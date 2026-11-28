# USB 设备层（pc_host）

`device/pc_host/` 是固件的 USB 设备层。插上一根 Type-C，电脑看到的是一个复合设备：一个 CDC 串口（走控制协议，见 `protocol.md`）加一个 Vendor Bulk 接口（走 RAW10 图像，见 `usb_raw10.md`）。设备 VID `303A`，PID `40A7`。

本文讲这个目录里各文件的分工、相互调用关系和对外接口。帧格式、寄存器表不在这一层，分别在 `protocol/` 和相机/光源等驱动里。

## 1. 名词解释

| 名词 | 说明 |
|---|---|
| 上位机 | 连设备的电脑端程序，本工程是 `project/tools/camera_view.py` |
| 复合设备 | 一个 USB 设备里装多个功能。本机含"CDC 串口 + Vendor Bulk"，电脑上仍只枚举出一个设备 |
| CDC | USB 标准串口类。电脑上出现 COM 口（Linux 为 `/dev/ttyACM`）。本机用它跑控制协议 |
| Vendor Bulk | 厂商自定义类 + 批量端点。没有系统预设语义，带宽利用率高，本机用它传图像 |
| 端点（EP） | USB 传输通道编号，最高位表方向：IN = 设备发给电脑，OUT = 电脑发给设备。本机：`0x81` CDC 通知、`0x02` CDC OUT、`0x82` CDC IN、`0x83` Bulk IN |
| 接口（Interface） | 复合设备里的一个功能单元。本机 3 个：CDC 控制、CDC 数据、Vendor |
| 描述符 | 设备自我介绍的数据表（VID/PID、接口数、端点尺寸等），电脑枚举时读取 |
| 枚举 | 电脑识别设备的过程：读描述符、装驱动、分配地址 |
| VID / PID | 厂商编号 / 产品编号，枚举时给电脑识别用 |
| TinyUSB | 开源 USB 协议栈，经 IDF 组件 `espressif/tinyusb` 0.19 引入 |
| PHY | USB 物理层。P4 的高速口是片内 port 1 |
| DWC2 | P4 片内 USB 控制器核，内置 AHB DMA |
| DMA | 控制器自己搬数据，CPU 不参与逐字节传输 |
| FIFO | 控制器片内收发缓冲。发送路径：内存 → DMA → FIFO → 线上 |
| WinUSB | Windows 自带驱动。MS OS 2.0 描述符告诉 Windows 图像接口用它，免装驱动 |
| MS OS 2.0 描述符 | 微软约定的描述符，设备在枚举时回答"我这个接口请绑 WinUSB" |
| 控制传输 | 端点 0 上的双向小消息。本机用它应答 MS 描述符请求和预览开关 |
| 环形缓冲 | 头尾相接的字节数组，写指针追读指针，做串口收流缓存 |
| RAW10 | 传感器原始 Bayer 数据，每像素 10 位，4 像素打包 5 字节，整帧 6,298,560 字节 |
| 信号量 | 任务/中断间同步原语。Bulk 发送用它等"上一笔发完" |

## 2. 文件分工

| 文件 | 作用 |
|---|---|
| `pc_host.c` | USB 核心：PHY 与 TinyUSB 初始化、全部描述符、TinyUSB 栈回调（枚举、挂拔、控制传输） |
| `pc_host.h` | `pc_host.c` 的头文件：USB 设备初始化与启动 |
| `pc_host_cdc.c` | CDC 通道（传输层）：串口字节环形缓冲收发，只搬字节、不识内容 |
| `pc_host_cdc.h` | `pc_host_cdc.c` 的头文件：CDC 字节收发 |
| `pc_host_bulk.c` | Bulk 图像通道：按 6.5 fps 把相机最新帧发给上位机 |
| `pc_host_bulk.h` | `pc_host_bulk.c` 的头文件：开流开关，及内部的 `pc_host_bulk_start_task()` |
| `tusb_config.h` | TinyUSB 库的编译配置头（消费者是库本身，见第 9 节） |
| `CMakeLists.txt` | 组件构建脚本；把本目录注入 TinyUSB 库的 include 路径 |
| `idf_component.yml` | 组件依赖声明：`espressif/tinyusb` 0.19.0~3 |

一句话概括：`pc_host.c` 管"这是个什么 USB 设备"，`pc_host_cdc.c` 管命令通道，`pc_host_bulk.c` 管图像通道，每个 `.c` 各有一个同名头文件。

## 3. 文件关系

共用底座：`main.c` 调 `pc_host_init` / `pc_host_start`；`pc_host.c` 建 PHY、描述符和 TinyUSB 栈任务，再分别拉起 CDC 任务与 Bulk 任务。`tusb_config.h` 只给 TinyUSB 库编译用。

