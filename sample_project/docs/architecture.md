# 咖啡浓度仪 — 系统架构设计

ESP32-P4 + LVGL v9.6。466×466 圆屏 AMOLED（CO5300，QSPI）、OV5645 相机（MIPI CSI）、两个按键、温度传感器（ADC）、照明 LED、一根 Type-C USB。

细分主题各有文档：显示控制器 `co5300.md`、预览送屏 `preview.md`、CDC 协议 `protocol.md`、RAW10 图像通道 `usb_raw10.md`、USB 设备层 `pc_host.md`。

---

## 1. 分层架构

```
┌──────────────────────────────────────────────────────────────────┐
│                       UI Layer (LVGL v9.6)                       │
│              measure │ home │ brightness │ camera                │
├──────────────────────────────────────────────────────────────────┤
│                      Application Layer                           │
│  ui_manager(页面栈) │ ui_input(按键路由/双键组合) │ boot_anim    │
├───────────────────────────────┬──────────────────────────────────┤
│   protocol/ (通信协议层)      │          Storage (NVS)           │
│   CDC:控制参数                │          LED/相机参数            │
├───────────────────────────────┴──────────────────────────────────┤
│                   Device Layer (device/)                         │
│  oled(CO5300) │ camera(OV5645) │ key │ thermo │ led              │
│  pc_host:USB 传输(CDC 字节流 + RAW10 图像传输到上位机)          │
├──────────────────────────────────────────────────────────────────┤
│   ESP-IDF v6.1: esp_lcd │ MIPI CSI+DW-GDMA │ TinyUSB │ ADC │ GPIO│
└──────────────────────────────────────────────────────────────────┘
```

---

## 2. 目录结构

```
project/
├── main/
│   └── main.c                        # app_main,按序拉起各模块,失败隔离
│
├── device/                           # 硬件驱动层
│   ├── oled/                         # CO5300 面板 + QSPI IO,50 MHz
│   ├── camera/                       # OV5645,CSI + DW-GDMA,三块 PSRAM 帧缓冲
│   ├── pc_host/                      # TinyUSB 设备(见 pc_host.md)
│   │   ├── pc_host.c/h               # 描述符、栈任务 tusb、init/start
│   │   ├── pc_host_cdc.c/h           # CDC 字节管道任务 pc_cdc
│   │   ├── pc_host_bulk.c/h          # Vendor Bulk RAW10 发流任务 pc_bulk
│   │   └── tusb_config.h             # TinyUSB 编译配置
│   ├── key/                          # KEY0=GPIO46 KEY1=GPIO45,扫描任务只入队
│   ├── thermo/                       # 温度:GPIO52 ADC2 ch3,200 ms 采样任务
│   └── led/                          # 照明 LED 亮度
│
├── storage/                          # NVS 参数:LED 亮度、相机参数
│
├── protocol/                         # CDC 通信协议(业务层)
│   ├── cdc_protocol.c/h              # 帧格式/功能码定义与帧层:编解码、命令分发、变化事件上报,对应 tools/protocol/cdc_proto.py
│   └── regs.c/h                      # 寄存器表:协议层访问设备/业务的唯一入口
│
├── ui/                               # LVGL 之上的 UI 层
│   ├── ui.c                          # 入口:LVGL port/取整器/双键回调/启动动画
│   ├── ui_manager.c/h                # 页面栈 (push/back/top/pop_to_root)
│   ├── ui_input.c/h                  # 按键路由 + 双键 2 秒组合检测
│   ├── boot_anim/
│   │   └── bootlogo.bin              # 48 帧开机 Logo,打包后嵌入 elf
│   └── screens/
│       ├── measure_screen.c/h        # 根页:测量主界面(折射率/READY/实时温度)
│       ├── home_screen.c/h           # 菜单页,相机/调光入口
│       ├── brightness_screen.c/h     # 调光
│       ├── camera_screen.c/h         # 相机预览(整页 GRAY256)
│       └── boot_anim_screen.c/h      # 开机 Logo 播放(不进页栈)
│
├── tools/                            # 上位机,Python venv 在 tools/.venv
│   ├── camera_view.py                # 拉 Bulk RAW10 看图,CDC 调曝光/增益/亮度
│   └── protocol/cdc_proto.py         # 协议帧库,对应固件 cdc_protocol.h
│
└── docs/                             # 设计文档
```

---

## 3. 模块职责说明

### 3.1 设备层(device/)

