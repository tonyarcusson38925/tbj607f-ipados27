#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Generate the Apple Device Tree (ADT) binary for Lenovo TB-J607F + iPadOS 27.0.1 (24A446).

Derived from UniXNU-gauguin (scripts/make-gauguin-adt.py) and UniXNU-tb128fu
(scripts/make-tb128fu-adt.py), pinned to TB-J607F (SM7225 / lagoon) verified facts:
  - DRAM base 0x80000000, 3 segments (6,092 MiB usable, span 0x1_80000000, excl max 0x2_00000000)
  - DRAM hole 0x0_bcc00000..0x0_c0000000 (52 MiB) exported in /chosen/tbj607f-dram-holes
  - GICv3 distributor 0x17a00000/0x10000, redistributor 0x17a60000/0x100000, stride 0x20000
  - Timer 19,200,000 Hz, QCOM non-standard PPIs 1/2/3/0 -> INTIDs 17/18/19/16 (LEVEL_LOW)
  - CPU Affinity1 regs: 0x0..0x500 (6x Cortex-A55 'E') + 0x600..0x700 (2x Cortex-A77 'P')
  - Framebuffer cont_splash 0xa0000000 (reserved 0x2300000, active 0x927c00), 1200x2000 stride 4800
  - Target OS profile: ipados-27.0.1-24A446 (iPad17,3 / j820ap, board-id 12, chip-id 33090)
  - Safety: zero qfprom0 / icc_osm_l3 / vp9_sec_mode=1 references.
