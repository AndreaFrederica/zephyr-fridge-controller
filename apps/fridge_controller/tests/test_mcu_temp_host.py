# SPDX-License-Identifier: MIT
"""Test the actual legacy MCU-temperature wrapper using simulated PHY reads."""
from pathlib import Path
import subprocess
import tempfile

SRC=Path(__file__).resolve().parents[1]/'src'
HARNESS=r'''
#include <assert.h>
#include <stdio.h>
#include "fridge.h"
struct fridge_state state;
static int64_t clock_ms;
static bool connected;
static uint8_t raw;
static unsigned reads;
int64_t k_uptime_get(void) { return clock_ms; }
bool wifi_is_connected(void) { return connected; }
uint8_t temprature_sens_read(void) { reads++;return raw; }
int main(void) {
    raw=122;mcu_temperature_update();assert(!state.mcu_valid && reads==0);
    connected=true;mcu_temperature_update();
    assert(state.mcu_valid && state.mcu_c10==500 && reads==1);
    raw=32;clock_ms=4999;mcu_temperature_update();assert(reads==1);
    clock_ms=5000;mcu_temperature_update();assert(state.mcu_valid && state.mcu_c10==0);
    raw=14;clock_ms+=5000;mcu_temperature_update();
    assert(state.mcu_valid && state.mcu_c10==-100);
    raw=0;clock_ms+=5000;mcu_temperature_update();assert(!state.mcu_valid);
    raw=255;clock_ms+=5000;mcu_temperature_update();assert(!state.mcu_valid);
    raw=128;clock_ms+=5000;mcu_temperature_update();
    assert(state.mcu_valid && state.mcu_c10==533);
    connected=false;unsigned before=reads;mcu_temperature_update();
    assert(!state.mcu_valid && reads==before);
    connected=true;clock_ms+=5000;mcu_temperature_update();assert(state.mcu_valid);
    puts("PASS: MCU estimate conversion, invalid raw readings, PHY availability, sampling interval");
}
'''
with tempfile.TemporaryDirectory(prefix='fridge-mcu-test-') as temp:
    folder=Path(temp)
    (folder/'zephyr').mkdir()
    (folder/'zephyr/kernel.h').write_text('#include <stdint.h>\nint64_t k_uptime_get(void);\n')
    source=folder/'test.c';source.write_text(HARNESS)
    exe=folder/'test.exe'
    subprocess.run(['gcc','-std=gnu11','-Wall','-Wextra','-Werror','-I',str(folder),
                    '-I',str(SRC),str(source),str(SRC/'mcu_temp.c'),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
