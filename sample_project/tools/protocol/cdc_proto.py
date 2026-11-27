"""CDC 二进制帧协议。和固件 protocol/cdc_protocol.h、protocol/regs.h、docs/protocol.md 是同一份。

帧头 6 字节：AA 55 | VER | FUNC | LEN(u16 LE)，跟 PAYLOAD，尾部 CRC16-Modbus LE。
一问一答：上位机同一时刻只发一个请求，设备按顺序处理，应答用"功能码 | 0x80"
即可对上号，不需要请求编号；事件用 EVENT 功能码自我标识。参数和状态是寄存器表
（REG_* 分组地址），上位机用 GET_REGS/SET_REGS 主动读写；屏上本地改动被监视的
RW 寄存器时，设备立即发该寄存器的单块变化事件，除此之外设备不主动发帧
（RO 数据要上位机自己读）。

图像走 Vendor Bulk，不在这里。
"""

from __future__ import annotations

import struct
from dataclasses import dataclass

MAGIC = b"\xAA\x55"
VERSION = 0x01
HEADER_LEN = 6
MAX_PAYLOAD = 256

# 应答功能码 = 请求功能码 | 0x80；事件也是功能码的一种，方向只有设备到上位机。
FUNC_RESPONSE_BIT = 0x80

# 功能码。事件也是功能码的一种，方向只有设备到上位机，固定取 0xFF。
FUNC_GET_REGS = 0x01
FUNC_SET_REGS = 0x02
FUNC_GET_DEVICE_INFO = 0x03
FUNC_EVENT = 0xFF

FUNC_NAME = {
    FUNC_GET_REGS: "GET_REGS",
    FUNC_SET_REGS: "SET_REGS",
    FUNC_GET_DEVICE_INFO: "GET_DEVICE_INFO",
    FUNC_EVENT: "EVENT",
}

# 结果码：应答 payload 首 2 字节。失败的具体原因（地址不存在/只读/越界/长度错/
# 版本错/未知功能码）只记设备日志，不再上线。
RESULT_OK = 0x0000
RESULT_FAIL = 0x0001

# 寄存器表。值在线上是 u32 小端；温度是有符号 i32 按 u32 传，用 u32_to_i32 解读。
# 地址高字节是所属域的分组号，与固件 regs.h 一致。
# 0x00xx 相机
REG_EXPOSURE_US = 0x0001
REG_GAIN_X10 = 0x0002
REG_FRAME_US = 0x0008
REG_FRAMES = 0x0009
REG_CSI_ERR = 0x000A
# 0x10xx 光源
REG_LED_PERCENT = 0x1001
# 0x20xx 链路
REG_PREVIEW_ON = 0x2001
REG_USB_SENT = 0x2008
REG_USB_SKIP = 0x2009
# 0x30xx 传感
REG_TEMP_C_X100 = 0x3001

# 名称/读写/范围，方便上位机做校验和展示。min/max 对 RO 测量值不适用，填 None。
REGS = {
    REG_EXPOSURE_US: {"name": "EXPOSURE_US", "rw": "RW", "min": 1, "max": 200000, "desc": "曝光，us"},
    REG_GAIN_X10: {"name": "GAIN_X10", "rw": "RW", "min": 10, "max": 155, "desc": "增益，0.1 倍"},
    REG_FRAME_US: {"name": "FRAME_US", "rw": "RO", "min": None, "max": None, "desc": "当前一帧，us"},
    REG_FRAMES: {"name": "FRAMES", "rw": "RO", "min": None, "max": None, "desc": "CSI 累计帧数"},
    REG_CSI_ERR: {"name": "CSI_ERR", "rw": "RO", "min": None, "max": None, "desc": "CSI 累计错误"},
    REG_LED_PERCENT: {"name": "LED_PERCENT", "rw": "RW", "min": 0, "max": 100, "desc": "光源亮度，%"},
    REG_PREVIEW_ON: {"name": "PREVIEW_ON", "rw": "RW", "min": 0, "max": 1, "desc": "Bulk 预览开关，0/1"},
    REG_USB_SENT: {"name": "USB_SENT", "rw": "RO", "min": None, "max": None, "desc": "Bulk 已发帧数"},
    REG_USB_SKIP: {"name": "USB_SKIP", "rw": "RO", "min": None, "max": None, "desc": "Bulk 跳过帧数"},
    REG_TEMP_C_X100: {"name": "TEMP_C_X100", "rw": "RO", "min": None, "max": None, "desc": "液体温度，i32，0.01 ℃"},
}

