#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Generate a local-only C array for TB-J607F Himax HX83102E zero-flash firmware.

IMPORTANT: Never commit the generated C file or the proprietary firmware blob.
Output always goes under out/ (or another explicitly chosen untracked path).
"""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path

HX_FW_MAX = 0x40000  # 256 KiB ceiling matching HimaxProtocol.h


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "firmware",
        type=Path,
        help="Path to local Himax_firmware.bin (e.g. extracted from the tablet's vendor partition).",
    )
    parser.add_argument(
        "-o",
        "--out",
        type=Path,
        default=Path("out/touch-fw/HimaxFirmware.c"),
        help="Output C file path (default: out/touch-fw/HimaxFirmware.c).",
    )
    args = parser.parse_args()

    blob = args.firmware.read_bytes()
    if not blob or len(blob) > HX_FW_MAX:
        raise SystemExit(f"ERROR: invalid firmware size {len(blob)} (expected 1..{HX_FW_MAX} bytes)")

    digest = hashlib.sha256(blob).hexdigest()
    args.out.parent.mkdir(parents=True, exist_ok=True)

    lines = [
        "// GENERATED LOCALLY — DO NOT COMMIT TO GIT.",
        f"// Source size: {len(blob)} bytes, SHA-256: {digest}",
        "#include <stdint.h>",
        "",
        f"const uint8_t native_touch_firmware[{len(blob)}] = {{",
    ]
    for off in range(0, len(blob), 16):
        chunk = blob[off : off + 16]
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in chunk) + ",")
    lines.extend([
        "};",
        f"const uint32_t native_touch_firmware_size = {len(blob)}u;",
        "",
    ])
    args.out.write_text("\n".join(lines), encoding="utf-8")
    print(f"Wrote {args.out} ({len(blob)} bytes, sha256={digest})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
