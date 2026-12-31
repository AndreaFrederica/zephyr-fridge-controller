Fridge controller reference
===========================

This Zephyr application targets the classic ESP32-WROOM-32(E) on
``esp32_devkitc/esp32/procpu`` with 4 MiB flash. Follow the repository
`build instructions <../../README.md>`_ for west, MCUboot, the ESP32 Wi-Fi
libraries and the Xtensa toolchain. Run the commands below from the repository
root after setting up the workspace.

Wiring and first power-up
-------------------------

Keep the compressor disconnected while testing. Use low-voltage indicators
or a dummy load. Check the relay input level during reset, boot and sensor
faults before attaching a load. GPIO16 starts inactive and is active high in
``boards/esp32_devkitc_esp32_procpu.overlay``. For an inverted driver, change
the devicetree flag and verify the hardware again. A GPIO requires a suitable
isolated driver and independent protection for the compressor.

* **Display.** ST7735R, 128 × 160 RGB565 on SPI3 at up to 8 MHz. Use SCK 18,
  MOSI 23, CS 5, D/C 17, RESET 4 and backlight 25. CS and RESET are active
  low. Check that GPIO5, a strapping pin, is not held low during reset. Drive
  the backlight through a suitable transistor if needed. The overlay sets
  both offsets to zero. Check module-specific offsets if the image is shifted.
* **Wall.** SHT4x at I²C address ``0x44`` on SDA 21 and SCL 22. Use pull-ups
  to 3.3 V. The controller samples this sensor every 100 ms.
* **Cold compartment.** DHT22 / AM2302 on GPIO27, with an external 4.7–10 kΩ
  pull-up to 3.3 V. The data line idles high. Sample interval is two seconds.
* **Evaporator.** MAX31865 on SPI2 with SCLK 14, MOSI 19, MISO 35 and CS 13.
  Use a PT100 with a 430 Ω reference resistor. Both the breakout and the
  devicetree must be configured for a three-wire probe. The firmware uses
  the 50 Hz filter and reads the evaporator once per second.
* **Keys.** K1–K4 connect GPIO34, GPIO26, GPIO33 and GPIO32 to ground.
  GPIO34 is input only and needs an external pull-up. The remaining keys
  use internal pull-ups. K3 and K4 held together for five seconds request a
  reboot.
* **UART0.** Use 115200 baud and 3.3 V levels with a common ground. Connect
  the adapter TX to GPIO3 and adapter RX to GPIO1. Avoid powering the board
  from two supplies. Do not apply 5 V to GPIOs.

The UI uses a 40 KiB RGB565 framebuffer and updates changed rows up to four
times per second. Use ``fridge colortest`` to check byte order and
``fridge display`` to inspect the rotation.

Configuration and control
-------------------------

The defaults in ``src/config.c`` are a 4.0 °C wall setpoint, 3.0 °C air limit,
1.0 °C hysteresis and minimum on/off times of 30/180 seconds. Configuration
validation requires a minimum off time of at least 120 seconds. Set these
values according to the compressor manufacturer's requirements.

The default dual-probe mode uses the evaporator cut-in threshold (−12 °C)
and the air limit to decide when to start. Cooling stops at the lower air
threshold or the evaporator cut-out (−26 °C), subject to the minimum run time.
If one probe is unavailable, this mode can operate on the other probe. If both
are unavailable, it inhibits starting and stops an active run once both have
been unavailable for 120 seconds. Other options are single-probe wall, air or
evaporator control, and the three-probe mode described below.

The shell provides the following commands. Changes made with ``fridge set``
are kept in memory until saved. Manual relay control bypasses the automatic
temperature and timing logic. Test it only with the load disconnected.::

   fridge status
   fridge get
   fridge set setpoint 4.0
   fridge set hysteresis 1.0
   fridge set min-on 30
   fridge set min-off 180
   fridge relay auto
   fridge save
   fridge load
   fridge net
   fridge hist fast 10

Settings are stored in ``/lfs1/fridge.json`` on the 192 KiB LittleFS partition.
Wi-Fi credentials are stored separately in plaintext in ``/lfs1/wifi.txt``.
Use the panel keyboard or Wi-Fi scan to enter credentials. The display shows
the station address after association. Protect physical access and backups.

Web dashboard
-------------

The HTTP server has no authentication or TLS. Restrict it to an isolated,
trusted network. Both settings and firmware can be changed through this
interface. Do not expose it to the public internet.

* ``GET /`` serves the dashboard.
* ``GET /api/status`` returns sensor, relay, network and build information.
* ``GET /api/hist`` returns history. ``GET /api/scan`` provides Wi-Fi scan data.
* ``POST /api/set`` accepts form fields for controller parameters.
* ``POST /api/wifi`` accepts ``ssid`` and ``pass`` to change the network.
* ``POST /api/ota`` receives an MCUboot application image.

Firmware installation and updates
---------------------------------

Build both images using sysbuild::

   west build --sysbuild -b esp32_devkitc/esp32/procpu -d build-fridge apps/fridge_controller

