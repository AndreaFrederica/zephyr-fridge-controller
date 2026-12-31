# SPDX-License-Identifier: MIT

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(fridge_controller)

target_sources(app PRIVATE
	src/main.c
	src/config.c
	src/control.c
	src/mcu_temp.c
	src/display.c
	src/ui.c
	src/keys.c
	src/shell.c
	src/bridge.c
	src/wifi.c
	src/httpd.c
	src/history.c
	src/ota_serial.c
	src/keyboard.c
)
# Short git hash, reported by /api/status so an update can be verified remotely.
execute_process(
	COMMAND git -C "${CMAKE_CURRENT_SOURCE_DIR}" rev-parse --short HEAD
	OUTPUT_VARIABLE FRIDGE_GIT
	OUTPUT_STRIP_TRAILING_WHITESPACE
	ERROR_QUIET
)
execute_process(
	COMMAND git -C "${CMAKE_CURRENT_SOURCE_DIR}" status --porcelain -- .
	OUTPUT_VARIABLE FRIDGE_DIRTY
	OUTPUT_STRIP_TRAILING_WHITESPACE
	ERROR_QUIET
)
string(TIMESTAMP FRIDGE_STAMP "%m%d-%H%M" UTC)
if(NOT FRIDGE_GIT)
	set(FRIDGE_GIT "unknown")
endif()
if(FRIDGE_DIRTY)
	set(FRIDGE_GIT "${FRIDGE_GIT}-dirty")
endif()
set(FRIDGE_GIT "${FRIDGE_GIT}/${FRIDGE_STAMP}")
target_compile_definitions(app PRIVATE FRIDGE_BUILD_ID="${FRIDGE_GIT}")
