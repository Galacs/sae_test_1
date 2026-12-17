# Two-Microphone Acoustic Bearing (ESP32-S3)

Two analog MEMS microphones (**ICS-40212 + preamp**) are sampled on the
ESP32-S3 internal ADC. The firmware estimates the **TDOA** between the two
channels and prints the bearing in the serial terminal.

The processing follows the notebooks:

- 4th-order Butterworth band-pass, **800–2000 Hz**
- Hann-windowed **GCC-PHAT**, 1 % magnitude floor
- parabolic interpolation of the correlation peak
- TDOA → angle for a linear two-mic array

## Hardware

```text
mic0 (ICS-40212) -> preamp -> GPIO1 (ADC1_CH0)
mic1 (ICS-40212) -> preamp -> GPIO2 (ADC1_CH1)

<---------- 20 cm ---------->
```

Both preamps are identical, run from 3.3 V, and have a 1.65 V output bias.
A suitable preamp is a TLV9061 non-inverting stage:

```text
ICS-40212 OUT -- C 2.2uF -- +IN
                            |
                        R 100k
                            |
                     1.65 V bias -- 100nF -- GND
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

Gain is `1 + 100k/1k = 101`. Use 68k instead of 100k in the feedback if loud
sounds clip.

## Build and flash

```bash
idf.py menuconfig
# Two-microphone bearing -> MIC0/MIC1 channels, spacing, TDOA offset
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

On this board the USB port is `/dev/ttyACM0` (ESP32-S3 USB-Serial/JTAG).

## Terminal output

```text
I (1217) BEARING: theta=  93.1 deg (mirror 266.9)  tau= +45.49 us  peak=  2.5  rms=  9/  2
```

- `theta = 0°` points from **mic0 to mic1**
- `theta = 90°` is broadside
- `mirror = 360° - theta` is the unavoidable front/back ambiguity of a
  two-microphone linear array

## Calibration

The ADC scans the two channels sequentially, and the analog chains can have a
small constant delay. Put a source exactly at **90°** (broadside), read the
reported `tau`, and set `TDOA_OFFSET_US` to that value so broadside reads 0 µs.

## LED ring

The bearing is displayed on a 20-LED WS2813 ring on **GPIO8**, powered from 3.3 V.

```text
ESP32-S3 GPIO8 -- 330 ohm -- WS2813 DI
WS2813 VDD -- 3.3 V -- 1000 uF -- GND
WS2813 GND -- GND (common with ESP32)
WS2813 BI (first LED) -- GND
```

- 20 LEDs = 18° per LED; brightness is a Gaussian angular gradient, so adjacent LEDs blend.
- LED 0 is at `theta = 0°` (mic0 → mic1), indices increase counter-clockwise.
- `LED_RING_OFFSET_DEG` rotates the mapping; `LED_RING_REVERSE` flips the index direction.
- The gradient is centered on the bearing: red at the bearing, then yellow→green→cyan→blue→magenta with angular distance. The mirrored direction is shown at 45 % brightness. Disable `LED_RING_SHOW_MIRROR` to show only theta.
- `LED_RING_GRADIENT_SIGMA_DEG` controls the gradient width (default 12°).
- `LED_RING_BASE_BRIGHTNESS_PERCENT` sets a dim background (default 0).
- `LED_RING_HUE_PER_DEG` controls how fast the color changes with angular distance (default 8).
- `LED_RING_SMOOTHING_PERCENT` controls temporal smoothing (default 45 % per 102 ms window).
- `LED_RING_MAX_STEP_DEG` limits the angle change per update (default 10° at 10 Hz, ≈100°/s).
- Select the GPIO/count/orientation in `menuconfig > LED ring`.

For a 5 V ring, use a 74AHCT125 level shifter between GPIO8 and DI.

## Offline WAV version

The same algorithm is available on the PC for an audio file:

```bash
python3 bearing_offline.py recording.wav            # stereo: ch0, ch1
python3 bearing_offline.py mic0.wav mic1.wav        # two mono files
python3 bearing_offline.py recording.wav --spacing 0.20 --offset-us 0
```

It prints one line per 4096-sample window.

## Notes

- This build is **bearing-only**; the previous Wi-Fi/WAV upload path is not
  included.
- `CONFIG_MIC_SPACING_MM` defaults to **200 mm**.
- The ADC runs at **80 kHz total = 40 kHz per microphone**.
- GPIO1/GPIO2 are ADC1 channels 0/1 on the ESP32-S3. Avoid GPIO0 (BOOT),
  GPIO19/20 (USB), and strapping pins when changing pins.
