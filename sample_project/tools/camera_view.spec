# -*- mode: python ; coding: utf-8 -*-
"""打包浓度仪上位机。在 project/tools 下执行：

    .venv\\Scripts\\python.exe -m PyInstaller --noconfirm camera_view.spec
"""
from pathlib import Path

root = Path(SPECPATH)
libusb_dll = root / ".venv" / "Lib" / "site-packages" / "libusb_package" / "libusb-1.0.dll"

a = Analysis(
    [str(root / "camera_view.py")],
    pathex=[str(root)],
    binaries=[(str(libusb_dll), "libusb_package")],
    datas=[],
    hiddenimports=[
        "device.usb_raw",
        "device.usb_cdc",
        "protocol.board_uart",
        "usb.backend.libusb1",
        "libusb_package",
        "serial",
        "serial.tools.list_ports",
    ],
    hookspath=[],
    hooksconfig={},
    runtime_hooks=[],
    excludes=[],
    noarchive=False,
    optimize=0,
)
pyz = PYZ(a.pure)

exe = EXE(
    pyz,
    a.scripts,
    [],
    exclude_binaries=True,
    name="camera_view",
    debug=False,
    bootloader_ignore_signals=False,
    strip=False,
    upx=False,
    console=True,
    disable_windowed_traceback=False,
)

coll = COLLECT(
    exe,
    a.binaries,
    a.datas,
    strip=False,
    upx=False,
    name="camera_view",
)
