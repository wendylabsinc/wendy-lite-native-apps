# Seeed XIAO ESP32S3 Logger Hat

Reads the SHT40 temperature and humidity sensor on the logger hat every 2 s and
logs the values on the console. The onboard user LED toggles on each reading.

The SHT40 is on I2C: SDA on D4 (GPIO5), SCL on D5 (GPIO6), address 0x44 (0x45
is also probed). The pins are set at the top of `main/main.c`.

The board must run Wendy Lite with native app support. Build and deploy with:

```sh
wendy run
```

`wendy run` selects the ESP-IDF version of the device's Wendy Lite build and
writes `sdkconfig.defaults.wendy` for the device. Do not edit that file; put the
app's own settings in `sdkconfig.defaults`.

Expected output:

```text
I (...) sht40: SHT40 at 0x44, serial 0x........
I (...) logger: temperature 23.41 C, humidity 45.12 %RH
```
