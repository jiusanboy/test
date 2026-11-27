"""USB CDC (virtual COM) for the board's USBIN composite device."""

from __future__ import annotations

try:
    from serial.tools import list_ports
except ImportError:
    list_ports = None

ESP_VID = "303a"
BOARD_PID = "40a7"


def score_cdc_port(device: str, description: str, hwid: str) -> int:
    blob = f"{device} {description} {hwid}".lower()
    h = (hwid or "").lower()
    score = 0
    if f"vid_{ESP_VID}" in h or ESP_VID in blob:
        score += 100
    if f"pid_{BOARD_PID}" in h or BOARD_PID in blob:
        score += 80
    if any(k in blob for k in ("board cdc", "ov5645", "raw10", "concentration", "coffee")):
        score += 50
    if "jtag" in blob:
        score -= 40
    if "bluetooth" in blob:
        score -= 80
    if any(k in blob for k in ("cp210", "ch340", "ch343", "ch910", "silicon labs")):
        score += 15
    if "usb serial" in blob or "usb-serial" in blob:
        score += 20
    return score


def describe_ports() -> list[tuple[int, str, str, str]]:
    if list_ports is None:
        return []
    out: list[tuple[int, str, str, str]] = []
    for p in list_ports.comports():
        desc = p.description or ""
        hwid = p.hwid or ""
        out.append((score_cdc_port(p.device, desc, hwid), p.device, desc, hwid))
    out.sort(reverse=True)
    return out


def list_cdc_ports(preferred: str | None = None, min_score: int = 80) -> list[str]:
    ranked = describe_ports()
    names: list[str] = []
    if preferred:
        names.append(preferred)
    for score, dev, _, _ in ranked:
        if score < min_score:
            continue
        if dev not in names:
            names.append(dev)
    return names