"""

from __future__ import annotations

import argparse
import os
import struct
import sys
import tempfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRIPTS_DIR = Path(__file__).resolve().parent
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import assert_tbj607f as tbj_assert  # noqa: E402

# Verified TB-J607F SM7225 hardware constants (docs/TBJ607F-HW-SPEC.md)
DRAM_BASE = 0x0_8000_0000
DRAM_SPAN_SIZE = 0x1_8000_0000        # 0x80000000..0x200000000 (6 GiB span)
DRAM_USABLE_SIZE = 0x1_7CC0_0000      # 3 measured segments sum (6,092 MiB)
DRAM_HOLE_BASE = 0x0_BCC0_0000
DRAM_HOLE_SIZE = 0x0_0340_0000        # ends at 0x0_c0000000

ARMIO_BASE = 0x1700_0000              # APSS window covering GICv3
ARMIO_SIZE = 0x0800_0000
GIC_DIST = 0x17A0_0000
GIC_DIST_SIZE = 0x0001_0000
GIC_REDIST = 0x17A6_0000
GIC_REDIST_SIZE = 0x0010_0000         # 8 cores x 0x20000
GIC_REDIST_STRIDE = 0x0002_0000
GIC_MAINT_INTID = 24
PMU_INTID = 21

TIMEBASE = 19_200_000
TIMER_INTID_SEC_PHYS = 17             # GIC_PPI 1 (LEVEL_LOW)
TIMER_INTID_NS_PHYS = 18              # GIC_PPI 2 (LEVEL_LOW)
TIMER_INTID_VIRT = 19                 # GIC_PPI 3 (LEVEL_LOW)
TIMER_INTID_HYP = 16                  # GIC_PPI 0 (LEVEL_LOW)

LITTLE_CPU_REGS = frozenset(range(0x000, 0x600, 0x100))
BIG_CPU_REGS = frozenset(range(0x600, 0x800, 0x100))
DEFAULT_CPU_REGS = "0,0x100,0x200,0x300,0x400,0x500,0x600,0x700"

FB_BASE = 0x0_A000_0000
FB_RESERVED_SIZE = 0x0230_0000
FB_ACTIVE_SIZE = 1200 * 2000 * 4      # 0x927c00
FB_WIDTH = 1200
FB_HEIGHT = 2000
FB_STRIDE = 4800
FB_ROTATION = 180

# iPadOS 27.0.1 (24A446) profile constants (refs/UniXNU/profiles/os/ipados-27.0.1-24A446/profile.toml)
DEFAULT_MODEL = "iPad17,3"
DEFAULT_TARGET_TYPE = "J820"
DEFAULT_COMPAT_CLASS = "J820AP"
DEFAULT_BOARD_ID = 12
DEFAULT_CHIP_ID = 33090               # 0x8142
DEFAULT_ROOT_UUID = "2F8E6EED-68D5-4261-B8A3-12571BAA2DD4"
DEFAULT_OWNED_MEM = 0x8000_0000       # 256 MiB initial bring-up window (fits below hole)


def adt_node(name: str, properties=(), children=()) -> bytes:
    """Serialize one Apple Device Tree node (32-byte key + u32 len + 4-byte padded value)."""
    props = [("name", name.encode("ascii") + b"\0"), *properties]
    out = bytearray(struct.pack("<II", len(props), len(children)))
    for key, data in props:
        kb = key.encode("ascii")
        if len(kb) > 31:
            raise ValueError(f"ADT property name exceeds 31 bytes: {key!r}")
        out += struct.pack("<32sI", kb, len(data))
        out += data + bytes((-len(data)) % 4)
    for child in children:
        out += child
    return bytes(out)


def parse_adt(buf: bytes, offset: int = 0) -> tuple[dict, int]:
    """Parse a serialized ADT node recursively for roundtrip verification."""
    if offset + 8 > len(buf):
        raise ValueError(f"truncated ADT node header at {offset:#x}")
    n_props, n_children = struct.unpack_from("<II", buf, offset)
    pos = offset + 8
    props: dict[str, bytes] = {}
    for _ in range(n_props):
        if pos + 36 > len(buf):
            raise ValueError(f"truncated ADT property header at {pos:#x}")
        raw_key, length = struct.unpack_from("<32sI", buf, pos)
        pos += 36
        key = raw_key.split(b"\0", 1)[0].decode("ascii")
        if pos + length > len(buf):
            raise ValueError(f"truncated ADT property value for {key!r} at {pos:#x}")
        props[key] = buf[pos : pos + length]
        pos += length + ((-length) % 4)
    children: list[dict] = []
    for _ in range(n_children):
        child, pos = parse_adt(buf, pos)
        children.append(child)
    return {"name": props.get("name", b"").rstrip(b"\0").decode("ascii"), "props": props, "children": children}, pos


def find_child(node: dict, name: str) -> dict | None:
    for c in node["children"]:
        if c["name"] == name:
            return c
    return None


def empty_nvram_proxy() -> list[tuple[str, bytes]]:
    """Fresh volatile CHRP NVRAM bank for upstream IODTNVRAM."""
    def header(name: bytes, size: int) -> bytearray:
        raw = bytearray(struct.pack("<BBH12s", 0x70, 0, size // 16, name))
        checksum = sum(raw)
        while checksum > 255:
            checksum = (checksum & 255) + (checksum >> 8)
        raw[1] = checksum
        return raw

    image = bytearray(8192)
    image[:16] = header(b"nvram", 32)
    image[32:48] = header(b"common", 16 + 2048)
    free_at = 32 + 16 + 2048
    image[free_at : free_at + 16] = header(b"free", len(image) - free_at)
    struct.pack_into("<I", image, 16, zlib.adler32(image[20:]))
    return [
        ("nvram-bank-size", struct.pack("<I", len(image))),
        ("nvram-bank-count", struct.pack("<I", 1)),
        ("nvram-current-bank", struct.pack("<I", 0)),
        ("nvram-proxy-data", bytes(image)),
    ]


def validate_cpu_regs(cpu_regs_str: str) -> list[int]:
    regs = [int(v.strip(), 0) for v in cpu_regs_str.split(",") if v.strip()]
    allowed = LITTLE_CPU_REGS | BIG_CPU_REGS
    if not regs or regs[0] != 0:
        raise ValueError("cpu-regs must be non-empty with boot CPU 0 first")
    if len(set(regs)) != len(regs) or len(regs) > 8:
        raise ValueError("cpu-regs must contain up to 8 distinct cores")
    if any(r not in allowed for r in regs):
        raise ValueError(f"cpu-regs must be in 0x0..0x700 Affinity1 steps, got {regs}")
    return regs


def build_tbj607f_adt(
    *,
    dram_size: int = DRAM_SPAN_SIZE,
    owned_memory_size: int | None = DEFAULT_OWNED_MEM,
    root_match_volume_uuid: str = DEFAULT_ROOT_UUID,
    unique_chip_id: int | None = None,
    chip_id: int = DEFAULT_CHIP_ID,
    board_id: int = DEFAULT_BOARD_ID,
    model: str = DEFAULT_MODEL,
    target_type: str = DEFAULT_TARGET_TYPE,
    compat_class: str = DEFAULT_COMPAT_CLASS,
    cpu_regs_str: str = DEFAULT_CPU_REGS,
    psci_method: str = "smc",
    packed_data_ramdisk: bool = True,
    data_ramdisk: bool = False,
    persistent_data: bool = False,
    trust_cache: bool = False,
    root_policies: bool = False,
    gpu_addon: bool = False,
    random_seed: bytes | None = None,
    text_fixups: tuple[str, ...] = (),
) -> bytes:
    """Build and return the serialized TB-J607F ADT binary."""
    if dram_size <= 0 or dram_size > DRAM_SPAN_SIZE:
        raise ValueError(f"dram_size {dram_size:#x} exceeds physical span {DRAM_SPAN_SIZE:#x}")
    if owned_memory_size is not None and (
        not 0x1000_0000 <= owned_memory_size <= 0x2_0000_0000 or owned_memory_size % 0x20_0000
    ):
        raise ValueError("owned_memory_size must be 256 MiB..8 GiB aligned to 2 MiB")
    if unique_chip_id is not None and not (0 < unique_chip_id < (1 << 64)):
        raise ValueError("unique_chip_id must fit in nonzero u64")
    if not (0 < chip_id < (1 << 32)):
        raise ValueError("chip_id must fit in nonzero u32")
    if psci_method not in ("smc", "hvc"):
        raise ValueError(f"invalid psci_method: {psci_method!r}")

    cpu_regs = validate_cpu_regs(cpu_regs_str)
    seed = random_seed if random_seed is not None else os.urandom(256)
    if len(seed) != 256:
        raise ValueError("random_seed must be exactly 256 bytes")

    cpus = [
        adt_node(
            f"cpu{idx}",
            [
                ("state", b"running\0" if idx == 0 else b"waiting\0"),
                ("reg", struct.pack("<I", reg)),
                ("device_type", b"cpu\0"),
                ("compatible", b"arm,cortex-a55\0" if reg in LITTLE_CPU_REGS else b"arm,cortex-a77\0"),
                ("cluster-type", b"E\0" if reg in LITTLE_CPU_REGS else b"P\0"),
                ("timebase-frequency", struct.pack("<I", TIMEBASE)),
            ],
        )
        for idx, reg in enumerate(cpu_regs)
    ]

    chosen_props: list[tuple[str, bytes]] = [
        ("random-seed", seed),
        ("osenvironment", b"main\0"),
        ("board-id", struct.pack("<I", board_id)),
        ("chip-id", struct.pack("<I", chip_id)),
        ("security-domain", struct.pack("<I", 1)),
        ("certificate-production-status", struct.pack("<I", 0)),
        ("effective-production-status-ap", struct.pack("<I", 0)),
        ("certificate-security-mode", struct.pack("<I", 1)),
        ("effective-security-mode-sep", struct.pack("<I", 1)),
        ("amfi-only-platform-code", struct.pack("<I", 1)),
        ("crypto-hash-method", b"sha2-384\0"),
        ("display-scale", struct.pack("<I", 2)),
        ("kernel-ctrr-to-be-enabled", struct.pack("<I", 0)),
        ("dram-base", struct.pack("<Q", DRAM_BASE)),
        ("dram-size", struct.pack("<Q", dram_size)),
        ("tbj607f-dram-holes", struct.pack("<QQ", DRAM_HOLE_BASE, DRAM_HOLE_SIZE)),
    ]
    if unique_chip_id is not None:
        chosen_props.append(("unique-chip-id", struct.pack("<Q", unique_chip_id)))
    if (data_ramdisk or packed_data_ramdisk) and not persistent_data:
        chosen_props.append(("ephemeral-storage", struct.pack("<I", 1)))
    if owned_memory_size is not None:
        chosen_props.append(("darwinboot-memory-size", struct.pack("<Q", owned_memory_size)))
    if root_match_volume_uuid:
        root_xml = (
            "<dict><key>IOProviderClass</key><string>IOMedia</string>"
            "<key>IOPropertyMatch</key><dict><key>UUID</key><string>"
            f"{root_match_volume_uuid.upper()}</string></dict></dict>\0"
        ).encode("ascii")
        chosen_props.append(("root-matching", root_xml))
    if text_fixups:
        chosen_props.append(("text-fixups", b"".join(t.encode("ascii") + b"\0" for t in text_fixups)))
    chosen_props.extend(empty_nvram_proxy())

    # Populate empty 16-byte placeholders directly on memory-map properties for DarwinBoot.
    mmap_props: list[tuple[str, bytes]] = []
    if data_ramdisk or packed_data_ramdisk:
        mmap_props.append(("PackedRAMDisk" if packed_data_ramdisk else "RAMDisk", bytes(16)))
    if trust_cache:
        mmap_props.append(("TrustCache", bytes(16)))
    if root_policies:
        mmap_props.append(("RootPolicies", bytes(16)))
    if gpu_addon:
        mmap_props.append(("GpuAddon", bytes(16)))

    max_vnodes = max(32768, ((owned_memory_size or (4 << 30)) // 65536) + 1024)

    root_children: list[bytes] = [
        adt_node(
            "chosen",
            chosen_props,
            [
                adt_node("memory-map", mmap_props),
                adt_node("manifest-properties"),
            ],
        ),
        adt_node("cpus", children=cpus),
    ]
    if len(cpus) > 1:
        root_children.append(
            adt_node(
                "psci",
                [
                    ("compatible", b"arm,psci-1.0\0"),
                    ("method", psci_method.encode("ascii") + b"\0"),
                ],
            )
        )
    root_children.extend(
        [
            adt_node(
                "defaults",
                [
                    ("sleep-disabled", struct.pack("<I", 1)),
                    ("vmm-present", struct.pack("<I", 1)),
                    ("kern.maxvnodes", struct.pack("<I", max_vnodes)),
                ],
            ),
            adt_node("options"),
            adt_node("filesystems", [("DoNotUseSEP", b"")]),
            adt_node(
                "buttons",
                [
                    ("compatible", b"buttons\0"),
                    ("device_type", b"buttons\0"),
                    ("button-names", b"hold\0voldown\0volup\0"),
                    ("home-button-type", struct.pack("<I", 2)),
                ],
            ),
            adt_node(
                "product",
                [
                    ("product-name", b"iPad (TB-J607F)\0"),
                    ("model", b"lenovo,tb-j607f\0"),
                    ("artwork-device-idiom", b"pad\0"),
                    ("artwork-display-gamut", b"sRGB\0"),
                    ("artwork-device-subtype", struct.pack("<I", 2000)),
                    ("artwork-scale-factor", struct.pack("<I", 2)),
                ],
            ),
            adt_node(
                "arm-io",
                [
                    ("device_type", b"arm-io\0"),
                    ("#address-cells", struct.pack("<I", 2)),
                    ("#size-cells", struct.pack("<I", 2)),
                    ("ranges", struct.pack("<QQQ", 0, ARMIO_BASE, ARMIO_SIZE)),
                ],
                [
                    adt_node(
                        "intc",
                        [
                            ("compatible", b"arm,gic-v3\0"),
                            ("interrupt-controller", b""),
                            ("#interrupt-cells", struct.pack("<I", 3)),
                            ("AAPL,phandle", struct.pack("<I", 1)),
                            (
                                "reg",
                                struct.pack(
                                    "<4Q",
                                    GIC_DIST - ARMIO_BASE,
                                    GIC_DIST_SIZE,
                                    GIC_REDIST - ARMIO_BASE,
                                    GIC_REDIST_SIZE,
                                ),
                            ),
                            ("redistributor-stride", struct.pack("<Q", GIC_REDIST_STRIDE)),
                            ("maint-intid", struct.pack("<I", GIC_MAINT_INTID)),
                            ("pmu-intid", struct.pack("<I", PMU_INTID)),
                        ],
                    ),
                    adt_node(
                        "timer",
                        [
                            ("compatible", b"arm,armv8-timer\0"),
                            ("clock-frequency", struct.pack("<I", TIMEBASE)),
                            ("interrupt-parent", struct.pack("<I", 1)),
                            (
                                "interrupts",
                                struct.pack(
                                    "<4I",
                                    TIMER_INTID_SEC_PHYS,
                                    TIMER_INTID_NS_PHYS,
                                    TIMER_INTID_VIRT,
                                    TIMER_INTID_HYP,
                                ),
                            ),
                        ],
                    ),
                    # UFS (0x01d84000) is below the arm-io window; present for class matching only.
                    adt_node("ufshc", [("compatible", b"qcom,sm6350-ufshc\0qcom,ufshc\0")]),
                    # Display framebuffer descriptor (cont_splash @ 0xa0000000).
                    adt_node(
                        "disp0",
                        [
                            ("compatible", b"lenovo,tb-j607f-panel\0simple-framebuffer\0"),
                            ("fb-base", struct.pack("<Q", FB_BASE)),
                            ("fb-reserved-size", struct.pack("<Q", FB_RESERVED_SIZE)),
                            ("fb-size", struct.pack("<Q", FB_ACTIVE_SIZE)),
                            ("width", struct.pack("<I", FB_WIDTH)),
                            ("height", struct.pack("<I", FB_HEIGHT)),
                            ("stride", struct.pack("<I", FB_STRIDE)),
                            ("format", b"a8r8g8b8\0"),
                            ("rotation", struct.pack("<I", FB_ROTATION)),
                        ],
                    ),
                ],
            ),
        ]
    )

    root_compat = f"{compat_class}\0lenovo,tb-j607f\0qcom,lagoon\0qcom,sm7225\0".encode("ascii")
    tree = adt_node(
        "device-tree",
        [
            ("model", model.encode("ascii") + b"\0"),
            ("target-type", target_type.encode("ascii") + b"\0"),
            ("compatible", root_compat),
            ("#address-cells", struct.pack("<I", 2)),
            ("#size-cells", struct.pack("<I", 2)),
        ],
        root_children,
    )
    return tree


def run_self_test() -> int:
    failures: list[str] = []

    def expect(label: str, cond: bool, detail: str = "") -> None:
        print(f"[{'PASS' if cond else 'FAIL'}] {label}" + (f": {detail}" if detail else ""))
        if not cond:
            failures.append(label)

    blob = build_tbj607f_adt(
        unique_chip_id=0x0011223344556677,
        random_seed=b"\x42" * 256,
        trust_cache=True,
    )
    expect("adt::aligned_4b", len(blob) % 4 == 0, f"len={len(blob)}")

    root, end_off = parse_adt(blob)
    expect("adt::roundtrip_exact_end", end_off == len(blob), f"end={end_off} len={len(blob)}")
    expect("adt::root_model", root["props"]["model"] == b"iPad17,3\0")
    expect("adt::root_target_type", root["props"]["target-type"] == b"J820\0")
    expect("adt::root_compat_j820ap", b"j820ap\0" in root["props"]["compatible"].lower())

    chosen = find_child(root, "chosen")
    assert chosen is not None
    expect("chosen::board_id_12", struct.unpack("<I", chosen["props"]["board-id"])[0] == 12)
    expect("chosen::chip_id_33090", struct.unpack("<I", chosen["props"]["chip-id"])[0] == 33090)
    expect("chosen::dram_base", struct.unpack("<Q", chosen["props"]["dram-base"])[0] == DRAM_BASE)
    expect("chosen::dram_size", struct.unpack("<Q", chosen["props"]["dram-size"])[0] == DRAM_SPAN_SIZE)
    hole_b, hole_s = struct.unpack("<QQ", chosen["props"]["tbj607f-dram-holes"])
    expect("chosen::dram_hole", hole_b == DRAM_HOLE_BASE and hole_s == DRAM_HOLE_SIZE, f"{hole_b:#x}+{hole_s:#x}")
    expect("chosen::root_uuid", DEFAULT_ROOT_UUID.encode() in chosen["props"]["root-matching"])
    mmap = find_child(chosen, "memory-map")
    expect("chosen::memory_map_packed", mmap is not None and "PackedRAMDisk" in mmap["props"] and "TrustCache" in mmap["props"])

    cpus = find_child(root, "cpus")
    assert cpus is not None
    expect("cpus::count_8", len(cpus["children"]) == 8)
    e_cores = [c for c in cpus["children"] if c["props"]["cluster-type"] == b"E\0"]
    p_cores = [c for c in cpus["children"] if c["props"]["cluster-type"] == b"P\0"]
    expect("cpus::cluster_6_plus_2", len(e_cores) == 6 and len(p_cores) == 2, f"E={len(e_cores)} P={len(p_cores)}")
    expect(
        "cpus::timebase_19_2mhz",
        all(struct.unpack("<I", c["props"]["timebase-frequency"])[0] == TIMEBASE for c in cpus["children"]),
    )
    expect("psci::present_smc", (find_child(root, "psci") or {}).get("props", {}).get("method") == b"smc\0")

    arm_io = find_child(root, "arm-io")
    assert arm_io is not None
    intc = find_child(arm_io, "intc")
    assert intc is not None
    gd, gds, gr, grs = struct.unpack("<4Q", intc["props"]["reg"])
    expect("intc::gicd", ARMIO_BASE + gd == GIC_DIST and gds == GIC_DIST_SIZE)
    expect("intc::gicr", ARMIO_BASE + gr == GIC_REDIST and grs == GIC_REDIST_SIZE)
    expect("intc::stride_0x20000", struct.unpack("<Q", intc["props"]["redistributor-stride"])[0] == GIC_REDIST_STRIDE)
    expect("intc::interrupt_controller", intc["props"].get("interrupt-controller") == b"")
    expect("intc::interrupt_cells_3", struct.unpack("<I", intc["props"]["#interrupt-cells"])[0] == 3)
    expect("intc::phandle_1", struct.unpack("<I", intc["props"]["AAPL,phandle"])[0] == 1)

    timer = find_child(arm_io, "timer")
    assert timer is not None
    expect("timer::freq_19_2mhz", struct.unpack("<I", timer["props"]["clock-frequency"])[0] == TIMEBASE)
    expect("timer::interrupt_parent_1", struct.unpack("<I", timer["props"]["interrupt-parent"])[0] == 1)
    expect("timer::qcom_intids_17_18_19_16", struct.unpack("<4I", timer["props"]["interrupts"]) == (17, 18, 19, 16))

    disp = find_child(arm_io, "disp0")
    assert disp is not None
    expect("disp0::fb_base", struct.unpack("<Q", disp["props"]["fb-base"])[0] == FB_BASE)
    expect("disp0::resolution", struct.unpack("<I", disp["props"]["width"])[0] == 1200 and struct.unpack("<I", disp["props"]["height"])[0] == 2000)
    expect("disp0::stride", struct.unpack("<I", disp["props"]["stride"])[0] == 4800)
    expect("disp0::fb_in_dram", tbj_assert.validate_allocation_range(FB_BASE, FB_RESERVED_SIZE).ok)

    # Safety: ensure zero forbidden tokens appear anywhere in generated ADT bytes.
    printable = blob.decode("latin1")
    expect("safety::no_forbidden_tokens", tbj_assert.scan_forbidden_tokens(printable).ok)

    # Negative check: out-of-range dram_size and bad cpu-regs rejected.
    bad_dram = False
    try:
        build_tbj607f_adt(dram_size=0x3_0000_0000)
    except ValueError:
        bad_dram = True
    expect("neg::reject_oversize_dram", bad_dram)

    bad_cpu = False
    try:
        build_tbj607f_adt(cpu_regs_str="1,0")
    except ValueError:
        bad_cpu = True
    expect("neg::reject_bad_boot_cpu", bad_cpu)

    # Temp file roundtrip write check
    with tempfile.TemporaryDirectory() as td:
        out_p = Path(td) / "kernel.macho.adt"
        out_p.write_bytes(blob)
        expect("file::write_roundtrip", out_p.read_bytes() == blob)

    if failures:
        print(f"\nADT SELF-TEST FAILED ({len(failures)}): {', '.join(failures)}", file=sys.stderr)
        return 1
    print("\nADT SELF-TEST PASSED (all checks green)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--self-test", action="store_true", help="Run roundtrip and invariant self-tests")
    ap.add_argument("--output", type=Path, default=ROOT / "build" / "tbj607f" / "boot" / "kernel.macho.adt")
    ap.add_argument("--dram-size", type=lambda v: int(v, 0), default=DRAM_SPAN_SIZE)
    ap.add_argument("--owned-memory-size", type=lambda v: int(v, 0), default=DEFAULT_OWNED_MEM)
    ap.add_argument("--root-match-volume-uuid", default=DEFAULT_ROOT_UUID)
    ap.add_argument(
        "--unique-chip-id",
        type=lambda v: int(v, 16),
        default=(int(os.environ["UNIXNU_UNIQUE_CHIP_ID"], 16) if os.environ.get("UNIXNU_UNIQUE_CHIP_ID") else None),
        help="Optional 8-byte hex ECID seed (or set UNIXNU_UNIQUE_CHIP_ID env var)",
    )
    ap.add_argument("--chip-id", type=lambda v: int(v, 0), default=DEFAULT_CHIP_ID)
    ap.add_argument("--board-id", type=lambda v: int(v, 0), default=DEFAULT_BOARD_ID)
    ap.add_argument("--model", default=DEFAULT_MODEL)
    ap.add_argument("--target-type", default=DEFAULT_TARGET_TYPE)
    ap.add_argument("--compat-class", default=DEFAULT_COMPAT_CLASS)
    ap.add_argument("--cpu-regs", default=DEFAULT_CPU_REGS)
    ap.add_argument("--psci-method", choices=("smc", "hvc"), default="smc")
    ap.add_argument("--packed-data-ramdisk", action="store_true", default=True)
    ap.add_argument("--no-packed-data-ramdisk", dest="packed_data_ramdisk", action="store_false")
    ap.add_argument("--data-ramdisk", action="store_true")
    ap.add_argument("--persistent-data", action="store_true")
    ap.add_argument("--trust-cache", action="store_true")
    ap.add_argument("--root-policies", action="store_true")
    ap.add_argument("--gpu-addon", action="store_true")
    ap.add_argument("--text-fixup", action="append", default=[])
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    blob = build_tbj607f_adt(
        dram_size=args.dram_size,
        owned_memory_size=args.owned_memory_size,
        root_match_volume_uuid=args.root_match_volume_uuid,
        unique_chip_id=args.unique_chip_id,
        chip_id=args.chip_id,
        board_id=args.board_id,
        model=args.model,
        target_type=args.target_type,
        compat_class=args.compat_class,
        cpu_regs_str=args.cpu_regs,
        psci_method=args.psci_method,
        packed_data_ramdisk=args.packed_data_ramdisk,
        data_ramdisk=args.data_ramdisk,
        persistent_data=args.persistent_data,
        trust_cache=args.trust_cache,
        root_policies=args.root_policies,
        gpu_addon=args.gpu_addon,
        text_fixups=tuple(args.text_fixup),
    )
    safety = tbj_assert.scan_forbidden_tokens(blob.decode("latin1"))
    if not safety.ok:
        sys.exit(f"SAFETY REFUSAL: {safety.detail}")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(blob)
    print(f"tbj607f ADT: {args.output} ({len(blob)} bytes, dram {args.dram_size:#x}, timebase {TIMEBASE})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
