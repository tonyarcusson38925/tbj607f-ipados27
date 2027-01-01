#!/usr/bin/env python3
"""Build the tablet's display-only adapter for the original 24A446 framebuffer ABI.

Adapted from UniXNU-sheng 9a69dc2de2a8aade744b2187693e9c69c03625a0,
BSD-2-Clause-Patent, Copyright (c) 2026 UniXNU contributors.
Apollo's existing no-PAC rewrite runs after prelink. No SM8550 board drivers.
"""
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
sys.path.insert(0,str(Path.cwd()/'scripts'))
from kernel_target import ARCH, IOS_VERSION, TRIPLE
# The OS profile's build selects the class fixtures: the reviewed iPadOS 27 ones, or the macOS 27.3 ones that
# gen-board-abi.py writes from the symbols of the macOS collection.
BUILD = os.environ.get('UNIXNU_IPSW_BUILD') or '24A446'
MACOS = os.environ.get('UNIXNU_XNU_TARGET') == 'macosx'
if ARCH != 'arm64e' or IOS_VERSION.split('.')[0] != '27' or BUILD != '24A446' or MACOS:
    raise SystemExit('This Legacy display builder supports arm64e iPadOS 27 (24A446) and macOS 27.3 (26C5035r).')
ROOT = Path.cwd()
OUT = ROOT / 'build/native-legacy-display'
OUT.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))
DEVICE = Path(os.path.realpath(ROOT / 'kits/tbj607f')).parent
ABI_PATH = DEVICE/'package/display27/legacy-display-24A446.json'
abi = json.loads(ABI_PATH.read_text())
original = next((p/'ipsw'/BUILD/'kernelcache.decompressed' for p in ROOT.parents if (p/'ipsw'/BUILD/'kernelcache.decompressed').is_file()),None)
if original is None or hashlib.sha256(original.read_bytes()).hexdigest()!=abi['kernelcache_sha256']:
    raise SystemExit('Original collection differs from the display fixture')
# IOService's vtable length in this kernel and the pure-virtual target of the collection: fixed for iPadOS 27, recorded
# in the fixture for macOS.
BASE = abi.get('base_slots', 168)
slide = int(abi['collection_slide'], 16)
# Original targets are fixed collection addresses. XnuPrelink recomputes the
# BTI/B adapter displacement after placing native text; no prior build is needed.
slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
D, R, N = abi['display'], abi['request'], abi.get('notify', {})


def run(cmd, **kw):
    return subprocess.check_output([str(x) for x in cmd], timeout=300, **kw)


def require(v, why):
    if not v:
        raise SystemExit(why)


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


# The imported fixture originally named the MetaClass destructor as the
# instance D2. Qualify the actual instance chain independently of virtual slots:
# Legacy D2 -> IOMobileFramebuffer D2 -> original IOService D2 (tombstone).
# Addresses/bytes are from the SHA-bound 24A446 collection, XNU 12377.121.6.
from kc_image import Image
collection = Image(original.read_bytes())
family = Image(collection.data, collection.entries['com.apple.iokit.IOMobileGraphicsFamily'][1])
require(int(abi['bindings']['__ZN25IOMobileFramebufferLegacyD2Ev'],16)==0xfffffe000a288cac,
        'Instance destructor must not name the MetaClass destructor')
require(family.read(0xfffffe000a288cac,8).hex()=='5f2403d543e3ff17',
        'Legacy instance destructor branch changed')
require(family.read(0xfffffe000a2819bc,8).hex()=='5f2403d508600014',
        'Framebuffer instance destructor branch changed')
require(family.read(0xfffffe000a2999e0,16).hex()=='9106ffd031020d91300240f9110a1fd7',
        'IOService destructor import stub changed')
require(collection.fixups().get(0xfffffe000836b340)==(0xfffffe000b46c2d0,1,0,0,1),
        'IOService destructor import changed')
kernel = Image(collection.data,collection.entries['com.apple.kernel'][1])
require(kernel.read(0xfffffe000b46c2d0,16).hex()=='5f2403d508008092080000f9c0035fd6',
        'Original IOService instance destructor changed')


def discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 with the fixed key, modulo 0xffff, plus one."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)
    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m; rounds(2); v[0] ^= m
    b = len(data) << 56 & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xff; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