# 一次 GET/SET 最多读写的寄存器个数。
REGS_BATCH_MAX = 8

# 变化事件监视的 RW 寄存器：屏上本地改动时设备立即发该寄存器的单块事件。
# 上位机自己 SET 的不回声。RO 寄存器设备不推送，要上位机自己 GET_REGS。
WATCH_REGS = (REG_EXPOSURE_US, REG_GAIN_X10, REG_LED_PERCENT, REG_PREVIEW_ON)

# 温度哨兵：未采样或越界。
TEMP_INVALID = -32768


def response_of(func: int) -> int:
    """请求功能码对应的应答功能码。"""
    return func | FUNC_RESPONSE_BIT


def is_response(func: int) -> bool:
    """带响应位的是应答。事件 0xFF 例外，它是设备到上位机的单向帧。"""
    return bool(func & FUNC_RESPONSE_BIT) and func != FUNC_EVENT


def func_name(func: int) -> str:
    """日志用名字：应答显示成 GET_REGS_RSP 之类。"""
    if func == FUNC_EVENT:
        return "EVENT"
    base = FUNC_NAME.get(func & ~FUNC_RESPONSE_BIT)
    if base is None:
        return f"0x{func:02X}"
    return f"{base}_RSP" if func & FUNC_RESPONSE_BIT else base


def crc16_modbus(data: bytes) -> int:
    """CRC-16/MODBUS：多项式 0x8005，初值 0xFFFF，输入输出反射，结果异或 0x0000。"""
    crc = 0xFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            if crc & 1:
                crc = (crc >> 1) ^ 0xA001
            else:
                crc >>= 1
    return crc & 0xFFFF


def encode(func: int, payload: bytes = b"") -> bytes:
    if len(payload) > MAX_PAYLOAD:
        raise ValueError("payload 超过 256 字节")
    head = struct.pack("<2sBBH", MAGIC, VERSION, func, len(payload))
    body = head + payload
    return body + struct.pack("<H", crc16_modbus(body))


@dataclass
class Frame:
    version: int
    func: int
    payload: bytes


class Parser:
    """从字节流里找出完整帧。CRC 错、超长或魔数不对时丢掉一个字节再同步。"""

    def __init__(self) -> None:
        self._buf = bytearray()

    def feed(self, data: bytes) -> list[Frame]:
        self._buf.extend(data)
        found: list[Frame] = []
        while True:
            frame = self._pop()
            if frame is None:
                break
            found.append(frame)
        if len(self._buf) > HEADER_LEN + MAX_PAYLOAD + 2:
            self._buf = self._buf[-(HEADER_LEN + MAX_PAYLOAD + 2) :]
        return found

    def _pop(self) -> Frame | None:
        buf = self._buf
        while True:
            while buf and buf[0] != 0xAA:
                del buf[0]
            if len(buf) < 2:
                return None
            if buf[1] != 0x55:
                del buf[0]
                continue
            if len(buf) < HEADER_LEN:
                return None
            length = buf[4] | (buf[5] << 8)
            if length > MAX_PAYLOAD:
                del buf[0]
                continue
            total = HEADER_LEN + length + 2
            if len(buf) < total:
                return None
            body = bytes(buf[: HEADER_LEN + length])
            got = buf[HEADER_LEN + length] | (buf[HEADER_LEN + length + 1] << 8)
            if got != crc16_modbus(body):
                del buf[0]
                continue
            frame = Frame(
                version=buf[2],
                func=buf[3],
                payload=bytes(buf[HEADER_LEN : HEADER_LEN + length]),
            )
            del buf[:total]
            return frame


