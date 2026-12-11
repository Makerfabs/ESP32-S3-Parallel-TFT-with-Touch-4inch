# Matouch 4 英寸板烧录指南

本指南适用于 Makerfabs ESP32-S3 Parallel TFT with Touch 4.0 英寸板（ST7701 RGB，480×480）。本项目配置按 16 MB Flash 和 8 MB OPI PSRAM 设置，已在实机启动日志中核对过。

## 构建前准备

1. 安装 ESP-IDF 5.4.x 和 ESP-IDF VS Code 扩展。
2. 打开本项目目录 pocket-tank-main，不要单独打开 firmware 子目录作为项目根目录。
3. 连接板子的 USB 数据口，并确认电脑出现对应串口。烧录时需要使用板上 ESP32-S3 的 USB/UART 连接。
4. 本地配置只有 firmware/sdkconfig.defaults；板级选项已设为 Matouch 4 英寸板。无需生成或提供 OTA 签名密钥。
5. 若要启用 AI 模型，确认仓库中存在 model/out/model_q4.bin。新板首次烧录或模型内容更新时，需要单独写入模型分区。

## 使用命令行编译和烧录

在 ESP-IDF PowerShell 终端中，从仓库根目录执行：

~~~powershell
cd firmware
idf.py -B build-matouch4 -D SDKCONFIG=build-matouch4/sdkconfig -D SDKCONFIG_DEFAULTS=sdkconfig.defaults build
idf.py -B build-matouch4 -D SDKCONFIG=build-matouch4/sdkconfig -D SDKCONFIG_DEFAULTS=sdkconfig.defaults -p COMx flash
~~~

把 COMx 换成设备管理器中的实际端口，例如 COM14。如果电脑上只有一个可用串口，也可以省略 -p COMx，让 ESP-IDF 自动选择。

首次烧录完成后，如果板子还没有模型，返回仓库根目录，再执行以下命令。把 COMx 换成实际串口号：

~~~powershell
python tools/model_trailer.py --check --build-dir firmware/build-matouch4
python -m esptool --chip esp32s3 -p COMx -b 460800 write_flash 0x290000 model/out/model_q4.bin
python -m esptool --chip esp32s3 -p COMx -b 460800 write_flash 0xA8F000 firmware/build-matouch4/model_trailer.bin
~~~

模型正文写到 0x290000，有效性标记写到模型分区末尾 0xA8F000。请只在首次写入、模型文件更新或模型校验提示损坏时重复写模型。普通固件更新只需执行 idf.py ... flash。

## 使用 ESP-IDF VS Code 扩展

1. 在 VS Code 中打开仓库根目录。
2. 打开 ESP-IDF 终端并运行前述 idf.py 构建命令，确保使用 sdkconfig.defaults。
3. 点击 ESP-IDF 的 Build，再选择对应串口执行 Flash。若扩展使用默认构建目录，确认它使用了本仓库的 firmware/sdkconfig.defaults。
4. 打开串口监视器查看启动信息。按复位键重启后，屏幕应显示水族箱画面。

## 烧录后检查

- 启动日志应识别 ESP32-S3、16 MB Flash、8 MB PSRAM、ST7701 显示屏和 GT911 触摸。
- 轻触屏幕四角和常用按钮，确认触摸位置与画面一致；方向旋转时由界面映射坐标。
- 若看到 AI 模型损坏或使用规则模式，检查模型文件是否存在，并按上面的步骤写入模型与 trailer。
- 此构建保留 ESP-NOW 所需的 Wi-Fi 驱动，但关闭互联网访问和网络 OTA。更新页面会提示通过 USB/UART 与 ESP-IDF VS Code 烧录。
- 分区表只有一个 factory 应用分区。不要使用需要 ota_0、ota_1 或 otadata 的更新流程。

## 常见问题

**找不到 idf.py：** 在 ESP-IDF PowerShell 终端中操作，或先运行 ESP-IDF 安装目录提供的 export.ps1。

**串口打开失败：** 关闭串口监视器和其他占用端口的程序；核对 COM 号。若自动下载失败，按住 BOOT，轻按 RESET 后松开 BOOT，再重新烧录。

**构建仍提示签名密钥：** 清除旧构建缓存后按本指南命令重新配置。配置会从 sdkconfig.defaults 载入，应用签名和回滚均关闭。

**烧录后没有 AI 模型：** idf.py flash 只写应用和分区表，不会写入 model 数据分区。单独烧录模型及 trailer；这不会擦除存档分区。