两条业务主干：

**CDC（命令）**

```mermaid
flowchart LR
    host["上位机 CDC"] --> tusb["TinyUSB"]
    tusb -->|tud_cdc_rx_cb| cdc["pc_host_cdc.c"]
    cdc -->|rx 回调 feed| proto["cdc_protocol.c"]
    proto -->|pc_host_cdc_write| cdc
    proto --> regs["regs.c"]
```

字节管道在 `pc_host_cdc`；帧语义在 `cdc_protocol`；参数落地在 `regs`。

**Bulk（图像）**

```mermaid
flowchart LR
    cam["camera"] -->|cam_hold_raw10| bulk["pc_host_bulk.c"]
    bulk -->|Vendor Bulk IN| tusb2["TinyUSB"]
    tusb2 --> host2["上位机 WinUSB"]
    regs2["regs.c"] -->|sw / is_on| bulk
```

`pc_host_bulk` 按节拍取帧发出；开流由 `regs` 的 `PREVIEW_ON`（或 Vendor 控制请求 / 拔线）控制。

头文件：`pc_host.h` ← `main` / `pc_host.c`；`pc_host_cdc.h` ← `cdc_protocol` / `pc_host_cdc.c`；`pc_host_bulk.h` ← `regs` / `pc_host.c` / `pc_host_bulk.c`。

## 4. 启动顺序

`main.c` 里的调用链（任何一步失败即硬停，整机不工作）：

1. `pc_host_init()`：开片内 PHY（高速、设备模式、port 1）→ `tusb_init()`。此后电脑即可枚举到设备。
2. `pc_host_start()`：在核 1 起 `tusb_task`（优先级 18，跑 `tud_task()` 事件循环）→ `pc_host_cdc_start_task()` 建 CDC 任务（优先级 5）→ `pc_host_bulk_start_task()` 建 Bulk 发送任务（优先级 8）。
3. `main.c` 随后调 `protocol_cdc_init()`：协议层向 CDC 任务注册 `feed` 回调，随后有字节才会喂给协议层。

## 5. 传输层与协议层的分工

CDC 这条线分两层，职责互不越界（`cdc_protocol.c` 在 `protocol/` 目录，不属于本模块，这里并提是因为两层共同构成 CDC 通路）：

| | `pc_host_cdc.c`（传输层） | `cdc_protocol.c`（协议层） |
|---|---|---|
| 角色 | 串口字节管道：只搬字节、不识内容 | 帧语义：编解码、命令分发、主动上报、`boot` 监听 |
| 任务 | CDC 任务 `pc_cdc`（优先级 5）：等信号量取字节，逐字节调上层注册的回调 | 无任务、无线程，只有处理函数 |
| 发送 | 提供 `pc_host_cdc_write()` | 拼好帧后调用它 |
| 接收 | TinyUSB 回调只把字节推进环形缓冲并给信号量 | 注册 `feed`：有数据才回调（同普通串口），滑窗监听 `boot`、拼帧、解析、分发 |

协议层以注册回调的方式接收（函数指针注入，驱动层不认识协议层），回调跑在 CDC 任务（优先级 5），不是 TinyUSB 栈任务（核 1、优先级 18）：栈回调只做"进缓冲 + 给信号量"。SET 寄存器要做的 SCCB I2C 写、NVS 写 Flash 都在 CDC 任务里执行，卡不到 USB 事件循环。无数据时不回调上层。两层解耦：传输层不知道帧，协议层不知道 USB。

## 6. 数据通路

### 6.1 CDC 收：电脑 → 设备

电脑发的字节由 TinyUSB 收进，回调 `tud_cdc_rx_cb` 读出后经 `cdc_rx_push` 逐字节写入环形缓冲 `s_rx`（1024 字节，写满则丢新字节），然后给信号量唤醒 CDC 任务。CDC 任务取空缓冲，逐字节调协议层注册的 `feed`：滑窗监听烧录字符串（见第 10 节）、拼帧、解析、分发；无数据时阻塞等待、不回调。帧语义不在本层。

### 6.2 CDC 发：设备 → 电脑

`cdc_protocol.c` 拼好一帧后调 `pc_host_cdc_write()`，循环写 TinyUSB 发送缓冲并 flush，总等待上限约 800 ms（上位机拆一帧 RAW10 时会暂停读 CDC，回复要多等）。对端不读会写不满，函数返回实际写入字节数。

### 6.3 Bulk 发：设备 → 电脑

