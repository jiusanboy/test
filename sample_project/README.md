# 浓度仪

#### 介绍
基于ESP32-P4 咖啡浓度测量仪：圆屏本地交互 + 一根 Type-C 连上位机看图调参。

#### 安装教程

1.  安装 ESP-IDF **v6.1**（当前固件在此版本上开发验证，路径示例 `C:\esp\v6.1\esp-idf`）。
2.  编译固件：PowerShell 设 `$env:IDF_PATH = "C:\esp\v6.1\esp-idf"`，`cd project\build` 后 `ninja app`，产物 `project.bin`。
3.  烧录：`bootloader.bin` → `0x2000`、`partition-table.bin` → `0x10000`、`project.bin` → `0x20000`；分区表没变时只烧 `project.bin`。
4.  上位机环境：`cd project\tools`，`python -m venv .venv`，然后 `.\.venv\Scripts\pip install -r requirements.txt`。

#### 使用说明

1.  固件平台为 ESP-IDF **v6.1**；换 IDF 版本需按安装教程重新编译验证。
2.  上位机看图调参：插上 USB，`cd project\tools` 后 `.\.venv\Scripts\python.exe camera_view.py`，自动出图（RAW10，6.5 fps），滑条调曝光/增益/亮度，参数掉电保存。
3.  屏上操作：主界面显示 READY 与液温；双键同按 2 秒进菜单（相机预览 / 调光），菜单里 KEY0 换焦点、KEY1 确认；调光页 KEY0 减、KEY1 加，按住 KEY0 满 1 秒返回；任意深层页双键同按 2 秒回主界面。
4.  快捷烧录：向 CDC 口发 `boot` 四个字符，设备自动进下载模式，不用按 BOOT 键。

#### 文档

- [系统架构](docs/architecture.md)
- [CDC 控制协议](docs/protocol.md)
- [RAW10 图像通道](docs/usb_raw10.md)
- [USB 设备层 pc_host](docs/pc_host.md)
- [CO5300 显示控制器](docs/co5300.md)
- [预览送屏](docs/preview.md)
