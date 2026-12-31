# SPDX-License-Identifier: MIT
"""Host regression checks for the firmware's HTTP transport and embedded JS.

Requires GCC and Node.js. Compiles the actual C functions from httpd.c with
host socket adapters and inert application handlers; never contacts hardware.
"""

import os
from pathlib import Path
import socket
import subprocess
import tempfile
import time
import unittest


SRC = Path(__file__).resolve().parents[1] / "src"


def section(text, start, end):
    return text[text.index(start):text.index(end)]


HOST = r'''
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
typedef intptr_t ssize_t;
#define zsock_pollfd pollfd
#define zsock_poll WSAPoll
#define ZSOCK_POLLIN POLLRDNORM
#define ZSOCK_MSG_DONTWAIT 0
#define zsock_close closesocket
static int64_t k_uptime_get(void) { return GetTickCount64(); }
static void k_sleep(int ms) { Sleep(ms); }
static ssize_t host_io(int fd, char *buf, size_t n, bool tx) {
    u_long nonblock = 1;
    ioctlsocket(fd, FIONBIO, &nonblock);
    int rc = tx ? send(fd, buf, (int)n, 0) : recv(fd, buf, (int)n, 0);
    if (rc < 0) {
        errno = WSAGetLastError() == WSAEWOULDBLOCK ? EAGAIN : ECONNRESET;
    }
    return rc;
}
#define zsock_recv(fd,b,n,f) host_io(fd,b,n,false)
#define zsock_send(fd,b,n,f) host_io(fd,(char *)b,n,true)
#define zsock_setsockopt(fd,l,o,v,n) setsockopt(fd,l,o,(const char *)v,n)
#else
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <poll.h>
#include <time.h>
#define zsock_pollfd pollfd
#define zsock_poll poll
#define ZSOCK_POLLIN POLLIN
#define ZSOCK_MSG_DONTWAIT MSG_DONTWAIT
#define zsock_close close
#define zsock_recv recv
#define zsock_send send
#define zsock_setsockopt setsockopt
static int64_t k_uptime_get(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void k_sleep(int ms) { usleep(ms * 1000); }
#endif
#define zsock_socket socket
#define zsock_bind bind
#define zsock_listen listen
#define zsock_accept accept
#define snprintk snprintf
#define MIN(a,b) ((a)<(b)?(a):(b))
#define K_MSEC(ms) (ms)
#define ARG_UNUSED(x) (void)(x)
#define LOG_ERR(...) ((void)0)
#define LOG_WRN(...) ((void)0)
#define LOG_INF(...) ((void)0)
/* Shorten production deadlines for repeatable, fast host checks. */
#define HTTP_HEADER_TIMEOUT_MS 250
#define HTTP_IO_TIMEOUT_MS 250
#define HTTP_OTA_TIMEOUT_MS 250
static int test_port;
#define HTTP_PORT test_port
static bool httpd_listening;
static int httpd_err;
static char hdr_buf[192], json_buf[700];
#include "web_page.h"
'''

STUBS = r'''
static bool iface_ready(void) { return true; }
static void build_json(void) { strcpy(json_buf, "{\"ok\":1}"); }
static void build_scan_json(void) { strcpy(json_buf, "{\"nets\":[]}"); }
static void wifi_scan_start(void) {}
static void api_set(int fd, char *b) { respond(fd,"200 OK","text/plain",b,strlen(b)); }
static void api_wifi(int fd, char *b) { api_set(fd,b); }
static void handle_hist(int fd, const char *path) {
    /* Exercise backpressure on a body larger than the host TCP send buffer. */
    static char large[32 * 1024 * 1024];
    respond(fd,"200 OK","application/octet-stream",large,sizeof(large));
}
'''

FLASH = r'''
#define PARTITION_SIZE(x) (2 * 1024 * 1024)
#define PARTITION_ID(x) 1
#define BOOT_UPGRADE_TEST 0
#define SYS_REBOOT_COLD 0
#define k_msleep k_sleep
struct flash_img_context { FILE *file; };
static int flash_img_init_id(struct flash_img_context *ctx, int id) {
    if (ctx->file) fclose(ctx->file);
    ctx->file = fopen("uploaded.bin", "wb");
    return ctx->file ? 0 : -EIO;
}
static int flash_img_buffered_write(struct flash_img_context *ctx,
                                   const uint8_t *data, size_t n, bool final) {
    FILE *fail = fopen("fail-write", "rb");
    if (fail) { fclose(fail); return -EIO; }
    if (n && fwrite(data,1,n,ctx->file) != n) return -EIO;
    fflush(ctx->file);
    if (final) { fclose(ctx->file); ctx->file = NULL; }
    return 0;
}
static int boot_request_upgrade(int mode) {
    FILE *fail = fopen("fail-upgrade", "rb");
    if (fail) { fclose(fail); return -EIO; }
    FILE *f = fopen("upgrade-requested", "wb"); fclose(f); return 0;
}
static void sys_reboot(int mode) {
    FILE *f = fopen("reboot-requested", "wb"); fclose(f);
}
'''

