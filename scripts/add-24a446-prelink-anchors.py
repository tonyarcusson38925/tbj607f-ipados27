#!/usr/bin/env python3
"""Idempotently add verified 24A446 XnuPrelink function anchors to fileset-24A446-symbols.json.

Covers the 24A446 native-kernel symbols left unmapped by XnuPrelink's automatic matcher
in Run #22 (25 total stubbed GOT slots; 8 of those 25 are resolved below, including
100% of com.apple.security.sandbox, com.apple.filesystems.apfs, IOGPUFamily,
AppleM2ScalerCSCDriver, IOAVFamily, IOHDCPFamily, and IOSurface):

  - _IOLockAlloc: 16 previously-fixed slots (kept idempotent here too)
  - _thread_tid: 5 kexts / 16 call sites (Run #22 launchd panic in sandbox iokit.cpp + APFS)
  - _vm_map_page_size: com.apple.iokit.IOGPUFamily (3 call sites)
  - _thread_set_allocation_name: com.apple.iokit.IOGPUFamily (4 call sites)
  - __ZN18IOMemoryDescriptor26ktraceEmitPhysicalSegmentsEv: com.apple.iokit.IOSurface (1 call site)
  - _get_system_inshutdown: com.apple.filesystems.apfs (1 GOT slot 0xfffffe000849f6a8;
    Run #28 matched it at 0xfffffff00b24efb8, Run #31 dropped it to _unixnu_fileset_unmapped
    raising stubbed functions 17->18)

Also ensures the verified 24A446 data anchor is present:
  - _vnop_listxattr_desc: 4 com.apple.filesystems.apfs vnodeopv_entry_desc slots
    (Run #24 dropped this from reference data names 237->236, leaving raw original
    offset 0x4894f10 which collided with native _zone_array+0x1c10 and aborted in
    _vfs_fsadd+0x364!)

All original VAs, sizes, and SHA-256 digests were computed via XnuPrelink's own
kc_image.Image + fileset_match.Side parser against iPadOS 27.0.1 24A446
kernelcache.release.ipad17 (SHA-256 38e6d9fa5f789b8228f4617ef4c6d2a3fd8ab564abdc9b62920f1db53fc1780a).
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

DEFAULT_FIXTURE = Path("kits/XnuPrelink/fixtures/fileset-24A446-symbols.json")

ANCHORS = [
    {
        "original": "0xfffffe000b4424c4",
        "original_size": 16,
        "original_sha256": "b113410a1cd6adc823c24b2b23af585cd9c7ccbcec8e9219693fa20f7c417cc8",
        "native_symbol": "_IOLockAlloc",
        "evidence": "Loads IOLockGroup and tail-calls lck_mtx_alloc_init (verified on TB-J607F 24A446 hardware).",
    },
    {
        "original": "0xfffffe000ad94128",
        "original_size": 16,
        "original_sha256": "486f0d0485670e933a6986389c215972ab15ae46a265bfa627f24f6f43ee3ab1",
        "native_symbol": "_thread_tid",
        "evidence": (
            "bti c; cbz x0, +8; ldr x0, [x0, #0x4f0]; ret (native reads thread_id at +0x5e8). "
            "Resolves 5 kexts / 16 call sites in 24A446: com.apple.security.sandbox (10, Run #22 panic "
            "from 0xfffffff00aa7bd74 in iokit.cpp right after /sbin/launchd load_machfile), "
            "com.apple.filesystems.apfs (2), AppleM2ScalerCSCDriver (2), IOAVFamily (1), IOHDCPFamily (1)."
        ),
    },
    {
        "original": "0xfffffe000ae14d08",
        "original_size": 32,
        "original_sha256": "5fb51dd740f43c93bdf2a80fe754b033423025c869862799b89c4b5b92f72325",
        "native_symbol": "_vm_map_page_size",
        "evidence": (
            "bti c; cbz x0, +12; ldrb w8, [x0, #0x2c]; b +8; mov w8, #14; mov w9, #1; lsl w0, w9, w8; ret "
            "(native reads page_shift at +0x44 and falls back to vm_page_shift). "
            "Called right after get_task_map in com.apple.iokit.IOGPUFamily (3 call sites)."
        ),
    },
    {
        "original": "0xfffffe000ad94e9c",
        "original_size": 84,
        "original_sha256": "15e9c81465efac6623f23e50ec9ccfe028aa75f4b8d009b2ad9962c2639727a8",
        "native_symbol": "_thread_set_allocation_name",
        "evidence": (
            "Reads current_thread()->tro (+0x150, PAC discriminator 0x6d42), swaps pointer at +0xc0 when "
            "new is NULL or old is NULL, and returns old. Identical sequence in native _thread_set_allocation_name. "
            "Resolves com.apple.iokit.IOGPUFamily (4 call sites)."
        ),
    },
    {
        "original": "0xfffffe000b4b6724",
        "original_size": 308,
        "original_sha256": "c378259811821b6a5a228380edfe89cab21a3f9a336cd1a4d34a3409a129d92a",
        "native_symbol": "__ZN18IOMemoryDescriptor26ktraceEmitPhysicalSegmentsEv",
        "evidence": (
            "Emits kdebug trace code 0x05410004 and checks vtable[0xa0] (getLength) against 2; "
            "native uses the exact same 0x05410004 trace code. Resolves com.apple.iokit.IOSurface (1 call site)."
        ),
    },
    {
        "original": "0xfffffe000b2725b4",
        "original_size": 16,
        "original_sha256": "d8a0036ce5b0b7582cc74b1e1160a6bbbb22d602941116199c59ef2d1a8fe4bc",
        "native_symbol": "_get_system_inshutdown",
        "evidence": (
            "bti c; adrp x8, 0xfffffe000b90a000; ldr w0, [x8, #0xb40]; ret (immediately precedes "
            "_get_system_inuserspacereboot at 0xfffffe000b2725c4; native reads _system_inshutdown at "
            "0xfffffff00b24efb8 in Run #28 and 0xfffffff00b24efc8 in Run #31). Resolves 1 "
            "com.apple.filesystems.apfs GOT slot (0xfffffe000849f6a8, fo=0x149b6a8) that Run #31 "
            "dropped to _unixnu_fileset_unmapped (stubbed functions 17->18)."
        ),
    },
]

DATA_ANCHORS = [
    {
        "original": "0xfffffe000b898f10",
        "native_symbol": "_vnop_listxattr_desc",
        "addend": 0,
        "evidence": (
            "struct vnodeop_desc whose vdesc_name (+8) points to the string \"vnop_listxattr\"; "
            "it follows vnop_read_desc in the descriptor table. Present in gts7xlwifi's 30-entry "
            "24A446 fixture but absent in CI's pinned 29-entry XnuPrelink checkout, causing Run #24 "
            "to leave 4 APFS vnodeopv_entry_desc slots at raw 0x4894f10 (_zone_array+0x1c10) and "
            "abort in _vfs_fsadd+0x364. Source: bsd/vfs/vnode_if.c."
        ),
    },
]


def _ensure_entries(
    entries: list[dict],
    desired: list[dict],
    kind: str,
    check_only: bool,
    check_sha: bool,
) -> tuple[list[str], list[str]]:
    by_sym = {e.get("native_symbol"): e for e in entries}
    by_orig = {e.get("original"): e for e in entries}
    added: list[str] = []
    missing: list[str] = []
    for anchor in desired:
        sym = anchor["native_symbol"]
        orig = anchor["original"]
        if sym in by_sym:
            existing = by_sym[sym]
            if existing.get("original") != orig or (
                check_sha and existing.get("original_sha256") != anchor["original_sha256"]
            ):
                raise SystemExit(f"ERROR: conflicting existing {kind} anchor for {sym}: {existing}")
            if not check_sha and existing.get("addend", 0) != anchor.get("addend", 0):
                raise SystemExit(f"ERROR: conflicting existing {kind} addend for {sym}: {existing}")
            continue
        if orig in by_orig:
            raise SystemExit(f"ERROR: conflicting existing {kind} anchor for {orig}: {by_orig[orig]}")
        if check_only:
            missing.append(f"{kind}:{sym}")
        else:
            entries.append(anchor)
            added.append(f"{kind}:{sym}")
    return added, missing


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "fixture",
        nargs="?",
        type=Path,
        default=DEFAULT_FIXTURE,
        help=f"Path to fileset-24A446-symbols.json (default: {DEFAULT_FIXTURE})",
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="Verify all anchors are present without modifying the file.",
    )
    args = parser.parse_args()

    path: Path = args.fixture
    data = json.loads(path.read_text(encoding="utf-8"))
    fn_added, fn_missing = _ensure_entries(data["functions"], ANCHORS, "func", args.check, True)
    data_added, data_missing = _ensure_entries(data.setdefault("data", []), DATA_ANCHORS, "data", args.check, False)
    added = fn_added + data_added
    missing = fn_missing + data_missing
    total = len(ANCHORS) + len(DATA_ANCHORS)

    if args.check:
        if missing:
            print("Missing anchors:", ", ".join(missing))
            return 1
        print(f"All {total} anchors already present in {path}")
        return 0

    if added:
        path.write_text(json.dumps(data, indent=1) + "\n", encoding="utf-8")
        print(f"Added {len(added)} anchor(s) to {path}: {', '.join(added)}")
    else:
        print(f"All {total} anchors already present in {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