The default build uses MCUboot scratch swaps. The two 1344 KiB application
slots begin at ``0x20000`` and ``0x170000``. Confirm the generated partition
layout in ``build-fridge/fridge_controller/zephyr/zephyr.dts`` before flashing.
Back up the device first. An initial installation or a migration from a single
image layout requires installing the bootloader over UART. With the board in
download mode, substitute the actual serial port for PORT and run::

   esptool --chip esp32 --port PORT --baud 115200 write-flash 0x1000 build-fridge/mcuboot/zephyr/zephyr.bin 0x20000 build-fridge/fridge_controller/zephyr/zephyr.signed.bin

Use the application image alone for subsequent HTTP updates. Replace DEVICE
with the controller address. The server accepts raw bytes with a content
length and does not support chunked transfer encoding.::

   curl --fail --data-binary "@build-fridge/fridge_controller/zephyr/zephyr.signed.bin" http://DEVICE/api/ota

MCUboot signature verification is **disabled by default**. The filename
``zephyr.signed.bin`` does not guarantee cryptographic authentication.
The application streams the update to slot 1, requests a test boot and
restarts. The application confirms the image early in startup, before Wi-Fi
and the dashboard are ready. Automatic rollback only covers a reset before
confirmation. After reboot, check the build ID in ``GET /api/status`` and
verify the sensor values and relay behaviour.

Serial OTA uses ``fridge ota <bytes>``. Wait for the single ``@`` byte and send
one length byte followed by 1–128 payload bytes per block. Wait for ``K``
before the next block, sending exactly the declared number of bytes. Stop on
an error, timeout or ``N``. Do not retransmit an unacknowledged block in place.
Check for ``OTA OK`` and verify the build ID after reboot. Never run two update
methods concurrently.

Three-probe control
-------------------

The dashboard's ``壁温+空气+蒸发器`` button selects algorithm 4. Existing saved
algorithms retain their meanings. This mode uses the wall temperature as the
main thermostat, with compartment air and evaporator limits:

* Start only when all three probes are valid, the minimum off time has elapsed,
  wall temperature is at least ``setpoint + hysteresis/2``, air temperature is
  strictly above ``air_sp - hysteresis/2``, and the evaporator has reached
  ``evap_on`` and is above ``evap_off``.
* After the minimum on time, stop when **any** valid probe reaches its stop
  condition: wall at/below ``setpoint - hysteresis/2``, air at/below
  ``air_sp - hysteresis/2``, or evaporator at/below ``evap_off``.
* A missing probe inhibits starting. During a run, the remaining valid probes
  can still request a normal stop. If any missing probe has not produced a valid
  reading for 120 seconds, stop regardless of the minimum on time.
* The master disable still stops immediately. Manual relay mode bypasses
  automatic temperature control, as in the existing modes.

With wall setpoint 0 C, air setpoint 3 C, hysteresis 1.2 C, evaporator thresholds
-12/-26 C and minimum on/off times 60/300 seconds, starting requires wall
>= 0.6 C, air > 2.4 C and evaporator >= -12 C after five minutes off. After one
minute running, wall <= -0.6 C **or** air <= 2.4 C **or** evaporator <= -26 C
stops the compressor. Air need not reach 2.4 C if the wall is already cold enough.

The ``/api/set`` values for ``air-sp``, ``evap-on`` and ``evap-off`` are integer
tenths of a degree. The dashboard displays degrees and converts its buttons.
``setpoint`` and ``hysteresis`` accept decimal degrees.

Host regression checks (Python, GCC and Node.js required)::

   python apps/fridge_controller/tests/test_control_host.py
   python apps/fridge_controller/tests/test_http_host.py
   python apps/fridge_controller/tests/test_mcu_temp_host.py

Probe temperature trends
------------------------

The cold-compartment and evaporator cards show warming/cooling in C/min and
signed C/h. Each uses a least-squares fit over up to the most recent five
minutes of valid fast-history samples. At least eight distinct timestamps
spanning 30 seconds are required (normally about 35 seconds after boot).
Invalid probes, stale data and insufficient samples have no displayed rate.
These rates are diagnostic and do not change compressor control.

History starts fresh on every boot: its arrays live in SRAM ``.noinit`` for
placement, but MCUboot can overwrite them and uptime restarts at zero. History
is therefore not retained across firmware updates or resets.

Rate and boot-history regression check::

   python apps/fridge_controller/tests/test_rates_host.py

MCU temperature estimate
------------------------

The classic ESP32 does not support Zephyr's standard ESP32 temperature driver.
This application reads the legacy ``temprature_sens_read`` PHY function once
every five seconds while Wi-Fi is connected. The dashboard labels the converted
reading as an uncalibrated die-temperature estimate. Raw values 0 and 255 are
rejected; ``mcu`` and ``mcuv`` expose tenths of a degree and validity in status.
It does not participate in compressor control.

Repeated firmware updates
-------------------------

``CONFIG_IMG_ERASE_PROGRESSIVELY`` enables erasing slot-1 pages before writing
each new upload, including clearing old MCUboot trailer state. Both Web OTA and
serial OTA use the same image writer. An older running image that lacks erase
support must first be replaced through a direct serial flash operation.
