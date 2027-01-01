#!/usr/bin/env python3
"""Idempotently wire XNU_QCOM_USB_DEBUG=1 into UniXNU's scripts/build-xnu-4k-baseline.sh.

Leaves bootstrap pass (XNU_BOOTSTRAP=1) with XNU_QCOM_USB_DEBUG=0 so compile records
can be generated before libQcomXnuUsbDebug.a is built.
"""
import sys
from pathlib import Path

target = Path(sys.argv[1] if len(sys.argv) > 1 else 'scripts/build-xnu-4k-baseline.sh')
text = target.read_text()

if 'QCOM_USB_DEBUG=' in text:
    print(f'{target}: QCOM_USB_DEBUG already wired')
    raise SystemExit(0)

old_bsd = (
    'EXTRA_MAKE_ARGS+=("bsd_init.o_CFLAGS_ADD=-DXNU_SHENG_PMGR=$SHENG_PMGR '
    '-DXNU_VERIFIED_ROOT_PROBE=$OWNER_ROOT_PROBE -DXNU_OWNER_ROOT_AUDIT=$OWNER_ROOT_AUDIT '
    '-DXNU_OWNER_ROOT_TRUST=$OWNER_ROOT_TRUST -DXNU_ADRENO_FIRMWARE_PROBE=$ADRENO_FIRMWARE_PROBE '
    '-DXNU_ADRENO_PM4_PROBE=$ADRENO_PM4_PROBE -DXNU_SMMU4K_PROBE=$SMMU4K_PROBE '
    '-DXNU_CONSTANT_UPLOADS_PROBE=$CONSTANT_UPLOADS_PROBE '
    '-DXNU_NATIVE_LEGACY_DISPLAY=${XNU_NATIVE_LEGACY_DISPLAY:-0} '
    '-DXNU_NATIVE_OFFLINE_GPU=$NATIVE_OFFLINE_GPU")'
)
new_bsd = (
    'QCOM_USB_DEBUG=${XNU_QCOM_USB_DEBUG:-0}\n'
    'if [ "$QCOM_USB_DEBUG" != 0 ] && [ "$QCOM_USB_DEBUG" != 1 ]; then\n'
    '  echo \'XNU_QCOM_USB_DEBUG must be 0 or 1\' >&2\n'
    '  exit 1\n'
    'fi\n'
    'QCOM_USB_EFFECTIVE=0\n'
    'QCOM_USB_INCLUDE=""\n'
    'if [ "$QCOM_USB_DEBUG" = 1 ] && [ "$BOOTSTRAP" = 0 ]; then\n'
    '  QCOM_USB_EFFECTIVE=1\n'
    '  QCOM_USB_DIR="${UNIXNU_DEVICE:-$ROOT/..}/drivers/QcomXnuUsbDebug"\n'
    '  if [ -d "$ROOT/drivers/QcomXnuUsbDebug/include" ]; then\n'
    '    QCOM_USB_DIR="$ROOT/drivers/QcomXnuUsbDebug"\n'
    '  fi\n'
    '  QCOM_USB_INCLUDE="-I$QCOM_USB_DIR/include"\n'
    'fi\n'
    + old_bsd[:-2]
    + ' -DXNU_QCOM_USB_DEBUG=$QCOM_USB_EFFECTIVE $QCOM_USB_INCLUDE")'
)
if text.count(old_bsd) != 1:
    raise SystemExit(f'{target}: expected 1 bsd_init.o_CFLAGS_ADD anchor, found {text.count(old_bsd)}')
text = text.replace(old_bsd, new_bsd, 1)

old_link = '  KERNEL_EXTRA_ARCHIVES="$KERNEL_EXTRA_ARCHIVES ${XNU_EXTRA_LD_ARCHIVES:-}"\n'
new_link = (
    '  if [ "$QCOM_USB_EFFECTIVE" = 1 ]; then\n'
    '    QCOM_USB_ARCHIVE=${XNU_QCOM_USB_ARCHIVE:-$ROOT/.cache/qcom-usb-debug/libQcomXnuUsbDebug.a}\n'
    '    if [ ! -f "$QCOM_USB_ARCHIVE" ]; then\n'
    '      echo "XNU_QCOM_USB_DEBUG=1 but $QCOM_USB_ARCHIVE is missing; build the component first" >&2\n'
    '      exit 1\n'
    '    fi\n'
    '    KERNEL_EXTRA_ARCHIVES="$KERNEL_EXTRA_ARCHIVES -Wl,-force_load,$QCOM_USB_ARCHIVE"\n'
    '    KERNEL_ARCHIVE_DEPENDENCIES="$KERNEL_ARCHIVE_DEPENDENCIES $QCOM_USB_ARCHIVE"\n'
    '    QCOM_USB_STAMP=$ROOT/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/.qcom-usb-debug-mode\n'
    '    if [ "$(cat "$QCOM_USB_STAMP" 2>/dev/null || echo -)" != "$QCOM_USB_EFFECTIVE" ]; then\n'
    '      for object in pe_kprintf printf debug serial_console serial_general bootlog; do\n'
    '        rm -f "$ROOT/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/pexpert/DEVELOPMENT/$object.o" \\\n'
    '              "$ROOT/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/$object.o"\n'
    '      done\n'
    '      rm -f "$ROOT/build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/bsd_init.o"\n'
    '      printf \'%s\\n\' "$QCOM_USB_EFFECTIVE" > "$QCOM_USB_STAMP"\n'
    '    fi\n'
    '    for object in pe_kprintf.o printf.o debug.o serial_console.o serial_general.o bootlog.o; do\n'
    '      EXTRA_MAKE_ARGS+=("${object}_CFLAGS_ADD=-DXNU_QCOM_USB_DEBUG=1 $QCOM_USB_INCLUDE")\n'
    '    done\n'
    '  fi\n'
    + old_link
)
if text.count(old_link) != 1:
    raise SystemExit(f'{target}: expected 1 XNU_EXTRA_LD_ARCHIVES anchor, found {text.count(old_link)}')
text = text.replace(old_link, new_link, 1)

target.write_text(text)
print(f'{target}: patched QCOM_USB_DEBUG OK')
