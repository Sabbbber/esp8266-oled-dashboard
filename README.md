# ESP8266 OLED Dashboard

基于 NodeMCU ESP8266 和 0.96 英寸 SSD1306 OLED 的桌面信息屏。设备自动轮播时间、室内温湿度、天气、Codex 配额以及 Bambu Lab 打印机状态。

## 功能

- NTP 时间、日期和星期显示，时区默认为 UTC+8。
- DHT11 室内温湿度。
- 心知天气今日和明日预报。
- 两个 Codex 账号的 5 小时与 Weekly 剩余额度、重置倒计时。
- Bambu Lab 打印进度、剩余时间、层数、喷嘴和热床温度。
- Wi-Fi 断线重连和最近一次有效数据缓存。
- 板载 LED 心跳指示。

Codex 和打印机页面依赖同一台 Windows 电脑上运行的本地 Node.js 代理；时间、DHT11 和天气页面不依赖该代理。

## 硬件

| 部件 | 规格 |
| --- | --- |
| 开发板 | NodeMCU 1.0 / ESP-12E，ESP8266 |
| OLED | SSD1306，0.96 英寸，128×64，I2C |
| 温湿度传感器 | DHT11 |
| 上拉电阻 | 4.7 kΩ，连接 DHT11 DATA 与 3V3，建议使用 |
| 数据线 | Micro-USB 数据线 |

### 接线

| 模块引脚 | NodeMCU 引脚 | ESP8266 GPIO |
| --- | --- | --- |
| OLED GND | GND | — |
| OLED VCC | 3V3 | — |
| OLED SCL | D1 | GPIO5 |
| OLED SDA | D2 | GPIO4 |
| DHT11 VDD | 3V3 | — |
| DHT11 DATA | D5 | GPIO14 |
| DHT11 NC | 不连接 | — |
| DHT11 GND | GND | — |

OLED 使用构造器：

```cpp
U8G2_SSD1306_128X64_NONAME_F_HW_I2C display(
  U8G2_R0,
  U8X8_PIN_NONE,
  D1,
  D2
);
```

默认使用常见 I2C 地址 `0x3C`。如果屏幕无显示，可在 `display.begin()` 前尝试：

```cpp
display.setI2CAddress(0x3D * 2);
```

## 软件依赖

本项目验证环境：

- Windows 10/11。
- Arduino CLI 1.5.1，或支持 ESP8266 的 Arduino IDE。
- ESP8266 Arduino Core 3.1.2。
- Node.js 18 或更高版本；开发环境验证版本为 Node.js 24。

Arduino 库：

| 库 | 验证版本 |
| --- | --- |
| ArduinoJson | 7.4.3 |
| DHT sensor library | 1.4.7 |
| Adafruit Unified Sensor | 1.1.15 |
| NTPClient | 3.2.1 |
| U8g2 | 2.36.19 |

安装示例：

```powershell
arduino-cli core update-index
arduino-cli core install esp8266:esp8266
arduino-cli lib install ArduinoJson
arduino-cli lib install "DHT sensor library"
arduino-cli lib install "Adafruit Unified Sensor"
arduino-cli lib install NTPClient
arduino-cli lib install U8g2
```

目标板：

```text
NodeMCU 1.0 (ESP-12E Module)
FQBN: esp8266:esp8266:nodemcuv2
```

## 配置

复制配置模板：

```powershell
Copy-Item .\config.example.h .\config.h
```

编辑 `config.h`：

```cpp
#define WIFI_SSID "YOUR_WIFI_SSID"
#define WIFI_PASS "YOUR_WIFI_PASSWORD"
#define WEATHER_API_KEY "YOUR_SENIVERSE_API_KEY"
#define WEATHER_CITY "Jinan"
#define CODEX_STATUS_URL "http://YOUR_COMPUTER_IP:8099/codex"
#define PRINTER_STATUS_URL "http://YOUR_COMPUTER_IP:8099/printer"
```

`YOUR_COMPUTER_IP` 是运行本地代理的电脑在局域网中的 IPv4 地址。ESP8266 和电脑必须处于同一网络。

