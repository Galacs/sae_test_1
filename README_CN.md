# 双麦克风声源方位估计（ESP32-S3）

两路模拟 MEMS 麦克风（**ICS-40212 + 前置放大**）接到 ESP32-S3 内部 ADC。
固件估计两路之间的 **TDOA**，并在串口终端打印方位角。

处理流程与 notebook 一致：

- 4 阶 Butterworth 带通，**800–2000 Hz**
- Hann 窗 **GCC-PHAT**，幅度下限 1 %
- 相关峰抛物线插值
- 线性双麦克风阵列的 TDOA → 角度

## 硬件

```text
mic0 (ICS-40212) -> 前置放大 -> GPIO1 (ADC1_CH0)
mic1 (ICS-40212) -> 前置放大 -> GPIO2 (ADC1_CH1)

<---------- 20 cm ---------->
```

两路前置放大电路完全相同，3.3 V 供电，输出直流偏置 1.65 V。可使用 TLV9061
同相放大电路：

```text
ICS-40212 OUT -- C 2.2uF -- +IN
                            |
                        R 100k
                            |
                     1.65 V 偏置 -- 100nF -- GND
                            |
                        R 100k
                            |
                           GND
-IN -- R 1k -- C 10uF -- GND
-IN -- R 100k -- OUT
OUT -- R 1k --+-- GPIO1 / GPIO2
              |
            10nF
              |
             GND
```

增益为 `1 + 100k/1k = 101`。如果大声时削顶，可把反馈电阻 100k 改为 68k。

## 编译和下载

```bash
idf.py menuconfig
# Two-microphone bearing -> 麦克风通道、间距、TDOA 校准偏移
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

本板 USB 端口为 `/dev/ttyACM0`（ESP32-S3 USB-Serial/JTAG）。

## 终端输出

```text
I (1217) BEARING: theta=  93.1 deg (mirror 266.9)  tau= +45.49 us  peak=  2.5  rms=  9/  2
```

- `theta = 0°` 指向 **mic0 → mic1**
- `theta = 90°` 为阵列正侧方
- `mirror = 360° - theta` 是双麦克风线性阵列无法消除的前后模糊

## 校准

ADC 按顺序扫描两个通道，模拟链路也可能存在固定延迟。将声源放在 **90°**
（正侧方），读取终端中的 `tau`，把 `TDOA_OFFSET_US` 设为该值，使正侧方显示 0 µs。

## LED 灯环

方位角显示在 **GPIO8** 驱动的 20 颗 WS2813 灯环上，灯环使用 3.3 V 供电。

```text
ESP32-S3 GPIO8 -- 330 ohm -- WS2813 DI
WS2813 VDD -- 3.3 V -- 1000 uF -- GND
WS2813 GND -- GND（与 ESP32 共地）
WS2813 BI（第一颗灯）-- GND
```

- 20 颗灯，每颗 18°；亮度按高斯角度渐变，相邻灯平滑过渡。
- LED 0 对应 `theta = 0°`（mic0 → mic1），索引逆时针递增。
- `LED_RING_OFFSET_DEG` 可旋转映射；`LED_RING_REVERSE` 可反转索引方向。
- 渐变以方位角为中心：方位角处为红色，随角度距离依次变为黄→绿→青→蓝→品红。镜像方向以 45 % 亮度显示。关闭 `LED_RING_SHOW_MIRROR` 后只显示 theta。
- `LED_RING_GRADIENT_SIGMA_DEG` 控制渐变宽度（默认 12°）。
- `LED_RING_BASE_BRIGHTNESS_PERCENT` 设置背景亮度（默认 0）。
- `LED_RING_HUE_PER_DEG` 控制颜色随角度变化的速度（默认 8）。
- `LED_RING_SMOOTHING_PERCENT` 控制时间平滑（默认每个 102 ms 窗口 45 %）。
- `LED_RING_MAX_STEP_DEG` 限制每次更新的角度变化（默认 10 Hz 下 10°，约 100°/s）。
- 在 `menuconfig > LED ring` 中选择 GPIO、灯数和方向。

若灯环为 5 V 供电，请在 GPIO8 与 DI 之间加 74AHCT125 电平转换。

## 离线 WAV 版本

PC 上可使用相同算法处理音频文件：

```bash
python3 bearing_offline.py recording.wav            # 立体声：ch0、ch1
python3 bearing_offline.py mic0.wav mic1.wav        # 两个单声道文件
python3 bearing_offline.py recording.wav --spacing 0.20 --offset-us 0
```

每 4096 个采样打印一行。

## 说明

- 本固件只做方位估计，不包含之前的 Wi-Fi/WAV 上传功能。
- `CONFIG_MIC_SPACING_MM` 默认为 **200 mm**。
- ADC 总采样率为 **80 kHz，即每个麦克风 40 kHz**。
- ESP32-S3 上 GPIO1/GPIO2 对应 ADC1 通道 0/1。更换引脚时请避开 GPIO0（BOOT）、
  GPIO19/20（USB）和启动 strapping 引脚。
