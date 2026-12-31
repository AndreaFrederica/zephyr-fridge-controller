# Zephyr Fridge Controller

一块 **ESP32** 同时监测箱壁、冷藏室空气和蒸发器，控制压缩机启停。四键彩屏离线可用。连上 Wi-Fi 后，可以在浏览器里对照温度曲线和压缩机运行时段，排查制冷过度或频繁启动。

[接线](#硬件接线) · [首刷](#编译与首刷) · [面板](#面板操作) · [温控](#温控模式) · [网页](#网页与接口) · [升级](#固件升级) · [English](apps/fridge_controller/README.rst)

![三幅 128 × 160 面板画面，依次为温湿度与压缩机状态、最短停机时间设置、Wi-Fi 扫描列表](docs/images/panel.png)

*画面由固件的 [UI](apps/fridge_controller/src/ui.c) 和 [显示驱动](apps/fridge_controller/src/display.c) 渲染。本文的温度、网络和历史数据均为示例。*

左图的 `3.8 C` 是箱壁温度，`COLD` 是冷藏室空气温湿度，`EVAP` 是蒸发器温度。右上角 `RUN` 表示总开关已启用。看压缩机当前是否运行，要读下方的 `COMP ON` 或 `COMP OFF`。图中的 `STOP NOW` 表示最短运行时间已过，温控条件满足时可以停机。

> [!WARNING]
> 初次测试请断开压缩机，用低压指示灯或测试负载确认继电器极性、复位时的输出和故障处理。GPIO16 只能连接合适的驱动电路。接入实际负载时，隔离、启动电流额定值和独立保护装置都需要符合设备要求。手动模式会绕过自动温控与启停延时。

## 硬件接线

参考板为经典 **ESP32-WROOM-32 / 32E**，使用 4 MiB Flash。下表是 ESP32 的 GPIO 编号，信号使用 3.3 V 逻辑。换板时请先核对[设备树配置](apps/fridge_controller/boards/esp32_devkitc_esp32_procpu.overlay)。

| 部件 | 接到 ESP32 | 接线要点 |
| --- | --- | --- |
| 箱壁 · SHT4x | SDA 21，SCL 22 | I²C 地址 `0x44`，上拉至 3.3 V |
| 冷藏室 · DHT22 / AM2302 | DATA 27 | 外接 4.7–10 kΩ 上拉至 3.3 V，每 2 秒采样 |
| 蒸发器 · MAX31865 + PT100 | SCK 14，MOSI 19，MISO 35，CS 13 | 三线 PT100，430 Ω 参考电阻，模块跳线也要设为三线 |
| 128 × 160 彩屏 · ST7735R | SCK 18，MOSI 23，CS 5，D/C 17，RESET 4，BL 25 | SPI 写入，背光高电平有效。上电时避免拉低 GPIO5 |
| K1 / K2 / K3 / K4 | 34 / 26 / 33 / 32 | 按下接地。GPIO34 需外部上拉，其余三路启用内部上拉 |
| 继电器驱动输入 | 16 | 默认高电平有效，固件初始化时置为非活动状态 |
| UART0 | RX 3，TX 1，GND | USB 串口的 TX 接 3，RX 接 1，115200 波特率 |

## 编译与首刷

先按 [Zephyr 安装指南](https://docs.zephyrproject.org/latest/develop/getting_started/index.html) 准备 Git、CMake、Ninja、设备树编译器和已激活的 Python 3.12+ 虚拟环境。验证过的组合是 [Zephyr 4.4.99](west.yml)、west 1.5.0 和 Zephyr SDK 1.0.1 的 `xtensa-espressif_esp32_zephyr-elf` 工具链。

从空目录开始。`west init` 会克隆本项目，`west update` 按清单获取 Zephyr 和依赖。Wi-Fi 所需的 Espressif 二进制库单独下载。

```sh
python -m pip install west
west init -m https://github.com/AndreaFrederica/zephyr-fridge-controller fridge-workspace
cd fridge-workspace
west update
python -m pip install -r zephyr/scripts/requirements-base.txt
python -m pip install -r modules/hal/espressif/zephyr/requirements.txt
python -m pip install -r bootloader/mcuboot/scripts/requirements.txt
west zephyr-export
west blobs fetch hal_espressif
cd zephyr-fridge-controller
west build --sysbuild -b esp32_devkitc/esp32/procpu -d build-fridge apps/fridge_controller
```

下文在 `zephyr-fridge-controller` 仓库根目录操作。第一次安装要先备份设备，再核对 `build-fridge/fridge_controller/zephyr/zephyr.dts` 的分区。**仅当布局与下表相符时使用这些地址。**

| 用途 | 首刷地址 | 文件名 |
| --- | --- | --- |
| MCUboot | `0x1000` | `zephyr.bin` |
| 应用 | `0x20000` | `zephyr.signed.bin` |

引导镜像在 `build-fridge/mcuboot/zephyr/` 下，应用镜像在 `build-fridge/fridge_controller/zephyr/` 下。注意应用目录里也有一个 `zephyr.bin`，首刷应用分区要选带 `.signed` 的文件。

<details>
<summary><b>通过串口首次写入</b> · 会覆盖上述分区</summary>

关闭串口终端，在下载模式下将 `PORT` 换成实际设备名，例如 `COM5` 或 `/dev/ttyUSB0`。以下命令使用 esptool 5.x。没有自动下载电路时，按住 BOOT、轻按 EN，再松开 BOOT。

```sh
esptool --chip esp32 --port PORT --baud 115200 write-flash 0x1000 build-fridge/mcuboot/zephyr/zephyr.bin 0x20000 build-fridge/fridge_controller/zephyr/zephyr.signed.bin
```

写完复位，用 115200 波特率打开 UART0。保持压缩机断开，输入以下命令。

```text
fridge status
fridge get
fridge net
```

三路探头都接好后，应看到 `sensor=ok`、`cold_ok=1` 和 `evap_ok=1`。同时检查 `mode=auto`、`relay` 和保护剩余秒数 `protection`。如果温度异常，请先确认传感器位置、供电及 MAX31865 跳线。

</details>

## 面板操作

| 当前画面 | K1 / K2 | K3 | K4 |
| --- | --- | --- | --- |
| 主屏 | 设定值 ±0.5 °C | 打开设置 | 保存 |
| 设置页 | 调整数值或打开键盘 | 选择下一项 | 保存并退出 |
| 屏幕键盘 | 向左 / 右移动 | 输入字符或执行所选操作 | 删除一个字符 |
| Wi-Fi 扫描 | 上 / 下选择网络 | 选中网络，进入密码页 | 返回 |

配网时按 K3 选到 `WIFI SSID`，按 K1 打开键盘，移到末行 `SCAN` 再按 K3。选择 **2.4 GHz** 网络，输入密码，选中 `OK` 并按 K3 提交。键盘提供小写字母、数字及 `-._@`，请先确认能输入密码。设置页底部显示 IP。长按 K3 和 K4 五秒可以重启，倒计时期间松开即可取消。

> [!TIP]
> 默认双探头模式下，要改变冷藏室的停机温度，请在网页里调 **空气设定**。主屏的 `SET` 和 K1 / K2 修改的是另一项 `setpoint`，默认模式不使用它判断启停。

## 温控模式

**为什么温度升高了，压缩机还没有启动？** 默认最短停机时间是 180 秒。停机 90 秒后，即使温度已达到启动条件，也要再等 90 秒。上电后同样要等这个保护期。默认最短运行时间为 30 秒，关闭总开关或探头故障超时可以提前停机。

网页可以选择以下五种模式。表中温度按[默认参数](apps/fridge_controller/src/config.c)计算，假设相关探头均有效，且已满足最短时间。每一行的开机条件须同时满足，停机条件满足任意一项即可。

| 模式 | 开机条件 | 停机条件 |
| --- | --- | --- |
| **蒸发器 + 空气**（默认） | 蒸发器 ≥ −12 °C，空气 ≥ 2.5 °C | 空气 ≤ 2.5 °C 或蒸发器 ≤ −26 °C |
| 壁温 + 空气 + 蒸发器 | 箱壁 ≥ 4.5 °C，空气 > 2.5 °C，蒸发器 ≥ −12 °C | 箱壁 ≤ 3.5 °C、空气 ≤ 2.5 °C 或蒸发器 ≤ −26 °C |
| 壁温 | 箱壁 ≥ 4.5 °C | 箱壁 ≤ 3.5 °C |
| 空气 | 空气 ≥ 4.5 °C | 空气 ≤ 3.5 °C |
| 蒸发器 | 蒸发器 ≥ −12 °C | 蒸发器 ≤ −26 °C |

单独选「空气」时，固件使用与「壁温」相同的 `setpoint`，默认 4.0 °C。双探头和三探头模式使用独立的「空气设定」`air-sp`，默认 3.0 °C。回差默认 1.0 °C，所以上表的空气下限是 3.0 − 0.5 = 2.5 °C。

<details>
<summary><b>探头掉线后，压缩机会怎样？</b></summary>

- **单探头**　所选探头失效时禁止启动。运行中，从最后一次有效采样算起，满 120 秒仍未恢复就停机。
- **双探头**　只剩一路有效时，继续按有效探头判断。两路都失效后禁止启动，两路都超时 120 秒才强制停机。
- **三探头**　缺任意一路都不能启动。运行中，其他有效探头仍可触发正常停机。任一失效探头满 120 秒未恢复会强制停机，无需等最短运行时间结束。

阈值比较和超时处理见 [thermostat_update](apps/fridge_controller/src/control.c)，边界测试见 [test_control_host.py](apps/fridge_controller/tests/test_control_host.py)。

</details>

## 网页与接口

> [!IMPORTANT]
> 网页、控制接口与 OTA 使用明文 HTTP，没有身份验证。请只接入隔离的可信网络，勿向公网开放端口。Wi-Fi 凭据以明文存放在设备的 `/lfs1/wifi.txt` 中。

用同一网络内的浏览器打开 `http://设备IP/`。网页每秒刷新状态，每 30 秒更新历史曲线。**历史图中绿线是箱壁，橙线是蒸发器，红色背景表示压缩机运行时段。**

![实际内嵌网页使用模拟数据展示箱壁、空气与蒸发器读数，历史曲线，以及双探头温控设置](docs/images/dashboard.png)

- **查频繁启停**　选「5 秒」看近期记录。选「60 秒」看较长时间的制冷周期。两档分别容纳 512 和 2,048 条记录，启停、探头状态变化也会占用记录。历史只存于 RAM，重启后重新采集。
- **查降温趋势**　冷藏室与蒸发器的变化率按最近 5 分钟内的有效数据拟合，通常要等约 35 秒才有首个结果。MCU 温度是未校准估值，不参与控制。

<details>
<summary><b>串口命令和 HTTP 字段速查</b></summary>

| 操作 | 用法 |
| --- | --- |
| 查传感器和保护状态 | UART0 输入 `fridge status`，或请求 `GET /api/status` |
| 看近期事件 | `fridge hist fast 10`，或读取 `GET /api/hist?ring=fast` 的 `FRH1` 二进制记录 |
| 保存配置 | `fridge set` 调整后执行 `fridge save`。网页修改成功后会请求保存到 `/lfs1/fridge.json` |
| 读取已保存参数 | `fridge load` 后执行 `fridge get` |

`GET /api/status` 的 `t`、`ct`、`et` 分别是箱壁、空气和蒸发器温度，单位均为 0.1 °C。先检查对应的 `ok`、`cv`、`ev` 是否为 1。`on` 表示继电器状态，`p` 是剩余保护秒数，`algo` 是算法编号，`build` 是固件版本标识。

`POST /api/set` 每次提交一个 `键=值`。`setpoint` 和 `hysteresis` 以摄氏度填写，支持一位小数。`air-sp`、`evap-on`、`evap-off` 使用十分之一摄氏度的整数，例如 `air-sp=30` 表示 3.0 °C。见 [HTTP 实现](apps/fridge_controller/src/httpd.c)和[参数校验](apps/fridge_controller/src/config.c)。

</details>

## 固件升级

装好 MCUboot 后，后续升级只传应用镜像。默认构建**没有启用签名验证**，文件名中的 `signed` 不能证明固件来源。请在设备能安全重启时操作。

<details>
<summary><b>通过局域网更新并核对版本</b></summary>

先重新构建应用。若刚切换提交，可在上面的 `west build` 命令中加 `-c`，让 CMake 重新读取提交号。把 `DEVICE` 换成设备 IP，Windows PowerShell 可用 `curl.exe`。第一条命令记录旧版本，第二条写入备用槽并请求重启。等设备重新联网后再执行第三条，核对 `build`、三路探头状态和继电器状态。

```sh
curl --fail http://DEVICE/api/status
curl --fail --data-binary "@build-fridge/fridge_controller/zephyr/zephyr.signed.bin" http://DEVICE/api/ota
curl --fail http://DEVICE/api/status
```

MCUboot 通过 scratch 分区交换两个镜像槽。新应用在启动早期、Wi-Fi 和网页就绪前确认镜像。**自动回退只覆盖确认前发生的复位**。后续网络故障仍可能需要串口救援。详见[串口升级和分区说明](apps/fridge_controller/README.rst)。

</details>

## 开发与测试

[控制逻辑](apps/fridge_controller/src/control.c) · [历史记录](apps/fridge_controller/src/history.c) · [内嵌网页](apps/fridge_controller/src/web_page.h) · [板级配置](apps/fridge_controller/boards/) · [测试用例](apps/fridge_controller/tests/)

在安装 Python、GCC 和 Node.js 的电脑上，可独立运行以下测试。它们覆盖启停阈值、探头异常、HTTP 与 OTA 传输、芯片温度估算和历史趋势。实际接线、继电器极性与带载保护仍需逐板检查。

```sh
python apps/fridge_controller/tests/test_control_host.py
python apps/fridge_controller/tests/test_http_host.py
python apps/fridge_controller/tests/test_mcu_temp_host.py
python apps/fridge_controller/tests/test_rates_host.py
```

## 许可

项目自有代码采用 [MIT](LICENSE)。[5×7 字体表](apps/fridge_controller/src/font5x7.h)保留 [Apache-2.0](LICENSES/Apache-2.0.txt) 标注，外部依赖遵循各自许可。
