"""CDC 链路层：串口/WinUSB 收发协议帧，事件里的寄存器块并进 last_regs。"""

from __future__ import annotations

import threading
import time

from device.usb_cdc import describe_ports, list_cdc_ports
from protocol.cdc_proto import (
    FUNC_EVENT,
    FUNC_GET_DEVICE_INFO,
    RESULT_OK,
    VERSION,
    Frame,
    Parser,
    decode_device_info,
    decode_regs_event,
    encode,
    func_name,
    is_response,
    response_of,
)

try:
    import serial
except ImportError:
    serial = None


class BoardLink:
    def __init__(self) -> None:
        self.ser = None
        self._usb = None
        self.lock = threading.Lock()
        self.port = ""
        self.connected = False
        self.last_stat = ""
        # 事件上报的寄存器最新值：地址 -> u32 原始值（温度显示前要先 u32_to_i32）。
        self.last_regs: dict[int, int] = {}
        self._rx = bytearray()
        self._cam_evt = threading.Event()
        self._cam_line: Frame | None = None
        self._parser = Parser()
        # 一问一答：同一时刻只有一个在途请求，应答靠 func|0x80 对上号
        self._wait_func = 0
        self._bin_need = 0
        self._bin_buf = bytearray()
        self._bin_evt = threading.Event()
        self._snap_info: dict[str, str] | None = None
        self._snap_err: str | None = None
        self._stop = False
        self._thread: threading.Thread | None = None

    def close(self) -> None:
        self._stop = True
        with self.lock:
            if self.ser is not None:
                try:
                    self.ser.close()
                except Exception:
                    pass
            self.ser = None
            self._usb = None
            self.connected = False
            self.port = ""
        if self._thread is not None:
            self._thread.join(timeout=0.5)
            self._thread = None

    def _on_frame(self, frame: Frame) -> None:
        name = func_name(frame.func)
        if frame.func == FUNC_EVENT:
            # 变化事件：被监视 RW 寄存器屏上本地改动，单寄存器块，按地址并进缓存。
            blk = decode_regs_event(frame.payload)
            if blk is not None:
                for i, value in enumerate(blk["values"]):
                    self.last_regs[blk["addr"] + i] = value
            self.last_stat = f"EVENT {blk}"
            print(f"[HOST] RX EVENT {blk}", flush=True)
            return
        if is_response(frame.func) and frame.func == response_of(self._wait_func):
            print(f"[HOST] RX RSP {name} {frame.payload.hex()}", flush=True)
            self._cam_line = frame
            self._cam_evt.set()
            return
        print(f"[HOST] RX {name}", flush=True)

    def _take_binary(self, buf: bytearray) -> bytearray:
        if self._bin_need <= 0:
            return buf
        take = min(len(buf), self._bin_need)
        self._bin_buf.extend(buf[:take])
        self._bin_need -= take
        if self._bin_need == 0:
            print(f"[HOST] SNAP payload {len(self._bin_buf)}B", flush=True)
            self._bin_evt.set()
        return buf[take:]

    def _reader(self) -> None:
        while not self._stop and self.connected and self.ser is not None:
            try:
                chunk = self.ser.read(262144)
            except Exception as exc:
                print(f"[HOST] RX fail {self.port}: {exc}", flush=True)
                self.connected = False
                break
            if not chunk:
                continue
            for frame in self._parser.feed(chunk):
                self._on_frame(frame)

    def open(self, port: str, keep_if_no_info: bool = False) -> bool:
        if serial is None:
            return False
        self.close()
        self._stop = False
        self.last_stat = ""
        try:
            ser = serial.Serial(
                port=port,
                baudrate=115200,
                timeout=0.2,
                write_timeout=2.0,
                dsrdtr=False,
                rtscts=False,
            )
            try:
                ser.set_buffer_size(rx_size=8 * 1024 * 1024, tx_size=64 * 1024)
            except Exception:
                pass
            # TinyUSB CDC uses DTR as "host connected". Keep RTS off to avoid UART reset.
            ser.dtr = True
            ser.rts = False
            time.sleep(0.6)
            ser.reset_input_buffer()
            self.ser = ser
            self.port = port
            self.connected = True
            self._parser = Parser()
            self._thread = threading.Thread(target=self._reader, daemon=True)
            self._thread.start()
            # 连上后第一条发 GET_DEVICE_INFO：确认对面是这台设备、能正常通信
            # （结果码 OK 且协议版本一致），顺便拿协议/固件版本号
            print(f"[HOST] opened {port} DTR=1, probe GET_DEVICE_INFO", flush=True)
            info = None
            for _ in range(5):
                st = self.transact(FUNC_GET_DEVICE_INFO, timeout=0.6)
                if st is not None:
                    info = decode_device_info(st.payload)
                    if info is not None and info["err"] == RESULT_OK and info["proto"] == VERSION:
                        break
                    info = None
                if self.last_stat:
                    break
                time.sleep(0.25)
            if info is not None:
                fw = info["fw"]
                print(f"[HOST] {port} 固件 {fw[0]}.{fw[1]}.{fw[2]} 协议 {info['proto']}", flush=True)
                return True
            if self.last_stat:
                print(f"[HOST] {port} no INFO but got EVENT, keep it", flush=True)
                return True
            if keep_if_no_info:
                print(f"[HOST] {port} no INFO yet, keep VID_303A CDC anyway", flush=True)
                return True
            print(f"[HOST] {port} no INFO/EVENT, close", flush=True)
            self.close()
        except Exception as exc:
            print(f"[HOST] open {port} fail: {type(exc).__name__}: {exc}", flush=True)
            self.close()
            return False
        return False

    def auto_open(self, preferred: str | None) -> str:
        if serial is not None:
            deadline = time.time() + 5.0
            while time.time() < deadline:
                ports = describe_ports()
                print("[HOST] COM list:", flush=True)
                for score, dev, desc, hwid in ports:
                    print(f"[HOST]   {dev} score={score} {desc} {hwid}", flush=True)
                names = list_cdc_ports(preferred, min_score=80)
                print(f"[HOST] try ports={names} preferred={preferred}", flush=True)
                for score, dev, _, hwid in ports:
                    if preferred and dev == preferred:
                        pass
                    elif score < 80:
                        continue
                    keep = "40a7" in (hwid or "").lower()
                    print(f"[HOST] open {dev} keep={keep} ...", flush=True)
                    if self.open(dev, keep_if_no_info=keep):
                        print(f"[HOST] connected {dev}", flush=True)
                        return f"串口 {dev} 已连接"
                time.sleep(0.4)
        if self._open_winusb():
            return "WinUSB 已连接（Windows 可以没有 COM 口）"
        return "没找到板子。设备管理器里 VID_303A PID_40A7 的 COM 口才是板子"

    def _open_winusb(self) -> bool:
        try:
            from device.usb_raw import PID, VID, _backend
            import usb.core
        except Exception as exc:
            print(f"[HOST] WinUSB import fail: {exc}", flush=True)
            return False
        backend = _backend()
        try:
            dev = usb.core.find(idVendor=VID, idProduct=PID, backend=backend)
        except Exception as exc:
            print(f"[HOST] WinUSB find fail: {exc}", flush=True)
            return False
        if dev is None:
            print("[HOST] WinUSB 303A:40A7 not found", flush=True)
            return False
        self.close()
        self._stop = False
        self._usb = dev
        self.port = "WinUSB 303A:40A7"
        self.connected = True
        st = self.transact(FUNC_GET_DEVICE_INFO, timeout=0.8)
        info = decode_device_info(st.payload) if st is not None else None
        if (info is not None and info["err"] == RESULT_OK) or self.last_stat:
            print("[HOST] WinUSB control OK", flush=True)
            return True
        print("[HOST] WinUSB device found but GET_DEVICE_INFO no-ack, keep it for preview", flush=True)
        return True

    def transact(self, func: int, payload: bytes = b"", timeout: float = 1.5) -> Frame | None:
        if not self.connected or self.ser is None:
            print(f"[HOST] TX skip (no CDC): func=0x{func:02X}", flush=True)
            return None
        frame = encode(func, payload)
        name = func_name(func)
        with self.lock:
            try:
                self._wait_func = func
                self._cam_evt.clear()
                self._cam_line = None
                n = self.ser.write(frame)
                self.ser.flush()
                print(f"[HOST] TX {self.port} {n}B {name}", flush=True)
            except Exception as exc:
                print(f"[HOST] TX fail {self.port} {name}: {exc}", flush=True)
                self.connected = False
                return None
            if self._cam_evt.wait(timeout):
                return self._cam_line
            print(f"[HOST] TX no-ack {name} last={self.last_stat[:80]!r}", flush=True)
            return None

    def snap_raw10(self, timeout: float = 120.0, progress=None) -> tuple[dict[str, str], bytes] | None:
        del timeout, progress
        print("[HOST] SNAP 不在 CDC 协议里，图像走 Bulk", flush=True)
        return None