# Prototypes of the original slots the owned backend overrides or calls; every other slot is an opaque dispatch target.
PROTOTYPES = {
    'isMainDisplay': 'bool isMainDisplay()', 'getDotPitch': 'IOReturn getDotPitch(uint32_t *)',
    'supportedFrameInfo': 'IOReturn supportedFrameInfo(uint32_t,uint32_t *,char *,uint32_t *)=0',
    'getDisplayDimensions': 'void getDisplayDimensions(uint32_t *,uint32_t *)', 'startHardware': 'bool startHardware()',
    'kickSwapQueue': 'void kickSwapQueue()', 'completeCurrentSwap': 'void completeCurrentSwap()',
    'validateSwap': 'bool validateSwap(const OriginalLegacySwapRequest *)',
    'getRefreshAttributes': 'bool getRefreshAttributes(uint64_t *,bool)',
    'collectCompletionReports': 'IOReturn collectCompletionReports(uint32_t,void *,uint32_t *,uint32_t)=0',
    'applyStateRequest': 'int applyStateRequest(OriginalLegacyStateRequest *,bool)',
    # Slot 366: swap_wait_gated calls it (this only, result logged) after a swap waited 5 s, then cancels its own queue (slot 367).
    'cancelSwapsAfterTimeout': 'bool cancelSwapsAfterTimeout()',
    # Slot 316 initializes optional family state and returns void; x0 is not an IOSurface result.
    'create_default_fb_surface': 'void create_default_fb_surface()'}
# A macOS fixture carries its own prototypes (the reference labels plus the family hooks it implements).
PROTOTYPES = abi.get('prototypes', PROTOTYPES)
by_slot = {slot: name for name, slot in abi['methods'].items()}
PURE_TARGET = int(abi['pure_target'], 16) if 'pure_target' in abi else slots[214][0]
pure = {i for i, (t, _) in enumerate(slots) if t == PURE_TARGET}
renames = []
for base, (name, suffix) in abi['names'].items():
    mangled = f'_ZN25IOMobileFramebufferLegacy{len(name)}{name}{suffix}'
    slot = abi['methods'].get(base) or int(base[len('opaque'):])
    require(discriminator(mangled) == slots[slot][1], f'Reviewed name {name} has the diversity of slot {slot}')
    renames.append(f'#define {base} {name}\n')
leaves = ' '.join(f'LEAF({i})' for i in abi['leaves'])
# The macOS family's swap request and notification fields (gen-board-abi.py); the iPadOS header has none of them.
MACOS_CONSTANTS = ('#define NATIVE_LEGACY_MACOS 1\n'
    f"static constexpr unsigned kLegacyCurrentSwap={D['current']};\n"
    f"static constexpr unsigned kRequestDropReasons={R.get('drop_reasons', 0)},kRequestSwapInfoA={R.get('swap_info_a', 0)},kRequestSwapInfoB={R.get('swap_info_b', 0)};\n"
    f"static constexpr unsigned kLegacySwapInfoTime={D.get('swap_info_time', 0)},kLegacySwapInfoHeld={D.get('swap_info_held', 0)};\n"
    f"static constexpr unsigned kNotifyAsyncReference={N.get('async_reference', 0)},kNotifyMask={N.get('mask', 0)},kNotifyLastTime={N.get('last_time', 0)};\n"
    ) if MACOS else ''
