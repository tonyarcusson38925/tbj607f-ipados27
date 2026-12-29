#!/usr/bin/env python3
"""Archive the no-op probe hooks of kits/tbj607f/LinkStubs.c for the kernel link."""
import os
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    from kernel_target import TRIPLE
except ImportError:
    TRIPLE = "arm64e-apple-macho"

ROOT = Path(__file__).resolve().parents[1]
out = ROOT / "build/link-stubs"
out.mkdir(parents=True, exist_ok=True)
legacy_display = os.environ.get("XNU_NATIVE_LEGACY_DISPLAY", "0")
source = ROOT / "kits/tbj607f/LinkStubs.c"
obj = out / (source.stem + ".o")
subprocess.run(
    [
        "clang",
        "-target",
        TRIPLE,
        "-mkernel",
        "-ffreestanding",
        "-fvisibility=hidden",
        f"-DXNU_NATIVE_LEGACY_DISPLAY={legacy_display}",
        "-DTBJ607F_IPADOS27=1",
        "-Os",
        "-Wall",
        "-Werror",
        "-c",
        source,
        "-o",
        obj,
    ],
    check=True,
)
archive = out / "libLinkStubs.a"
archive.unlink(missing_ok=True)
subprocess.run(["xcrun", "ar", "rcs", archive, obj], check=True)
print(archive)
