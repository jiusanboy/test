# RAW10 图像通道设计

上位机的图像走 USB 高速 Vendor Bulk IN `0x83`。曝光、增益、预览开关和光源走 CDC，见 `protocol.md`。设备 VID `303A`，PID `40A7`。

这一路要做的事：把 2592×1944 的 RAW10 整帧交给电脑，CPU 不搬像素。发送节拍是 6.5 fps。借帧与屏上预览共用 `cam_hold_raw10`：Bulk 占用时预览跳过该帧。

一帧长度固定：

```
2592 × 1944 × 10 / 8 = 6,298,560 字节
```

## 系统结构

传感器出来的是 MIPI CSI。DW-GDMA 把 RAW10 写进 PSRAM。USB 控制器自带的 DMA 再从 PSRAM 读走，经片内发送 FIFO 送到电脑。屏上预览也从同一套帧缓冲取数，与 Bulk 共用 `cam_hold_raw10`（互斥）。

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
    busy[cam_hold 占用]
  end
  writing -->|写完| done
  done -->|hold| busy
  busy -->|unhold| writing
```

CSI 选下一块时，会避开正在 hold 的缓冲以及当前“最新完成”帧。同一时刻只有一个 hold：Bulk 发送占用时，屏上预览拿不到帧就跳过。

USB 任务的用法是：`cam_hold_raw10()` 按住最新完成帧 → `cam_raw10_sync()` 整帧 cache 同步 → 发完 `cam_unhold_raw10()`。CPU 不搬像素，地址直接交给 USB DMA。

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

## 参数与硬件上限

| 设计量 | 取值 | 上限 |
|---|---|---|
| 发送 FIFO | 1024 字节，2 个包 | 高速口数据 FIFO 一共 4096 字节，还要分给 EP0、CDC 和接收 FIFO |
| DMA 突发 | INCR16，64 字节 | `HBSTLEN` 只有 16 / 32 / 64 字节三档 |
| 一次提交 | 523,776 字节 | `DIEPTSIZ` 最多 1023 个包，且总字节不超过 524,287 |
| 发送节拍 | 6.5 fps，153846 微秒 | 见下面的时间预算 |

**片内 FIFO 一共 4096 字节。** P4 高速口 16 个端点，DMA 模式还要在顶部留出每个端点的描述空间。EP0、CDC 通知端点、CDC 发送端点各有自己的发送 FIFO。CDC 的 512 字节接收端点会把接收 FIFO 扩到大约 304 个 32 位字。图像端点用的是接收 FIFO 上方剩下的区域。两个包是 256 个字，上面再留 64 个字。再往下占会和接收 FIFO 贴到一起，枚举阶段会掉总线，所以深度停在两个包。

**单次传输 523,776 字节。** `1023 × 512 = 523776`，同时不超过 19 位字节计数的 524,287。一帧大约 13 次提交。

**USB 2.0 高速批量载荷上限大约 53.2 MB/s**（每 125 µs 微帧最多 13×512 字节）。6,298,560 字节理论最短约 118 ms；实测一帧发送约 146 ms，因此节拍取 6.5 fps（153.8 ms），排不进 8 fps。

**瓶颈在 USB 侧**（512 字节包 + 两包 FIFO），不是 PSRAM 管脚带宽。

## 6.5 fps 的时间预算

节拍按 153.8 ms 一拍。发送约占 146 ms，空等约 8 ms。间隔从“开始发这一帧”算起。

```mermaid
flowchart LR
  slot[一拍 153.8 ms]
  slot --> tx[USB 发送约 146 ms<br/>头加 6298560 字节]
  slot --> gap[空等约 8 ms]
```

仅 Bulk 开流时，电脑约 6.5 fps、平均约 40.9 MB/s。某一帧发送超过 153.8 ms 时不再额外等待，下一帧紧接着发。

屏上预览与 Bulk 共用一把 `cam_hold_raw10`：预览计算约数十毫秒也会 hold，两边互斥，同时开着时 Bulk 有效帧率会下降；关掉预览后回到约 6.5 fps。

## 日志

启动时：`RAW10 bulk armed, 6.5 fps, interval 153846 us`；开/关流各打一行 `RAW bulk stream ON/OFF`。传输不足长时打 `RAW xfer short` 警告。