header = f'''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Opaque ABI storage for the original iPadOS 27 (24A446) class, generated from {ABI_PATH.name}. Each original slot is declared
// under a name whose pointer-authentication discriminator is the original slot's diversity (the names below), so original
// callers authenticate the owned subclass's entries. Only qualified base prototypes may be called from source.
#pragma once
#include <IOKit/IOService.h>
#include <libkern/libkern.h>
extern "C" OSObject *native_legacy_default_surface_create(OSObject *,uint32_t,uint32_t);
struct OriginalLegacySwapRequest;
struct OriginalLegacyStateRequest {{uint32_t skipRequested,requested,skipPowered,powered;uint8_t changed;uint8_t pad[11];}};
static constexpr unsigned kLegacyVsyncClients={D['vsync_clients']};
static constexpr unsigned kRequestRect0={R['rect0']},kRequestRect1={R['rect1']},kRequestMasks={R['masks']},kRequestOptions={R['options']},kRequestDims={R['dims']},kRequestSurfaces={R['surfaces']},kRequestNext={R['next']};
#define NATIVE_LEGACY_LEAVES(LEAF) {leaves}
#define NATIVE_LEGACY_DEFAULT_SURFACE 1
#define NATIVE_LEGACY_CANCEL_SWAPS 1
{MACOS_CONSTANTS}static constexpr unsigned kLegacyDefaultSurface={D['default_surface']};
{''.join(renames)}class IOMobileFramebufferLegacy : public IOService {{
 OSDeclareAbstractStructors(IOMobileFramebufferLegacy)
 unsigned char originalPrivate[{abi['instance_size']}-sizeof(IOService)];
public:
 bool installDefaultSurface(uint32_t width,uint32_t height) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  OSObject *root=nullptr,*surface=nullptr;
  memcpy(&surface,self+kLegacyDefaultSurface,sizeof(surface));
  if(surface)return true;
  memcpy(&root,self+{D['surface_root']},sizeof(root));
  if(!root)return false;
  surface=native_legacy_default_surface_create(root,width,height);
  if(!surface)return false;
  // Transfer the factory reference to the family; its stop path releases this field.
  memcpy(self+kLegacyDefaultSurface,&surface,sizeof(surface));
  return true;
 }}
 void installBootDimensions(uint32_t width,uint32_t height) {{
  memcpy(reinterpret_cast<unsigned char *>(this)+{D['width']},&width,4);memcpy(reinterpret_cast<unsigned char *>(this)+{D['height']},&height,4);
 }}
 const OriginalLegacySwapRequest *pendingSwapRequest() const {{
  const OriginalLegacySwapRequest *request=nullptr;
  memcpy(&request,reinterpret_cast<const unsigned char *>(this)+{D['head']},sizeof(request));return request;
 }}
 const OriginalLegacySwapRequest *queuedAfter(const OriginalLegacySwapRequest *request) const {{
  if(!request)return nullptr;
  const OriginalLegacySwapRequest *next=nullptr;
  memcpy(&next,reinterpret_cast<const unsigned char *>(request)+kRequestNext,sizeof(next));return next;
 }}
 // Tail queue: head {D['head']}, tail pointer {D['tail']}, each request's next {R['next']} and previous-link {R['prev']}; the head moves
 // to the current-swap slot {D['current']} for the original completion body.
 bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *request) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  auto bytes=reinterpret_cast<const unsigned char *>(request);
  const void *current=nullptr,*head=nullptr,*tail=nullptr,*next=nullptr,*previous=nullptr;
  memcpy(&current,self+{D['current']},8);memcpy(&head,self+{D['head']},8);memcpy(&tail,self+{D['tail']},8);
  if(!request || current || head!=request)return false;
  memcpy(&next,bytes+{R['next']},8);memcpy(&previous,bytes+{R['prev']},8);
  if(previous!=self+{D['head']})return false;
  if(next) {{
   const void *link=self+{D['head']};
   memcpy(const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(next))+{R['prev']},&link,8);
  }} else if(tail!=bytes+{R['next']})return false;
  memcpy(self+{D['current']},&request,8);
  if(next) {{memcpy(self+{D['head']},&next,8);}}
  else {{const void *empty=nullptr,*emptyTail=self+{D['head']};memcpy(self+{D['head']},&empty,8);memcpy(self+{D['tail']},&emptyTail,8);}}
  return true;
 }}
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 void systemWillShutdown(IOOptionBits) override;
 IOService *probe(IOService *,SInt32 *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn newUserClient(task_t,void *,UInt32,IOUserClient **) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
'''
for i in range(BASE, len(slots)):
    if i in by_slot:
        header += f' virtual {PROTOTYPES[by_slot[i]]};\n'
    elif i in pure:
        header += f' virtual __attribute__((noreturn)) void opaque{i}()=0;\n'
    else:
        header += f' virtual __attribute__((deprecated("Unclassified ABI: never call from source"))) void opaque{i}();\n'
