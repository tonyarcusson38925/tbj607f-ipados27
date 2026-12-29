#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""TB-J607F UniXNU Stage 0+ artifact & safety assertion tool (stdlib only).

Checks:
  1. 3-segment RAM upper bound clamping (catches gauguin's 0x35C989000 bug)
  2. DRAM hole overlap detection (0x0_bcc00000..0x0_c0000000)
  3. Android boot header v2 validation (dtb_size @ 1648, dtb_addr = 0x1f00000, not @ 1632)
  4. Forbidden token detection (qfprom0, icc_osm_l3, vp9_sec_mode=1)
  5. Protected partition guard (dtbo_a, persist, modemst1, modemst2, fsg, fsc)
  6. FAT32 LFN decoder regression test guarding kernel.macho vs kernel.macho.adt
"""

from __future__ import annotations

import argparse
import re
import struct
import sys
import tomllib
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable

DEVICE_DIR = Path(__file__).resolve().parents[1]
DEFAULT_MEMORY_MAP = DEVICE_DIR / "memory-map.toml"
DEFAULT_BOARD_TOML = DEVICE_DIR / "board.toml"
DEFAULT_DEFCONFIG = DEVICE_DIR / "configs" / "tbj607f_ipados27_defconfig"

BOOT_MAGIC = b"ANDROID!"
HEADER_V2_SIZE = 1660
EXPECTED_PAGE_SIZE = 4096
EXPECTED_DTB_ADDR = 0x1F00000
EXPECTED_DTB_ADDR_ZUI14 = 0x11F00000
EXPECTED_RECOVERY_DTBO_OFF = 1632
EXPECTED_DTB_SIZE_OFF = 1648
EXPECTED_DTB_ADDR_OFF = 1652

FORBIDDEN_TOKENS = ("qfprom0", "icc_osm_l3", "vp9_sec_mode=1")
PROTECTED_PARTITIONS = frozenset({"dtbo_a", "persist", "modemst1", "modemst2", "fsg", "fsc"})

# TB-J607F 3 measured DRAM segments & hole (canonical defaults matching memory-map.toml)
DEFAULT_SEGMENTS = (
    (0x0_8000_0000, 0x0_3CC0_0000),  # -> 0x0_bcc0_0000
    (0x0_C000_0000, 0x0_4000_0000),  # -> 0x1_0000_0000
    (0x1_0000_0000, 0x1_0000_0000),  # -> 0x2_0000_0000
)
DEFAULT_HOLES = (
    (0x0_BCC0_0000, 0x0_0340_0000),  # 0x0_bcc0_0000..0x0_c000_0000
)


@dataclass(frozen=True)
class CheckResult:
    name: str
    ok: bool
    detail: str


def ranges_overlap(base_a: int, size_a: int, base_b: int, size_b: int) -> bool:
    if size_a <= 0 or size_b <= 0:
        return False
    return base_a < (base_b + size_b) and base_b < (base_a + size_a)


def load_memory_map(path: Path) -> tuple[list[tuple[int, int]], list[tuple[int, int]], dict]:
    data = tomllib.loads(path.read_text(encoding="utf-8"))
    segs = [(int(s["base"]), int(s["size"])) for s in data["dram_segments"]]
    holes = [(int(h["base"]), int(h["size"])) for h in data["holes"]]
    return segs, holes, data


def validate_allocation_range(
    base: int,
    size: int,
    segments: Iterable[tuple[int, int]] = DEFAULT_SEGMENTS,
    holes: Iterable[tuple[int, int]] = DEFAULT_HOLES,
) -> CheckResult:
    """Validate [base, base+size) lies strictly inside one DRAM segment and skips all holes."""
    segs = list(segments)
    hole_list = list(holes)
    if size <= 0 or base < 0:
        return CheckResult("ram_range", False, f"invalid range base={base:#x} size={size:#x}")
    end = base + size
    dram_min = min(b for b, _ in segs)
    dram_max = max(b + s for b, s in segs)
    if base < dram_min or end > dram_max:
        return CheckResult(
            "ram_upper_bound",
            False,
            f"range [{base:#x}, {end:#x}) outside physical DRAM [{dram_min:#x}, {dram_max:#x})",
        )
    for hbase, hsize in hole_list:
        if ranges_overlap(base, size, hbase, hsize):
            return CheckResult(
                "hole_overlap",
                False,
                f"range [{base:#x}, {end:#x}) overlaps hole [{hbase:#x}, {hbase + hsize:#x})",
            )
    for sbase, ssize in segs:
        if base >= sbase and end <= (sbase + ssize):
            return CheckResult("ram_range", True, f"range [{base:#x}, {end:#x}) within [{sbase:#x}, {sbase + ssize:#x})")
    return CheckResult("ram_range", False, f"range [{base:#x}, {end:#x}) crosses segment boundary")


def validate_memory_map_file(path: Path) -> list[CheckResult]:
    segs, holes, data = load_memory_map(path)
    results: list[CheckResult] = []
    results.append(CheckResult("dram_segment_count", len(segs) == 3, f"count={len(segs)} expected=3"))
    for i, (b, s) in enumerate(segs):
        seg_data = data["dram_segments"][i]
        results.append(
            CheckResult(
                f"dram_segment_{i}_end",
                b + s == int(seg_data["end"]),
                f"{b:#x}+{s:#x}={b + s:#x} vs end={int(seg_data['end']):#x}",
            )
        )
    total = sum(s for _, s in segs)
    results.append(
        CheckResult(
            "dram_usable_total",
            total == int(data["bounds"]["usable_total_bytes"]),
            f"sum={total:#x} expected={int(data['bounds']['usable_total_bytes']):#x}",
        )
    )
    dram_max = max(b + s for b, s in segs) if segs else 0
    expected_max = int(data["bounds"]["dram_max_exclusive"])
    results.append(
        CheckResult(
            "dram_max_exclusive",
            dram_max == expected_max,
            f"max={dram_max:#x} expected={expected_max:#x}",
        )
    )
    # Check no DRAM segment overlaps any hole.
    overlaps = [
        f"seg {sb:#x}+{ss:#x} overlaps hole {hb:#x}+{hs:#x}"
        for sb, ss in segs
        for hb, hs in holes
        if ranges_overlap(sb, ss, hb, hs)
    ]
    if overlaps:
        for detail in overlaps:
            results.append(CheckResult("segment_hole_disjoint", False, detail))
    else:
        results.append(CheckResult("segment_hole_disjoint", True, "3 DRAM segments disjoint from holes"))
    # Verify cont_splash @ 0xa0000000 (both active scanout and full 35 MiB reservation) fits inside dram0.
    disp = data["display"]
    fb_size = int(disp["framebuffer_size"])
    rsv_size = int(disp["reserved_size"])
    fb_res = validate_allocation_range(int(disp["base"]), fb_size, segs, holes)
    rsv_res = validate_allocation_range(int(disp["base"]), rsv_size, segs, holes)
    results.append(CheckResult("cont_splash_in_dram", fb_res.ok and rsv_res.ok and fb_size <= rsv_size, rsv_res.detail))
    results.append(
        CheckResult(
            "cont_splash_base",
            int(disp["base"]) == 0xA000_0000,
            f"base={int(disp['base']):#x} expected=0xa0000000",
        )
    )
    # Verify non-zero reserved regions match base+size==end and sit inside valid DRAM segments.
    for entry in data.get("reserved", []):
        rb, rs, re_end = int(entry["base"]), int(entry["size"]), int(entry["end"])
        ok_end = (rb + rs == re_end)
        ok_fit = (rs == 0) or validate_allocation_range(rb, rs, segs, holes).ok
        results.append(
            CheckResult(
                f"reserved_{entry['name']}",
                ok_end and ok_fit,
                f"[{rb:#x}, {re_end:#x}) size={rs:#x}",
            )
        )
    # Verify gauguin sentinel is caught.
    bad_addr = int(data["bounds"]["gauguin_bad_alloc_addr"])
    bad_res = validate_allocation_range(bad_addr, 0x1000, segs, holes)
    results.append(CheckResult("gauguin_sentinel_rejected", not bad_res.ok, f"addr={bad_addr:#x}: {bad_res.detail}"))
    return results


def parse_and_validate_boot_header_v2(
    buf: bytes,
    *,
    expect_dtb_addr: int = EXPECTED_DTB_ADDR,
    expect_page_size: int = EXPECTED_PAGE_SIZE,
) -> CheckResult:
    if len(buf) < HEADER_V2_SIZE:
        return CheckResult("boot_header_v2", False, f"file too short: {len(buf)} < {HEADER_V2_SIZE}")
    if buf[:8] != BOOT_MAGIC:
        return CheckResult("boot_header_v2", False, f"bad magic: {buf[:8]!r}")
    page_size = struct.unpack_from("<I", buf, 36)[0]
    header_version = struct.unpack_from("<I", buf, 40)[0]
    recovery_dtbo_size = struct.unpack_from("<I", buf, EXPECTED_RECOVERY_DTBO_OFF)[0]
    header_size = struct.unpack_from("<I", buf, 1644)[0]
    dtb_size = struct.unpack_from("<I", buf, EXPECTED_DTB_SIZE_OFF)[0]
    dtb_addr = struct.unpack_from("<Q", buf, EXPECTED_DTB_ADDR_OFF)[0]
    if header_version != 2:
        return CheckResult("boot_header_v2", False, f"header_version={header_version} expected=2")
    if page_size != expect_page_size:
        return CheckResult("boot_header_v2", False, f"page_size={page_size} expected={expect_page_size}")
    if header_size != HEADER_V2_SIZE:
        return CheckResult("boot_header_v2", False, f"header_size={header_size} expected={HEADER_V2_SIZE}")
    if dtb_size <= 0:
        return CheckResult(
            "boot_header_v2",
            False,
            f"dtb_size@1648 is {dtb_size} (recovery_dtbo_size@1632={recovery_dtbo_size}; do not confuse offsets)",
        )
    if dtb_addr != expect_dtb_addr:
        return CheckResult("boot_header_v2", False, f"dtb_addr@1652={dtb_addr:#x} expected={expect_dtb_addr:#x}")
    return CheckResult(
        "boot_header_v2",
        True,
        f"v2 page={page_size} hdr={header_size} dtb_size@1648={dtb_size} dtb_addr={dtb_addr:#x}",
    )


def _strip_safe_comments_for_config(text: str, *, is_config: bool) -> str:
    """Ignore commented-out reminders when scanning defconfig/cmdline/TOML safely."""
    lines = []
    for line in text.splitlines():
        stripped = line.strip()
        if is_config and stripped.startswith("#") and not stripped.startswith("# CONFIG_"):
            continue
        if is_config and stripped.startswith("# CONFIG_") and stripped.endswith(" is not set"):
            # Unset Kconfig symbols (e.g. `# CONFIG_INTERCONNECT_QCOM_OSM_L3 is not set`) are safe.
            continue
        if not is_config and stripped.startswith("#"):
            continue
        lines.append(line)
    return "\n".join(lines)


def scan_forbidden_tokens(text: str, *, is_config: bool = False) -> CheckResult:
    cleaned = _strip_safe_comments_for_config(text, is_config=is_config)
    hits: list[str] = []
    for tok in FORBIDDEN_TOKENS:
        if tok == "icc_osm_l3":
            # Match bare icc_osm_l3 or CONFIG_INTERCONNECT_QCOM_OSM_L3=y/m (not `is not set`).
            if re.search(r"icc_osm_l3", cleaned, re.IGNORECASE) or re.search(
                r"^\s*CONFIG_INTERCONNECT_QCOM_OSM_L3\s*=\s*[ym]", cleaned, re.MULTILINE
            ):
                hits.append(tok)
        elif tok == "vp9_sec_mode=1":
            if re.search(r"vp9_sec_mode\s*=\s*1\b", cleaned, re.IGNORECASE):
                hits.append(tok)
        else:
            if re.search(re.escape(tok), cleaned, re.IGNORECASE):
                hits.append(tok)
    if hits:
        return CheckResult("forbidden_tokens", False, f"forbidden token(s) found: {', '.join(hits)}")
    return CheckResult("forbidden_tokens", True, "no active forbidden tokens found")


def validate_target_partitions(partitions: Iterable[str]) -> CheckResult:
    bad = sorted({p.strip().lower() for p in partitions if p.strip().lower() in PROTECTED_PARTITIONS})
    if bad:
        return CheckResult("protected_partitions", False, f"refusing write to protected partition(s): {', '.join(bad)}")
    return CheckResult("protected_partitions", True, "no protected partitions targeted")


# --- Minimal FAT32 LFN encoder/decoder for kernel.macho vs kernel.macho.adt regression ---

def _sfn_checksum(sfn11: bytes) -> int:
    chk = 0
    for b in sfn11:
        chk = (((chk & 1) << 7) | (chk >> 1)) + b
        chk &= 0xFF
    return chk


def encode_fat_lfn_entries(long_name: str, sfn11: bytes) -> bytes:
    """Encode a filename as FAT32 LFN directory entries + trailing 32-byte SFN entry."""
    assert len(sfn11) == 11
    chk = _sfn_checksum(sfn11)
    raw = long_name.encode("utf-16le") + b"\x00\x00"
    chunk_bytes = 26  # 13 UTF-16LE chars per entry
    rem = len(raw) % chunk_bytes
    if rem:
        raw += b"\xff" * (chunk_bytes - rem)
    n_entries = len(raw) // chunk_bytes
    out = bytearray()
    for idx in range(n_entries, 0, -1):
        piece = raw[(idx - 1) * chunk_bytes : idx * chunk_bytes]
        ordinal = idx | (0x40 if idx == n_entries else 0)
        entry = bytearray(32)
        entry[0] = ordinal
        entry[1:11] = piece[0:10]
        entry[11] = 0x0F  # ATTR_LONG_NAME
        entry[12] = 0x00
        entry[13] = chk
        entry[14:26] = piece[10:22]
        entry[26:28] = b"\x00\x00"
        entry[28:32] = piece[22:26]
        out.extend(entry)
    sfn = bytearray(32)
    sfn[0:11] = sfn11
    sfn[11] = 0x20  # ATTR_ARCHIVE
    out.extend(sfn)
    return bytes(out)


def decode_fat_directory(dir_bytes: bytes) -> list[str]:
    """Strict FAT32 LFN+SFN directory decoder (validates reverse ordinal, 0x40 flag, checksum)."""
    if len(dir_bytes) % 32 != 0:
        raise ValueError("directory size must be a multiple of 32 bytes")
    names: list[str] = []
    lfn_parts: dict[int, bytes] = {}
    lfn_chk: int | None = None
    lfn_expected_count: int | None = None
    for off in range(0, len(dir_bytes), 32):
        ent = dir_bytes[off : off + 32]
        first = ent[0]
        if first == 0x00:
            break
        if first == 0xE5:
            lfn_parts.clear()
            lfn_chk = None
            lfn_expected_count = None
            continue
        attr = ent[11]
        if attr == 0x0F:
            is_last = bool(first & 0x40)
            seq = first & 0x1F
            if seq == 0:
                raise ValueError("invalid LFN sequence number 0")
            chk = ent[13]
            if is_last:
                lfn_parts.clear()
                lfn_chk = chk
                lfn_expected_count = seq
            elif lfn_chk != chk:
                raise ValueError("LFN checksum mismatch across continuation entries")
            lfn_parts[seq] = ent[1:11] + ent[14:26] + ent[28:32]
            continue
        # Short 8.3 entry closes any pending LFN chain
        if lfn_parts:
            if lfn_expected_count is None:
                raise ValueError("LFN chain missing 0x40 terminator entry")
            if lfn_chk != _sfn_checksum(ent[0:11]):
                raise ValueError("LFN checksum does not match SFN entry")
            if sorted(lfn_parts.keys()) != list(range(1, lfn_expected_count + 1)):
                raise ValueError("incomplete or out-of-order LFN sequence")
            payload = b"".join(lfn_parts[i] for i in range(1, lfn_expected_count + 1))
            chars = []
            for i in range(0, len(payload), 2):
                code = struct.unpack_from("<H", payload, i)[0]
                if code == 0x0000:
                    break
                chars.append(chr(code))
            names.append("".join(chars))
            lfn_parts.clear()
            lfn_chk = None
            lfn_expected_count = None
        else:
            stem = ent[0:8].decode("ascii").rstrip(" ")
            ext = ent[8:11].decode("ascii").rstrip(" ")
            names.append(f"{stem}.{ext}" if ext else stem)
    if lfn_parts:
        raise ValueError("dangling LFN entries without SFN terminator")
    return names


def check_fat_lfn_pair(dir_bytes: bytes) -> CheckResult:
    try:
        names = decode_fat_directory(dir_bytes)
    except ValueError as exc:
        return CheckResult("fat_lfn", False, str(exc))
    if len(names) != len(set(names)):
        return CheckResult("fat_lfn", False, f"duplicate decoded FAT names: {names}")
    if "kernel.macho" not in names or "kernel.macho.adt" not in names:
        return CheckResult("fat_lfn", False, f"missing expected pair in decoded names: {names}")
    if names.count("kernel.macho") != 1 or names.count("kernel.macho.adt") != 1:
        return CheckResult("fat_lfn", False, f"colliding kernel.macho / kernel.macho.adt entries: {names}")
    return CheckResult("fat_lfn", True, f"distinct LFN entries decoded: {names}")


def _make_boot_hdr_v2(
    *,
    page_size: int = EXPECTED_PAGE_SIZE,
    header_version: int = 2,
    header_size: int = HEADER_V2_SIZE,
    recovery_dtbo_size: int = 0,
    dtb_size: int = 2017086,
    dtb_addr: int = EXPECTED_DTB_ADDR,
) -> bytes:
    buf = bytearray(HEADER_V2_SIZE)
    buf[0:8] = BOOT_MAGIC
    struct.pack_into("<I", buf, 36, page_size)
    struct.pack_into("<I", buf, 40, header_version)
    struct.pack_into("<I", buf, EXPECTED_RECOVERY_DTBO_OFF, recovery_dtbo_size)
    struct.pack_into("<I", buf, 1644, header_size)
    struct.pack_into("<I", buf, EXPECTED_DTB_SIZE_OFF, dtb_size)
    struct.pack_into("<Q", buf, EXPECTED_DTB_ADDR_OFF, dtb_addr)
    return bytes(buf)


def run_self_test() -> int:
    failures: list[str] = []

    def expect(label: str, cond: bool, detail: str = "") -> None:
        status = "PASS" if cond else "FAIL"
        print(f"[{status}] {label}" + (f": {detail}" if detail else ""))
        if not cond:
            failures.append(label)

    # 0. Validate real device/ TOML and defconfig files
    mm_results = validate_memory_map_file(DEFAULT_MEMORY_MAP)
    for r in mm_results:
        expect(f"memory-map.toml::{r.name}", r.ok, r.detail)
    board_data = tomllib.loads(DEFAULT_BOARD_TOML.read_text(encoding="utf-8"))
    expect("board.toml::schema_version==2", board_data.get("schema_version") == 2)
    expect("board.toml::os_profile", board_data["board"]["os_profile"] == "ipados-27.0.1-24A446")
    expect("board.toml::forbidden_tokens", scan_forbidden_tokens(DEFAULT_BOARD_TOML.read_text("utf-8")).ok)
    expect(
        "defconfig::forbidden_tokens",
        scan_forbidden_tokens(DEFAULT_DEFCONFIG.read_text("utf-8"), is_config=True).ok,
    )
    expect(
        "defconfig::4k_pages",
        "CONFIG_XNU_ARM64_16K_PAGES=n" in DEFAULT_DEFCONFIG.read_text("utf-8"),
    )

    segs, holes, _ = load_memory_map(DEFAULT_MEMORY_MAP)

    # 1. Positive & negative 3-segment RAM upper bound clamping (catches gauguin's 0x35C989000)
    expect("ram::pos_seg0_window", validate_allocation_range(0x0_8000_0000, 0x1000_0000, segs, holes).ok)
    expect("ram::pos_seg1_top", validate_allocation_range(0x0_F000_0000, 0x1000_0000, segs, holes).ok)
    expect("ram::pos_seg2_top", validate_allocation_range(0x1_F000_0000, 0x1000_0000, segs, holes).ok)
    expect("ram::neg_gauguin_0x35C989000", not validate_allocation_range(0x3_5C98_9000, 0x1000, segs, holes).ok)
    expect("ram::neg_below_dram", not validate_allocation_range(0x0_7FFF_F000, 0x1000, segs, holes).ok)
    expect("ram::neg_above_dram_end", not validate_allocation_range(0x1_FFFF_F000, 0x2000, segs, holes).ok)

    # 2. Hole overlap detection (0x0_bcc00000..0x0_c0000000)
    expect("hole::pos_ends_at_hole", validate_allocation_range(0x0_BCBF_F000, 0x1000, segs, holes).ok)
    expect("hole::pos_starts_after_hole", validate_allocation_range(0x0_C000_0000, 0x1000, segs, holes).ok)
    expect("hole::neg_inside_hole", not validate_allocation_range(0x0_BD00_0000, 0x1000, segs, holes).ok)
    expect("hole::neg_spans_into_hole", not validate_allocation_range(0x0_BCBF_F000, 0x2000, segs, holes).ok)
    expect("hole::neg_crosses_hole_to_seg1", not validate_allocation_range(0x0_BCBF_0000, 0x0350_0000, segs, holes).ok)

    # 3. Boot header v2 dtb_size@1648 & dtb_addr=0x1f00000 (ZUI 12.6) / 0x11f00000 (ZUI 14), reject @1632 confusion
    expect("boothdr::pos_valid_v2", parse_and_validate_boot_header_v2(_make_boot_hdr_v2()).ok)
    expect(
        "boothdr::pos_valid_v2_zui14",
        parse_and_validate_boot_header_v2(
            _make_boot_hdr_v2(dtb_size=2207219, dtb_addr=EXPECTED_DTB_ADDR_ZUI14),
            expect_dtb_addr=EXPECTED_DTB_ADDR_ZUI14,
        ).ok,
    )
    expect(
        "boothdr::neg_zui14_addr_rejected_under_zui12_default",
        not parse_and_validate_boot_header_v2(
            _make_boot_hdr_v2(dtb_size=2207219, dtb_addr=EXPECTED_DTB_ADDR_ZUI14),
            expect_dtb_addr=EXPECTED_DTB_ADDR,
        ).ok,
    )
    expect(
        "boothdr::neg_wrong_dtb_addr",
        not parse_and_validate_boot_header_v2(_make_boot_hdr_v2(dtb_addr=0x1E00000)).ok,
    )
    expect(
        "boothdr::neg_dtb_size_in_recovery_slot_1632",
        not parse_and_validate_boot_header_v2(_make_boot_hdr_v2(recovery_dtbo_size=2017086, dtb_size=0)).ok,
    )
    expect(
        "boothdr::neg_wrong_header_version",
        not parse_and_validate_boot_header_v2(_make_boot_hdr_v2(header_version=1)).ok,
    )

    # 4. Forbidden qfprom0 / icc_osm_l3 / vp9_sec_mode=1 checks
    expect("safety::pos_clean_cmdline", scan_forbidden_tokens("debug=0x14e smp=1 qcom-usb-debug=1").ok)
    expect(
        "safety::pos_unset_osm_l3_kconfig",
        scan_forbidden_tokens("# CONFIG_INTERCONNECT_QCOM_OSM_L3 is not set\n", is_config=True).ok,
    )
    expect("safety::neg_qfprom0", not scan_forbidden_tokens("nvmem-cells = <&qfprom0>;").ok)
    expect("safety::neg_icc_osm_l3_token", not scan_forbidden_tokens("modprobe icc_osm_l3").ok)
    expect(
        "safety::neg_osm_l3_enabled_kconfig",
        not scan_forbidden_tokens("CONFIG_INTERCONNECT_QCOM_OSM_L3=y\n", is_config=True).ok,
    )
    expect("safety::neg_vp9_sec_mode", not scan_forbidden_tokens("venus_core.vp9_sec_mode=1").ok)

    # 5. Protected partition guard
    expect("part::pos_boot_a_only", validate_target_partitions(["boot_a", "userdata"]).ok)
    for p in ("dtbo_a", "persist", "modemst1", "modemst2", "fsg", "fsc"):
        expect(f"part::neg_{p}", not validate_target_partitions([p]).ok)

    # 6. FAT LFN regression test guarding kernel.macho vs kernel.macho.adt
    good_dir = encode_fat_lfn_entries("kernel.macho", b"KERNEL~1MAC") + encode_fat_lfn_entries(
        "kernel.macho.adt", b"KERNEL~2ADT"
    )
    expect("fat_lfn::pos_distinct_pair", check_fat_lfn_pair(good_dir).ok)

    # Negative: corrupted LFN where second entry (0x42 "adt") is dropped, leaving truncated single entry "kernel.macho."
    adt_entries = encode_fat_lfn_entries("kernel.macho.adt", b"KERNEL~2ADT")
    truncated_dir = encode_fat_lfn_entries("kernel.macho", b"KERNEL~1MAC") + adt_entries[32:]
    expect("fat_lfn::neg_missing_0x40_last_entry", not check_fat_lfn_pair(truncated_dir).ok)

    # Negative: mis-decoded duplicate where kernel.macho.adt collides as kernel.macho
    colliding_dir = encode_fat_lfn_entries("kernel.macho", b"KERNEL~1MAC") + encode_fat_lfn_entries(
        "kernel.macho", b"KERNEL~2ADT"
    )
    expect("fat_lfn::neg_colliding_name", not check_fat_lfn_pair(colliding_dir).ok)

    # Negative: checksum corruption inside LFN entry
    bad_chk_adt = bytearray(adt_entries)
    bad_chk_adt[13] ^= 0xFF
    expect(
        "fat_lfn::neg_bad_checksum",
        not check_fat_lfn_pair(encode_fat_lfn_entries("kernel.macho", b"KERNEL~1MAC") + bytes(bad_chk_adt)).ok,
    )

    if failures:
        print(f"\nSELF-TEST FAILED ({len(failures)}): {', '.join(failures)}", file=sys.stderr)
        return 1
    print("\nSELF-TEST PASSED (all checks green)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="TB-J607F UniXNU artifact & safety assertions")
    ap.add_argument("--self-test", action="store_true", help="Run built-in positive/negative regression suite")
    ap.add_argument("--memory-map", type=Path, default=DEFAULT_MEMORY_MAP)
    ap.add_argument("--boot-img", type=Path, help="Validate Android boot header v2 image")
    ap.add_argument(
        "--expect-dtb-addr",
        type=lambda v: int(v, 0),
        default=EXPECTED_DTB_ADDR,
        help="Expected boot header v2 dtb_addr (default: 0x1f00000 ZUI 12.6; use 0x11f00000 for ZUI 14)",
    )
    ap.add_argument("--scan-file", type=Path, action="append", default=[], help="Scan text/config for forbidden tokens")
    ap.add_argument("--target-partition", action="append", default=[], help="Check partition name is not protected")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    results = validate_memory_map_file(args.memory_map)
    if args.boot_img:
        results.append(parse_and_validate_boot_header_v2(args.boot_img.read_bytes(), expect_dtb_addr=args.expect_dtb_addr))
    for sf in args.scan_file:
        is_cfg = sf.name.endswith("defconfig") or sf.name.endswith(".config")
        results.append(scan_forbidden_tokens(sf.read_text(encoding="utf-8"), is_config=is_cfg))
    if args.target_partition:
        results.append(validate_target_partitions(args.target_partition))

    failed = [r for r in results if not r.ok]
    for r in results:
        print(f"[{'PASS' if r.ok else 'FAIL'}] {r.name}: {r.detail}")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
