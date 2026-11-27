# RAW10 图像通道设计

上位机的图像走 USB 高速 Vendor Bulk IN `0x83`。曝光、增益、预览开关和光源走 CDC，见 `protocol.md`。设备 VID `303A`，PID `40A7`。

这一路要做的事：把 2592×1944 的 RAW10 整帧交给电脑，CPU 不搬像素。发送节拍是 6.5 fps。屏幕预览可以同时看同一帧，预览不经过 USB 缓冲。

一帧长度固定：

```
2592 × 1944 × 10 / 8 = 6,298,560 字节
```

## 系统结构

传感器出来的是 MIPI CSI。DW-GDMA 把 RAW10 写进 PSRAM。USB 控制器自带的 DMA 再从 PSRAM 读走，经片内发送 FIFO 送到电脑。预览从同一块 PSRAM 取数，在另一个核上做成小图，不占用 USB 的发送缓冲。

```mermaid
flowchart LR
  subgraph sensor [传感器]
    cam[OV5645]
  end
  subgraph p4 [ESP32-P4]
    csi[MIPI CSI]
    gdma[DW-GDMA]
    psram[PSRAM 三块帧缓冲]
    dma[USB DMA]
    fifo[发送 FIFO]
    phy[USB 2.0 高速]
    preview[预览]
  end
  subgraph host [电脑]
    bulk[Bulk IN 0x83]
  end
  cam --> csi --> gdma --> psram
  psram --> dma --> fifo --> phy --> bulk
  psram --> preview
```

CSI 写入和 USB 读出用的是两套 DMA。CSI 侧是 DW-GDMA，目标是 PSRAM。USB 侧是 DWC2 内部的 AHB DMA，源地址就是这块 PSRAM。中间没有 CPU 拷贝。

## 三块帧缓冲

每块 6,298,560 字节，64 字节对齐，放在 PSRAM 堆里。三块同时存在，角色会换：

```mermaid
flowchart TB
  subgraph buffers [三块 RAW10]
    writing[CSI 正在写]
    done[最新完成帧]
    busy[USB 按住 或 预览锁定]
  end
  writing -->|写完| done
  done -->|USB 按住| busy
  done -->|预览锁定| busy
  busy -->|释放| writing
```

CSI 选下一块时，会避开正在被按住、被预览锁定、以及当前这帧“最新完成”的缓冲。这样 USB 按住一帧的期间，传感器还能继续写，预览也能看最近一帧。

USB 任务的用法是：`cam_hold_raw10()` 按住最新完成帧，发完调用 `cam_unhold_raw10()`。按住期间 CPU 先按 4 KB 把这块缓冲的缓存作废，DMA 才看得到 CSI 刚写进 PSRAM 的数据。发送前再按块做写回，保证 DMA 读到的是内存里的内容。

## 一帧的发送流程

节拍从这一帧开始发送时算起，间隔 153846 微秒，即 6.5 fps。没开流或电脑还没认领 Bulk 端点时不发，避免 Windows 把总线复位。

```mermaid
flowchart TD
  loop[循环] --> ready{已挂载且开流?}
  ready -->|否| idle[等待 50 ms] --> loop
  ready -->|是| pace{距上一帧起点已满 153846 us?}
  pace -->|否| tick[等待 1 ms] --> loop
  pace -->|是| hold{按住到最新完成帧?}
  hold -->|否| tick
  hold -->|是| header[从内部 SRAM 发出 32 字节头]
  header --> payload[从 PSRAM 按笔发出像素]
  payload --> release[放开这一帧]
  release --> loop
```

线上的顺序是头在前、像素在后。头只有 32 字节，放在内部 SRAM 的 64 字节对齐缓冲里。像素留在 PSRAM，地址直接交给 USB DMA。

32 字节头全部小端：