`bulk_task` 按 153846 us 节拍工作：`cam_hold_raw10()` 按住最新完成帧 → `cam_raw10_sync()` 整帧 cache 同步 → 先发 32 字节帧头（内部 SRAM）→ 再把 6.3 MB 像素（PSRAM）按每笔不超过 1023×512 字节交给 `usbd_edpt_xfer()` → 每笔等信号量，传输完成中断 `tud_vendor_tx_cb` 释放信号量 → 发完 `cam_unhold_raw10()`。CPU 不搬像素，地址直接交给 USB DMA。未开流或电脑未认领端点时不发，避免 Windows 复位总线。借帧与屏上预览共用一把 hold，预览占用时本拍拿不到帧就跳过。

开流有三个入口：上位机经 CDC 写 `PREVIEW_ON`（`regs.c`）、上位机经 Vendor 控制请求（`pc_host.c`）、拔线（`tud_umount_cb` 里强制关）。

### 6.4 控制传输：端点 0，双向

`tud_vendor_control_xfer_cb` 处理两类请求：请求 1 是预览开关（`wValue` 非零即开）；请求 2 是微软约定码，按 `wIndex` 回答 MS OS 2.0 描述符（`0x0004` 回兼容 ID `WINUSB`，`0x0005` 回接口 GUID），Windows 据此给图像接口绑 WinUSB，免装驱动。

## 7. 对外接口

`pc_host.h`（USB 核心）：

| 接口 | 作用 | 阻塞语义 | 主要调用方 |
|---|---|---|---|
| `pc_host_init()` | 开 PHY、初始化 TinyUSB | 一次性 | `main.c` |
| `pc_host_start()` | 起 USB 栈任务、CDC 任务和 Bulk 任务 | 一次性 | `main.c` |

`pc_host_cdc.h`（CDC 传输；对协议层只暴露写与注册回调，取字节是文件内 `static`）:

| 接口 | 作用 | 阻塞语义 | 主要调用方 |
|---|---|---|---|
| `pc_host_cdc_write()` | 写 CDC，返回实际写入字节数 | 阻塞至发完或约 800 ms | `cdc_protocol.c` |
| `pc_host_cdc_register(rx)` | 注册收字节回调 | 有数据才回调，在 CDC 任务上下文 | `cdc_protocol.c` |
| `pc_host_cdc_start_task()` | 建信号量和 CDC 任务 | 一次性 | 仅 `pc_host.c` 内部调用 |

`pc_host_bulk.h`（Bulk 图像通道）：

| 接口 | 作用 | 阻塞语义 | 主要调用方 |
|---|---|---|---|
| `pc_host_bulk_sw(on)` | 开/关 Bulk 图像流 | 不阻塞 | `regs.c`、`pc_host.c` |
| `pc_host_bulk_is_on()` | 是否正在发流 | 不阻塞 | `regs.c` |
| `pc_host_bulk_start_task()` | 建信号量和发送任务 | 一次性 | 仅 `pc_host.c` 内部调用 |

## 8. 内部接口

`pc_host_cdc_start_task()` 和 `pc_host_bulk_start_task()` 是内部接口：只由 `pc_host.c` 的 `pc_host_start()` 调用（先起 USB 栈任务，再起各通道任务，顺序有约束），其他模块不应调用。

## 9. 配置与构建

`tusb_config.h` 是 TinyUSB **库**编译时要包含的配置头，不是本模块的代码：库用它决定编不编设备栈、启用哪些类驱动、FIFO 尺寸和 DMA 模式。文件名固定，`CMakeLists.txt` 把本目录注入 TinyUSB 库的 include 路径让库找到它。关键取值：

| 配置 | 取值 | 原因 |
|---|---|---|
| `CFG_TUD_DWC2_DMA_ENABLE` | 1 | 从机模式实测约 7 MB/s，图像必须开 DMA |
| `CFG_TUD_DWC2_HBSTLEN` | 4 | DMA 突发 INCR16（64 字节） |
| `CFG_TUD_VENDOR_TX_BUFSIZE` | 0 | 图像绕过软件 FIFO；FIFO 抽空时 TinyUSB 会补零长度包，Windows 的大块读会被提前结束 |
| `CFG_TUD_CDC_*_BUFSIZE` | 512 | 协议帧很短，512 足够 |

## 10. 一键烧录

监听在协议层 `cdc_protocol.c` 的取字节循环里：维护最近 4 字节的滑动窗口，出现连续 ASCII `boot` 即置 `LP_SYSTEM_REG_FORCE_DOWNLOAD_BOOT` 后复位，ROM 无视 BOOT 脚直接进 USB-OTG 下载模式，同一 Type-C 口重新枚举成 `303A:0012`，随后用烧录工具对该口烧录即可。协议帧的 payload 都是小数值，不可能连续出现这四个字母，不会误触发。
