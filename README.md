# Zephyr Fridge Controller

基于经典 ESP32 的冰箱温控器。可独立使用四键面板和 128 × 160 彩屏，也可以在局域网查看温度曲线、调整控制参数和升级固件。

## 硬件与控制

目标板为 `esp32_devkitc/esp32/procpu`，使用 4 MiB Flash 分区布局。接线以[设备树 overlay](apps/fridge_controller/boards/esp32_devkitc_esp32_procpu.overlay)为准。

| 部件 | 接口和 GPIO |
| --- | --- |
| 壁温与湿度 | SHT4x，I²C 地址 `0x44`，SDA 21、SCL 22 |
| 冷藏室空气 | DHT22 / AM2302，数据 27，外接 4.7–10 kΩ 上拉至 3.3 V |
| 蒸发器 | MAX31865，三线 PT100、430 Ω 参考电阻，SCK 14、MOSI 19、MISO 35、CS 13 |
| ST7735R 显示屏 | SCK 18、MOSI 23、CS 5、D/C 17、RESET 4、背光 25 |
| 四个低电平按键 | K1–K4 依次为 34、26、33、32，GPIO34 需要外部上拉 |
| 压缩机继电器控制 | GPIO16，默认高电平有效 |

默认按空气与蒸发器双探头控制。还可选壁温、空气、蒸发器单探头模式，以及壁温主控、空气和蒸发器限温的三探头模式。默认最短运行 30 秒、最短停机 180 秒。各模式在探头缺失时的策略有差异，见[使用说明](apps/fridge_controller/README.rst)及[控制逻辑](apps/fridge_controller/src/control.c)。

> 首次通电先断开压缩机，用低压测试负载核实启动电平、继电器极性、探头故障处理和最短停机时间。GPIO 只能驱动适配的控制电路。实际负载需要符合额定启动电流要求的隔离与保护装置。手动继电器模式会绕过自动温控。

## 编译

准备 Git、已激活的 Python 3.12 或更新版本虚拟环境、CMake、Ninja、设备树编译器和 Zephyr SDK 1.0.1 的 `xtensa-espressif_esp32_zephyr-elf` 工具链。从空工作区开始运行以下命令。

```sh
python -m pip install west
west init -m https://github.com/AndreaFrederica/zephyr-fridge-controller fridge-workspace
cd fridge-workspace
west update
python -m pip install -r zephyr/scripts/requirements-base.txt -r modules/hal/espressif/zephyr/requirements.txt -r bootloader/mcuboot/scripts/requirements.txt
west zephyr-export
west blobs fetch hal_espressif
cd zephyr-fridge-controller
west build --sysbuild -b esp32_devkitc/esp32/procpu -d build-fridge apps/fridge_controller
```

[west.yml](west.yml) 固定公开的 Zephyr 4.4.99 提交，按需引入 Espressif HAL、LittleFS、MCUboot 和加密库。Wi-Fi 需要按 Espressif 的许可另行获取库文件。初装使用 `build-fridge/mcuboot/zephyr/zephyr.bin` 和 `build-fridge/fridge_controller/zephyr/zephyr.signed.bin`，操作前核对[分区和升级说明](apps/fridge_controller/README.rst)。

## 使用与安全

在面板设置中选择 Wi-Fi 并输入密码。设备连网后，可在浏览器访问面板显示的地址。`GET /api/status` 中的 `build` 字段包含配置构建时的应用提交号和 UTC 时间。串口控制台使用 115200 波特率，输入 `fridge status` 或 `fridge get` 查看当前状态。

**当前 HTTP 控制和 OTA 接口没有鉴权或 TLS，MCUboot 默认未启用固件签名验证。** `zephyr.signed.bin` 是构建系统生成的文件名。请仅在隔离且可信的网络运行，避免将端口暴露到公网。设备在 LittleFS 中以明文保存运行时输入的 Wi-Fi 信息，请保护设备和 Flash 备份。

## 主机端测试

安装 Python、GCC 和 Node.js 后在本仓库根目录运行。测试使用模拟输入，不需要连接继电器或 ESP32。

```sh
python apps/fridge_controller/tests/test_control_host.py
python apps/fridge_controller/tests/test_http_host.py
python apps/fridge_controller/tests/test_mcu_temp_host.py
python apps/fridge_controller/tests/test_rates_host.py
```

## 许可

本项目自有代码使用 [MIT 许可证](LICENSE)。[5×7 字体表](apps/fridge_controller/src/font5x7.h)保留原有 [Apache-2.0](LICENSES/Apache-2.0.txt) 标注。外部依赖均遵循各自许可。
