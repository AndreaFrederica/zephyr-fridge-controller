# SPDX-License-Identifier: MIT
"""Compile the actual thermostat/configuration functions and test without GPIO.

Run with Python and GCC on the host. All temperatures are in tenths of a C.
The clock and relay output are simulated; no hardware is contacted.
"""
from pathlib import Path
import subprocess
import tempfile

SRC = Path(__file__).resolve().parents[1] / 'src'

HARNESS = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fridge.h"
struct fridge_state state;
bool ui_dirty;
static int64_t now;
static int changes;
static int64_t k_uptime_get(void) { return now; }
#define LOG_WRN(...) ((void)0)
void relay_set(bool on) {
    if (state.relay_on != on) {
        state.relay_on = on;
        state.relay_changed_ms = now;
        changes++;
    }
}
'''

CASES = r'''
static void reset(bool on, int elapsed_s) {
    memset(&state,0,sizeof(state)); now=600000; changes=0;
    state.cfg=(struct fridge_config){
        .setpoint_c10=0,.hysteresis_c10=12,.air_sp_c10=30,
        .evap_on_c10=-120,.evap_off_c10=-260,
        .min_on_s=60,.min_off_s=300,.enabled=1,
        .rotation=180,.graph_min=2,.ctrl_algo=CTRL_ALGO_TRIPLE
    };
    state.sensor_valid=state.cold_valid=state.evap_valid=true;
    state.sensor_ok_ms=state.cold_ok_ms=state.evap_ok_ms=now;
    state.relay_auto=true; state.relay_on=on;
    state.relay_changed_ms=now-(int64_t)elapsed_s*1000;
    state.temperature_c10=6; state.cold_c10=85; state.evap_c10=-120;
}
static void expect(bool on) { thermostat_update(); assert(state.relay_on==on); }
static void lose(int sensor, int age_s) {
    switch(sensor) {
    case 0: state.sensor_valid=false;state.sensor_ok_ms=now-age_s*1000LL;break;
    case 1: state.cold_valid=false;state.cold_ok_ms=now-age_s*1000LL;break;
    case 2: state.evap_valid=false;state.evap_ok_ms=now-age_s*1000LL;break;
    }
}
int main(void) {
    /* Starting needs wall demand AND warm evaporator AND non-cold air. */
    const int wall[]={-6,0,5,6,7};
    const int air[]={23,24,25,85};
    const int evap[]={-260,-121,-120,-119};
    for(size_t w=0;w<5;w++)for(size_t a=0;a<4;a++)for(size_t e=0;e<4;e++) {
        reset(false,300); state.temperature_c10=wall[w];state.cold_c10=air[a];
        state.evap_c10=evap[e];
        expect(wall[w]>=6 && air[a]>24 && evap[e]>=-120);
    }
    reset(false,299); expect(false); now+=1000;expect(true);
    assert(changes==1 && state.relay_changed_ms==now);
    reset(false,300);state.cfg.evap_off_c10=-120;expect(false);

    /* Each probe can independently request a stop, including exact limits. */
    for(int mask=0;mask<8;mask++)for(int seconds=59;seconds<=60;seconds++) {
        reset(true,seconds);
        if(mask&1)state.temperature_c10=-6;
        if(mask&2)state.cold_c10=24;
        if(mask&4)state.evap_c10=-260;
        expect(!(mask && seconds==60));
    }
    reset(true,60);state.temperature_c10=-5;state.cold_c10=25;
    state.evap_c10=-259;expect(true);

    /* Wall stops even with warm air; no restart until all gates reopen. */
    reset(true,60);state.temperature_c10=-6;expect(false);
    now+=300000;state.temperature_c10=5;expect(false);
    state.temperature_c10=6;state.evap_c10=-121;expect(false);
    state.evap_c10=-120;state.cold_c10=24;expect(false);
    state.cold_c10=25;expect(true);

    /* Every missing probe inhibits start; long failures stop immediately. */
    for(int sensor=0;sensor<3;sensor++) {
        reset(false,300);lose(sensor,1);expect(false);
        reset(true,60);lose(sensor,119);expect(true);
        now+=1000;expect(false);
        reset(true,1);lose(sensor,120);expect(false);
    }
    reset(true,60);lose(0,1);state.evap_c10=-260;expect(false);
    reset(true,60);lose(2,1);state.cold_c10=24;expect(false);
    reset(true,60);lose(1,1);state.temperature_c10=-6;expect(false);
    reset(false,300);lose(0,120);expect(false);
    state.sensor_valid=true;state.sensor_ok_ms=now;expect(true);
    reset(true,1);state.cfg.enabled=0;expect(false);
    reset(false,300);state.relay_auto=false;expect(false);
    reset(true,60);state.relay_auto=false;state.evap_c10=-300;expect(true);

    /* Existing modes retain their original independent control behavior. */
    reset(false,300);state.cfg.ctrl_algo=CTRL_ALGO_WALL;
    state.evap_c10=-300;state.cold_c10=0;expect(true);
    reset(false,300);state.cfg.ctrl_algo=CTRL_ALGO_AIR;
    state.temperature_c10=-100;state.evap_c10=-300;expect(true);
    reset(false,300);state.cfg.ctrl_algo=CTRL_ALGO_EVAP;
    state.temperature_c10=-100;state.cold_c10=0;expect(true);
    reset(false,300);state.cfg.ctrl_algo=CTRL_ALGO_DUAL;
    state.temperature_c10=-100;state.cold_c10=24;expect(true);

    /* The normal API/config path accepts mode 4 and preserves tenths. */
    reset(false,300);
    for(int mode=0;mode<=4;mode++) {state.cfg.ctrl_algo=mode;assert(config_validate(&state.cfg)==0);}
    state.cfg.ctrl_algo=5;assert(config_validate(&state.cfg)<0);
    state.cfg.ctrl_algo=3;
    assert(fridge_set_value("ctrl-algo","4")==0);
    assert(state.cfg.ctrl_algo==CTRL_ALGO_TRIPLE);
    assert(fridge_set_value("ctrl-algo","5")<0);
    assert(state.cfg.ctrl_algo==CTRL_ALGO_TRIPLE);
    assert(fridge_set_value("air-sp","31")==0 && state.cfg.air_sp_c10==31);
    assert(fridge_set_value("setpoint","-0.1")==0 && state.cfg.setpoint_c10==-1);
    assert(fridge_set_value("evap-on","-130")==0 && state.cfg.evap_on_c10==-130);
    puts("PASS: start/stop thresholds, all three probes, timing, faults, legacy modes, configuration");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='fridge-control-test-') as temp:
    folder = Path(temp)
    (folder / 'zephyr').mkdir()
    (folder / 'zephyr/kernel.h').write_text('/* Host clock defined by test. */\n')
    control = (SRC / 'control.c').read_text(encoding='utf-8')
    config = (SRC / 'config.c').read_text(encoding='utf-8')
    thermostat = control[control.index('void  thermostat_update'):control.index('void read_sensor')]
    validation = config[config.index('int  config_validate'):config.index('int  config_save')]
    setters = config[config.index('int  parse_c10'):]
    source = folder / 'test.c'
    source.write_text(HARNESS + thermostat + validation + setters + CASES, encoding='utf-8')
    executable = folder / 'test.exe'
    subprocess.run(['gcc','-std=gnu11','-Wall','-Wextra','-Werror','-I',str(folder),
                    '-I',str(SRC),str(source),'-o',str(executable)],check=True)
    subprocess.run([str(executable)],check=True)
