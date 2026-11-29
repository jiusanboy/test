"""Apply the HS bulk patch onto a downloaded TinyUSB tree.

Git, when run inside this repository, treats the component directory as a
subdirectory and skips every hunk while still exiting 0. A checkout on Windows
also turns the patch into CRLF, which does not match the LF sources from the
component registry. This script avoids both of those.
"""

import subprocess
import sys
import tempfile
from pathlib import Path

MARKER = b"DIEPTSIZ.PKTCNT is 10 bits"


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: apply_tinyusb_patch.py <tinyusb_dir> <patch>", file=sys.stderr)
        return 2
    tiny = Path(sys.argv[1])
    patch = Path(sys.argv[2])
    dwc2 = tiny / "src/portable/synopsys/dwc2/dcd_dwc2.c"
    if not dwc2.is_file():
        print(f"missing {dwc2}", file=sys.stderr)
        return 1
    if MARKER in dwc2.read_bytes():
        print("TinyUSB HS bulk patch already applied")
        return 0
    if not patch.is_file():
        print(f"missing {patch}", file=sys.stderr)
        return 1

    data = patch.read_bytes().replace(b"\r\n", b"\n").replace(b"\r", b"\n")
    with tempfile.TemporaryDirectory() as tmp:
        lf_patch = Path(tmp) / "tinyusb_hs_bulk.patch"
        lf_patch.write_bytes(data)
        # A git dir outside this repo stops "Skipped patch" with exit code 0.
        proc = subprocess.run(
            [
                "git",
                "--git-dir",
                str(Path(tmp) / "not-a-repo"),
                "apply",
                "--whitespace=nowarn",
                "--unsafe-paths",
                str(lf_patch),
            ],
            cwd=tiny,
            capture_output=True,
            text=True,
        )
    if proc.returncode != 0 or MARKER not in dwc2.read_bytes():
        sys.stderr.write(proc.stdout)
        sys.stderr.write(proc.stderr)
        print("TinyUSB HS bulk patch failed", file=sys.stderr)
        return 1
    print("TinyUSB HS bulk patch applied")
    return 0


if __name__ == "__main__":
    sys.exit(main())