| 模块 | 职责 |
|------|------|
| `oled` | CO5300 初始化(软复位,无 RESX)；`oled_set_format` 切 RGB565/GRAY256；预览直写 `oled_draw_bitmap`/`oled_draw_end`；句柄供 LVGL |
| `camera` | OV5645 初始化/曝光/增益,CSI 帧回调；三块 RAW10 帧缓冲，一套 `cam_hold_raw10`/`cam_unhold_raw10` |
| `pc_host` | USB 复合设备：`pc_host.c` 描述符与栈任务；`pc_host_cdc` 字节管道；`pc_host_bulk` RAW10 发流（见 `pc_host.md`） |
| `key` | 按键扫描任务,去抖/长按/连按,事件入队 `key_receive` |
| `thermo` | 200 ms 周期采样 ADC,`thermo_get` 任意时刻可取最新 0.01 °C(未采样/越界为 -32768 哨兵) |
| `led` | 照明 LED 亮度 |

### 3.2 通信层(protocol/)

| 模块 | 职责 |
|------|------|
| `cdc_protocol.h` | 线上帧格式/功能码/结果码定义,与上位机 `tools/protocol/cdc_proto.py` 一一对应 |
| `cdc_protocol` | 帧层:帧状态机 + CRC + 组帧;命令分发(GET_REGS/SET_REGS/GET_DEVICE_INFO);主动推 EVENT |
| `regs` | 寄存器表(分组地址:0x00xx 相机/0x10xx 光源/0x20xx 链路/0x30xx 传感):曝光/增益/亮度/预览是 RW,温度是 RO;读写权限与范围校验集中在这里,对 camera/led/storage/thermo 的依赖也都集中在 regs.c,cdc_protocol.c 不直接调设备接口 |

### 3.3 应用层(ui/)

| 模块 | 职责 |
|------|------|
| `ui.c` | LVGL port 配置(32K 栈/双缓冲/字节交换)、注册取整器、组合键导航、启动动画 |
| `ui_manager` | 页面栈(最深 4),生命周期调度,切页时重建焦点组 |
| `ui_input` | 按键事件总入口:页面自处理 / LVGL 焦点导航两种模式,并行的双键组合检测 |
| `measure` | 根页。折射率占位、大号 READY、250 ms 刷新实时温度、操作提示 |
| `boot_anim` | 硬件 JPEG 解码 48 帧 Logo,30 fps,4.5 s 后让位给页栈 |

### 3.4 基础与工具

| 模块 | 职责 |
|------|------|
| `main` | 入口。按序初始化各模块;除 LED、USB 外失败只记日志继续,不 abort |
| `storage` | 曝光/增益/亮度三项的 NVS 读写 |
| `tools/` | 上位机:`camera_view.py` 看图调参、`protocol/cdc_proto.py` 协议库 |

---

## 4. 启动流程

### 4.1 app_main 顺序

```
storage → LED(套保存亮度) → thermo → key → oled → ui → camera(套保存参数)
        → pc_host_init → cam_start → pc_host_start → protocol_cdc_init
```

顺序由依赖决定：storage 最先，LED 和 camera 要套 NVS 里保存的亮度和相机参数；oled 成功才进 ui；`pc_host_init` 先建好 USB 设备，`cam_start` 开流出图后 `pc_host_start` 才放 Bulk 发送；`protocol_cdc_init` 最后，它向 pc_host 的 CDC 任务注册 RX 回调。

### 4.2 UI 两段式启动

```
ui_init()
    ↓
LVGL port(任务栈 32K,双缓冲,RGB565 字节交换)
    ↓
注册屏驱 + 偶数对齐取整器 + 翻译表 + ui_input + 双键回调
    ↓
boot_anim_start() ── 4.5 s 动画 ──→ ui_manager_init() → 根页 measure
    └── 资源/解码任何一步失败 ──────→ 直接回退进根页
```

开机 Logo:48 帧 480×480 JPEG 打包成 `bootlogo.bin`(头 `BTLG`+版本+帧数+偏移表,约 281 KB),`target_add_binary_data` 嵌进 elf。P4 硬件 JPEG 解成 RGB565,480→466 用中心裁剪 7 px + LVGL image stride,不占 LVGL 内存池。30 fps 循环。

偶数对齐取整器:CO5300 要求写显存窗口宽高均为偶数,奇数窗口会让该片像素错位倾斜。`ui.c` 的 `oled_area_rounder()` 挂 `LV_EVENT_INVALIDATE_AREA`,把脏矩形外扩到偶数对齐;绘制缓冲 40 行为偶数,分块冲刷后每块仍偶数高。

