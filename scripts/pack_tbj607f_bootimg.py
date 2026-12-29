#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Pack and verify Android boot header v2 images for Lenovo TB-J607F.

Layout (stdlib only, modeled on tbj607f-mainline/tools/bootimg_lib.py & pack_boot_v2.py):
  header v2 (1660 B) | pad | kernel (uncompressed) | pad | ramdisk | pad | dtb chain | pad
  - page_size = 4096
  - recovery_dtbo_size @ 1632 (kept 0; do NOT confuse with dtb_size!)
  - header_size @ 1644 = 1660
  - dtb_size @ 1648
  - dtb_addr @ 1652:
      ZUI 12.6 (--zui-ver 12.6): 0x01f00000 (base: kernel=0x00008000, ramdisk=0x01000000, tags=0x00000100)
      ZUI 14   (--zui-ver 14):   0x11f00000 (+0x10000000 offset: kernel=0x10008000, ramdisk=0x11000000, tags=0x10000100)

Runs assert_tbj607f safety & header checks before writing the output file.
"""

from __future__ import annotations

import argparse
import hashlib
import struct
import sys
import tempfile
from pathlib import Path

SCRIPTS_DIR = Path(__file__).resolve().parent
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import assert_tbj607f as tbj_assert  # noqa: E402

BOOT_MAGIC = b"ANDROID!"
FDT_MAGIC = b"\xd0\x0d\xfe\xed"
PAGE_SIZE = 4096
HDR_FMT = "<8s10I16s512s32s1024sIQIIQ"
HEADER_V2_SIZE = struct.calcsize(HDR_FMT)
assert HEADER_V2_SIZE == 1660

# Verified TB-J607F load-address profiles (docs/TBJ607F-HW-SPEC.md Section 6.1)
ZUI_PROFILES: dict[str, dict[str, int]] = {
    "12.6": {
        "kernel_addr": 0x0000_8000,
        "ramdisk_addr": 0x0100_0000,
        "second_addr": 0x0000_0000,
        "tags_addr": 0x0000_0100,
        "dtb_addr": 0x01F0_0000,
        "os_version": 0x1600_0168,  # reference Android 11 placeholder when --ref omitted
    },
    "14": {
        "kernel_addr": 0x1000_8000,
        "ramdisk_addr": 0x1100_0000,
        "second_addr": 0x0000_0000,
        "tags_addr": 0x1000_0100,
        "dtb_addr": 0x11F0_0000,
        "os_version": 0x1A00_0174,  # live backup/tbj_bk/boot_a.img ZUI 14 value
    },
}


def align_up(n: int, alignment: int = PAGE_SIZE) -> int:
    return (n + alignment - 1) // alignment * alignment


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def parse_boot_v2(data: bytes) -> dict:
    """Parse Android boot header v2 and compute payload segment offsets."""
    if len(data) < HEADER_V2_SIZE or data[:8] != BOOT_MAGIC:
        raise ValueError("invalid ANDROID! magic or truncated header")
    ks, ka, rs, ra, ss, sa, ta, pg, hv, osv = struct.unpack_from("<10I", data, 8)
    if hv != 2:
        raise ValueError(f"unsupported header_version={hv} (expected 2)")
    if pg != PAGE_SIZE:
        raise ValueError(f"unexpected page_size={pg} (expected {PAGE_SIZE})")
    name = data[48:64].split(b"\0", 1)[0].decode("ascii", "replace")
    cmdline = data[64:576].split(b"\0", 1)[0].decode("utf-8", "replace")
    extra_cmdline = data[608:1632].split(b"\0", 1)[0].decode("utf-8", "replace")
    full_cmdline = cmdline + ((" " + extra_cmdline) if extra_cmdline else "")
    recovery_dtbo_size = struct.unpack_from("<I", data, 1632)[0]
    recovery_dtbo_offset = struct.unpack_from("<Q", data, 1636)[0]
    header_size = struct.unpack_from("<I", data, 1644)[0]
    dtb_size = struct.unpack_from("<I", data, 1648)[0]
    dtb_addr = struct.unpack_from("<Q", data, 1652)[0]

    off = align_up(header_size, pg)
    segs = {}
    segs["kernel"] = (off, ks)
    off += align_up(ks, pg)
    segs["ramdisk"] = (off, rs)
    off += align_up(rs, pg)
    segs["second"] = (off, ss)
    off += align_up(ss, pg)
    segs["recovery_dtbo"] = (off, recovery_dtbo_size)
    off += align_up(recovery_dtbo_size, pg)
    segs["dtb"] = (off, dtb_size)
    off += align_up(dtb_size, pg)

    return {
        "kernel_size": ks,
        "kernel_addr": ka,
        "ramdisk_size": rs,
        "ramdisk_addr": ra,
        "second_size": ss,
        "second_addr": sa,
        "tags_addr": ta,
        "page_size": pg,
        "header_version": hv,
        "os_version": osv,
        "name": name,
        "full_cmdline": full_cmdline,
        "recovery_dtbo_size": recovery_dtbo_size,
        "recovery_dtbo_offset": recovery_dtbo_offset,
        "header_size": header_size,
        "dtb_size": dtb_size,
        "dtb_addr": dtb_addr,
        "segments": segs,
        "payload_end": off,
    }


def validate_fdt_blob(blob: bytes, label: str = "fdt") -> int:
    if len(blob) < 40 or blob[:4] != FDT_MAGIC:
        raise ValueError(f"{label}: invalid FDT magic")
    total_size = struct.unpack_from(">I", blob, 4)[0]
    if total_size != len(blob):
        raise ValueError(f"{label}: length {len(blob)} != FDT totalsize {total_size}")
    return total_size


def pack_boot_v2(
    *,
    kernel: bytes,
    ramdisk: bytes,
    fdts: list[bytes],
    zui_ver: str = "14",
    cmdline: str = "",
    os_version: int | None = None,
    ref_header: dict | None = None,
    target_partition: str | None = None,
    allow_gzip_kernel: bool = False,
) -> tuple[bytes, dict]:
    """Pack an Android boot v2 image and validate all assert_tbj607f safety checks."""
    if zui_ver not in ZUI_PROFILES:
        raise ValueError(f"unsupported zui_ver={zui_ver!r} (choose '12.6' or '14')")
    if not kernel:
        raise ValueError("kernel payload must be non-empty")
    if not allow_gzip_kernel and kernel[:2] == b"\x1f\x8b":
        raise ValueError("kernel is gzip-compressed; TB-J607F ABL expects uncompressed Image/FD")
    if not fdts:
        raise ValueError("at least one FDT is required")

    for i, fdt in enumerate(fdts):
        validate_fdt_blob(fdt, f"fdt[{i}]")
    dtb_blob = b"".join(fdts)

    cmd_bytes = cmdline.encode("utf-8")
    if len(cmd_bytes) > 1536:
        raise ValueError(f"cmdline too long: {len(cmd_bytes)} > 1536")

    # Safety assertions before emitting output
    if target_partition:
        pchk = tbj_assert.validate_target_partitions([target_partition])
        if not pchk.ok:
            raise ValueError(f"SAFETY REFUSAL: {pchk.detail}")
    cchk = tbj_assert.scan_forbidden_tokens(cmdline)
    if not cchk.ok:
        raise ValueError(f"SAFETY REFUSAL in cmdline: {cchk.detail}")

    prof = dict(ZUI_PROFILES[zui_ver])
    if ref_header is not None:
        prof["kernel_addr"] = ref_header["kernel_addr"]
        prof["ramdisk_addr"] = ref_header["ramdisk_addr"]
        prof["second_addr"] = ref_header["second_addr"]
        prof["tags_addr"] = ref_header["tags_addr"]
        prof["dtb_addr"] = ref_header["dtb_addr"]
        prof["os_version"] = ref_header["os_version"]
    if os_version is not None:
        prof["os_version"] = os_version

    cmd_main = cmd_bytes[:512] + b"\0" * max(0, 512 - len(cmd_bytes))
    cmd_extra_raw = cmd_bytes[512:]
    cmd_extra = cmd_extra_raw + b"\0" * (1024 - len(cmd_extra_raw))

    hdr = struct.pack(
        HDR_FMT,
        BOOT_MAGIC,
        len(kernel),
        prof["kernel_addr"],
        len(ramdisk),
        prof["ramdisk_addr"],
        0,
        prof["second_addr"],
        prof["tags_addr"],
        PAGE_SIZE,
        2,
        prof["os_version"],
        b"\0" * 16,
        cmd_main,
        b"\0" * 32,
        cmd_extra,
        0,                 # recovery_dtbo_size @ 1632 (must stay 0)
        0,                 # recovery_dtbo_offset @ 1636
        HEADER_V2_SIZE,    # header_size @ 1644 = 1660
        len(dtb_blob),     # dtb_size @ 1648
        prof["dtb_addr"],  # dtb_addr @ 1652
    )
    assert len(hdr) == HEADER_V2_SIZE

    out = bytearray()
    out += hdr
    out += b"\0" * (align_up(len(out)) - len(out))
    out += kernel
    out += b"\0" * (align_up(len(out)) - len(out))
    out += ramdisk
    out += b"\0" * (align_up(len(out)) - len(out))
    out += dtb_blob
    out += b"\0" * (align_up(len(out)) - len(out))
    image = bytes(out)

    # Validate assembled header through assert_tbj607f
    expected_dtb_addr = prof["dtb_addr"]
    hdr_chk = tbj_assert.parse_and_validate_boot_header_v2(
        image,
        expect_dtb_addr=expected_dtb_addr,
        expect_page_size=PAGE_SIZE,
    )
    if not hdr_chk.ok:
        raise ValueError(f"boot header validation failed: {hdr_chk.detail}")

    # Validate memory-map invariants (no hole overlap, upper bound intact)
    mm_results = tbj_assert.validate_memory_map_file(tbj_assert.DEFAULT_MEMORY_MAP)
    mm_failed = [r for r in mm_results if not r.ok]
    if mm_failed:
        raise ValueError(f"memory-map assertion failed: {mm_failed[0].name}: {mm_failed[0].detail}")

    info = {
        "total_size": len(image),
        "zui_ver": zui_ver,
        "dtb_addr": prof["dtb_addr"],
        "dtb_size": len(dtb_blob),
        "kernel_size": len(kernel),
        "kernel_sha256": sha256_bytes(kernel),
        "ramdisk_size": len(ramdisk),
        "ramdisk_sha256": sha256_bytes(ramdisk),
        "dtb_sha256": sha256_bytes(dtb_blob),
        "image_sha256": sha256_bytes(image),
        "parsed": parse_boot_v2(image),
    }
    return image, info


def _make_synthetic_fdt(payload_size: int = 128) -> bytes:
    """Create a minimal valid FDT header + padded payload for self-testing."""
    total = align_up(40 + payload_size, 4)
    hdr = struct.pack(">10I", 0xD00DFEED, total, 40, 40, 40, 17, 16, 0, 0, 0)
    return hdr + b"\x00" * (total - len(hdr))


def run_self_test() -> int:
    failures: list[str] = []

    def expect(label: str, cond: bool, detail: str = "") -> None:
        print(f"[{'PASS' if cond else 'FAIL'}] {label}" + (f": {detail}" if detail else ""))
        if not cond:
            failures.append(label)

    syn_kernel = b"UEFI_FD_TEST" * 500  # 6000 B (spans 2 pages)
    syn_ramdisk = b"RDISK" * 100        # 500 B
    syn_fdt1 = _make_synthetic_fdt(96)
    syn_fdt2 = _make_synthetic_fdt(64)
    syn_cmd = "console=ttyMSM0,115200,n8 debug=0x14e"

    # 1. ZUI 14 (+0x10000000 offset)
    img14, info14 = pack_boot_v2(
        kernel=syn_kernel,
        ramdisk=syn_ramdisk,
        fdts=[syn_fdt1, syn_fdt2],
        zui_ver="14",
        cmdline=syn_cmd,
        target_partition="boot_a",
    )
    p14 = parse_boot_v2(img14)
    expect("zui14::size_page_aligned", len(img14) % PAGE_SIZE == 0, f"len={len(img14)}")
    expect("zui14::dtb_addr_0x11f00000", p14["dtb_addr"] == 0x11F0_0000)
    expect("zui14::kernel_addr_0x10008000", p14["kernel_addr"] == 0x1000_8000)
    expect("zui14::ramdisk_addr_0x11000000", p14["ramdisk_addr"] == 0x1100_0000)
    expect("zui14::recovery_dtbo_zero", p14["recovery_dtbo_size"] == 0)
    expect("zui14::header_size_1660", p14["header_size"] == 1660)
    expect("zui14::dtb_size_exact", p14["dtb_size"] == len(syn_fdt1) + len(syn_fdt2))
    koff, ksz = p14["segments"]["kernel"]
    roff, rsz = p14["segments"]["ramdisk"]
    doff, dsz = p14["segments"]["dtb"]
    expect("zui14::kernel_offset_0x1000", koff == 0x1000 and ksz == len(syn_kernel))
    expect("zui14::kernel_sha256", sha256_bytes(img14[koff : koff + ksz]) == sha256_bytes(syn_kernel))
    expect("zui14::ramdisk_offset_0x3000", roff == 0x3000 and rsz == len(syn_ramdisk))
    expect("zui14::ramdisk_sha256", sha256_bytes(img14[roff : roff + rsz]) == sha256_bytes(syn_ramdisk))
    expect("zui14::dtb_offset_0x4000", doff == 0x4000 and dsz == len(syn_fdt1) + len(syn_fdt2))
    expect("zui14::dtb_sha256", sha256_bytes(img14[doff : doff + dsz]) == sha256_bytes(syn_fdt1 + syn_fdt2))
    expect("zui14::cmdline_exact", p14["full_cmdline"] == syn_cmd)
    expect("zui14::assert_tbj607f_pass", tbj_assert.parse_and_validate_boot_header_v2(img14, expect_dtb_addr=0x11F0_0000).ok)

    # 2. ZUI 12.6 (0x1f00000)
    img12, _ = pack_boot_v2(
        kernel=syn_kernel,
        ramdisk=b"",
        fdts=[syn_fdt1],
        zui_ver="12.6",
        cmdline=syn_cmd,
    )
    p12 = parse_boot_v2(img12)
    expect("zui12.6::dtb_addr_0x1f00000", p12["dtb_addr"] == 0x01F0_0000)
    expect("zui12.6::kernel_addr_0x8000", p12["kernel_addr"] == 0x0000_8000)
    expect("zui12.6::assert_tbj607f_pass", tbj_assert.parse_and_validate_boot_header_v2(img12, expect_dtb_addr=0x01F0_0000).ok)

    # 3. Negative safety tests
    for bad_part in ("dtbo_a", "persist", "modemst1", "modemst2", "fsg", "fsc"):
        blocked = False
        try:
            pack_boot_v2(kernel=syn_kernel, ramdisk=b"", fdts=[syn_fdt1], target_partition=bad_part)
        except ValueError:
            blocked = True
        expect(f"neg::block_protected_{bad_part}", blocked)

    for bad_cmd in ("qfprom0.read=1", "modprobe=icc_osm_l3", "venus.vp9_sec_mode=1"):
        blocked = False
        try:
            pack_boot_v2(kernel=syn_kernel, ramdisk=b"", fdts=[syn_fdt1], cmdline=bad_cmd)
        except ValueError:
            blocked = True
        expect(f"neg::block_forbidden_cmd_{bad_cmd.split('.')[0].split('=')[0]}", blocked)

    gzip_blocked = False
    try:
        pack_boot_v2(kernel=b"\x1f\x8b\x08\x00" + syn_kernel, ramdisk=b"", fdts=[syn_fdt1])
    except ValueError:
        gzip_blocked = True
    expect("neg::reject_gzip_kernel", gzip_blocked)

    # 4. File write & re-parse check
    with tempfile.TemporaryDirectory() as td:
        out_p = Path(td) / "boot-test.img"
        out_p.write_bytes(img14)
        expect("file::sha256_roundtrip", sha256_bytes(out_p.read_bytes()) == info14["image_sha256"])

    if failures:
        print(f"\nBOOTIMG SELF-TEST FAILED ({len(failures)}): {', '.join(failures)}", file=sys.stderr)
        return 1
    print("\nBOOTIMG SELF-TEST PASSED (all checks green)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--self-test", action="store_true", help="Build synthetic v2 image and verify offsets/hashes/guards")
    ap.add_argument("--kernel", type=Path, help="Uncompressed kernel Image or UEFI FD payload")
    ap.add_argument("--ramdisk", type=Path, help="Optional ramdisk cpio payload")
    ap.add_argument("--fdt", type=Path, action="append", default=[], help="Compiled FDT (.dtb); repeatable")
    ap.add_argument("--zui-ver", choices=("12.6", "14"), default="14", help="Load-address offset profile (default: 14 -> dtb_addr 0x11f00000)")
    ap.add_argument("--ref", type=Path, help="Optional stock boot_a.img header reference (overrides --zui-ver addrs/cmdline)")
    ap.add_argument("--cmdline", help="Kernel command line (default: empty or --ref cmdline)")
    ap.add_argument("--append-cmdline", default="", help="Append extra cmdline tokens")
    ap.add_argument("--target-partition", default="boot_a", help="Target partition guard (refuses protected partitions)")
    ap.add_argument("--out", type=Path, help="Output Android boot v2 image path")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    if not args.kernel or not args.fdt or not args.out:
        ap.error("--kernel, --fdt, and --out are required (or pass --self-test)")

    ref_header = parse_boot_v2(args.ref.read_bytes()) if args.ref else None
    cmdline = args.cmdline if args.cmdline is not None else (ref_header["full_cmdline"] if ref_header else "")
    if args.append_cmdline:
        cmdline = (cmdline + " " + args.append_cmdline).strip()

    kernel_bytes = args.kernel.read_bytes()
    ramdisk_bytes = args.ramdisk.read_bytes() if args.ramdisk else b""
    fdt_blobs = [p.read_bytes() for p in args.fdt]

    image, info = pack_boot_v2(
        kernel=kernel_bytes,
        ramdisk=ramdisk_bytes,
        fdts=fdt_blobs,
        zui_ver=args.zui_ver,
        cmdline=cmdline,
        ref_header=ref_header,
        target_partition=args.target_partition,
    )
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(image)
    print(
        f"[pack] {args.out}: {info['total_size']} B (zui={info['zui_ver']}, "
        f"dtb_addr={info['dtb_addr']:#x}, dtb_size={info['dtb_size']}, sha256={info['image_sha256'][:16]}...)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
