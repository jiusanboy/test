#!/usr/bin/env python3
"""USB bulk RAW10 live preview. No serial, no camera controls."""

from __future__ import annotations

import argparse
import datetime as dt
import queue
import sys
import threading
import time
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, ttk

ROOT = Path(__file__).resolve().parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from device.usb_raw import RawBulk
from protocol.board_uart import BoardLink
from protocol.cdc_proto import (
    FUNC_GET_REGS,
    FUNC_SET_REGS,
    REG_EXPOSURE_US,
    REG_GAIN_X10,
    REG_LED_PERCENT,
    REG_PREVIEW_ON,
    REG_TEMP_C_X100,
    TEMP_INVALID,
    decode_regs_resp,
    payload_get_regs,
    payload_set_regs,
    u32_to_i32,
)

try:
    import cv2
    import numpy as np
except ImportError as exc:
    print(f"当前解释器: {sys.executable}")
    print(f"缺少依赖: {exc}")
    print("请用项目虚拟环境运行:")
    print(r"  tools\.venv\Scripts\python.exe tools\camera_view.py")
    sys.exit(1)

VIEW_MODES = ("RAW强度", "彩色", "增强图")
# Save format is chosen in the file dialog (unique suffixes), not the toolbar.


def enhance_frame(frame: np.ndarray) -> np.ndarray:
    lab = cv2.cvtColor(frame, cv2.COLOR_BGR2LAB)
    l_ch, a_ch, b_ch = cv2.split(lab)
    clahe = cv2.createCLAHE(clipLimit=2.4, tileGridSize=(8, 8))
    l_ch = clahe.apply(l_ch)
    merged = cv2.merge((l_ch, a_ch, b_ch))
    out = cv2.cvtColor(merged, cv2.COLOR_LAB2BGR)
    blur = cv2.GaussianBlur(out, (0, 0), 1.2)
    return cv2.addWeighted(out, 1.35, blur, -0.35, 0)


