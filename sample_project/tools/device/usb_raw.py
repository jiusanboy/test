"""Read packed RAW10 frames from the board vendor bulk endpoint (WinUSB)."""

from __future__ import annotations

import datetime as dt
import struct
import sys
import threading
import time

VID = 0x303A
PID = 0x40A7
PIDS = (0x40A7, 0x40A6, 0x40A5, 0x40A4, 0x40A3, 0x40A2, 0x40A1)
VENDOR_REQUEST_CAM = 1
HDR_LEN = 32
HDR_FMT = "<8sHHHHIIII"
FRAME_BYTES = 2592 * 10 // 8 * 1944  # 6298560

try:
    import usb.core
    import usb.util
except ImportError:
    usb = None

try:
    import libusb_package
    import usb.backend.libusb1
except ImportError:
    libusb_package = None


def _backend():
    if usb is None:
        return None
    if libusb_package is not None:
        return usb.backend.libusb1.get_backend(find_library=libusb_package.find_library)
    return None


# 图像接口的 WinUSB 设备接口 GUID，和固件 MS OS 描述符一致。
_WINUSB_GUID = "{975F44D9-0D08-43FD-8B3E-127CA8AFFF9D}"
_PIPE_RAW_IO = 7
_PIPE_MAX_TRANSFER = 8
_PIPE_TIMEOUT = 3
_PIPE_AUTO_CLEAR = 2