MAIN = r'''
int main(int argc, char **argv) {
    if (argc == 1) {
        fwrite(web_index_html,1,sizeof(web_index_html)-1,stdout);
        return 0;
    }
#ifdef _WIN32
    WSADATA w; WSAStartup(MAKEWORD(2,2),&w);
#endif
    test_port = atoi(argv[1]);
    http_thread(NULL,NULL,NULL);
    return 0;
}
'''


class HttpRegression(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="fridge-http-test-")
        folder = Path(cls.tmp.name)
        source = (SRC / "httpd.c").read_text(encoding="utf-8")
        transport = section(source, "static ssize_t recv_until", "static void build_json")
        handler = section(source, "static long request_content_length", "/* Binding before")
        ota = section(source, "static struct flash_img_context ota_ctx", "/* Binary dump")
        worker = section(source, "static void http_thread(", "K_THREAD_STACK_DEFINE")
        (folder / "server.c").write_text(
            HOST + transport + FLASH + ota + STUBS + handler + worker + MAIN,
            encoding="utf-8"
        )
        cls.exe = folder / "server.exe"
        command = ["gcc", "-std=gnu11", "-I", str(SRC), str(folder / "server.c"),
                   "-o", str(cls.exe)]
        if os.name == "nt":
            command.append("-lws2_32")
        subprocess.run(command, check=True, capture_output=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def setUp(self):
        self.files = Path(self.tmp.name)
        for name in ("uploaded.bin", "upgrade-requested", "reboot-requested",
                     "fail-write", "fail-upgrade"):
            (self.files / name).unlink(missing_ok=True)
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]
        self.server = subprocess.Popen([str(self.exe), str(self.port)], cwd=self.files)
        for _ in range(100):
            try:
                with self.connect():
                    break
            except OSError:
                time.sleep(0.02)
        else:
            self.fail("host HTTP server did not start")

    def tearDown(self):
        self.server.terminate()
        self.server.wait(timeout=3)

    def connect(self):
        return socket.create_connection(("127.0.0.1", self.port), timeout=2)

    def status(self):
        with self.connect() as s:
            s.sendall(b"GET /api/status HTTP/1.0\r\n\r\n")
            result = b""
            while chunk := s.recv(4096):
                result += chunk
        self.assertIn(b"200 OK", result)
        self.assertTrue(result.endswith(b'{"ok":1}'), result)

    def test_idle_connection_releases_worker(self):
        with self.connect() as stalled:
            time.sleep(0.05)
            self.status()
            self.assertEqual(stalled.recv(1), b"")

    def test_partial_header_is_not_dispatched(self):
        with self.connect() as stalled:
            stalled.sendall(b"GET /api/status HTTP/1.1\r\nHost:")
            self.assertEqual(stalled.recv(4096), b"")
            self.status()

    def test_header_deadline_is_not_reset_by_trickle(self):
        with self.connect() as s:
            s.sendall(b"GET /api/status HTTP/1.1\r\nX:")
            for _ in range(3):
                time.sleep(0.06)
                s.sendall(b"x")
            start = time.monotonic()
            self.assertEqual(s.recv(4096), b"")
            self.assertLess(time.monotonic() - start, 0.2)
            self.status()

    def test_fragmented_complete_header(self):
        with self.connect() as s:
            s.sendall(b"GET /api/status HTTP/1.1\r\n")
            time.sleep(0.03)
            s.sendall(b"Host: localhost\r\n\r\n")
            self.assertIn(b"200 OK", s.recv(4096))

    def test_oversized_header(self):
        with self.connect() as s:
            # Fill the parser's limit exactly. Extra unread bytes make Windows
            # close with RST, which can discard the otherwise valid 431 reply.
            prefix = b"GET / HTTP/1.1\r\nX: "
            s.sendall(prefix + b"x" * (1535 - len(prefix)))
            self.assertIn(b"431 Request Header Fields Too Large", s.recv(4096))
        self.status()

    def test_nonreading_client_releases_worker(self):
        with self.connect() as stalled:
            stalled.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024)
            stalled.sendall(b"GET /api/hist HTTP/1.0\r\n\r\n")
            time.sleep(0.1)
            self.status()

    def test_stalled_upload_releases_worker(self):
        with self.connect() as stalled:
            stalled.sendall(b"POST /api/ota/1024 HTTP/1.0\r\nContent-Length: 1024\r\n\r\n")
            time.sleep(0.05)
            self.status()
            self.assertIn(b"500 Internal Error", stalled.recv(4096))
            self.assertFalse((self.files / "upgrade-requested").exists())
            self.assertFalse((self.files / "reboot-requested").exists())

    def upload(self, image, path=b"/api/ota", field=b"Content-Length"):
        with self.connect() as s:
            header = b"POST " + path + b" HTTP/1.1\r\nHost: localhost\r\n"
            if field:
                header += field + b": " + str(len(image)).encode() + b"\r\n"
            s.sendall(header + b"\r\n")
            # Deliberately separate the headers and body, then fragment it.
            time.sleep(0.03)
            for i in range(0, len(image), 137):
                s.sendall(image[i:i+137])
                time.sleep(0.002)
            response = b""
            while chunk := s.recv(4096):
                response += chunk
        return response

    def test_ota_content_length_and_url_forms(self):
        image = bytes(range(256)) * 17
        for path, field in ((b"/api/ota", b"Content-Length"),
                            (b"/api/ota", b"content-length"),
                            (b"/api/ota/4352", None)):
            with self.subTest(path=path, field=field):
                response = self.upload(image, path, field)
                self.assertIn(b"200 OK", response)
                self.assertIn(b"ok, rebooting", response)
                self.assertEqual((self.files / "uploaded.bin").read_bytes(), image)
                self.assertTrue((self.files / "upgrade-requested").exists())
                self.assertTrue((self.files / "reboot-requested").exists())
                self.status()

    def test_ota_header_and_body_in_one_packet(self):
        image = b"\x00\xff\r\n\r\n" * 10
        with self.connect() as s:
            s.sendall(b"POST /api/ota/60 HTTP/1.0\r\n\r\n" + image)
            self.assertIn(b"200 OK", s.recv(4096))
        self.status()
        self.assertEqual((self.files / "uploaded.bin").read_bytes(), image)

    def test_ota_abort_then_retry(self):
        with self.connect() as s:
            s.sendall(b"POST /api/ota/4096 HTTP/1.0\r\n\r\npartial")
        self.status()
        self.assertFalse((self.files / "upgrade-requested").exists())
        image = b"replacement" * 100
        self.assertIn(b"200 OK", self.upload(image))
        self.assertEqual((self.files / "uploaded.bin").read_bytes(), image)

    def test_ota_flash_error_never_requests_upgrade(self):
        (self.files / "fail-write").touch()
        with self.connect() as s:
            s.sendall(b"POST /api/ota/4 HTTP/1.0\r\n\r\ntest")
            self.assertIn(b"500 Internal Error", s.recv(4096))
        self.status()
        self.assertFalse((self.files / "upgrade-requested").exists())
        self.assertFalse((self.files / "reboot-requested").exists())

    def test_ota_upgrade_error_never_reboots(self):
        (self.files / "fail-upgrade").touch()
        self.assertIn(b"500 Internal Error", self.upload(b"test"))
        self.assertFalse((self.files / "reboot-requested").exists())

    def test_fragmented_form_body(self):
        with self.connect() as s:
            s.sendall(b"POST /api/set HTTP/1.0\r\nContent-Length: 12\r\n\r\n")
            time.sleep(0.03)
            s.sendall(b"setpoint=1.5")
            response = b""
            while chunk := s.recv(4096):
                response += chunk
            self.assertTrue(response.endswith(b"setpoint=1.5"), response)

    def test_compiled_page_javascript(self):
        html = subprocess.check_output([str(self.exe)])
        script = html.split(b"<script>")[1].split(b"</script>")[0]
        # Execute definitions without starting periodic fetches.
        script = script.replace(
            b"tick();setInterval(tick,1000);loadHist();setInterval(loadHist,30000);", b""
        )
        script += b"\nif(!barHTML('test',1,2,'red').includes(\"class='br'\"))throw Error('bar');"
        script += b"\nif(!barHTML('test',null,null,'red').includes('--'))throw Error('null');"
        self.assertIn(b"id='a4'", html)
        self.assertIn(b"setv('ctrl-algo',4)", html)
        script += b"\nvar calls=[];setv=(k,v)=>calls.push([k,String(v)]);"
        script += b"\nS={asp:30,sp:0,eon:-120,eoff:-260,moff:120,hy:1};"
        script += b"\nadj('air-sp',0.1);adj('setpoint',-0.1);adj('evap-on',-10);"
        script += b"\nadj('evap-off',10);adj('min-off',-30);adj('hysteresis',-0.1);"
        script += b"\nvar want=[['air-sp','31'],['setpoint','-0.1'],['evap-on','-130'],['evap-off','-250'],['min-off','120'],['hysteresis','0.1']];"
        script += b"\nif(JSON.stringify(calls)!==JSON.stringify(want))throw Error(JSON.stringify(calls));"
        script += b"\nvar rateEl={};var document={getElementById:()=>rateEl};"
        script += "\nshowRate('x',720,true,true);if(rateEl.textContent!=='升温 1.20 °C/min（+72.0 °C/h）')throw Error(rateEl.textContent);".encode('utf-8')
        script += "\nshowRate('x',-1440,true,true);if(rateEl.textContent!=='降温 2.40 °C/min（-144.0 °C/h）')throw Error(rateEl.textContent);".encode('utf-8')
        script += "\nshowRate('x',0,true,true);if(!rateEl.textContent.startsWith('平稳'))throw Error('flat');".encode('utf-8')
        script += "\nshowRate('x',720,false,true);if(rateEl.textContent!=='变化率：等待数据')throw Error('pending');".encode('utf-8')
        script += "\nshowRate('x',720,true,false);if(rateEl.textContent!=='变化率：探头异常')throw Error('fault');".encode('utf-8')
        subprocess.run(["node"], input=script, check=True, capture_output=True)


if __name__ == "__main__":
    unittest.main(verbosity=2)