header += f'}};\nstatic_assert(sizeof(IOMobileFramebufferLegacy)=={abi["instance_size"]},"Actual original instance extent");\n'
(OUT / 'OriginalLegacyFramebufferABI.h').write_text(header)
r = json.loads((ROOT/'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
def _compile(source, output, extra=(), c_mode=False):
    a = r['arguments']; command = []; i = 0
    while i < len(a):
        v = a[i]
        if v == r['file']:
            command.append(str(source))
        elif v == '-o':
            command += ['-o', str(output)]; i += 1
        elif v in ('-MF', '-MT', '-MJ'):
            i += 1
        elif v == '-Xclang' and i + 1 < len(a) and a[i + 1].startswith('-W'):
            i += 1
        elif c_mode and v == '-xc++':
            command.append('-xc')
        elif c_mode and v.startswith('-std='):
            command.append('-std=gnu11')
        elif c_mode and v in ('--driver-mode=g++', '-fsized-deallocation', '-fc++-static-destructors=none', '-fapple-kext', '-DLIBKERNCPP'):
            pass
        elif c_mode and v == '-D' and i + 1 < len(a) and a[i + 1] == 'LIBKERNCPP':
            i += 1
        elif not v.startswith('-W'):
            command.append(v)
        i += 1
    warnings = ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-c99-designator',
                '-Wno-missing-designated-field-initializers']
    if not c_mode:
        warnings += ['-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-Wno-unnecessary-virtual-specifier']
    command += warnings + ['-mgeneral-regs-only', '-I', str(ROOT / '.cache/xnu-work/osfmk'),
                            '-I', str(OUT), '-I', str(DEVICE / 'drivers/GopFramebuffer27')]
    run(command + list(extra), cwd=r['directory'])
    from kernel_target import check_object
    check_object(output.read_bytes(), source.name)


QCA_BT=DEVICE/'drivers/QcaBluetooth'
def compile_cpp(source, output, extra=()):
    _compile(source, output, extra, c_mode=False)


def compile_c(source, output, extra=()):
    _compile(source, output, extra, c_mode=True)


def compile_bsd(source, output, extra=()):
    """A C source that needs BSD's private headers: with the command of bsd/kern/kern_exec.c."""
    record = json.loads((ROOT/'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/kern_exec.o.json').read_text().strip().rstrip(','))
    command, words = [], iter(record['arguments'])
    for word in words:
        if word.endswith('/kern/kern_exec.c'):
            command.append(str(source))
        elif word in ('-o', '-MF', '-MT', '-MJ'):
            next(words)
        elif word not in ('-MD', '-MMD', '-MP') and not word.startswith('-W'):
            command.append(word)
    run(command + ['-Wall', '-Werror', '-Wno-unused-parameter', '-Wno-c99-designator', *extra, '-o', str(output)], cwd=record['directory'])
    from kernel_target import check_object
    check_object(output.read_bytes(), source.name)


source=DEVICE/'drivers/GopFramebuffer27/NativeLegacyDisplay.cpp'
if hashlib.sha256(source.read_bytes()).hexdigest()!='bf83ef6874a21d90cfa4c73b48269810d82990f06216a7a645af1ffcd37c39ba':
    raise SystemExit('Unexpected GopFramebuffer backend source')
# The firmware GOP is already the active primary display. In 24A446 the
# original swap_submit drops valid swaps (returning success) when requested=0.
# The shared backend only announces powered=1, skipping requested entirely.
# Keep this board correction in the generated copy: core sources are reset by
# feed preparation. The original source hash above pins the replacement input.
backend_source=source
backend=source.read_text()
old_request='OriginalLegacyStateRequest request={1,0,0,1,1,{}};'
require(backend.count(old_request)==1,'Firmware state announcement changed')
backend=backend.replace(old_request,
    'OriginalLegacyStateRequest request={0,1,0,1,1,{}};')
backend=backend.replace('with only the powered word named.',
    'with requested and powered named for the active firmware GOP (Apollo correction).')
source=OUT/'NativeLegacyDisplay.cpp'
source.write_text(backend)
compile_cpp(source,OUT/'NativeLegacyDisplay.o')



def macho(data):
    """Load commands, segments and sections of an arm64e relocatable object."""
    magic, cpu, _, _, count = struct.unpack_from('<5I', data)
    require(magic == 0xfeedfacf and cpu == 0x100000c, 'arm64 Mach-O object')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', data, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', data, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', data, at + 32)
                sections.append({'name': data[at:at + 16].rstrip(b'\0').decode(), 'va': va, 'size': length,
                                 'fileoff': fileoff, 'command_offset': at})
            segments.append({'sections': sections})
        offset += size
    return {'commands': commands, 'segments': segments}


def stage_touch(sdk_headers):
    """Compile the opt-in digitizer and bind it to the verified original HID family."""
    touch = DEVICE / 'package/touch27'
    fixture = touch / 'hid-device-24A446.json'
    hid_abi = json.loads(fixture.read_text())
    require(hid_abi['kernelcache_sha256'] == abi['kernelcache_sha256'] and
            int(hid_abi['collection_slide'], 16) == slide, 'Matched HID collection and slide')
    hid_slots = [(int(target, 16), int(div, 16)) for target, div in hid_abi['slots']]
    require(len(hid_slots) == 207 and int(hid_abi['instance_size'], 16) == 0xd0, 'Expected IOHIDDevice ABI')
    original_fixups = collection.fixups()
    original_table = int(hid_abi['vtable'], 16)
    for index, (target, diversity) in enumerate(hid_slots):
        entry = original_fixups.get(original_table + 8 * index)
        require(entry and entry[:4] == (target, 1, 0, diversity), f'Original IOHIDDevice slot {index}')

    sdk_header = sdk_headers / 'HIDDriverKit/IOHIDDevice.h'
    require(sdk_header.is_file(), 'Missing generated SDK HIDDriverKit/IOHIDDevice.h')
    source = ROOT / 'refer/IOHIDFamily'
    includes = OUT / 'hid-include'
    header_sources = []
    for directory, path in (('IOHIDFamily', 'IOKit/hid'), ('IOHIDSystem/IOKit/hidsystem', 'IOKit/hidsystem')):
        target = includes / path
        target.mkdir(parents=True, exist_ok=True)
        for header in sorted((source / directory).glob('*.h')):
            (target / header.name).write_bytes(header.read_bytes())
            header_sources.append(header)
    require((includes / 'IOKit/hid/IOHIDDevice.h').is_file(), 'Missing pinned IOHIDFamily sources')
    graphics = Path(run(['xcrun','--sdk','macosx','--show-sdk-path'],text=True).strip())/'System/Library/Frameworks/Kernel.framework/Headers/IOKit/graphics'
    (includes/'IOKit/graphics').mkdir(exist_ok=True)
    for name in ('IOGraphicsTypes.h','IOGraphicsTypesPrivate.h'):
        if (graphics/name).is_file():(includes/'IOKit/graphics'/name).write_bytes((graphics/name).read_bytes())
    hid_src, publish_src = touch / 'ApolloTouchHid.cpp', touch / 'T970TouchPublish27.cpp'
    hid_obj, publish_obj = OUT / 'ApolloTouchHid.o', OUT / 'T970TouchPublish27.o'
    compile_cpp(hid_src, hid_obj, ('-I', str(includes), '-I', str(ROOT / 'build/storage-abi/include'),
                                   '-idirafter', str(sdk_headers), '-Wno-deprecated-declarations'))
    compile_cpp(publish_src, publish_obj)

    data = hid_obj.read_bytes()
    hid_image = macho(data)
    symbol_table = next(p for c, p, _ in hid_image['commands'] if c == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', data, symbol_table + 8)
    hid_symbols = []
    for i in range(count):
        ix, kind, _, _, address = struct.unpack_from('<IBBHQ', data, sy + 16 * i)
        start = strings + ix
        hid_symbols.append((data[start:data.index(b'\0', start)].decode(), kind, address))
    table = next(address for name, _, address in hid_symbols if name == '__ZTV14ApolloTouchHid')
    section = next(s for seg in hid_image['segments'] for s in seg['sections']
                   if s['va'] <= table < s['va'] + s['size'])
    rel, count = struct.unpack_from('<2I', data, section['command_offset'] + 56)
    entries = {}
    for i in range(count):
        offset, bits = struct.unpack_from('<2I', data, rel + 8 * i)
        if (bits >> 28, bits >> 25 & 3, bits >> 27 & 1) == (11, 3, 1):
            word, = struct.unpack_from('<Q', data, section['fileoff'] + offset)
            entries[section['va'] + offset] = (hid_symbols[bits & 0xffffff][0], word)
    bindings = {name: int(address, 16) + slide for name, address in hid_abi['bindings'].items()}
    slots_by_name = {}
    for index, (_, diversity) in enumerate(hid_slots):
        entry = entries.get(table + 16 + 8 * index)
        require(entry and entry[1] >> 63 == 1 and entry[1] >> 48 & 7 == 1 and
                entry[1] >> 32 & 0xffff == diversity, f'Owned HID vtable slot {index}')
        if '11IOHIDDevice' in entry[0]:
            require(slots_by_name.setdefault(entry[0], index) == index, 'Unique IOHIDDevice virtual import')
    for name, kind, _ in hid_symbols:
        if kind != 1 or '11IOHIDDevice' not in name or name in bindings:
            continue
        matches = [slots_by_name[name]] if name in slots_by_name else [
            i for i, (_, div) in enumerate(hid_slots) if div == discriminator(name[1:])]
        require(len(matches) == 1, f'Unique original HID import for {name}')
        address = hid_slots[matches[0]][0]
        require(address not in {target for i, (target, _) in enumerate(slots) if i in pure},
                f'Concrete original HID import for {name}')
        bindings[name] = address + slide

    text, addresses = '.text\n.p2align 2\n', ''
    data_symbols = {'__ZN11IOHIDDevice10gMetaClassE', '__ZTV11IOHIDDevice'}
    for name, address in sorted(bindings.items()):
        if name in data_symbols:
            addresses += f'.globl {name}\n.set {name}, {address:#x}\n'
        else:
            addresses += f'.globl {name}.original\n.set {name}.original, {address:#x}\n'
            text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    objects = [publish_obj]
    for stem, asm in (('hid-bindings', text), ('hid-addresses', addresses)):
        source_file, output = OUT / (stem + '.S'), OUT / (stem + '.o')
        source_file.write_text(asm)
        run([r['arguments'][0], '-target', TRIPLE, '-c', source_file, '-o', output])
        objects.append(output)
    late = OUT / 'ApolloTouchHid.late.o'
    run([shutil.which('llvm-objcopy'), '--remove-section=__DATA,__mod_init_func',
         '--globalize-symbol=__GLOBAL__sub_I_ApolloTouchHid.cpp', hid_obj, late])
    objects.append(late)
    header_sources.extend(sorted((sdk_headers / 'HIDDriverKit').glob('*.h')))
    return objects, [fixture, hid_src, publish_src, *sorted(touch.glob('*.h')), *header_sources]


obj = OUT / 'NativeLegacyDisplay.o'
raw = obj.read_bytes()
image = macho(raw)
st = next(p for c, p, _ in image['commands'] if c == 2)
sy, count, strings, _ = struct.unpack_from('<4I', raw, st + 8)
symbols = []
for i in range(count):
    ix, kind, section, _, va = struct.unpack_from('<IBBHQ', raw, sy + i * 16)
    symbols.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), va, kind))