class _WinReader:
    """Windows 上直接走 WinUSB，并打开 RAW_IO。libusb 同步读大约停在 22 MB/s。"""

    def __init__(self) -> None:
        self.dev = None
        self.iface = None
        self.pipe = 0
        self.mps = 512
        self._buf = None
        self._pending = bytearray()

    def open(self) -> bool:
        if sys.platform != "win32":
            return False
        import ctypes
        from ctypes import wintypes

        class GUID(ctypes.Structure):
            _fields_ = [
                ("Data1", wintypes.DWORD),
                ("Data2", wintypes.WORD),
                ("Data3", wintypes.WORD),
                ("Data4", ctypes.c_ubyte * 8),
            ]

        class SP_DEVICE_INTERFACE_DATA(ctypes.Structure):
            _fields_ = [
                ("cbSize", wintypes.DWORD),
                ("InterfaceClassGuid", GUID),
                ("Flags", wintypes.DWORD),
                ("Reserved", ctypes.c_void_p),
            ]

        class SP_DEVICE_INTERFACE_DETAIL_DATA_W(ctypes.Structure):
            _fields_ = [
                ("cbSize", wintypes.DWORD),
                ("DevicePath", wintypes.WCHAR * 512),
            ]

        class WINUSB_PIPE_INFORMATION(ctypes.Structure):
            _fields_ = [
                ("PipeType", ctypes.c_int),
                ("PipeId", ctypes.c_ubyte),
                ("MaximumPacketSize", ctypes.c_ushort),
                ("Interval", ctypes.c_ubyte),
            ]

        self._ctypes = ctypes
        self._wintypes = wintypes
        self._PIPE_INFO = WINUSB_PIPE_INFORMATION
        setup = ctypes.WinDLL("setupapi", use_last_error=True)
        winusb = ctypes.WinDLL("winusb", use_last_error=True)
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        ole = ctypes.WinDLL("ole32", use_last_error=True)
        winusb.WinUsb_Initialize.restype = wintypes.BOOL
        winusb.WinUsb_Free.argtypes = [wintypes.HANDLE]
        winusb.WinUsb_QueryPipe.argtypes = [
            wintypes.HANDLE, ctypes.c_ubyte, ctypes.c_ubyte, ctypes.c_void_p,
        ]
        winusb.WinUsb_SetPipePolicy.argtypes = [
            wintypes.HANDLE, ctypes.c_ubyte, wintypes.ULONG, wintypes.ULONG, ctypes.c_void_p,
        ]
        winusb.WinUsb_ReadPipe.argtypes = [
            wintypes.HANDLE, ctypes.c_ubyte, ctypes.c_void_p, wintypes.ULONG,
            ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p,
        ]
        winusb.WinUsb_ReadPipe.restype = wintypes.BOOL
        winusb.WinUsb_GetPipePolicy.argtypes = [
            wintypes.HANDLE, ctypes.c_ubyte, wintypes.ULONG,
            ctypes.POINTER(wintypes.ULONG), ctypes.c_void_p,
        ]
        winusb.WinUsb_GetPipePolicy.restype = wintypes.BOOL
        winusb.WinUsb_AbortPipe.argtypes = [wintypes.HANDLE, ctypes.c_ubyte]
        winusb.WinUsb_GetOverlappedResult.argtypes = [
            wintypes.HANDLE, ctypes.c_void_p, ctypes.POINTER(wintypes.DWORD), wintypes.BOOL,
        ]
        winusb.WinUsb_GetOverlappedResult.restype = wintypes.BOOL
        kernel.CreateEventW.argtypes = [
            ctypes.c_void_p, wintypes.BOOL, wintypes.BOOL, wintypes.LPCWSTR,
        ]
        kernel.CreateEventW.restype = wintypes.HANDLE
        kernel.ResetEvent.argtypes = [wintypes.HANDLE]
        kernel.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
        kernel.WaitForSingleObject.restype = wintypes.DWORD
        kernel.CloseHandle.argtypes = [wintypes.HANDLE]
        winusb.WinUsb_ControlTransfer.argtypes = [
            wintypes.HANDLE, ctypes.c_void_p, ctypes.c_void_p, wintypes.ULONG,
            ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p,
        ]
        winusb.WinUsb_ControlTransfer.restype = wintypes.BOOL
        setup.SetupDiEnumDeviceInterfaces.argtypes = [
            wintypes.HANDLE, ctypes.c_void_p, ctypes.POINTER(GUID),
            wintypes.DWORD, ctypes.c_void_p,
        ]
        setup.SetupDiGetDeviceInterfaceDetailW.argtypes = [
            wintypes.HANDLE, ctypes.c_void_p, ctypes.c_void_p, wintypes.DWORD,
            ctypes.c_void_p, ctypes.c_void_p,
        ]
        setup.SetupDiDestroyDeviceInfoList.argtypes = [wintypes.HANDLE]
        guid = GUID()
        ole.CLSIDFromString.argtypes = [wintypes.LPCWSTR, ctypes.POINTER(GUID)]
        if ole.CLSIDFromString(_WINUSB_GUID, ctypes.byref(guid)) != 0:
            return False
        setup.SetupDiGetClassDevsW.restype = wintypes.HANDLE
        setup.SetupDiGetClassDevsW.argtypes = [
            ctypes.POINTER(GUID), wintypes.LPCWSTR, wintypes.HWND, wintypes.DWORD,
        ]
        digcf = 0x12  # PRESENT | DEVICEINTERFACE
        hdev = setup.SetupDiGetClassDevsW(ctypes.byref(guid), None, None, digcf)
        invalid = wintypes.HANDLE(-1).value
        if not hdev or hdev == invalid:
            return False
        kernel.CreateFileW.restype = wintypes.HANDLE
        kernel.CreateFileW.argtypes = [
            wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
            wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE,
        ]
        winusb.WinUsb_Initialize.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.HANDLE)]
        path = None
        try:
            ifdata = SP_DEVICE_INTERFACE_DATA()
            ifdata.cbSize = ctypes.sizeof(ifdata)
            index = 0
            while setup.SetupDiEnumDeviceInterfaces(
                hdev, None, ctypes.byref(guid), index, ctypes.byref(ifdata)
            ):
                index += 1
                detail = SP_DEVICE_INTERFACE_DETAIL_DATA_W()
                detail.cbSize = 8 if ctypes.sizeof(ctypes.c_void_p) == 8 else 6
                ok = setup.SetupDiGetDeviceInterfaceDetailW(
                    hdev, ctypes.byref(ifdata), ctypes.byref(detail),
                    ctypes.sizeof(detail), None, None,
                )
                if not ok:
                    continue
                low = detail.DevicePath.lower()
                if "vid_303a" in low and "pid_40a" in low:
                    path = detail.DevicePath
                    break
        finally:
            setup.SetupDiDestroyDeviceInfoList(hdev)
        if not path:
            print("[HOST] WinUSB 接口未找到，改走 libusb", flush=True)
            return False
        # WinUsb_Initialize 要求句柄带 FILE_FLAG_OVERLAPPED，否则返回错误 6。
        handle = kernel.CreateFileW(
            path, 0xC0000000, 0x03, None, 3, 0x40000080, None,
        )
        if not handle or handle == invalid:
            err = ctypes.get_last_error()
            print(f"[HOST] WinUSB 打开失败 {err}，改走 libusb", flush=True)
            return False
        iface = wintypes.HANDLE()
        if not winusb.WinUsb_Initialize(handle, ctypes.byref(iface)):
            err = ctypes.get_last_error()
            kernel.CloseHandle(handle)
            print(f"[HOST] WinUsb_Initialize 失败 {err}，改走 libusb", flush=True)
            return False
        pipe_id = 0
        mps = 512
        info = WINUSB_PIPE_INFORMATION()
        for i in range(8):
            if not winusb.WinUsb_QueryPipe(iface, 0, i, ctypes.byref(info)):
                break
            if info.PipeType == 2 and (info.PipeId & 0x80):
                pipe_id = info.PipeId
                mps = info.MaximumPacketSize or 512
                break
        if pipe_id == 0:
            winusb.WinUsb_Free(iface)
            kernel.CloseHandle(handle)
            print("[HOST] WinUSB 没有 Bulk IN，改走 libusb", flush=True)
            return False

        def _policy(kind: int, value: int, wide: bool) -> tuple[bool, int]:
            blob = wintypes.DWORD(value) if wide else ctypes.c_ubyte(value)
            ok = bool(winusb.WinUsb_SetPipePolicy(
                iface, pipe_id, kind, ctypes.sizeof(blob), ctypes.byref(blob),
            ))
            return ok, (0 if ok else ctypes.get_last_error())

        # 先抬高单次传输上限，再开 RAW_IO。反过来时 4MB 策略会被拒绝，读图就被卡在 1MB。
        frame_ask = (FRAME_BYTES + mps - 1) // mps * mps
        candidates: list[int] = []
        for size in (frame_ask, 4 * 1024 * 1024, 2 * 1024 * 1024, 1024 * 1024):
            size -= size % mps
            if size >= mps and size not in candidates:
                candidates.append(size)
        max_used = 0
        max_err = 0
        for size in candidates:
            ok, err = _policy(_PIPE_MAX_TRANSFER, size, True)
            if ok:
                max_used = size
                break
            max_err = err
        raw_ok, _raw_err = _policy(_PIPE_RAW_IO, 1, False)
        if max_used == 0:
            for size in candidates:
                ok, err = _policy(_PIPE_MAX_TRANSFER, size, True)
                if ok:
                    max_used = size
                    break
                max_err = err
        _policy(_PIPE_TIMEOUT, 0, True)
        _policy(_PIPE_AUTO_CLEAR, 1, False)
        queried = 0
        glen = wintypes.ULONG(ctypes.sizeof(wintypes.DWORD))
        gval = wintypes.DWORD()
        if winusb.WinUsb_GetPipePolicy(
            iface, pipe_id, _PIPE_MAX_TRANSFER, ctypes.byref(glen), ctypes.byref(gval),
        ):
            queried = int(gval.value)
        cap = max(queried, max_used, 1024 * 1024)
        cap = min(cap, frame_ask)
        cap -= cap % mps

        class OVERLAPPED(ctypes.Structure):
            _fields_ = [
                ("Internal", ctypes.c_size_t),
                ("InternalHigh", ctypes.c_size_t),
                ("Offset", wintypes.DWORD),
                ("OffsetHigh", wintypes.DWORD),
                ("hEvent", wintypes.HANDLE),
            ]

        event = kernel.CreateEventW(None, True, False, None)
        ctrl_event = kernel.CreateEventW(None, True, False, None)
        if not event or event == invalid or not ctrl_event or ctrl_event == invalid:
            winusb.WinUsb_Free(iface)
            kernel.CloseHandle(handle)
            if event and event != invalid:
                kernel.CloseHandle(event)
            if ctrl_event and ctrl_event != invalid:
                kernel.CloseHandle(ctrl_event)
            print("[HOST] WinUSB 事件创建失败，改走 libusb", flush=True)
            return False
        ov = OVERLAPPED()
        ov.hEvent = event
        self.dev = handle
        self.iface = iface
        self.pipe = pipe_id
        self.mps = mps
        self.max_xfer = cap
        self._buf = (ctypes.c_ubyte * cap)()
        self._ov = ov
        self._event = event
        self._ctrl_event = ctrl_event
        self._winusb = winusb
        self._kernel = kernel
        note = "" if max_used else f" 设置失败{max_err}"
        print(
            f"[HOST] WinUSB RAW_IO={'on' if raw_ok else 'off'} "
            f"max={cap // 1024}KB{note} pipe=0x{pipe_id:02X} mps={mps}",
            flush=True,
        )
        return True

    def close(self) -> None:
        self._pending = bytearray()
        if self.iface and self.pipe:
            try:
                self._winusb.WinUsb_AbortPipe(self.iface, self.pipe)
            except Exception:
                pass
        if self.iface:
            try:
                self._winusb.WinUsb_Free(self.iface)
            except Exception:
                pass
            self.iface = None
        if self.dev:
            try:
                self._kernel.CloseHandle(self.dev)
            except Exception:
                pass
            self.dev = None
        for name in ("_event", "_ctrl_event"):
            event = getattr(self, name, None)
            if not event:
                continue
            try:
                self._kernel.CloseHandle(event)
            except Exception:
                pass
            setattr(self, name, None)

    def stream_on(self) -> None:
        import ctypes
        from ctypes import wintypes

        class SETUP(ctypes.Structure):
            _pack_ = 1
            _fields_ = [
                ("RequestType", ctypes.c_ubyte),
                ("Request", ctypes.c_ubyte),
                ("Value", ctypes.c_ushort),
                ("Index", ctypes.c_ushort),
                ("Length", ctypes.c_ushort),
            ]

        class OVERLAPPED(ctypes.Structure):
            _fields_ = [
                ("Internal", ctypes.c_size_t),
                ("InternalHigh", ctypes.c_size_t),
                ("Offset", wintypes.DWORD),
                ("OffsetHigh", wintypes.DWORD),
                ("hEvent", wintypes.HANDLE),
            ]

        # SetupPacket 按值传递。句柄带 OVERLAPPED 时，这里也不能传空。
        pkt = SETUP(0x40, VENDOR_REQUEST_CAM, 1, 0, 0)
        self._winusb.WinUsb_ControlTransfer.argtypes = [
            wintypes.HANDLE, SETUP, ctypes.c_void_p, wintypes.ULONG,
            ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p,
        ]
        got = wintypes.DWORD()
        ov = OVERLAPPED()
        ov.hEvent = self._ctrl_event
        self._kernel.ResetEvent(self._ctrl_event)
        ok = self._winusb.WinUsb_ControlTransfer(
            self.iface, pkt, None, 0, ctypes.byref(got), ctypes.byref(ov),
        )
        if ok:
            return
        err = ctypes.get_last_error()
        if err != 997:
            print(f"[HOST] stream-on control failed: {err}", flush=True)
            return
        if self._kernel.WaitForSingleObject(self._ctrl_event, 1000) != 0:
            print("[HOST] stream-on control failed: timeout", flush=True)
            return
        if not self._winusb.WinUsb_GetOverlappedResult(
            self.iface, ctypes.byref(ov), ctypes.byref(got), True,
        ):
            print(f"[HOST] stream-on control failed: {ctypes.get_last_error()}", flush=True)

    def read_into(self, dst: bytearray, offset: int, nbytes: int) -> int | None:
        import ctypes

        if nbytes <= 0:
            return 0
        if self._pending:
            n = min(len(self._pending), nbytes)
            dst[offset : offset + n] = self._pending[:n]
            del self._pending[:n]
            return n
        while True:
            ask = (nbytes + self.mps - 1) // self.mps * self.mps
            if ask > self.max_xfer:
                ask = self.max_xfer
            self._kernel.ResetEvent(self._event)
            self._ov.Internal = 0
            self._ov.InternalHigh = 0
            self._ov.Offset = 0
            self._ov.OffsetHigh = 0
            got = self._wintypes.DWORD()
            ok = self._winusb.WinUsb_ReadPipe(
                self.iface, self.pipe, ctypes.cast(self._buf, ctypes.c_void_p),
                ask, ctypes.byref(got), ctypes.byref(self._ov),
            )
            if not ok:
                err = ctypes.get_last_error()
                if err in (87, 1784) and ask > 1024 * 1024:
                    self.max_xfer = 1024 * 1024
                    print(f"[HOST] WinUSB 单次 {ask} 被拒 {err}，改为 1024KB", flush=True)
                    continue
                if err != 997:
                    if err in (121, 995):
                        return 0
                    print(f"[HOST] WinUSB read err {err}", flush=True)
                    return None
                if self._kernel.WaitForSingleObject(self._event, 3000) != 0:
                    self._winusb.WinUsb_AbortPipe(self.iface, self.pipe)
                    self._winusb.WinUsb_GetOverlappedResult(
                        self.iface, ctypes.byref(self._ov), ctypes.byref(got), True,
                    )
                    return 0
                if not self._winusb.WinUsb_GetOverlappedResult(
                    self.iface, ctypes.byref(self._ov), ctypes.byref(got), True,
                ):
                    err = ctypes.get_last_error()
                    if err in (121, 995):
                        return 0
                    print(f"[HOST] WinUSB read err {err}", flush=True)
                    return None
            n = int(got.value)
            if n <= 0:
                return 0
            take = n if n <= nbytes else nbytes
            view = (ctypes.c_ubyte * take).from_buffer(dst, offset)
            ctypes.memmove(view, self._buf, take)
            if n > take:
                self._pending += ctypes.string_at(
                    ctypes.addressof(self._buf) + take, n - take,
                )
            return take


