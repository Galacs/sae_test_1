# 录制 WAV 文件并上传到 HTTP 服务器例程

- [English Version](./README.md)
- 例程难度：![alt text](../../../docs/_static/level_basic.png "初级")


## 例程简介

本例程演示了使用 HTTP 流上传语音数据到 Python 创建的 HTTP 服务器并保存为 WAV 文件的过程。

开发板和 HTTP 服务器正确运行后，当按下 REC 按键（默认是 BOOT 按键，GPIO0）时，将录制语音数据并通过 HTTP 流上传数据到 HTTP 服务器，当释放 [Rec] 按键时，停止录音。同时 PC 端 HTTP 服务器将收到的数据写入以接收时间为名称的 WAV 文件中。

> **注意：** 本例程是原生 **ESP-IDF v6.1.1** 应用，使用 **ESP32 内部 ADC** 采集麦克风，
> 不再使用 ESP-ADF、ES8388 编解码器和 I2S。ADC 连续（DMA）驱动以 32 kHz 采样，
> 固件将其抽取为 16 kHz 单声道 16-bit PCM，再通过分块 HTTP 上传。

本例程的完整数据流如下：

```text
模拟麦克风 ---> ESP32-S3 ADC1 (GPIO1) ---> 32 kHz DMA ---> 抽取为 16 kHz ---> 分块 HTTP POST ---> http_server ---> wav_file
```


## 环境配置


### 硬件要求

将带有偏置/交流耦合输出的模拟麦克风模块（例如 MAX9814 或 MAX4466）连接到空闲的 ADC1 引脚：

```text
麦克风模块 VCC -> 3.3 V
麦克风模块 GND -> GND
麦克风模块 OUT -> GPIO1 (ADC1_CH0)
```

默认输入为 **GPIO1 / ADC1_CH0**，12 dB 衰减（约 0–3.1 V 输入范围）。请勿让引脚电压超过 3.3 V。
可在 `menuconfig > Example Configuration > Microphone ADC1 channel` 中选择 ADC 引脚：

```text
0=GPIO1   1=GPIO2   2=GPIO3   3=GPIO4   4=GPIO5
5=GPIO6   6=GPIO7   7=GPIO8   8=GPIO9   9=GPIO10
```

裸驻极体麦克风需要额外的偏置电阻和耦合电容，建议直接使用现成的麦克风模块。

> ESP32-S3 上 GPIO1 通常是可用的 ADC1 引脚。选择麦克风引脚时请避开 GPIO0（BOOT）、
> GPIO19/20（USB）以及启动 strapping 引脚。

REC 按键默认使用 **GPIO0（BOOT 按键）**，低电平有效。如果开发板上有专用的 REC 按键，
可在 `menuconfig > Example Configuration` 中修改 `REC_BUTTON_GPIO`。
GPIO0 带内部上拉；如果选择其他按键引脚，请确认是否需要外接上拉电阻。


## 编译和下载


### IDF 默认分支

ESP-IDF **v6.1.1**（或其他 v6.x 版本）。本例程不再需要 ESP-ADF，也不再使用 `ADF_PATH`。


### 配置

本例程需要先配置 Wi-Fi 连接信息，通过运行 `menuconfig > Example Configuration` 填写 `Wi-Fi SSID` 和 `Wi-Fi Password`。

```c
menuconfig > Example Configuration > (myssid) WiFi SSID > (myssid) WiFi Password
```

本例程还需要配置 HTTP 服务器（个人 PC）的 URI，请确保开发板和 HTTP 服务器处在同一个 Wi-Fi 局域网中，如 HTTP 服务器的 LAN IP 地址是 `192.168.5.72` 那么在 `menuconfig > Example Configuration` 配置为 `http://192.168.5.72:8000/upload`。

```c
menuconfig > Example Configuration > (http://192.168.5.72:8000/upload) Server URL to send data
```


### 编译和下载

请先编译版本并烧录到开发板上，然后运行 monitor 工具来查看串口输出 (替换 PORT 为端口名称)：

```
idf.py build
idf.py -p PORT flash monitor
```

退出调试界面使用 ``Ctrl-]``。

有关配置和使用 ESP-IDF 生成项目的完整步骤，请参阅 [《ESP-IDF 编程指南》](https://docs.espressif.com/projects/esp-idf/zh_CN/release-v6.1/esp32/index.html)。


## 如何使用例程


### 功能和用法

- 例程需要先运行 Python 脚本，需要 python 2.7，并且开发板和 HTTP 服务器连接在同一个 Wi-Fi 网络中。
- 文件 server.py 在此示例的根目录下，并确保此目录可写，运行 `python server.py`，Python 脚本运行 log 如下：

```c
python3 server.py
Serving HTTP on 192.168.5.72 port 8000
```

- 例程开始运行后，会先连接 Wi-Fi，Wi-Fi 连接成功后，按下 [Rec] 键录音，这时录制的声音会被上传到 HTTP 服务器的目录下，文件命名内容为当天的时间日期、音频采样率和通道数，并用下划线隔开，如` 20210918T070420Z_16000_16_2.wav`。

- 开发板连接 Wi-Fi 后等待 [Rec] 按键：

```text
I (xxx) REC_RAW_HTTP: Got IP: 192.168.2.45
I (xxx) REC_RAW_HTTP: Wi-Fi connected
I (xxx) REC_RAW_HTTP: Mic input: ADC1 channel 0, 16000 Hz mono
I (xxx) REC_RAW_HTTP: REC button: GPIO0 (active low)
I (xxx) REC_RAW_HTTP: Press the [Rec]/BOOT button to record, release it to upload
I (xxx) REC_RAW_HTTP: Recording...
I (xxx) REC_RAW_HTTP: Upload complete: 141312 bytes, HTTP status 200
```



### 日志输出

典型日志如下：

```text
I (xxx) REC_RAW_HTTP: Connecting to Wi-Fi SSID "myssid"...
I (xxx) REC_RAW_HTTP: Got IP: 192.168.2.45
I (xxx) REC_RAW_HTTP: Wi-Fi connected
I (xxx) REC_RAW_HTTP: Mic input: ADC1 channel 0, 16000 Hz mono
I (xxx) REC_RAW_HTTP: REC button: GPIO0 (active low)
I (xxx) REC_RAW_HTTP: Press the [Rec]/BOOT button to record, release it to upload
I (xxx) REC_RAW_HTTP: Recording...
I (xxx) REC_RAW_HTTP: Upload complete: 141312 bytes, HTTP status 200
I (xxx) REC_RAW_HTTP: Ready
```

HTTP 服务器端的完整日志如下：

```c
python3 server.py
Serving HTTP on 192.168.5.72 port 8000
Audio information, sample rates: 16000, bits: 16, channel(s): 1
Total bytes received: 141312
192.168.5.187 - - [18/Sep/2021 15:04:20] "POST /upload HTTP/1.1" 200 -
```


## 故障排除

如果开发板无法上传语音到 HTTP 服务器，那么请检查下面的配置：
1. 开发板的 Wi-Fi 配置是否正确。
2. 开发板是否已经连接 Wi-Fi 并成功获取 IP 地址。
3. 服务器端的 HTTP 脚本 URI 是否已经正确配置。
4. 服务器端的 HTTP 脚本是否已经正确运行。
5. 开发板和 HTTP 服务器是否在同一个 Wi-Fi 网络下。


## 技术支持

请按照下面的链接获取技术支持：

- 技术支持参见 [esp32.com](https://esp32.com/viewforum.php?f=20) 论坛
- 故障和新功能需求，请创建 [GitHub issue](https://github.com/espressif/esp-adf/issues)

我们会尽快回复。