| 字段 | 长度 | 说明 |
|---|---|---|
| magic | 8 | ASCII `RAW10`，其余填 0 |
| w, h, stride | 各 `u16` | 2592、1944、3240 |
| flags | `u16` | |
| bytes | `u32` | 像素字节数，6,298,560 |
| seq | `u32` | CSI 帧号 |
| t_ms | `u32` | 发送时的毫秒计时 |
| reserved | `u32` | Bulk 发送序号 |

像素是打包 RAW10，格式由上位机 `tools/device/usb_raw.py` 解。

```mermaid
sequenceDiagram
  participant Task as USB 任务
  participant SRAM as 内部 SRAM
  participant PSRAM as PSRAM 帧
  participant USB as DWC2
  participant PC as 电脑
  Task->>PSRAM: 按住最新帧
  Task->>SRAM: 填好 32 字节头
  Task->>USB: 提交头
  USB->>PC: 32 字节
  loop 约 13 笔
    Task->>USB: 提交最多 523776 字节
    USB->>PSRAM: DMA 读
    USB->>PC: 512 字节包
  end
  Task->>PSRAM: 放开
```

一笔的长度取控制器单次传输的上限，见下一节。6,298,560 字节约分成 13 笔：前 12 笔各 523,776 字节，最后一笔是余数。

## 控制器里的通路

USB 高速口的包长是 512 字节。DMA 不把数据直接推到线上，而是先写入控制器内部的发送 FIFO，协议引擎再从 FIFO 取出组成 USB 包。

```mermaid
flowchart LR
  subgraph src [源]
    hdr[32 字节头<br/>内部 SRAM]
    pix[像素<br/>PSRAM]
  end
  subgraph dwc2 [DWC2]
    ahb[AHB DMA<br/>INCR16 一次 64 字节]
    tx[发送 FIFO<br/>1024 字节 两个包]
    sie[协议引擎<br/>每包 512 字节]
  end
  hdr --> ahb
  pix --> ahb
  ahb --> tx --> sie --> pc[电脑]
```

两个包的深度用来把“从 PSRAM 填 FIFO”和“往线上发包”叠在一起：

```mermaid
flowchart TB
  subgraph n [包 N 正在发送]
    wireN[线上发出包 N]
    fillN[DMA 以 64 字节突发<br/>把包 N+1 写入 FIFO 的另一半]
  end
  subgraph n1 [下一拍]
    wireN1[线上发出包 N+1]
    fillN1[DMA 写入包 N+2]
  end
  n --> n1
```

一帧大约 12,300 个包。FIFO 里始终留着下一个包，线就不必每 512 字节停下来等 PSRAM。

INCR16 决定填这 512 字节要花多少次总线来回。控制器只提供三档，设计取最长的一档，填一个包是 8 次 64 字节连读。这个值在 USB 核复位时写入 `GAHBCFG.HBSTLEN`，运行中不能改。

| 寄存器值 | 名称 | 一次连读 | 填满一个 512 字节包 |
|---|---|---|---|
| 2 | INCR4 | 16 字节 | 32 次 |
| 3 | INCR8 | 32 字节 | 16 次 |
| 4 | INCR16 | 64 字节 | 8 次 |

## 参数是怎么被硬件上限卡住的

设计量都取在硬件给得出的位置上，不留“以后再调大”的空档。

| 设计量 | 取值 | 上限 |
|---|---|---|
| 发送 FIFO | 1024 字节，2 个包 | 高速口数据 FIFO 一共 4096 字节，还要分给 EP0、CDC 和接收 FIFO |
| DMA 突发 | INCR16，64 字节 | `HBSTLEN` 只有 16 / 32 / 64 字节三档 |
| 一次提交 | 523,776 字节 | `DIEPTSIZ` 最多 1023 个包，且总字节不超过 524,287 |
| 发送节拍 | 6.5 fps，153846 微秒 | 见下面的时间预算 |