vtable = next(va for name, va, _ in symbols if name == '__ZTV19NativeLegacyDisplay')
entries = {}
for segment in image['segments']:
    for sec in segment['sections']:
        if sec['va'] <= vtable < sec['va'] + sec['size']:
            ro, rc = struct.unpack_from('<2I', raw, sec['command_offset'] + 56)
            for i in range(rc):
                offset, bits = struct.unpack_from('<2I', raw, ro + i * 8)
                # extern, 8 bytes, ARM64_RELOC_AUTHENTICATED_POINTER
                if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                    word = struct.unpack_from('<Q', raw, sec['fileoff'] + offset)[0]
                    entries[sec['va'] + offset] = (symbols[bits & 0xffffff][0], word)
compiled = [entries.get(vtable + 16 + i * 8) for i in range(len(slots))]
require(all(compiled) and vtable + 16 + len(slots) * 8 not in entries, f'Exact owned {len(slots)}-entry vtable')
for i, (name, word) in enumerate(compiled):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
            f'Slot {i} ({name}) signed with IA, address diversity and the original diversity {slots[i][1]:#x}')
family = range(*(int(x, 16) for x in abi['family_text'])) if 'family_text' in abi else range(0xfffffe000a27c000, 0xfffffe000a29a000)
bindings = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
owned, native = [], []
for i, (name, _) in enumerate(compiled):
    if name.startswith(('__ZN19NativeLegacyDisplay', '__ZNK19NativeLegacyDisplay')):
        owned.append(i)
    elif '25IOMobileFramebufferLegacy' in name:
        require(i not in pure, f'No unresolved original abstract target at slot {i}')
        require(bindings.get(name, slots[i][0] + slide) == slots[i][0] + slide, 'One original address per name')
        bindings[name] = slots[i][0] + slide
    else:
        require(i < BASE and slots[i][0] not in family, f'Slot {i} ({name}) is inherited unchanged by the original family')
        native.append(i)
