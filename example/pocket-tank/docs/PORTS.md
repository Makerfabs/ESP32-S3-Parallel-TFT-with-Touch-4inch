# Community ports

This repo supports the four Waveshare AMOLED boards in the
[README](../README.md), to keep the project small while it is young. Other
people have put the tank on other hardware. Their ports live in their own
forks. They are not built or tested here, and they may lag behind this repo.

- [knoopx](https://github.com/knoopx) ported it to the Waveshare
  **ESP32-P4-WIFI6-Touch-LCD-4B** (4-inch 720×720 MIPI-DSI panel, GT911
  touch, ES8311 audio) in [their fork](https://github.com/knoopx/pocket-tank).
  It needs ESP-IDF 5.5.
  [Pull request #5](https://github.com/mediacutlet/pocket-tank/pull/5) has
  the details.
- [lmoiseichuk](https://github.com/lmoiseichuk) ported it to the 2.8-inch
  **ES3C28P "cheap yellow display"** (ESP32-S3, 320×240 ILI9341 IPS panel,
  FT6336 touch, ES8311 audio), with every page laid out for the smaller
  screen, in [their fork](https://github.com/lmoiseichuk/pocket-tank-cyd).
  [Pull request #10](https://github.com/mediacutlet/pocket-tank/pull/10) has
  the details.
- [kruzen510](https://github.com/kruzen510) ported it to the Waveshare
  **ESP32-S3-Touch-LCD-1.69** (240×280 ST7789V2 panel, CST816T touch, no
  sound) in
  [their fork](https://github.com/kruzen510/pocket-tank/tree/port/waveshare-lcd169).
  It is based on v0.2.0 and built with ESP-IDF 6.
  [Pull request #14](https://github.com/mediacutlet/pocket-tank/pull/14) has
  the details.
- [HaikuZen](https://github.com/HaikuZen) ported it to the Freenove
  **FNK0115** (4.3-inch and 5-inch 800×480 IPS, GT911 touch, ES8311 audio;
  experimental) and the Elecrow **CrowPanel Advanced** 7-inch and 10.1-inch
  (ESP32-P4, 1024×600) in
  [their fork](https://github.com/HaikuZen/pocket-tank/tree/advance-p4-support).
  The CrowPanel needs ESP-IDF 5.4.1.
  [Issue #43](https://github.com/mediacutlet/pocket-tank/issues/43) has
  the details.
- [ClingYang](https://github.com/ClingYang) ported it to the **LCKFB SZPI
  ESP32-S3 N16R8** (320×240 ST7789 LCD, FT5x06 touch) with a **Simplified
  Chinese UI**, in
  [their fork](https://github.com/ClingYang/pocket-tank-szpi-zh). It is
  based on v0.4.1 and built with ESP-IDF 6.0.2; the fork has firmware
  releases and a Chinese operation manual.
  [Pull request #42](https://github.com/mediacutlet/pocket-tank/pull/42) has
  the details.
- [Shally1986](https://github.com/Shally1986) ported it to the Waveshare
  **ESP32-S3-Touch-LCD-2.8-V2**, with touch, sound, battery and sleep
  working, in [their fork](https://github.com/Shally1986/pocket-tank-lcd28).
  It tracks v0.3.9.1 and builds with ESP-IDF 6.1.
  [Discussion #24](https://github.com/mediacutlet/pocket-tank/discussions/24)
  has the details.
- [KYordan](https://github.com/KYordan) ported it to **ArkOS handhelds**
  (64-bit ARM devices such as the R36S and RG351MP), run from
  EmulationStation's Ports menu with the D-pad or stick, in
  [their fork](https://github.com/KYordan/pocket-tank/tree/arkos-community-port).
  [Discussion #28](https://github.com/mediacutlet/pocket-tank/discussions/28)
  has the details.
- [Ggt572bb](https://github.com/Ggt572bb) ported it to the Waveshare
  **ESP32-S3-Touch-LCD-3.5B** as a desk tank (the board has no battery), in
  [their fork](https://github.com/Ggt572bb/pocket-tank_WaveShare-Esp32-S3-3.2B-C).
  It is based on v0.4.1.
  [Discussion #7](https://github.com/mediacutlet/pocket-tank/discussions/7)
  has the details.
- [menemy](https://github.com/menemy) ported it to the **M5Stack TriviaPOD**
  (TP-01-A: round 1.75-inch 466×466 AMOLED, CST820 touch, ES8311 audio,
  three keys) in
  [their fork](https://github.com/menemy/pocket-tank/tree/triviapod), with
  [port notes](https://github.com/menemy/pocket-tank/blob/triviapod/docs/board-triviapod.md).
  [Discussion #40](https://github.com/mediacutlet/pocket-tank/discussions/40)
  has the details.

Made a port? Open an issue with the board, the fork and the branch, and we
will add it here. [CONTRIBUTING.md](../CONTRIBUTING.md) has the rest.
