"""USB UVC camera device: enumerate, open, and capture."""

from __future__ import annotations

from dataclasses import dataclass

import cv2

PREFERRED_KEYWORDS = (
    "ov5645",
    "uvc cam",
    "esp uvc",
    "esp32",
    "concentration",
    "usb camera",
)
SKIP_KEYWORDS = (
    "asus",
    "fhd webcam",
    "integrated",
    "ir camera",
    "infrared",
    "rgb camera",
    "face",
    "hello",
    "obs",
    "virtual",
    "droidcam",
    "nvidia",
)

try:
    from cv2_enumerate_cameras import enumerate_cameras
except ImportError:
    enumerate_cameras = None


@dataclass(frozen=True)
class CameraDevice:
    index: int
    name: str
    backend: int
    backend_name: str


def _backends() -> list[tuple[int, str]]:
    return [
        (cv2.CAP_MSMF, "MSMF"),
        (cv2.CAP_DSHOW, "DSHOW"),
    ]


def list_cameras() -> list[CameraDevice]:
    found: list[CameraDevice] = []
    seen: set[tuple[int, str]] = set()

    if enumerate_cameras is not None:
        for backend, backend_name in _backends():
            try:
                devices = enumerate_cameras(backend)
            except Exception:
                continue
            for dev in devices:
                name = getattr(dev, "name", "") or f"Camera {dev.index}"
                key = (int(dev.index), backend_name)
                if key in seen:
                    continue
                seen.add(key)
                found.append(CameraDevice(int(dev.index), name, backend, backend_name))
        if found:
            return found

    for backend, backend_name in _backends():
        for index in range(8):
            cap = cv2.VideoCapture(index, backend)
            ok = cap.isOpened()
            cap.release()
            if not ok:
                continue
            key = (index, backend_name)
            if key in seen:
                continue
            seen.add(key)
            found.append(CameraDevice(index, f"Camera {index}", backend, backend_name))
    return found


def score_camera(cam: CameraDevice) -> int:
    name = cam.name.lower()
    if any(k in name for k in PREFERRED_KEYWORDS):
        return 100
    if any(k in name for k in SKIP_KEYWORDS):
        return -50
    if "usb" in name:
        return 20
    return 0


def pick_camera(cameras: list[CameraDevice], index: int | None) -> CameraDevice | None:
    if index is not None:
        matched = [c for c in cameras if c.index == index]
        if not matched:
            return None
        matched.sort(key=lambda cam: 1 if cam.backend == cv2.CAP_DSHOW else 0, reverse=True)
        return matched[0]

    ranked = sorted(
        cameras,
        key=lambda cam: (score_camera(cam), 1 if cam.backend == cv2.CAP_DSHOW else 0),
        reverse=True,
    )
    if not ranked:
        return None
    best = ranked[0]
    if score_camera(best) <= 0:
        return None
    return best


def print_cameras(cameras: list[CameraDevice]) -> None:
    print("可用摄像头:")
    for cam in cameras:
        mark = ""
        sc = score_camera(cam)
        if sc >= 100:
            mark = "  <-- 板子摄像头"
        elif sc < 0:
            mark = "  (电脑自带，已跳过)"
        print(f"  [{cam.backend_name} {cam.index}] {cam.name}{mark}")


def _configure_cap(cap: cv2.VideoCapture, width: int, height: int, fps: int) -> None:
    cap.set(cv2.CAP_PROP_FOURCC, cv2.VideoWriter_fourcc(*"MJPG"))
    cap.set(cv2.CAP_PROP_FRAME_WIDTH, width)
    cap.set(cv2.CAP_PROP_FRAME_HEIGHT, height)
    cap.set(cv2.CAP_PROP_FPS, float(fps))
    cap.set(cv2.CAP_PROP_CONVERT_RGB, 1)
    cap.set(cv2.CAP_PROP_BUFFERSIZE, 1)
    cap.set(cv2.CAP_PROP_FPS, float(fps))


def open_camera(cam: CameraDevice, width: int = 1280, height: int = 720, fps: int = 30) -> cv2.VideoCapture:
    prefer_dshow = "uvc" in cam.name.lower() or "ov5645" in cam.name.lower()
    backends = [cv2.CAP_DSHOW, cv2.CAP_MSMF] if prefer_dshow else [cam.backend]
    cap = None
    for backend in backends:
        trial = cv2.VideoCapture(cam.index, backend)
        if not trial.isOpened():
            trial.release()
            continue
        _configure_cap(trial, width, height, fps)
        got = trial.get(cv2.CAP_PROP_FPS)
        print(
            f"UVC {int(trial.get(cv2.CAP_PROP_FRAME_WIDTH))}x"
            f"{int(trial.get(cv2.CAP_PROP_FRAME_HEIGHT))} "
            f"asked {fps} got {got:.1f} ({'DSHOW' if backend == cv2.CAP_DSHOW else 'MSMF'})"
        )
        if abs(got - fps) <= 8 or cap is None:
            if cap is not None:
                cap.release()
            cap = trial
            if abs(got - fps) <= 8:
                break
        else:
            trial.release()
    if cap is None:
        cap = cv2.VideoCapture(cam.index, cam.backend)
        _configure_cap(cap, width, height, fps)
    return cap