界面字体统一 LVGL 内置 Montserrat(默认 14,数值 28,READY 48),内置字体没有中文字形,文案全英文(`ui_text_init` 翻译表也是 en)。

---

## 5. UI 页栈与按键路由

### 5.1 页面结构

```c
struct ui_page {
    const char *name;
    lv_obj_t *container;
    void (*on_create)(ui_page_t *page, void *param);  /* 建 LVGL 控件 */
    void (*on_enter)(ui_page_t *page, void *param);   /* 成为栈顶 */
    void (*on_exit)(ui_page_t *page);                 /* 离开栈顶 */
    void (*on_destroy)(ui_page_t *page);              /* 释放,删 container */
};
```

### 5.2 栈操作语义

- `push`:旧栈顶 `on_exit` → 新页 `on_create`(懒建,container 还在就跳过) → `on_enter` → `lv_screen_load` → 重建焦点组。**被盖住的页不销毁,container 保留**;
- `back`:栈顶 `on_exit` + `on_destroy`(经 `lv_obj_delete_async` 删控件) → 前一页 `on_enter` → 切回;
- `pop_to_root`:循环 `back` 到根页;`top` 返回当前页。

页面规范:页内禁止自删,只能 `ui_manager_back()`;页面都是静态 `ui_page_t`,不走堆分配。

### 5.3 页面清单与导航

```
measure(根页,测量主界面)
   │  双键同按 2 秒
   ▼
home ──┬── brightness(调光)
       └── camera(预览)
任意深层页 ── 双键同按 2 秒 ──→ 回根页 measure
```

### 5.4 按键路由(ui_input)

页面不直接碰 `key` 驱动。LVGL 轮询键盘输入设备时从 `key_receive` 取事件,两种分发模式:

| 模式 | 触发条件 | 行为 |
|------|---------|------|
| 页面自处理 | 该页注册了 `ui_input_set_handler` | 事件原样转发(设置页等要自己处理长按) |
| 焦点导航 | 默认 | KEY0=NEXT、KEY1=ENTER,焦点框橙色描边 |

**双键组合检测与两种模式并行**:每个事件先过 `combo_feed` 记录两键按下状态,同时按住满 2 秒(`COMBO_HOLD_US`)触发一次 `ui.c` 注册的 `ui_nav_combo`,松开重新计时,不连发。组合键不拦截事件,各页自己的按键逻辑不受影响。

---

## 6. 数据流

### 6.1 温度显示

```
thermo 任务(200 ms) → ADC2 单次采样 → 最新值(0.01 °C)
    ↓
measure 页 LVGL timer(250 ms) → thermo_ready/thermo_get
    ↓
有效 → "25.3" │ 无效(未采样过/越界 -32768) → "--"
    ↓
lv_label_set_text(值没变则跳过) → 脏矩形取整(§4.2) → flush
```

### 6.2 双键切换主界面

```
KEY0+KEY1 同按 ──2 秒──→ combo_poll 触发 ui_nav_combo
    ├── 当前是 measure → push home
    └── 否则 → pop_to_root 回 measure
```

### 6.3 一键烧录("boot" 字符串)

```
上位机/串口工具 → CDC 口发 "boot"(4 字节滑窗匹配,见 protocol.md §5)
    ↓
置 LP_SYSTEM_REG_FORCE_DOWNLOAD_BOOT → esp_restart()
    ↓
ROM 无视 BOOT 脚进 USB-OTG 下载模式 → 重枚举 303A:0012
    ↓
esptool/VSCode 烧录 → 断电重启(ROM 下载口不支持软复位)
```

### 6.4 相机预览:一条跨层数据通路

预览是 camera 页的功能,横跨三层:

```
Device: camera ── PSRAM RAW10 帧缓冲(1944x1944 居中裁剪源)
   ↓ (页面内的 preview 任务,§7,不碰 LVGL)
UI: camera_screen ── 灰度缩放成 466x466,双缓冲轮换
   ↓ (绕过 LVGL,TE 消隐沿对齐,避开帧率字/按钮区域)
Device: oled ── oled_draw_bitmap / oled_draw_end 直写 CO5300
   (停页期间整屏 GRAY256,见 preview.md)
```