天气数据来自[心知天气](https://www.seniverse.com/)。请自行申请私钥，不要把真实密钥写入 `config.example.h`。

## 编译与上传

先发现实际使用的 Arduino CLI：

```powershell
Get-Command arduino-cli -All
where.exe arduino-cli
arduino-cli version
```

编译：

```powershell
arduino-cli compile --fqbn esp8266:esp8266:nodemcuv2 .
```

查看串口：

```powershell
arduino-cli board list
```

上传时将 `COM_PORT` 替换为实际串口：

```powershell
arduino-cli upload -p COM_PORT --fqbn esp8266:esp8266:nodemcuv2 .
```

## Windows 本地代理

`codex_status_proxy.mjs` 提供：

- `GET /codex`：读取 Cockpit Tools 的本地 Codex 账号配额快照。
- `GET /printer`：通过局域网 MQTT 读取 Bambu Lab 打印机状态。

启动：

```powershell
.\start_codex_proxy.cmd
```

后台启动：

```powershell
wscript.exe .\start_codex_proxy_hidden.vbs
```

默认端口是 `8099`，可通过环境变量修改：

```powershell
$env:CODEX_PROXY_PORT = "8099"
```

验证：

```powershell
Invoke-RestMethod http://127.0.0.1:8099/codex |
  ConvertTo-Json -Depth 8
```

首次允许其他局域网设备访问时，可在管理员终端运行：

```powershell
.\allow_codex_proxy_firewall_admin.cmd
```

### Cockpit Tools

Codex 配额代理读取 Cockpit Tools WebView 的 LevelDB 本地存储。目前路径依据 Windows 的 `LOCALAPPDATA` 自动生成，不需要填写账号或令牌。

Cockpit Tools 的存储格式并非稳定 API；如果其内部字段或目录发生变化，`/codex` 解析可能需要更新。

### Bambu Lab 打印机

打印机 IP 必须通过环境变量提供：

```powershell
$env:BAMBU_PRINTER_IP = "YOUR_PRINTER_IP"
```

代理会尝试从 Bambu Studio 本地配置读取打印机序列号和 LAN access code。也可显式设置：

```powershell
$env:BAMBU_PRINTER_SERIAL = "YOUR_PRINTER_SERIAL"
$env:BAMBU_ACCESS_CODE = "YOUR_LAN_ACCESS_CODE"
$env:BAMBU_PRINTER_PORT = "8883"
```

这些变量只应保存在本机用户环境中，不要写入仓库脚本。

## 页面顺序

| 页面 | 默认停留时间 |
| --- | --- |
| 时间与室内温湿度 | 5 秒 |
| 今日天气 | 3 秒 |
| 明日天气 | 3 秒 |
| Codex 配额 | 8 秒 |
| 打印机状态 | 5 秒 |

## 故障排查

### OLED 无显示

- 检查供电和 D1/D2 接线。
- 确认构造器与 128×64 SSD1306 模块匹配。
- 尝试 `0x3D` I2C 地址。

### DHT11 显示 `--`

- 确认 DATA 连接 D5/GPIO14。
- 在 DATA 与 3V3 之间增加 4.7 kΩ 上拉电阻。
- DHT11 刷新频率不宜过高。

### Codex 页面显示 `NO PROXY`

- 确认 Node.js 代理正在运行。
- 确认电脑防火墙允许 TCP 8099。
- 确认 `CODEX_STATUS_URL` 使用电脑当前局域网地址。
- 确认 ESP8266 与电脑处于同一网络。

### 打印机显示离线

- 设置 `BAMBU_PRINTER_IP`。
- 在打印机上启用 LAN 模式并确认 LAN access code。
- 确认电脑能够访问打印机 MQTT 端口 8883。

### 天气加载失败

- 检查心知天气 API Key 和城市参数。
- 检查 API 配额及 ESP8266 的外网连接。

## 安全说明

- `config.h` 已加入 `.gitignore`，不要使用 `git add -f` 强制提交。
- 不要提交 `*.log`、Cockpit Tools LevelDB、Bambu Studio 配置或环境变量导出文件。
- 如果密钥曾进入 Git 历史，仅删除当前文件是不够的；应轮换密钥并重写或重建公开历史。
- 本代理默认监听 `0.0.0.0`，只应在可信局域网中使用，不要直接暴露到公网。

## License

[MIT](LICENSE)