require(pure <= set(owned), 'Every original abstract slot is implemented by the owned backend')
undefined = {n for n, _, k in symbols if k == 1 and 'IOMobileFramebufferLegacy' in n}
require(undefined <= set(bindings), 'Every original-class import is bound: ' + ', '.join(sorted(undefined - set(bindings))))

asm = OUT / 'original-bindings.S'
# Absolute symbols get no fixup: a pointer to one is neither signed nor moved. Every original function is therefore reached through
# an owned stub in kernel text (the vtable signs and moves it like any native code), whose branch lands on the original. Data
# symbols are reached through GOT entries, which keep their absolute value.
DATA = {'__ZN25IOMobileFramebufferLegacy10gMetaClassE', '__ZTV25IOMobileFramebufferLegacy'}
text, addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(bindings.items()):
    target = f'{va:#x}'
    if name in DATA:
        # Reached through GOT entries: plain pointers that the emitter does not move.
        addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        # The absolute target lives in the other object, so the branch stays a relocation the linker resolves.
        addresses += f'.globl {name}.original\n.set {name}.original, {target}\n'
        text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
asm.write_text(text)
(OUT / 'original-addresses.S').write_text(addresses)

import shutil
os.environ['PATH'] += os.pathsep + '/opt/homebrew/opt/llvm/bin'
for filename in ('original-bindings','original-addresses'):
    run([r['arguments'][0],'-target',TRIPLE,'-c',OUT/(filename+'.S'),'-o',OUT/(filename+'.o')])
late=OUT/'NativeLegacyDisplay.late.o'
run([shutil.which('llvm-objcopy') or '/usr/bin/llvm-objcopy','--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_NativeLegacyDisplay.cpp',obj,late])
gop_source=DEVICE/'drivers/GopFramebuffer27/NativeGOPPresenter.cpp'
gop_obj=OUT/'NativeGOPPresenter.o'
gop_late=OUT/'NativeGOPPresenter.late.o'
compile_cpp(gop_source,gop_obj)
run([shutil.which('llvm-objcopy') or '/usr/bin/llvm-objcopy','--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_NativeGOPPresenter.cpp',gop_obj,gop_late])
for filename in ('T970Display27','T970Support27'):
    compile_cpp(DEVICE/'package/display27'/(filename+'.cpp'),OUT/(filename+'.o'))
# HIDDriverKit's generated IOHIDDevice.h, from the DriverKit SDK of this Xcode.
sdk_headers = OUT/'driverkit-include'
sdk_headers.mkdir(exist_ok=True)
if not (sdk_headers/'HIDDriverKit').is_symlink():
    frameworks = Path(run(['xcrun','--sdk','driverkit','--show-sdk-path'],text=True).strip())/'System/DriverKit/System/Library/Frameworks'
    (sdk_headers/'HIDDriverKit').symlink_to(frameworks/'HIDDriverKit.framework/Headers')
hid_objects, hid_sources = stage_touch(sdk_headers)
# TB-J607F real Stage 2-4 services:
#   - GeniI2c (QUPv3_1 polling FIFO for i2c7 sgm-bl + i2c10 bq27541)
#   - BacklightProbe (SGM37603 @ i2c7) + TbjBattery (TI bq27541 @ i2c10 + read-only PM7250B SPMI observer)
#   - KeyStoreProbe + AppleKeyStoreState
#   - TouchProbe + GeniSpi + HimaxProtocol (FW loaded from /chosen/tbj607f-touch-fw or optional local HimaxFirmware.c)
service_sources=[DEVICE/'package'/(name+'.cpp') for name in ('GeniI2c','BacklightProbe','KeyStoreProbe','TouchProbe')]
service_objects=[]
for service_source in service_sources:
    service_obj=OUT/(service_source.stem+'.o')
    compile_cpp(service_source,service_obj,('-I',str(DEVICE/'package'),'-Wno-deprecated-volatile','-DT970_IPADOS27=1'))
    service_objects.append(service_obj)