def unpack_raw10_u16(packed: bytes, w: int = 2592, h: int = 1944) -> np.ndarray:
    stride = w * 10 // 8
    need = stride * h
    if len(packed) < need:
        raise ValueError(f"RAW10 长度不足 {len(packed)} < {need}")
    raw = np.frombuffer(packed, dtype=np.uint8, count=need).reshape(h, stride)
    blk = raw.reshape(h, w // 4, 5)
    lsb = blk[:, :, 4].astype(np.uint16)
    out = np.empty((h, w), dtype=np.uint16)
    out[:, 0::4] = (blk[:, :, 0].astype(np.uint16) << 2) | (lsb & 3)
    out[:, 1::4] = (blk[:, :, 1].astype(np.uint16) << 2) | ((lsb >> 2) & 3)
    out[:, 2::4] = (blk[:, :, 2].astype(np.uint16) << 2) | ((lsb >> 4) & 3)
    out[:, 3::4] = (blk[:, :, 3].astype(np.uint16) << 2) | (lsb >> 6)
    return out


def raw10_to_u8(gray10: np.ndarray) -> np.ndarray:
    return np.clip((gray10.astype(np.uint32) * 255 + 511) // 1023, 0, 255).astype(np.uint8)


def raw10_to_bgr8(gray10: np.ndarray) -> np.ndarray:
    code = getattr(cv2, "COLOR_BAYER_BG2BGR", cv2.COLOR_BayerBG2BGR)
    return cv2.cvtColor(raw10_to_u8(gray10), code)


def raw10_to_intensity(gray10: np.ndarray) -> np.ndarray:
    return cv2.cvtColor(raw10_to_u8(gray10), cv2.COLOR_GRAY2BGR)


def raw10_to_u16_fullscale(gray10: np.ndarray) -> np.ndarray:
    """Map RAW10 0..1023 evenly onto uint16 0..65535."""
    return ((gray10.astype(np.uint32) * 65535 + 511) // 1023).astype(np.uint16)


def bggr_interpolate_g_u10(gray10: np.ndarray) -> np.ndarray:
    """BGGR: keep native G, average orthogonal G neighbors at R/B → full luma 0..1023.

    Pattern:
      B G
      G R
    Edge pixels only average in-bounds neighbors (always G on a Bayer grid).
    """
    g = gray10.astype(np.uint32)
    h, w = g.shape
    acc = np.zeros((h, w), dtype=np.uint32)
    cnt = np.zeros((h, w), dtype=np.uint32)
    acc[:, :-1] += g[:, 1:]
    cnt[:, :-1] += 1
    acc[:, 1:] += g[:, :-1]
    cnt[:, 1:] += 1
    acc[:-1, :] += g[1:, :]
    cnt[:-1, :] += 1
    acc[1:, :] += g[:-1, :]
    cnt[1:, :] += 1
    interp = (acc + cnt // 2) // np.maximum(cnt, 1)
    out = g.copy()
    out[0::2, 0::2] = interp[0::2, 0::2]  # B → G
    out[1::2, 1::2] = interp[1::2, 1::2]  # R → G
    return np.clip(out, 0, 1023).astype(np.uint16)


def pack_raw10_u16(gray10: np.ndarray) -> bytes:
    h, w = gray10.shape
    pix = gray10.reshape(h, w // 4, 4).astype(np.uint16)
    lsb = (
        (pix[:, :, 0] & 3)
        | ((pix[:, :, 1] & 3) << 2)
        | ((pix[:, :, 2] & 3) << 4)
        | ((pix[:, :, 3] & 3) << 6)
    )
    blk = np.empty((h, w // 4, 5), dtype=np.uint8)
    blk[:, :, 0] = (pix[:, :, 0] >> 2).astype(np.uint8)
    blk[:, :, 1] = (pix[:, :, 1] >> 2).astype(np.uint8)
    blk[:, :, 2] = (pix[:, :, 2] >> 2).astype(np.uint8)
    blk[:, :, 3] = (pix[:, :, 3] >> 2).astype(np.uint8)
    blk[:, :, 4] = lsb.astype(np.uint8)
    return blk.tobytes()


def raw10_self_test() -> None:
    src = np.array([[0, 1, 2, 3, 1020, 1021, 1022, 1023]], dtype=np.uint16)
    back = unpack_raw10_u16(pack_raw10_u16(src), 8, 1)
    if not np.array_equal(back, src):
        raise RuntimeError(f"RAW10 pack/unpack 自检失败 {back.tolist()}")
    print("[HOST] RAW10 pack/unpack 自检通过 0,1,2,3,1020..1023", flush=True)


# Hard cap — never drive Tk PhotoImage from winfo_* (Label grows → feedback loop).
PREVIEW_MAX_W = 960
PREVIEW_MAX_H = 720


def bgr_to_photo(frame: np.ndarray, max_w: int = PREVIEW_MAX_W, max_h: int = PREVIEW_MAX_H) -> tk.PhotoImage:
    h, w = frame.shape[:2]
    scale = min(max_w / max(w, 1), max_h / max(h, 1), 1.0)
    if scale < 0.999:
        frame = cv2.resize(
            frame,
            (max(1, int(w * scale)), max(1, int(h * scale))),
            interpolation=cv2.INTER_AREA,
        )
    rgb = cv2.cvtColor(frame, cv2.COLOR_BGR2RGB)
    hh, ww = rgb.shape[:2]
    header = f"P6 {ww} {hh} 255 ".encode("ascii")
    return tk.PhotoImage(data=header + rgb.tobytes())


class CameraApp:
    def __init__(self) -> None:
        self.raw = RawBulk()
        self.link = BoardLink()
        self._duty_job = None
        self._duty_send = 0
        self._packed: bytes | None = None
        self._packed_wh = (2592, 1944)
        self.running = True
        self.frame_q: queue.Queue[np.ndarray] = queue.Queue(maxsize=2)
        self.photo = None
        self.fps = 0.0
        self.src_w = 0
        self.src_h = 0
        self._snap_frame: np.ndarray | None = None

        self.root = tk.Tk()
        self.duty = tk.IntVar(value=20)
        self.exp_text = tk.StringVar(value="20 ms")
        self._exp_ack = ""
        self.gain = tk.IntVar(value=39)
        self.gain_text = tk.StringVar(value="3.9 x")
        self._gain_job = None
        self._gain_send = 0
        self.led = tk.IntVar(value=0)
        self.led_text = tk.StringVar(value="0%")
        self.temp_text = tk.StringVar(value="-- ℃")
        self._led_job = None
        self._led_send = 0
        self._led_silent = False
        self._led_hold = 0.0
        self._temp_busy = False
        self.root.title("浓度仪 CameraView")
        self.root.geometry("1180x720")
        self.root.configure(bg="#f4f6f8")
        self.root.protocol("WM_DELETE_WINDOW", self.on_close)

        self.view = tk.StringVar(value="RAW强度")
        self._view_mode = "RAW强度"
        self._checked = False
        self._check_msg = ""
        self.status = tk.StringVar(value="正在查找板子 USB...")

        self._build()
        self.root.after(400, self._poll_led)
        self.root.after(1000, self._poll_temp)
        threading.Thread(target=self._open_cdc, daemon=True).start()
        threading.Thread(target=self._capture_loop, daemon=True).start()
        self.root.after(40, self._pump_frames)

    def _build(self) -> None:
        top = tk.Frame(self.root, bg="#ffffff", height=52)
        top.pack(side=tk.TOP, fill=tk.X)
        top.pack_propagate(False)
        tk.Label(top, text="RAW10 实时预览", bg="#ffffff", fg="#222",
                 font=("Microsoft YaHei UI", 13, "bold")).pack(side=tk.LEFT, padx=16)
        tk.Label(top, text="右侧调曝光和增益，下方滑条调光源", bg="#ffffff", fg="#888",
                 font=("Microsoft YaHei UI", 10)).pack(side=tk.LEFT)
        ttk.Button(top, text="保存原图", command=self._save_raw).pack(side=tk.RIGHT, padx=(0, 16), pady=10)
        ttk.Button(top, text="截图", command=self._screenshot).pack(side=tk.RIGHT, padx=6, pady=10)
        view_box = ttk.Combobox(
            top, textvariable=self.view, values=list(VIEW_MODES), state="readonly", width=12
        )
        view_box.pack(side=tk.RIGHT, padx=6)
        tk.Label(top, text="预览模式", bg="#ffffff", fg="#444",
                 font=("Microsoft YaHei UI", 10)).pack(side=tk.RIGHT)
        view_box.bind("<<ComboboxSelected>>", self._on_view_mode)

        body = tk.Frame(self.root, bg="#f4f6f8")
        body.pack(fill=tk.BOTH, expand=True)

        side = tk.Frame(body, bg="#ffffff", width=108)
        side.pack(side=tk.RIGHT, fill=tk.Y)
        side.pack_propagate(False)
        exp_box = tk.Frame(side, bg="#ffffff")
        exp_box.pack(side=tk.TOP, fill=tk.BOTH, expand=True)
        tk.Label(exp_box, text="曝光", bg="#ffffff", fg="#222",
                 font=("Microsoft YaHei UI", 11, "bold")).pack(side=tk.TOP, pady=(12, 2))
        tk.Label(exp_box, textvariable=self.exp_text, bg="#ffffff", fg="#333",
                 font=("Microsoft YaHei UI", 10)).pack(side=tk.TOP)
        ttk.Scale(exp_box, from_=200, to=1, orient=tk.VERTICAL, variable=self.duty,
                  command=self._on_duty_slide).pack(side=tk.TOP, fill=tk.Y, expand=True, padx=36, pady=(6, 8))
        gain_box = tk.Frame(side, bg="#ffffff")
        gain_box.pack(side=tk.TOP, fill=tk.BOTH, expand=True)
        tk.Label(gain_box, text="增益", bg="#ffffff", fg="#222",
                 font=("Microsoft YaHei UI", 11, "bold")).pack(side=tk.TOP, pady=(4, 2))
        tk.Label(gain_box, textvariable=self.gain_text, bg="#ffffff", fg="#333",
                 font=("Microsoft YaHei UI", 10)).pack(side=tk.TOP)
        ttk.Scale(gain_box, from_=155, to=10, orient=tk.VERTICAL, variable=self.gain,
                  command=self._on_gain_slide).pack(side=tk.TOP, fill=tk.Y, expand=True, padx=36, pady=(6, 12))

        left = tk.Frame(body, bg="#2b2b2b")
        left.pack(side=tk.LEFT, fill=tk.BOTH, expand=True, padx=12, pady=12)
        self.video_host = tk.Frame(left, bg="#2b2b2b")
        self.video_host.pack(fill=tk.BOTH, expand=True)
        self.video_host.pack_propagate(False)
        self.video = tk.Label(self.video_host, bg="#2b2b2b")
        self.video.pack(fill=tk.BOTH, expand=True)
        led_row = tk.Frame(left, bg="#2b2b2b")
        led_row.pack(fill=tk.X, padx=12, pady=(0, 2))
        tk.Label(led_row, text="光源", bg="#2b2b2b", fg="#f2f2f2",
                 font=("Microsoft YaHei UI", 10)).pack(side=tk.LEFT)
        tk.Label(led_row, textvariable=self.led_text, bg="#2b2b2b", fg="#f2f2f2",
                 font=("Microsoft YaHei UI", 10), width=5).pack(side=tk.RIGHT)
        tk.Label(led_row, textvariable=self.temp_text, bg="#2b2b2b", fg="#f2f2f2",
                 font=("Microsoft YaHei UI", 10), width=8).pack(side=tk.RIGHT)
        ttk.Scale(led_row, from_=0, to=100, orient=tk.HORIZONTAL, variable=self.led,
                  command=self._on_led_slide).pack(side=tk.LEFT, fill=tk.X, expand=True, padx=10)
        tk.Label(left, textvariable=self.status, bg="#2b2b2b", fg="#9ad18a",
                 font=("Microsoft YaHei UI", 10), anchor="w", padx=12, pady=6).pack(fill=tk.X)

    def _open_cdc(self) -> None:
        msg = self.link.auto_open(None)
        print(f"[HOST] CDC {msg}", flush=True)
        if not self.link.connected:
            self.root.after(0, lambda: self.exp_text.set("未连接"))
            self.root.after(0, lambda: self.gain_text.set("未连接"))
            self.root.after(0, lambda: self.led_text.set("未连接"))
            self.root.after(0, lambda: self.temp_text.set("未连接"))
            return
        # 参数初始化：曝光/增益在同一分组连续两个一次读；亮度、预览各在自己的分组，分开读
        frame = self.link.transact(FUNC_GET_REGS, payload_get_regs(REG_EXPOSURE_US, 2), timeout=0.8)
        got = decode_regs_resp(frame.payload) if frame is not None else None
        if got and got["err"] == 0 and len(got["values"]) == 2:
            exp_us, gain_x10 = got["values"]
            self.link.last_regs.update({REG_EXPOSURE_US: exp_us, REG_GAIN_X10: gain_x10})
            self.root.after(0, lambda e=int(exp_us), g=int(gain_x10): self._apply_params(e, g))
        led = self.link.transact(FUNC_GET_REGS, payload_get_regs(REG_LED_PERCENT, 1), timeout=0.8)
        led_got = decode_regs_resp(led.payload) if led is not None else None
        if led_got and led_got["err"] == 0 and led_got["values"]:
            pct = int(led_got["values"][0])
            self.link.last_regs[REG_LED_PERCENT] = pct
            self.root.after(0, lambda p=pct: self._show_led(p))
        prev = self.link.transact(FUNC_GET_REGS, payload_get_regs(REG_PREVIEW_ON, 1), timeout=0.8)
        prev_got = decode_regs_resp(prev.payload) if prev is not None else None
        if prev_got and prev_got["err"] == 0 and prev_got["values"]:
            self.link.last_regs[REG_PREVIEW_ON] = int(prev_got["values"][0])

    def _format_ms(self, exp_us: str) -> str:
        if str(exp_us).isdigit() and int(exp_us) > 0:
            return f"{int(exp_us) / 1000.0:.1f} ms"
        return f"{int(self.duty.get())} ms"

    def _apply_params(self, exp_us: int, gain_x10: int) -> None:
        """连接时读回的曝光/增益：刷新滑条和文字（不打印 ack）。"""
        ms = 20
        if exp_us > 0:
            ms = max(1, min(200, int(round(exp_us / 1000.0))))
        self._show_from_board(ms, str(exp_us), str(gain_x10))

    def _show_from_board(self, ms: int, exp_us: str, gain_x10: str) -> None:
        self._show_exposure(ms, exp_us, apply_slider=True)
        try:
            x10 = int(gain_x10)
        except ValueError:
            x10 = 39
        self.gain.set(max(10, min(155, x10)))
        self.gain_text.set(f"{x10 / 10:.1f} x")

    def _show_exposure(self, ms: int, exp_us: str, apply_slider: bool = False, acked: bool = False) -> None:
        if apply_slider:
            self.duty.set(max(1, min(200, ms)))
        text = self._format_ms(exp_us)
        self.exp_text.set(text)
        if acked:
            self._exp_ack = f"已收到曝光调整 {text}"
            print(f"[HOST] {self._exp_ack}", flush=True)

    def _on_duty_slide(self, _val: str) -> None:
        ms = max(1, min(200, int(round(float(_val)))))
        self.exp_text.set(f"{ms} ms")
        if self._duty_job is not None:
            self.root.after_cancel(self._duty_job)
        self._duty_job = self.root.after(150, lambda m=ms: self._send_duty(m))

    def _send_duty(self, ms: int) -> None:
        self._duty_send += 1
        token = self._duty_send

        def work() -> None:
            if not self.link.connected:
                self.root.after(0, lambda: self._note_exp("曝光调整未发出，CDC 未连接"))
                return
            us = max(1000, min(200000, int(ms) * 1000))
            frame = self.link.transact(FUNC_SET_REGS, payload_set_regs(REG_EXPOSURE_US, [us]), timeout=1.5)
            if token != self._duty_send:
                return
            got = decode_regs_resp(frame.payload) if frame is not None else None
            if not got:
                self.root.after(0, lambda: self._note_exp("曝光调整没有收到板子回复"))
                return
            if got["err"] != 0:
                # 结果码只有 OK/FAIL，失败原因记设备日志
                self.root.after(0, lambda: self._note_exp("曝光调整失败"))
                return
            exp_us = int(got["values"][0]) if got["values"] else us
            self.link.last_regs[REG_EXPOSURE_US] = exp_us
            exp = str(exp_us)
            ms_got = max(1, min(200, int(round(exp_us / 1000.0))))
            self.root.after(0, lambda m=ms_got, e=exp: self._show_exposure(m, e, acked=True))

        threading.Thread(target=work, daemon=True).start()

    def _on_gain_slide(self, _val: str) -> None:
        x10 = max(10, min(155, int(round(float(_val)))))
        self.gain_text.set(f"{x10 / 10:.1f} x")
        if self._gain_job is not None:
            self.root.after_cancel(self._gain_job)
        self._gain_job = self.root.after(150, lambda g=x10: self._send_gain(g))

    def _send_gain(self, x10: int) -> None:
        self._gain_send += 1
        token = self._gain_send

        def work() -> None:
            if not self.link.connected:
                self.root.after(0, lambda: self._note_exp("增益调整未发出，CDC 未连接"))
                return
            frame = self.link.transact(FUNC_SET_REGS, payload_set_regs(REG_GAIN_X10, [x10]), timeout=1.5)
            if token != self._gain_send:
                return
            got = decode_regs_resp(frame.payload) if frame is not None else None
            if not got:
                self.root.after(0, lambda: self._note_exp("增益调整没有收到板子回复"))
                return
            if got["err"] != 0:
                self.root.after(0, lambda: self._note_exp("增益调整失败"))
                return
            x = int(got["values"][0]) if got["values"] else x10
            self.link.last_regs[REG_GAIN_X10] = x
            text = f"{x / 10:.1f} x"

            def apply() -> None:
                self.gain_text.set(text)
                self._exp_ack = f"已收到增益调整 {text}"
                print(f"[HOST] {self._exp_ack}", flush=True)

            self.root.after(0, apply)

        threading.Thread(target=work, daemon=True).start()

    def _show_temp(self, temp_c_x100: int | None) -> None:
        """温度来自周期轮询的 REG_TEMP_C_X100，i32，0.01 ℃；-32768 表示未采样或越界。"""
        if temp_c_x100 is None or temp_c_x100 == TEMP_INVALID:
            self.temp_text.set("-- ℃")
        else:
            self.temp_text.set(f"{temp_c_x100 / 100.0:.1f} ℃")

    def _show_led(self, pct: int) -> None:
        pct = max(0, min(100, int(pct)))
        self._led_silent = True
        self.led.set(pct)
        self._led_silent = False
        self.led_text.set(f"{pct}%")

    def _on_led_slide(self, _val: str) -> None:
        if self._led_silent:
            return
        pct = max(0, min(100, int(round(float(_val)))))
        self.led_text.set(f"{pct}%")
        self._led_hold = time.time() + 1.2
        if self._led_job is not None:
            self.root.after_cancel(self._led_job)
        self._led_job = self.root.after(150, lambda p=pct: self._send_led(p))

    def _send_led(self, pct: int) -> None:
        self._led_send += 1
        token = self._led_send

        def work() -> None:
            if not self.link.connected:
                self.root.after(0, lambda: self._note_exp("光源亮度未发出，CDC 未连接"))
                return
            frame = self.link.transact(FUNC_SET_REGS, payload_set_regs(REG_LED_PERCENT, [pct]), timeout=1.5)
            if token != self._led_send:
                return
            got = decode_regs_resp(frame.payload) if frame is not None else None
            if not got:
                self.root.after(0, lambda: self._note_exp("光源亮度没有收到板子回复"))
                return
            if got["err"] != 0:
                self.root.after(0, lambda: self._note_exp("光源亮度失败"))
                return
            shown = int(got["values"][0]) if got["values"] else pct
            self.link.last_regs[REG_LED_PERCENT] = shown

            def apply() -> None:
                self._show_led(shown)
                self._led_hold = time.time() + 0.4
                self._exp_ack = f"已收到光源亮度 {shown}%"
                print(f"[HOST] {self._exp_ack}", flush=True)

            self.root.after(0, apply)

        threading.Thread(target=work, daemon=True).start()

    def _poll_led(self) -> None:
        # 亮度变化事件（屏上本地调光）已并进 last_regs，这里只把滑块拉齐
        pct = self.link.last_regs.get(REG_LED_PERCENT)
        if pct is not None and time.time() >= self._led_hold:
            pct = int(pct)
            if pct != int(self.led.get()):
                self._show_led(pct)
        if self.running:
            self.root.after(400, self._poll_led)

    def _poll_temp(self) -> None:
        """设备不推温度，每秒 GET_REGS 轮询。transact 放后台线程，UI 经 after 刷新。"""
        if self.link.connected and self.link.ser is not None and not self._temp_busy:
            self._temp_busy = True
            threading.Thread(target=self._read_temp_work, daemon=True).start()
        if self.running:
            self.root.after(1000, self._poll_temp)

    def _read_temp_work(self) -> None:
        try:
            frame = self.link.transact(FUNC_GET_REGS, payload_get_regs(REG_TEMP_C_X100, 1), timeout=0.8)
            got = decode_regs_resp(frame.payload) if frame is not None else None
            if got and got["err"] == 0 and got["values"]:
                self.link.last_regs[REG_TEMP_C_X100] = int(got["values"][0])
                temp = u32_to_i32(int(got["values"][0]))
                self.root.after(0, lambda t=temp: self._show_temp(t))
        finally:
            self._temp_busy = False

    def _note_exp(self, text: str) -> None:
        self._exp_ack = text
        print(f"[HOST] {text}", flush=True)

    def _with_exp_ack(self, body: str) -> str:
        if self._exp_ack:
            return f"{body}  |  {self._exp_ack}"
        return body

    def _on_view_mode(self, _event=None) -> None:
        self._view_mode = self.view.get()
        threading.Thread(target=self._refresh_preview_now, daemon=True).start()

    def _gray10_to_view(self, gray10: np.ndarray, mode: str) -> np.ndarray:
        if mode == "RAW强度":
            return raw10_to_intensity(bggr_interpolate_g_u10(gray10))
        frame = raw10_to_bgr8(gray10)
        if mode == "增强图":
            frame = enhance_frame(frame)
        return frame

    def _enqueue_preview(self, frame: np.ndarray) -> None:
        self.src_h, self.src_w = frame.shape[:2]
        ph, pw = frame.shape[:2]
        scale = min(PREVIEW_MAX_W / max(pw, 1), PREVIEW_MAX_H / max(ph, 1), 1.0)
        if scale < 0.999:
            frame = cv2.resize(
                frame,
                (max(1, int(pw * scale)), max(1, int(ph * scale))),
                interpolation=cv2.INTER_AREA,
            )
        try:
            self.frame_q.put_nowait(frame)
        except queue.Full:
            try:
                self.frame_q.get_nowait()
            except queue.Empty:
                pass
            try:
                self.frame_q.put_nowait(frame)
            except queue.Full:
                pass

    def _refresh_preview_now(self) -> None:
        packed = self._packed
        if not packed:
            return
        w, h = self._packed_wh
        try:
            gray10 = unpack_raw10_u16(packed, w, h)
            frame = self._gray10_to_view(gray10, self._view_mode)
            self._enqueue_preview(frame)
        except Exception as exc:
            print(f"[HOST] preview switch fail: {exc}", flush=True)

    def _save_raw(self) -> None:
        got = self.raw.take()
        packed = got[2] if got else self._packed
        if not packed:
            self.status.set("还没有 RAW 帧")
            return
        w, h = (got[0], got[1]) if got else self._packed_wh
        desktop = Path.home() / "Desktop"
        stamp = dt.datetime.now().strftime("raw10_%Y%m%d_%H%M%S")
        path = filedialog.asksaveasfilename(
            defaultextension=".raw10",
            filetypes=[
                ("Packed RAW10", "*.raw10"),
                ("RAW10→16位PNG（线性映射满幅）", "*.u16.png"),
                ("BGGR仅G插值→16位灰度（满尺寸）", "*.g16.png"),
                ("彩色 PNG（去马赛克）", "*.png"),
            ],
            initialdir=str(desktop if desktop.is_dir() else Path.home()),
            initialfile=stamp + ".raw10",
        )
        if not path:
            return
        low = path.lower()
        if low.endswith(".raw10"):
            kind = "packed"
        elif low.endswith(".g16.png") or ".g16." in low:
            kind = "g_plane16"
        elif low.endswith(".u16.png") or ".u16." in low:
            kind = "gray16"
        else:
            kind = "color"
        self.status.set("正在保存当前 RAW 帧 ...")
        threading.Thread(target=self._save_raw_worker, args=(path, kind, packed, w, h), daemon=True).start()

    def _write_image(self, path: str, img: np.ndarray) -> str:
        ok = cv2.imwrite(path, img, [int(cv2.IMWRITE_PNG_COMPRESSION), 1])
        out = path
        if not ok or not Path(path).is_file() or Path(path).stat().st_size < 64:
            out = str(Path(path).with_suffix(".tiff"))
            ok = bool(cv2.imwrite(out, img))
        if not ok or not Path(out).is_file():
            raise RuntimeError("写文件失败")
        return out

    def _save_raw_worker(self, path: str, kind: str, packed: bytes, w: int, h: int) -> None:
        path = str(Path(path).resolve())
        try:
            if kind == "packed":
                Path(path).write_bytes(packed)
                out = path
                msg = f"已保存 packed RAW10 {w}x{h} {len(packed)}B → {out}"
            elif kind == "gray16":
                gray10 = unpack_raw10_u16(packed, w, h)
                out = self._write_image(path, raw10_to_u16_fullscale(gray10))
                msg = f"已保存 RAW10→16位PNG {w}x{h}（Bayer原样线性满幅）→ {out}"
            elif kind == "g_plane16":
                gray10 = unpack_raw10_u16(packed, w, h)
                g10 = bggr_interpolate_g_u10(gray10)
                out = self._write_image(path, raw10_to_u16_fullscale(g10))
                msg = (
                    f"已保存 BGGR仅G插值→16位灰度 {w}x{h}（满尺寸，消Bayer麻点，"
                    f"线性满幅）→ {out}"
                )
            else:
                gray10 = unpack_raw10_u16(packed, w, h)
                out = self._write_image(path, raw10_to_bgr8(gray10))
                msg = f"已保存 {w}x{h} 彩色 PNG → {out}"
            print(f"[HOST] {msg}", flush=True)
            self.root.after(0, lambda m=msg: self.status.set(m))
        except Exception as exc:
            err = f"保存原图失败: {exc}"
            print(f"[HOST] {err}", flush=True)
            self.root.after(0, lambda e=err: self.status.set(e))

    def _screenshot(self) -> None:
        frame = self._snap_frame
        if frame is None:
            return
        path = filedialog.asksaveasfilename(
            defaultextension=".png",
            filetypes=[("PNG", "*.png"), ("JPEG", "*.jpg")],
            initialfile=dt.datetime.now().strftime("cam_%Y%m%d_%H%M%S.png"),
        )
        if path:
            cv2.imwrite(path, frame)

    def _capture_loop(self) -> None:
        fps_t = time.time()
        fps_n = 0
        last_seq = -1
        last_try = 0.0
        while self.running:
            if not self.raw.ok:
                now = time.time()
                if now - last_try >= 1.0:
                    last_try = now
                    self.raw.open()
                time.sleep(0.2)
                continue
            got = self.raw.take()
            if not got:
                time.sleep(0.03)
                continue
            w, h, packed = got
            if self.raw.seq == last_seq:
                time.sleep(0.01)
                continue
            last_seq = self.raw.seq
            self._packed = packed
            self._packed_wh = (w, h)
            try:
                gray10 = unpack_raw10_u16(packed, w, h)
                if not self._checked:
                    self._checked = True
                    lo = int(gray10.min())
                    hi = int(gray10.max())
                    stride = w * 10 // 8
                    ok = (w, h) == (2592, 1944) and len(packed) >= stride * h and 0 <= lo <= hi <= 1023
                    self._check_msg = (
                        f"首帧{'通过' if ok else '异常'} {w}x{h} {len(packed)}B "
                        f"像素 {lo}..{hi} CSI#{self.raw.seq}"
                    )
                    print(f"[HOST] {self._check_msg}", flush=True)
                frame = self._gray10_to_view(gray10, self._view_mode)
            except Exception as exc:
                print(f"[HOST] preview unpack fail: {exc}", flush=True)
                time.sleep(0.05)
                continue
            fps_n += 1
            now = time.time()
            if now - fps_t >= 1.0:
                self.fps = fps_n / (now - fps_t)
                fps_t = now
                fps_n = 0
            self._enqueue_preview(frame)

    def _status_ts(self) -> str:
        return dt.datetime.now().strftime("%H:%M:%S")

    def _pump_frames(self) -> None:
        frame = None
        try:
            while True:
                frame = self.frame_q.get_nowait()
        except queue.Empty:
            pass
        try:
            ts = self._status_ts()
            rx_fps = float(self.raw.fps)
            if frame is not None:
                overlay = frame.copy()
                live = (
                    f"{ts}  RAW10 {rx_fps:.1f}fps  {self.src_w}x{self.src_h}  "
                    f"CSI#{self.raw.seq}  skip {self.raw.skip}"
                )
                cv2.putText(
                    overlay, live, (16, 28), cv2.FONT_HERSHEY_SIMPLEX, 0.55, (255, 255, 255), 2, cv2.LINE_AA
                )
                self._snap_frame = overlay
                self.photo = bgr_to_photo(overlay, PREVIEW_MAX_W, PREVIEW_MAX_H)
                self.video.configure(image=self.photo)
            if not self.raw.ok:
                text = f"{ts}  |  {self.raw.err or '正在查找板子 USB...'}"
            elif self.raw.rx_frames == 0:
                text = f"{ts}  |  USB已连接，等待首帧…"
            else:
                text = (
                    f"{ts}  |  USB已连接  |  RAW10收图 {rx_fps:.2f} fps  |  "
                    f"CSI#{self.raw.seq}  USB#{self.raw.usb_seq}  跳帧 {self.raw.skip}"
                )
            self.status.set(self._with_exp_ack(text))
        except Exception as exc:
            print(f"[HOST] UI pump err: {exc}", flush=True)
        self.root.after(30, self._pump_frames)

    def on_close(self) -> None:
        self.running = False
        self.raw.close()
        self.link.close()
        self.root.destroy()

    def run(self) -> None:
        self.root.mainloop()


def main() -> int:
    parser = argparse.ArgumentParser(description="浓度仪 USB RAW10 预览")
    parser.parse_args()
    print("插上 USBIN 即可预览，不连串口。")
    raw10_self_test()
    CameraApp().run()
    return 0


if __name__ == "__main__":
    code = main()
    if getattr(sys, "frozen", False) and code != 0:
        input("按回车退出...")
    raise SystemExit(code)