**片内 FIFO 一共 4096 字节。** P4 高速口 16 个端点，DMA 模式还要在顶部留出每个端点的描述空间。EP0、CDC 通知端点、CDC 发送端点各有自己的发送 FIFO。CDC 的 512 字节接收端点会把接收 FIFO 扩到大约 304 个 32 位字。图像端点用的是接收 FIFO 上方剩下的区域。两个包是 256 个字，上面再留 64 个字。再往下占，就会和接收 FIFO 贴到一起；占满剩余字时，设备在枚举阶段离开总线。所以深度停在两个包。一个包则无法形成上面的流水，线每 512 字节就要等一次 PSRAM。

**单次传输停在 523,776 字节。** `1023 × 512 = 523776`，同时不超过 19 位字节计数的 524,287。这是一笔能交给硬件的最大长度，一帧因此大约 13 次提交。

**USB 2.0 高速批量的载荷上限大约 53.2 MB/s。** 每个 125 微秒微帧最多排 13 个 512 字节包：`13 × 512 / 125 µs ≈ 53.2 MB/s`。6,298,560 字节约要 118 ms，这是这一帧在线上的最短时间。8 fps 要求发送落在 125 ms 以内，比 118 ms 只多 7 ms，实测发送时间 146 ms，排不进 125 ms。

**PSRAM 的管脚速率不是这条通路的上限。** 16 位 DDR、250 MHz 的理论管脚带宽是 8 Gbit/s。同一帧用 CPU 从 PSRAM 拷出来大约 54 ms，约 116 MB/s。颗粒供得上比 USB 更快的读。这条设计把速率限制放在 USB 侧：512 字节的包，加上只能藏住一个包等待的 FIFO。

## 6.5 fps 的时间预算

节拍按 153.8 ms 一拍来排。发送占用其中大约 146 ms，剩下大约 8 ms 是空等。间隔从“开始发这一帧”计算，不是从“发完”再加 153.8 ms。

```mermaid
flowchart LR
  slot[一拍 153.8 ms]
  slot --> tx[USB 发送约 146 ms<br/>头加 6298560 字节]
  slot --> gap[空等约 8 ms]
```

146 ms 对应发送过程中大约 43 MB/s。把 8 ms 空等算进去，电脑平均大约每秒收到 6.5 帧，平均速率大约 40.9 MB/s。

某一帧的发送如果长到 153.8 ms 以上，任务不会再额外等待，下一帧紧接着开始，这一拍就被拉长。打开预览时，转换大约 90 ms，发生在另一个核上，USB 发送仍大约 148 ms，仍落在这一拍里面。

## 日志

开流时每一帧一行，没开流时每秒一行。`cpu` 是两个核忙碌百分比的平均。`psram` 是 PSRAM 堆的已用 KB、总 KB 和占用百分比。

```
frame 146 ms sent=12 cpu0=6 cpu1=1 cpu=3 psram=已用KB/总KB 占用%
```

`frame` 是头开始到像素发完的墙钟时间。DMA 填 FIFO 和线上发包是同时进行的，这一行不把它们拆开。`sent` 在 6.5 fps 下大约每秒增加 6 到 7。启动时还有 `burst=INCR16`、`RAW10 bulk armed, 6.5 fps, interval 153846 us`，以及 `USB mount ep3 fifo 1024 bytes`。

## 附：和其他排法的测量

同一台电脑、同一块板子上，只改 FIFO 深度、突发长度和数据源，得到的一帧发送时间如下。当前方案是最后一行。

| 排法 | 发送 FIFO | 突发 | 数据从哪读 | 一帧 | 速率 |
|---|---|---|---|---|---|
| CPU 拷进内部 SRAM 再发 | 512 字节 | INCR4 | 内部 SRAM | 219 ms | 28 MB/s |
| DMA 直读 PSRAM | 512 字节 | INCR16 | PSRAM | 366 ms | 17 MB/s |
| 当前方案 | 1024 字节 | INCR16 | PSRAM | 146 ms | 43 MB/s |

CSI 在这些测量里保持约 15 fps，`csi_err=0`。当前方案的发送任务占用大约 4%。拷贝到内部 SRAM 的那一排，拷贝本身大约 54 ms，发送任务占用大约 33%。