for c_name in ('GeniSpi','HimaxProtocol'):
    c_src=DEVICE/'package'/(c_name+'.c')
    c_obj=OUT/(c_name+'.o')
    compile_c(c_src,c_obj,('-std=c11','-I',str(DEVICE/'package')))
    service_sources.append(c_src)
    service_objects.append(c_obj)
# Adreno 619 (SM7225 / lagoon) default-off staged bring-up probe (tbj-gpu=1|2|3; zero firmware blobs).
a619_dir=DEVICE/'package/adreno619'
a619_probe=a619_dir/'TbjAdreno619Probe.cpp'
a619_probe_obj=OUT/'TbjAdreno619Probe.o'
compile_cpp(a619_probe,a619_probe_obj,('-I',str(a619_dir),'-Wno-deprecated-volatile','-DT970_IPADOS27=1'))
service_sources.append(a619_probe)
service_objects.append(a619_probe_obj)
for c_name in ('TbjA619Power','TbjA619Smmu','TbjA619Zap','TbjA619Gmu','TbjA619Cp'):
    c_src=a619_dir/(c_name+'.c')
    c_obj=OUT/(c_name+'.o')
    compile_c(c_src,c_obj,('-std=c11','-I',str(a619_dir)))
    service_sources.append(c_src)
    service_objects.append(c_obj)
# Stage 4A live GPU services: late-staged AGXAccelerator (: IOAcceleratorES) + NativeAdrenoGpuPublished.
accel_abi_path=ROOT/'scripts/data/ioaccelerator-base-abi-24A446.json'
accel_abi=json.loads(accel_abi_path.read_text())
require(accel_abi['instance_bytes']==136 and accel_abi['virtual_entries']==168 and
        accel_abi['operational_overrides']==[] and int(accel_abi['collection_slide'],16)==slide,
        'Unexpected IOAcceleratorES 24A446 ABI fixture')
a619_accel=a619_dir/'TbjAdreno619Accel.cpp'
a619_accel_obj=OUT/'TbjAdreno619Accel.o'
compile_cpp(a619_accel,a619_accel_obj,('-I',str(a619_dir),'-Wno-deprecated-volatile',
                                        '-Wno-overloaded-virtual','-DT970_IPADOS27=1'))
accel_raw=a619_accel_obj.read_bytes()
accel_img=macho(accel_raw)
accel_st=next(p for c,p,_ in accel_img['commands'] if c==2)
accel_sy,accel_cnt,accel_strs,_=struct.unpack_from('<4I',accel_raw,accel_st+8)
accel_undef=set()
for i in range(accel_cnt):
    ix,kind,_,_,_=struct.unpack_from('<IBBHQ',accel_raw,accel_sy+16*i)
    nm=accel_raw[accel_strs+ix:accel_raw.index(b'\0',accel_strs+ix)].decode()
    if kind==1 and '15IOAcceleratorES' in nm:
        accel_undef.add(nm)
accel_bindings={
    '__ZN15IOAcceleratorESC2EPK11OSMetaClass':int(accel_abi['protected_compatible_constructor_aliases'][0],16)+slide,
    '__ZN15IOAcceleratorESD2Ev':int(accel_abi['nondeleting_destructor'],16)+slide,
    '__ZN15IOAcceleratorES10gMetaClassE':int(accel_abi['metaclass'],16)+slide,
}
require(accel_undef<=set(accel_bindings) and bool(accel_undef & set(accel_bindings)),
        'Unexpected IOAcceleratorES imports: '+', '.join(sorted(accel_undef-set(accel_bindings))))
accel_text,accel_addrs='.text\n.p2align 2\n',''
for nm,addr in sorted(accel_bindings.items()):
    if nm not in accel_undef:
        continue
    if nm.endswith('gMetaClassE'):
        accel_addrs+=f'.globl {nm}\n.set {nm}, {addr:#x}\n'
    else:
        accel_addrs+=f'.globl {nm}.original\n.set {nm}.original, {addr:#x}\n'
        accel_text+=f'.globl {nm}\n{nm}:\n bti c\n b {nm}.original\n'
for stem,asm in (('a619-accel-bindings',accel_text),('a619-accel-addresses',accel_addrs)):
    sf,of=OUT/(stem+'.S'),OUT/(stem+'.o')
    sf.write_text(asm)
    run([r['arguments'][0],'-target',TRIPLE,'-c',sf,'-o',of])
    service_objects.append(of)
a619_accel_late=OUT/'TbjAdreno619Accel.late.o'
run([shutil.which('llvm-objcopy') or '/usr/bin/llvm-objcopy',
     '--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_TbjAdreno619Accel.cpp',
     a619_accel_obj,a619_accel_late])