class RawBulk:
    def __init__(self) -> None:
        self.dev = None
        self.ep = None
        self._win: _WinReader | None = None
        self._stop = False
        self._thread: threading.Thread | None = None
        self._lock = threading.Lock()
        self.latest: bytes | None = None
        self.w = 2592
        self.h = 1944
        self.seq = 0
        self.usb_seq = 0
        self.skip = 0
        self.cap_ms = 0
        self.stride = 3240
        self._prev_frame = 0
        self.fps = 0.0
        self.ok = False
        self.err = ""
        self.rx_frames = 0
        self.rx_fail = 0
        self._read_fails = 0

    def _arm(self) -> None:
        self._stop = False
        self.ok = True
        self.err = ""
        self.skip = 0
        self._prev_frame = 0
        self.seq = 0
        self.usb_seq = 0
        self.rx_frames = 0
        self.rx_fail = 0
        self._read_fails = 0
        self._thread = threading.Thread(target=self._reader, daemon=True)
        self._thread.start()

    def open(self) -> bool:
        self.close()
        win = _WinReader()
        if win.open():
            self._win = win
            self.ep = object()
            self._arm()
            win.stream_on()
            print("[HOST] RAW bulk opened WinUSB 303A:40A7", flush=True)
            return True
        if usb is None:
            self.err = "未安装 pyusb"
            print("[HOST] RAW bulk: pip install pyusb libusb-package", flush=True)
            return False
        backend = _backend()
        try:
            self.dev = None
            for pid in PIDS:
                self.dev = usb.core.find(idVendor=VID, idProduct=pid, backend=backend)
                if self.dev is not None:
                    break
        except Exception as exc:
            self.err = str(exc)
            print(f"[HOST] RAW bulk find fail: {exc}", flush=True)
            return False
        if self.dev is None:
            self.err = "未找到板子 USB（请烧录新固件后拔插 USBIN，PID 应为 40A7）"
            print("[HOST] RAW bulk device not found", flush=True)
            return False
        try:
            try:
                self.dev.set_configuration()
            except usb.core.USBError:
                pass
            cfg = self.dev.get_active_configuration()
            intf = usb.util.find_descriptor(cfg, bInterfaceClass=0xFF)
            if intf is None:
                try:
                    intf = cfg[(2, 0)]
                except Exception:
                    intf = cfg[(0, 0)]
            try:
                if self.dev.is_kernel_driver_active(intf.bInterfaceNumber):
                    self.dev.detach_kernel_driver(intf.bInterfaceNumber)
            except Exception:
                pass
            try:
                usb.util.claim_interface(self.dev, intf.bInterfaceNumber)
            except Exception as exc:
                self.err = (
                    f"无法占用 RAW Bulk（{exc}）。"
                    "设备管理器卸载「USB 打印支持」和旧的 OV5645 RAW10，拔插 USBIN 后再开上位机"
                )
                print(f"[HOST] RAW bulk claim fail: {self.err}", flush=True)
                return False
            self.ep = usb.util.find_descriptor(
                intf,
                custom_match=lambda e: usb.util.endpoint_direction(e.bEndpointAddress)
                == usb.util.ENDPOINT_IN,
            )
            if self.ep is None:
                self.err = "没有 Bulk IN"
                return False
        except Exception as exc:
            self.err = str(exc)
            print(f"[HOST] RAW bulk claim fail: {exc}", flush=True)
            return False
        self._arm()
        try:
            self.dev.ctrl_transfer(0x40, VENDOR_REQUEST_CAM, 1, 0, None, timeout=1000)
        except Exception as exc:
            print(f"[HOST] stream-on control failed: {exc}", flush=True)
        print(f"[HOST] RAW bulk opened 303A:{self.dev.idProduct:04X}", flush=True)
        return True

    def close(self) -> None:
        self._stop = True
        self.ok = False
        win = self._win
        if win is not None and win.iface and win.pipe:
            try:
                win._winusb.WinUsb_AbortPipe(win.iface, win.pipe)
            except Exception:
                pass
        if self._thread is not None:
            self._thread.join(timeout=0.5)
            self._thread = None
        if self.dev is not None:
            try:
                usb.util.dispose_resources(self.dev)
            except Exception:
                pass
        self.dev = None
        self.ep = None
        if self._win is not None:
            self._win.close()
            self._win = None

    def _read_exact(self, n: int) -> bytes | None:
        if self._win is not None:
            return self._read_exact_win(n)
        out = bytearray()
        # 1 MB URB：6.3 MB 一帧大约 6 次读完。64 KB 一次在 Windows 上会把整帧拖到约 1 秒。
        chunk_max = 1024 * 1024
        while len(out) < n and not self._stop:
            asked = min(chunk_max, n - len(out))
            try:
                chunk = self.ep.read(asked, timeout=3000)
            except usb.core.USBTimeoutError:
                if len(out) == 0:
                    return None
                # Keep waiting mid-frame; board xfer can be ~1 s.
                continue
            except Exception as exc:
                print(f"[HOST] RAW bulk read err after {len(out)}/{n}: {exc}", flush=True)
                return None
            if not chunk:
                continue
            if asked >= 64 * 1024 and not out and self.rx_frames == 0:
                print(f"[HOST] bulk 首包读到 {len(chunk)} / 请求 {asked} 字节", flush=True)
            out.extend(chunk)
        return bytes(out) if len(out) == n else None

    def _read_exact_win(self, n: int) -> bytearray | None:
        assert self._win is not None
        out = bytearray(n)
        filled = 0
        while filled < n and not self._stop:
            try:
                got = self._win.read_into(out, filled, n - filled)
            except Exception as exc:
                print(f"[HOST] RAW bulk read err after {filled}/{n}: {exc}", flush=True)
                return None
            if got is None:
                self._read_fails += 1
                return None
            if got <= 0:
                if filled == 0:
                    return None
                continue
            self._read_fails = 0
            if filled == 0 and n >= 64 * 1024 and self.rx_frames == 0:
                print(f"[HOST] bulk 首包读到 {got} / 请求 {n} 字节", flush=True)
            filled += got
        return out if filled == n else None

    def _resync(self) -> bool:
        """Scan Bulk stream for next RAW10 magic (up to one frame of junk)."""
        window = bytearray()
        scanned = 0
        chunk_len = self._win.mps if self._win is not None else 512
        chunk_buf = bytearray(chunk_len)
        while not self._stop and scanned < FRAME_BYTES + HDR_LEN:
            if self._win is not None:
                try:
                    got = self._win.read_into(chunk_buf, 0, chunk_len)
                except Exception:
                    return False
                if got is None or got <= 0:
                    return False
                chunk = chunk_buf[:got]
            else:
                try:
                    chunk = self.ep.read(512, timeout=500)
                except usb.core.USBTimeoutError:
                    return False
                except Exception:
                    return False
                if not chunk:
                    continue
            window.extend(chunk)
            scanned += len(chunk)
            idx = bytes(window).find(b"RAW10")
            if idx >= 0:
                rest = window[idx:]
                if len(rest) >= HDR_LEN:
                    return self._handle_header(bytes(rest[:HDR_LEN]), rest[HDR_LEN:])
                need = HDR_LEN - len(rest)
                more = self._read_exact(need)
                if not more:
                    return False
                return self._handle_header(bytes(rest) + more, bytearray())
            if len(window) > 8192:
                window = window[-16:]
        return False

    def _handle_header(self, hdr: bytes, already: bytearray | bytes) -> bool:
        if not hdr.startswith(b"RAW10"):
            return False
        _magic, w, h, stride, _flags, nbytes, seq, t_ms, usb_seq = struct.unpack(HDR_FMT, hdr)
        if (
            int(w) != 2592
            or int(h) != 1944
            or int(stride) != 3240
            or int(nbytes) != FRAME_BYTES
        ):
            print(
                f"[HOST] RAW 头异常 w={w} h={h} stride={stride} bytes={nbytes}",
                flush=True,
            )
            self.rx_fail += 1
            return False
        have = bytes(already)
        if len(have) > int(nbytes):
            have = have[: int(nbytes)]
        if len(have) < int(nbytes):
            rest = self._read_exact(int(nbytes) - len(have))
            if not rest:
                self.rx_fail += 1
                print(f"[HOST] RAW payload short seq={seq}", flush=True)
                return False
            payload = rest if not have else have + rest
        else:
            payload = have
        seq_i = int(seq)
        with self._lock:
            if self._prev_frame and seq_i > self._prev_frame:
                self.skip += seq_i - self._prev_frame - 1
            self._prev_frame = seq_i
            self.latest = payload
            self.w = int(w)
            self.h = int(h)
            self.stride = int(stride)
            self.seq = seq_i
            self.cap_ms = int(t_ms)
            self.usb_seq = int(usb_seq)
            self.rx_frames += 1
        if self.rx_frames <= 3 or self.rx_frames % 10 == 0:
            print(
                f"[HOST] RAW frame ok #{self.rx_frames} CSI#{seq_i} USB#{int(usb_seq)} "
                f"{len(payload)}B",
                flush=True,
            )
        return True

    def _reader(self) -> None:
        n_fps = 0
        t_fps = time.time()
        last_ms = 0.0
        try:
            while not self._stop and (self.ep is not None or self._win is not None):
                t_read = time.perf_counter()
                hdr = self._read_exact(HDR_LEN)
                if not hdr:
                    if self._read_fails >= 10:
                        self.err = "Bulk 连续读失败,断开重连"
                        print(f"[HOST] RAW reader: {self.err}", flush=True)
                        self.ok = False
                        return
                    continue
                if not hdr.startswith(b"RAW10"):
                    print("[HOST] RAW bulk bad magic, resync", flush=True)
                    self.rx_fail += 1
                    if not self._resync():
                        continue
                elif not self._handle_header(hdr, b""):
                    continue
                last_ms = (time.perf_counter() - t_read) * 1000.0
                n_fps += 1
                now = time.time()
                if now - t_fps >= 1.0:
                    self.fps = n_fps / (now - t_fps)
                    ts = dt.datetime.now().strftime("%H:%M:%S.%f")[:-3]
                    print(
                        f"[HOST] {ts} RAW10收图 {self.fps:.2f} fps  本帧 {last_ms:.0f} ms  "
                        f"rx={self.rx_frames} CSI#{self.seq} USB#{self.usb_seq} 跳帧={self.skip}",
                        flush=True,
                    )
                    t_fps = now
                    n_fps = 0
        except Exception as exc:
            print(f"[HOST] RAW reader died: {exc}", flush=True)
            self.err = str(exc)
            self.ok = False

    def take(self) -> tuple[int, int, bytes] | None:
        with self._lock:
            if not self.latest:
                return None
            return self.w, self.h, self.latest
