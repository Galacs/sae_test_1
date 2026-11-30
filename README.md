# Record and Upload WAV Files to HTTP Server

- [中文版本](./README_CN.md)


## Example Brief

This example demonstrates the process of using HTTP stream to upload voice data to an HTTP server created by Python and saving it as a WAV file.

After the development board and HTTP server are running correctly, press the [Rec] key on the audio board to record and upload the voice data to the HTTP server via HTTP streaming, and release the key to stop the recording. At the same time, the HTTP server on the PC side writes the received data into the WAV file and name it after the receiving time.

> **Note:** This project is a native **ESP-IDF v6.1.1** application that uses the
> **ESP32 internal ADC** for the microphone. ESP-ADF, the ES8388 codec and I2S are
> not used. The ADC continuous (DMA) driver samples at 32 kHz and the firmware
> decimates to 16 kHz mono 16-bit PCM before the chunked HTTP upload.

The pipeline of this implementation is:

```text
analog mic ---> ESP32 ADC1 (GPIO34) ---> 32 kHz DMA ---> decimate to 16 kHz ---> chunked HTTP POST ---> http_server ---> wav_file
```


## Environment Setup


#### Hardware Required

Connect an analog microphone module with a biased/AC-coupled output (for example
MAX9814 or MAX4466) to a free ADC1 pin:

```text
mic module VCC -> 3.3 V
mic module GND -> GND
mic module OUT -> GPIO34 (ADC1_CH6)
```

The default input is **GPIO34 / ADC1_CH6** with 12 dB attenuation (~0-3.1 V
range). Do not exceed 3.3 V on the pin. To use GPIO35 instead, change
`MIC_ADC_CHANNEL` to `ADC_CHANNEL_7` at the top of
[`main/record_raw_http.c`](main/record_raw_http.c). A bare electret capsule needs
its own bias resistor and coupling capacitor; a ready-made mic module is easier.

> The ESP32-Lyrat V4.3 uses GPIO34 for SD-card detect and routes its onboard
> microphone through the ES8388 codec, so this internal-ADC build is intended for
> a board where an analog mic output is wired directly to an ADC pin.


## Build and Flash


### Default IDF Branch

ESP-IDF **v6.1.1** (or another v6.x release). ESP-ADF is not required and
`ADF_PATH` is no longer used.


### Configuration

Configure the Wi-Fi connection information first. Go to `menuconfig > Example Configuration` and fill in the `Wi-Fi SSID` and `Wi-Fi Password`.

```c
menuconfig > Example Configuration > (myssid) WiFi SSID > (myssid) WiFi Password
```

Then, configure the URI of the HTTP server on the PC. Please make sure that the development board and the HTTP server are in the same Wi-Fi local area network (LAN). For example, if the LAN IP address of the HTTP server is `192.168.5.72`, go to `menuconfig> Example Configuration` and configure the URI as `http://192.168.5.72:8000/upload`.

```c
menuconfig > Example Configuration > (http://192.168.5.72:8000/upload) Server URL to send data
```


### Build and Flash

Build the project and flash it to the board, then run monitor tool to view serial output (replace `PORT` with your board's serial port name):

```
idf.py build
idf.py -p PORT flash monitor
```

To exit the serial monitor, type ``Ctrl-]``.

See [ESP-IDF Programming Guide](https://docs.espressif.com/projects/esp-idf/en/release-v6.1/esp32/index.html) for full steps to configure and build an ESP-IDF project.


## How to Use the Example


### Example Functionality

- Fist of all, run the Python script. The development board and HTTP server should be connected to the same Wi-Fi network.
-The script server.py is in the root directory of this example, and make sure that this directory is writable. Then, run `python server.py`, and the log is as follows:

```c
python server.py
Serving HTTP on 192.168.5.72 port 8000
```

- After the example starts running, it will connect to Wi-Fi first. After a successful connection, press the [Rec] key to record, and the recorded voice will be uploaded to the directory of the HTTP server. The file is named after the time and date of uploading, the audio sampling rate, and the number of channels, which are separated by underscores, such as `20210918T070420Z_16000_16_2.wav`.

- The board connects to Wi-Fi and then waits for the [Rec] button:

```text
I (xxx) REC_RAW_HTTP: Got IP: 192.168.2.45
I (xxx) REC_RAW_HTTP: Wi-Fi connected
I (xxx) REC_RAW_HTTP: Mic input: GPIO34 (ADC1 channel 6), 16000 Hz mono
I (xxx) REC_RAW_HTTP: Press the [Rec] button to record, release it to upload
I (xxx) REC_RAW_HTTP: Recording...
I (xxx) REC_RAW_HTTP: Upload complete: 141312 bytes, HTTP status 200
```

- Finally, press the [Mode] key to restart the example.

```c
I (xxxxx) REC_RAW_HTTP: Mode button pressed, restarting...
```


### Example Log

A typical log is as follows:

```text
I (xxx) REC_RAW_HTTP: Connecting to Wi-Fi SSID "myssid"...
I (xxx) REC_RAW_HTTP: Got IP: 192.168.2.45
I (xxx) REC_RAW_HTTP: Wi-Fi connected
I (xxx) REC_RAW_HTTP: Mic input: GPIO34 (ADC1 channel 6), 16000 Hz mono
I (xxx) REC_RAW_HTTP: Press the [Rec] button to record, release it to upload
I (xxx) REC_RAW_HTTP: Recording...
I (xxx) REC_RAW_HTTP: Upload complete: 141312 bytes, HTTP status 200
I (xxx) REC_RAW_HTTP: Ready
```

The complete log on the HTTP server is as follows:

```c
python server.py
Serving HTTP on 192.168.5.72 port 8000
Audio information, sample rates: 16000, bits: 16, channel(s): 1
Total bytes received: 141312
192.168.5.187 - - [18/Sep/2021 15:04:20] "POST /upload HTTP/1.1" 200 -
```


## Troubleshooting

If your development board cannot upload the voice to the HTTP server, please check the following configuration:
1. Whether the Wi-Fi configuration of the development board is correct.
2. Whether the development board has been connected to Wi-Fi and obtained the IP address successfully.
3. Whether the HTTP script URI on the server side is correctly configured.
4. Whether the HTTP script on the server side is running correctly.
5. Whether the development board and HTTP server are in the same Wi-Fi network.


## Technical Support and Feedback

Please use the following feedback channels:

* For technical queries, go to the [esp32.com](https://esp32.com/viewforum.php?f=20) forum
* For a feature request or bug report, create a [GitHub issue](https://github.com/espressif/esp-idf/issues)

We will get back to you as soon as possible.