RAW10 经三套 DMA 零拷贝上电脑见 `usb_raw10.md`;曝光/增益/亮度走 CDC 寄存器读写,见 `protocol.md`。

---

## 7. 线程设计

常驻任务（上电拉起后一直跑）：

| 任务 | 栈 | 优先级 | 职责 |
|------|-----|--------|------|
| `tusb` | 4096 | 18（钉核 1） | TinyUSB 协议栈 |
| `pc_bulk` | 6144 | 8 | Bulk RAW10 发送，6.5 fps 节拍 |
| `pc_cdc` | 6144 | 5 | CDC 任务（pc_host_cdc）；协议切帧/分发经注册 RX 回调在其中执行 |
| `cam` | 4096 | 5 | 每秒统计打印 fps、帧数、CSI 错误 |
| `key` | 3072 | 5 | 双键扫描，事件入队 |
| `thermo` | 2048 | 3 | 200 ms ADC 采样，只更新缓存 |
| `taskLVGL` | 32768 | 4（esp_lvgl_port 建，不钉核） | LVGL 渲染与 flush；所有 `lv_timer` 都在它里面跑 |

非常驻：

| 任务 | 生命周期 | 职责 |
|------|----------|------|
| `app_main` | 初始化完即退出 | 按序拉起各模块（§4.1） |
| `preview`（栈 8192，优先级 5） | 进 camera 页创建、离开自删 | RAW10 转 466×466 灰度小图，绕过 LVGL 直写 oled |

另有一类不占任务名的执行体：页面 `lv_timer`（页 `on_enter` 建、`on_exit` 删，跑在 taskLVGL 里：measure 250 ms 温度、brightness 200 ms、camera 预览节拍、boot 动画）。

线程之间的规矩三条：

1. **只有 taskLVGL 碰 LVGL**。key 事件入队、thermo 只写缓存、UI 页用 `lv_timer` 在 taskLVGL 里拉数据——没有跨任务调 LVGL API，不需要锁；
2. **图像帧不过任务之手**。CSI DMA 直写 PSRAM 三块帧缓冲；借帧只有一套 `cam_hold_raw10`/`cam_unhold_raw10`，Bulk 与屏上预览互斥（一方占用时另一方该帧跳过），全程零 CPU 拷贝；
3. **控制面只经协议层与上位机收发**（CDC 收帧与 EVENT 上报）；设备访问全部经 regs.c 寄存器表。

---

## 8. 存储规划

### 8.1 NVS(storage/)

| 内容 | 何时写 | 何时读 |
|------|--------|--------|
| LED 亮度(0–100) | 调光页/上位机 SET_REGS 改硬件后 `storage_save_value` | 开机 main 用 `storage_get_value` 取出后 `led_set_percent` |
| 相机曝光/增益 | 上位机 SET_REGS 改硬件后 `storage_save_value` | 开机 main 用 `storage_get_value` 取出后设给相机 |

nvs 分区不随固件烧录,参数不受影响。

### 8.2 分区表(flash 2 MB,SINGLE_APP_LARGE)

| 分区 | 偏移 | 大小 |
|------|------|------|
| nvs | `0x11000` | 24 KB |
| phy_init | `0x17000` | — |
| factory | `0x20000` | 约 1500 KB(`0x177000`) |


---

## 9. USB 与烧录

同一个 Type-C 口三种身份分时复用(D+/D− 接 P4 的 UTMI 高速 PHY 专用焊盘,不占 GPIO24–27):

| 场景 | VID:PID | 说明 |
|------|---------|------|
| 固件运行 | `303A:40A7` | TinyUSB:CDC 协议 + Vendor Bulk `0x83` |
| ROM 下载 | `303A:0012` | 按 BOOT 复位,或 CDC 发 `boot` 字符串(§6.3) |
| J139 座(GPIO24/25) | `303A:1001` | USJ 调试口,esptool 可一键烧录+自启,当前不用 |

烧录文件(分区表没变时只烧 app):

| 文件 | 地址 |
|------|------|
| `bootloader.bin` | `0x2000` |
| `partition-table.bin` | `0x10000` |
| `project.bin` | `0x20000` |

---

## 10. 编译与工具

```powershell
# 固件(project/build 下)
$env:IDF_PATH = "C:\esp\v6.1\esp-idf"
ninja app        # 产物 build/project.bin
```

| 工具 | 用途 |
|------|------|
| `tools/camera_view.py` | 上位机看图/调参,venv 在 `tools/.venv` |
