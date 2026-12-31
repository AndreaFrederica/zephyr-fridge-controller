# SPDX-License-Identifier: MIT
"""Exercise actual history and rate code with a simulated clock and probes."""
from pathlib import Path
import re
import subprocess
import tempfile

SRC = Path(__file__).resolve().parents[1] / 'src'
HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define __packed __attribute__((packed))
#define __noinit
#define LOG_INF(...) ((void)0)
#define LOG_MODULE_REGISTER(...)
#define LOG_LEVEL_INF 3
#include "fridge.h"
#include "history.h"
struct fridge_state state;
static int64_t clock_ms;
static int64_t k_uptime_get(void) { return clock_ms; }
'''
CASES = r'''
static void reset(void) {
    clock_ms=0;
    state=(struct fridge_state){.sensor_valid=true,.cold_valid=true,.evap_valid=true};
    history_init();
}
static void add(uint32_t t, int16_t cold, int16_t evap, uint8_t flags) {
    struct hist_rec rec={.t_s=t,.cold=cold,.evap=evap,.flags=flags};
    ring_put(fast_recs,HIST_FAST_CAP,&hist.fast_head,&hist.fast_count,&rec);
}
static void line(int count) {
    for(int i=0;i<count;i++) add(i*5,100+i,-100-i*2,HIST_F_COLD|HIST_F_EVAP);
    clock_ms=(count-1)*5000LL;
}
int main(void) {
    int32_t rate;
    /* Uptime zero is a valid origin; one extra degree per 50 seconds = 72 C/h. */
    reset();line(8);rate_update_probes();
    assert(state.cold_rate_valid && state.cold_rate_c10_h==720);
    assert(state.evap_rate_valid && state.evap_rate_c10_h==-1440);
    reset();line(7);rate_update_probes();
    assert(!state.cold_rate_valid && !state.evap_rate_valid);
    reset();
    for(int i=0;i<10;i++)add(i,100+i,-100,HIST_F_COLD|HIST_F_EVAP);
    clock_ms=9000;assert(!probe_slope(0,history_count(true),1,&rate));

    /* Stationary and opposite trends, duplicate events, invalid samples. */
    reset();
    for(int i=0;i<9;i++) {
        add(i*5,100,-100+i,HIST_F_COLD|HIST_F_EVAP);
        add(i*5,-200,300,HIST_F_COLD|HIST_F_EVAP);
    }
    clock_ms=40000;rate_update_probes();
    assert(state.cold_rate_valid && state.cold_rate_c10_h==0);
    assert(state.evap_rate_valid && state.evap_rate_c10_h==720);
    reset();
    for(int i=0;i<9;i++)add(i*5,100+i,INT16_MIN,HIST_F_COLD);
    clock_ms=40000;rate_update_probes();
    assert(state.cold_rate_valid && !state.evap_rate_valid);
    state.cold_valid=false;rate_update_probes();assert(!state.cold_rate_valid);

    /* Only the last 300 seconds count, including when there are >60 events. */
    reset();
    for(int i=0;i<50;i++)add(i*5,1000-i,200,HIST_F_COLD|HIST_F_EVAP);
    for(int i=0;i<61;i++)add(300+i*5,100+i,-100-i*2,HIST_F_COLD|HIST_F_EVAP);
    clock_ms=600000;rate_update_probes();
    assert(state.cold_rate_valid && state.cold_rate_c10_h==720);
    assert(state.evap_rate_valid && state.evap_rate_c10_h==-1440);
    clock_ms+=16000;rate_update_probes();
    assert(!state.cold_rate_valid && !state.evap_rate_valid);

    /* Future timestamps and records lacking validity flags are excluded. */
    reset();add(UINT32_MAX,1000,1000,HIST_F_COLD|HIST_F_EVAP);line(8);
    add(36,2000,2000,0);clock_ms=36000;rate_update_probes();
    assert(state.cold_rate_valid && state.cold_rate_c10_h==720);
    assert(state.evap_rate_valid && state.evap_rate_c10_h==-1440);

    /* A warm boot clears stale ring metadata even when magic still matches. */
    hist.slow_count=HIST_SLOW_CAP;hist.slow_head=HIST_SLOW_CAP-1;
    clock_ms=0;history_init();
    assert(history_count(true)==0 && history_count(false)==0);
    assert(hist.fast_head==0 && hist.slow_head==0);
    history_tick();assert(history_count(true)==1 && history_count(false)==1);
    struct hist_rec rec;assert(history_get(true,0,&rec) && rec.t_s==0);
    for(int i=1;i<=8;i++) {
        clock_ms=i*5000;state.cold_c10=100+i;state.evap_c10=-100-i*2;history_tick();
    }
    for(size_t i=1;i<history_count(true);i++) {
        struct hist_rec prev;history_get(true,i-1,&prev);history_get(true,i,&rec);
        assert(rec.t_s>=prev.t_s);
    }
    puts("PASS: warm/cold/flat trends, window, readiness, invalid probes, events, fresh boot history");
}
'''
history = (SRC / 'history.c').read_text(encoding='utf-8')
history = re.sub(r'^#include.*$', '', history, flags=re.M)
control = (SRC / 'control.c').read_text(encoding='utf-8')
rate_code = control[control.index('static bool probe_slope'):]
with tempfile.TemporaryDirectory(prefix='fridge-rate-test-') as temp:
    folder=Path(temp)
    (folder/'zephyr').mkdir()
    (folder/'zephyr/kernel.h').write_text('/* host clock */\n')
    source=folder/'test.c'
    source.write_text(HARNESS+history+rate_code+CASES,encoding='utf-8')
    executable=folder/'test.exe'
    subprocess.run(['gcc','-std=gnu11','-Wall','-Wextra','-Werror','-I',str(folder),
                    '-I',str(SRC),str(source),'-o',str(executable)],check=True)
    subprocess.run([str(executable)],check=True)