def u16_err(payload: bytes) -> int | None:
    if len(payload) < 2:
        return None
    return struct.unpack_from("<H", payload, 0)[0]


def u32_to_i32(value: int) -> int:
    """线上 u32 还原成有符号 i32（温度等用）。"""
    value &= 0xFFFFFFFF
    return value - 0x100000000 if value >= 0x80000000 else value


def payload_get_regs(addr: int, count: int) -> bytes:
    """GET_REGS 请求 payload：addr u16 + count u8（1..8）。"""
    if not 1 <= count <= REGS_BATCH_MAX:
        raise ValueError(f"count 必须 1..{REGS_BATCH_MAX}")
    return struct.pack("<HB", addr & 0xFFFF, count)


def payload_set_regs(addr: int, values: list[int]) -> bytes:
    """SET_REGS 请求 payload：addr u16 + count u8 + values u32×count。整批原子。"""
    if not 1 <= len(values) <= REGS_BATCH_MAX:
        raise ValueError(f"一次写 1..{REGS_BATCH_MAX} 个寄存器")
    vals = [v & 0xFFFFFFFF for v in values]
    return struct.pack("<HB" + "I" * len(vals), addr & 0xFFFF, len(vals), *vals)


def encode_get_regs(addr: int, count: int) -> bytes:
    """GET_REGS 完整请求帧（独立脚本直接用）。经 BoardLink 收发时用
    transact(FUNC_GET_REGS, payload_get_regs(addr, count))。"""
    return encode(FUNC_GET_REGS, payload_get_regs(addr, count))


def encode_set_regs(addr: int, values: list[int]) -> bytes:
    """SET_REGS 完整请求帧（独立脚本直接用）。经 BoardLink 收发时用
    transact(FUNC_SET_REGS, payload_set_regs(addr, values))。"""
    return encode(FUNC_SET_REGS, payload_set_regs(addr, values))


def _decode_regs_block(data: bytes, offset: int) -> dict | None:
    """解析 addr u16 + count u8 + values u32×count；长度或个数不符返回 None。"""
    if len(data) < offset + 3:
        return None
    addr, count = struct.unpack_from("<HB", data, offset)
    if not 1 <= count <= REGS_BATCH_MAX or len(data) < offset + 3 + count * 4:
        return None
    values = list(struct.unpack_from(f"<{count}I", data, offset + 3))
    return {"addr": addr, "count": count, "values": values}


def decode_regs_resp(payload: bytes) -> dict | None:
    """GET_REGS 应答：err u16；成功时后跟寄存器块。SET_REGS 应答只有 err，
    values 为空（上位机按写入值刷新界面即可）。"""
    err = u16_err(payload)
    if err is None:
        return None
    out = {"err": err, "addr": None, "count": 0, "values": []}
    blk = _decode_regs_block(payload, 2)
    if blk is not None:
        out.update(blk)
    return out


def decode_regs_event(payload: bytes) -> dict | None:
    """变化事件（FUNC=0xFF）：自描述寄存器块，没有结果码。
    事件只有单寄存器块（count=1），这里仍按通用块解析。"""
    return _decode_regs_block(payload, 0)


def decode_device_info(payload: bytes) -> dict | None:
    """GET_DEVICE_INFO 应答：err u16 + 协议版本 u8 + 固件 major/minor/patch。
    连接确认也用它：err 为 RESULT_OK 且 proto 等于 VERSION 才是同代设备。"""
    if len(payload) < 6:
        return None
    return {
        "err": u16_err(payload),
        "proto": payload[2],
        "fw": (payload[3], payload[4], payload[5]),
    }
