# TB-J607F UniXNU Device Skeleton & Bring-Up Components

**Lenovo XiaoXin Pad Plus 2021** (`TB-J607F`, Qualcomm SM7225 / `lagoon`, Adreno 619, 6 GB + 128 GB), targeting **iPadOS 27.0.1 (`24A446`, `arm64e` non-PAC, 4 KiB pages)**.

## Layout & Components

| Path | Description |
|---|---|
| [`board.toml`](file:///home/zhuhongxu/项目/tb607f-apple/device/board.toml) | UniXNU Format 2 board definition (`schema_version = 2`) |
| [`configs/tbj607f_ipados27_defconfig`](file:///home/zhuhongxu/项目/tb607f-apple/device/configs/tbj607f_ipados27_defconfig) | 4 KiB page, non-PAC `xnu-12377` defconfig baseline |
| [`memory-map.toml`](file:///home/zhuhongxu/项目/tb607f-apple/device/memory-map.toml) | 3 DRAM segments, hole `0x0_bcc00000..0x0_c0000000`, `cont_splash` `0xa0000000`, GICv3/timer INTIDs, boot header v2 offsets, safety invariants |
| [`scripts/assert_tbj607f.py`](file:///home/zhuhongxu/项目/tb607f-apple/device/scripts/assert_tbj607f.py) | Standalone pre-boot validator & regression suite (`--self-test`) |
| [`package/TouchBoard.h`](file:///home/zhuhongxu/项目/tb607f-apple/device/package/TouchBoard.h) | SM7225 QUPv3_0 SE2 SPI (`0x888000`), GCC (`0x100000`), TLMM (`0xf100000`), GPIO 21/22/45/46/56/57, 180° matrix & clock helpers (`TBJ607F_TOUCH_CS` default `1`, override `0`) |
| [`package/HimaxProtocol.h`](file:///home/zhuhongxu/项目/tb607f-apple/device/package/HimaxProtocol.h) / [`.c`](file:///home/zhuhongxu/项目/tb607f-apple/device/package/HimaxProtocol.c) | Pure-C Himax HX83102E zero-flash SPI protocol + watchdog check (no proprietary FW embedded) |
| [`package/TouchProbe.cpp`](file:///home/zhuhongxu/项目/tb607f-apple/device/package/TouchProbe.cpp) | XNU staged touch probe (`tbj607f-touch=1..5`) with patch `0033` balanced IRQ, stale flush, 2 s watchdog, and 1200 ms resume delay |
| [`package/HimaxProtocolTests.c`](file:///home/zhuhongxu/项目/tb607f-apple/device/package/HimaxProtocolTests.c) | Host unit tests for `HimaxProtocol.c` & `TouchBoard.h` (synthetic FW by default; optional real `Himax_firmware.bin` via `argv[1]`) |
| [`package/BacklightCore.h`](file:///home/zhuhongxu/项目/tb607f-apple/device/package/BacklightCore.h) / [`BacklightProbe.cpp`](file:///home/zhuhongxu/项目/tb607f-apple/device/package/BacklightProbe.cpp) | SGM37603/SGM37604 (`sgm-bl`) @ `i2c7` (`0x984000`, `0x36`, 12-bit `0..4096`) |
| [`package/BacklightCoreTests.c`](file:///home/zhuhongxu/项目/tb607f-apple/device/package/BacklightCoreTests.c) | Pure register-level host tests for `BacklightCore.h` |
| [`package/BootLog.c`](file:///home/zhuhongxu/项目/tb607f-apple/device/package/BootLog.c) | Persistent log writer targeting tail 32 MiB of LUN 0 `userdata` only |
| [`package/BootResetCore.h`](file:///home/zhuhongxu/项目/tb607f-apple/device/package/BootResetCore.h) / [`BootReset.c`](file:///home/zhuhongxu/项目/tb607f-apple/device/package/BootReset.c) | SM7225 SPMI v5 (`0xc440000`, cnfg `0xc40a000`) PM6350 PON reboot-to-fastboot helper + PSCI `SYSTEM_RESET` |
| [`package/LinkStubs.c`](file:///home/zhuhongxu/项目/tb607f-apple/device/package/LinkStubs.c) | Weak bring-up stubs matching `tbj607f_ipados27_defconfig` |

> **Touch CS discrepancy**: Vendor live DT records `himax_ts@1` (`CS=1`, default), while mainline DTS has `touch@0` (`CS=0`). Compile with `-DTBJ607F_TOUCH_CS=0` if Stage 4 probing requires CS0.

## Host Checks & Unit Tests

```bash
# TOML & safety assertions
python3 device/scripts/assert_tbj607f.py --self-test

# Himax HX83102E protocol + TouchBoard tests (both CS=1 and CS=0)
cc -std=c11 -Wall -Wextra -Werror -I device/package device/package/HimaxProtocolTests.c device/package/HimaxProtocol.c -o /tmp/hx_tests && /tmp/hx_tests
cc -std=c11 -Wall -Wextra -Werror -DTBJ607F_TOUCH_CS=0 -I device/package device/package/HimaxProtocolTests.c device/package/HimaxProtocol.c -o /tmp/hx_tests_cs0 && /tmp/hx_tests_cs0

# Backlight SGM37603/37604 register-level tests
cc -std=c11 -Wall -Wextra -Werror -I device/package device/package/BacklightCoreTests.c -o /tmp/bl_tests && /tmp/bl_tests

# Host syntax checks on pure C modules
clang -std=c11 -Wall -Wextra -fsyntax-only -I device/package device/package/HimaxProtocol.c device/package/LinkStubs.c
```

## Hard Safety Rules

1. **Never read `qfprom0`** (immediate TZ/XPU hard reset; keep GPU nodes free of `nvmem-cells`).
2. **Never enable or touch `icc_osm_l3`** (hard CrashDump).
3. **Never pass `vp9_sec_mode=1` to Venus** (immediate SoC hard reset without ramoops).
4. **Never modify `dtbo_a`, `persist`, `modemst1`, `modemst2`, `fsg`, or `fsc`**.
5. **Address UFS by LUN, never hardcoded `/dev/sdX`** (LUN4/LUN5 letters swap across boots).
6. **Never commit proprietary firmware, IPSWs, DMGs, Mach-Os, real MAC/BD addresses, or secrets**.
7. **Always test UEFI/boot images via `fastboot boot` first** (1 buffer per ABL session; do not flash `boot_a` prematurely).

See [PORTING-PLAN.md](file:///home/zhuhongxu/项目/tb607f-apple/PORTING-PLAN.md) for the Stage 0–5 roadmap.