def _text_only(data):
    return [s['name'] and data[s['fileoff']:s['fileoff']+s['size']]
            for g in macho(data)['segments'] for s in g['sections'] if s['name']=='__text']
require(_text_only(accel_raw)==_text_only(a619_accel_late.read_bytes()),
        'Late staging preserves TbjAdreno619Accel instructions')
service_sources.append(a619_accel)
service_objects.append(a619_accel_late)
# Optional local-only Himax firmware override (never committed to git/CI).
local_fw=os.environ.get('TBJ607F_TOUCH_FW_C') or str(ROOT/'out/touch-fw/HimaxFirmware.c')
if Path(local_fw).is_file():
    fw_obj=OUT/'HimaxFirmware.o'
    compile_c(Path(local_fw),fw_obj,('-std=c11',))
    service_objects.append(fw_obj)
# The key store class (component AppleKeyStoreState): registered by KeyStoreProbe when it is asked for, as in build-gop-legacy-display.py.
keystore_dir=ROOT/'build/apple-key-store-state'
run([shutil.which('llvm-objcopy'),'--remove-section=__DATA,__mod_init_func','--globalize-symbol=__GLOBAL__sub_I_NativeKeyStoreEvents.cpp',
     keystore_dir/'NativeKeyStoreEvents.o',OUT/'NativeKeyStoreEvents.late.o'])
service_objects.append(OUT/'NativeKeyStoreEvents.late.o')
# Real TI bq27541 + read-only PM7250B SPMI IOPMPowerSource (falls back to safe placeholder 80%/ext=1 if i2c10 fails).
battery_source=DEVICE/'package/TbjBattery.cpp'
battery_obj=OUT/'TbjBattery.o'
battery_late=OUT/'TbjBattery.late.o'
compile_cpp(battery_source,battery_obj,('-I',str(DEVICE/'package'),'-Wno-deprecated-volatile','-DT970_IPADOS27=1'))
run([shutil.which('llvm-objcopy') or '/usr/bin/llvm-objcopy','--remove-section=__DATA,__mod_init_func',
     '--globalize-symbol=__GLOBAL__sub_I_TbjBattery.cpp',battery_obj,battery_late])
service_objects.append(battery_late)
service_sources.append(battery_source)
archive=OUT/'libNativeLegacyDisplay.late.a'
archive.unlink(missing_ok=True)
run([shutil.which('llvm-ar') or '/usr/bin/llvm-ar','rcs',archive,late,gop_late,OUT/'original-bindings.o',
     OUT/'original-addresses.o',OUT/'T970Display27.o',OUT/'T970Support27.o',*hid_objects,*service_objects])
(OUT/'t970-build.json').write_text(json.dumps(dict(original_collection_sha256=abi['kernelcache_sha256'],
    fixture_sha256=sha(ABI_PATH),backend_sha256=sha(source),presenter_sha256=sha(gop_source),archive_sha256=sha(archive),
    compiled_slots=len(compiled),owned_slots=owned,original_imports=len(bindings),
    hardware_qualified=False),indent=2)+'\n')
# The core linker requires a report tied to this archive and all adapter inputs.
late_raw=late.read_bytes()
gop_raw=gop_obj.read_bytes()
gop_late_raw=gop_late.read_bytes()
def text_bytes(data):
    return [data[section['fileoff']:section['fileoff']+section['size']]
            for segment in macho(data)['segments'] for section in segment['sections']
            if section['name']=='__text']
require(text_bytes(raw)==text_bytes(late_raw),'Late staging preserves backend instructions')
require(text_bytes(gop_raw)==text_bytes(gop_late_raw),'Late staging preserves presenter instructions')
sources=[backend_source,source,gop_source,ABI_PATH,*sorted((DEVICE/'package/display27').glob('*.*')),Path(__file__).resolve(),OUT/'OriginalLegacyFramebufferABI.h',*hid_sources,*service_sources]
sources += [DEVICE/'drivers/GopFramebuffer27'/name for name in
            ('NativeLegacyRequest.h','NativeHalfCodes.h','NativeGOPWire.h','NativeGpuTrace.h')]
def source_name(path):
    try:return str(path.relative_to(ROOT))
    except ValueError:return str(path)
(OUT/'build-report.json').write_text(json.dumps(dict(
    source_sha256={source_name(p):sha(p) for p in sources},
    generated_abi_sha256=sha(OUT/'OriginalLegacyFramebufferABI.h'),
    kernelcache_sha256=abi['kernelcache_sha256'],compiled_object_sha256=sha(obj),
    late_object_sha256=sha(late),archive_sha256=sha(archive),
    bindings={n:hex(v) for n,v in bindings.items()},virtual_entries=len(slots),
    owned_entries=owned,inherited_native_entries=native,hardware_qualified=False),indent=2)+'\n')
print('T970 display archive built; 379-slot fixture audit passed')
