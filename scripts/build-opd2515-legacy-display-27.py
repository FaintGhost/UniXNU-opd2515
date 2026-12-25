#!/usr/bin/env python3
"""Bind the owned GOP framebuffer and AppleKeyStoreState to iPadOS 27 (24A446) for OPD2515.

Derived from UniXNU-sheng/scripts/build-gop-legacy-display-27.py, scoped strictly to
GopFramebuffer (NativeLegacyDisplay + NativeGOPPresenter) and AppleKeyStoreState
without SM8550/sheng-specific peripherals (Adreno 740, Novatek touch, ath12k, etc.).
"""
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
from kernel_target import ARCH, IOS_VERSION, TRIPLE, check_object

BUILD = os.environ.get('UNIXNU_IPSW_BUILD') or '24A446'
DPU_LINK = os.environ.get('OPD2515_LINK_DPU') == '1'
GPU_LINK = os.environ.get('OPD2515_LINK_GPU') == '1'
MACOS = os.environ.get('UNIXNU_XNU_TARGET') == 'macosx'
if ARCH != 'arm64e' or IOS_VERSION.split('.')[0] != '27' or BUILD != '24A446' or MACOS:
    raise SystemExit('build-opd2515-legacy-display-27.py supports arm64e iPadOS 27 (24A446).')

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/native-legacy-display'
OUT.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))
ABI_PATH = Path(__file__).resolve().with_name(f'legacy-display-{BUILD}.json')
abi = json.loads(ABI_PATH.read_text())
BASE = abi.get('base_slots', 168)
slide = int(abi['collection_slide'], 16)
slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
D, R = abi['display'], abi['request']


def run(cmd, **kw):
    return subprocess.check_output([str(x) for x in cmd], timeout=300, **kw)


def require(v, why):
    if not v:
        raise SystemExit(why)


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 with fixed key, modulo 0xffff, plus one."""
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


PROTOTYPES = {
    'isMainDisplay': 'bool isMainDisplay()', 'getDotPitch': 'IOReturn getDotPitch(uint32_t *)',
    'supportedFrameInfo': 'IOReturn supportedFrameInfo(uint32_t,uint32_t *,char *,uint32_t *)=0',
    'getDisplayDimensions': 'void getDisplayDimensions(uint32_t *,uint32_t *)', 'startHardware': 'bool startHardware()',
    'kickSwapQueue': 'void kickSwapQueue()', 'completeCurrentSwap': 'void completeCurrentSwap()',
    'validateSwap': 'bool validateSwap(const OriginalLegacySwapRequest *)',
    'getRefreshAttributes': 'bool getRefreshAttributes(uint64_t *,bool)',
    'collectCompletionReports': 'IOReturn collectCompletionReports(uint32_t,void *,uint32_t *,uint32_t)=0',
    'applyStateRequest': 'int applyStateRequest(OriginalLegacyStateRequest *,bool)',
    'cancelSwapsAfterTimeout': 'bool cancelSwapsAfterTimeout()',
    'create_default_fb_surface': 'void create_default_fb_surface()',
}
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

header = f'''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated from {ABI_PATH.name} for arm64e iPadOS 27 (24A446).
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
static constexpr unsigned kLegacyDefaultSurface={D['default_surface']};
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

r = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))


def compile_cpp(src, dst, extra=(), r=r):
    cmd, args, i = [], r['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == r['file']:
            cmd.append(str(src))
        elif value == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier', '-Wno-c99-designator',
            '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-I', str(ROOT / '.cache/xnu-work/osfmk'), *extra]
    run(cmd, cwd=r['directory'])


# The console and the phase 4 framebuffer alias the same reserved DRAM.
gop_source = ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp'
gop_code = gop_source.read_text()
mapping = 'provider->mapDeviceMemoryWithIndex(0,kIOMapInhibitCache)'
require(gop_code.count(mapping) == 1, 'Expected exactly one GOP framebuffer mapping')
local_source = OUT / gop_source.name
patched = gop_code.replace(mapping, 'provider->mapDeviceMemoryWithIndex(0,kIOMapWriteCombineCache)')
content_decl_anchor = 'extern "C" void native_legacy_copy_timing_observed(uint64_t ticks,uint64_t bytes);'
content_decl = content_decl_anchor + '\nextern "C" void native_legacy_content_observed(const void *,uint64_t,uint64_t,uint32_t,uint32_t,uint32_t,uint32_t);'
require(patched.count(content_decl_anchor) == 1, 'Expected one content telemetry declaration anchor')
patched = patched.replace(content_decl_anchor, content_decl)
content_call_anchor = '        if(!native_legacy_copy_layout(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),'
content_call = '        native_legacy_content_observed(reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height,format,0);\n' + content_call_anchor
require(patched.count(content_call_anchor) == 1, 'Expected one 8-bit content telemetry call anchor')
patched = patched.replace(content_call_anchor, content_call)
blank_anchor = '            native_legacy_frame_observed(1,0,0,0,0,0);'
blank_call = blank_anchor + '\n            native_legacy_content_observed(nullptr,0,0,bw,bh,0,1);'
require(patched.count(blank_anchor) >= 1, 'Expected at least one blank content telemetry call anchor')
patched = patched.replace(blank_anchor, blank_call)
local_source.write_text(patched)
compile_cpp(local_source, OUT / 'NativeLegacyDisplay.o', ['-I', str(gop_source.parent)])
check_object((OUT / 'NativeLegacyDisplay.o').read_bytes(), 'NativeLegacyDisplay')


def macho(data):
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


obj = OUT / 'NativeLegacyDisplay.o'
def object_table(obj, symbol, count, exact=False):
    raw = obj.read_bytes()
    image = macho(raw)
    st = next(p for c, p, _ in image['commands'] if c == 2)
    sy, nsyms, strings, _ = struct.unpack_from('<4I', raw, st + 8)
    symbols = []
    for i in range(nsyms):
        ix, kind, section, _, va = struct.unpack_from('<IBBHQ', raw, sy + i * 16)
        symbols.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), va, kind))
    vtable = next(va for name, va, _ in symbols if name == symbol)
    entries = {}
    for segment in image['segments']:
        for sec in segment['sections']:
            if sec['va'] <= vtable < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', raw, sec['command_offset'] + 56)
                for i in range(rc):
                    offset, bits = struct.unpack_from('<2I', raw, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        word = struct.unpack_from('<Q', raw, sec['fileoff'] + offset)[0]
                        entries[sec['va'] + offset] = (symbols[bits & 0xffffff][0], word)
    entries_in_order = [entries.get(vtable + 16 + i * 8) for i in range(count)]
    require(all(entries_in_order), f'{symbol}: missing authenticated method')
    require(not exact or vtable + 16 + count * 8 not in entries, f'{symbol}: unexpected extra slot')
    return symbols, entries_in_order


raw = obj.read_bytes()
symbols, compiled = object_table(obj, '__ZTV19NativeLegacyDisplay', len(slots), exact=True)
for i, (name, word) in enumerate(compiled):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
            f'Slot {i} ({name}) signed with IA, address diversity and original diversity {slots[i][1]:#x}')
family = range(*(int(x, 16) for x in abi['family_text'])) if 'family_text' in abi else range(0xfffffe000a27c000, 0xfffffe000a29a000)
bindings = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
# IOAcceleratorES original base (24A446, 168-entry IOService shape): the staged AGXAccelerator calls it.
_acc_path = ROOT / 'scripts/data/ioaccelerator-base-abi-24A446.json'
require(_acc_path.is_file(), '24A446 IOAcceleratorES ABI plan missing')
_acc = json.loads(_acc_path.read_text())
_acc_slide = int(_acc['collection_slide'], 16)
bindings.update({
    '__ZN15IOAcceleratorESC2EPK11OSMetaClass': int(_acc['protected_compatible_constructor_aliases'][0], 16) + _acc_slide,
    '__ZN15IOAcceleratorESD2Ev': int(_acc['nondeleting_destructor'], 16) + _acc_slide,
    '__ZN15IOAcceleratorES10gMetaClassE': int(_acc['metaclass'], 16) + _acc_slide,
})
owned, native = [], []
for i, (name, _) in enumerate(compiled):
    if name.startswith(('__ZN19NativeLegacyDisplay', '__ZNK19NativeLegacyDisplay')):
        owned.append(i)
    elif '25IOMobileFramebufferLegacy' in name:
        require(i not in pure, f'No unresolved original abstract target at slot {i}')
        require(bindings.get(name, slots[i][0] + slide) == slots[i][0] + slide, 'One original address per name')
        bindings[name] = slots[i][0] + slide
    else:
        require(i < BASE and slots[i][0] not in family, f'Slot {i} ({name}) is inherited unchanged by original family')
        native.append(i)
require(pure <= set(owned), 'Every original abstract slot is implemented by the owned backend')
undefined = {n for n, _, k in symbols if k == 1 and 'IOMobileFramebufferLegacy' in n}
require(undefined <= set(bindings), 'Every original-class import is bound: ' + ', '.join(sorted(undefined - set(bindings))))

# The 24A446 source profile pins IOHIDFamily. Keep generated headers outside the checkout.
import runpy
import shutil

KITS = ROOT / 'kits/opd2515'
hid_path = ABI_PATH.with_name('hid-device-24A446.json')
hid = json.loads(hid_path.read_text())
require(hid['kernelcache_sha256'] == abi['kernelcache_sha256'] and int(hid['collection_slide'], 16) == slide,
        'HID and display require the same kernelcache')
family_src = ROOT / 'refer/IOHIDFamily'
runpy.run_path(str(ROOT / 'scripts/prepare-storage-headers.py'))['pinned_source'](
    family_src, 'e31e90a24c27ad6cbe981650d12a1a4124065b03')
include = OUT / 'hid-include'
for folder, dest in [('IOHIDFamily', 'hid'), ('IOHIDSystem/IOKit/hidsystem', 'hidsystem')]:
    headers = include / 'IOKit' / dest
    headers.mkdir(parents=True, exist_ok=True)
    for path in (family_src / folder).glob('*.h'):
        shutil.copyfile(path, headers / path.name)
mac_sdk = Path(run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip())
shutil.copyfile(mac_sdk / 'usr/include/TargetConditionals.h', include / 'TargetConditionals.h')
sdk_headers = mac_sdk / 'System/Library/Frameworks/Kernel.framework/Versions/A/Headers'
spi = ROOT / 'drivers/QcomGeniSpi'
c_recipe = ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/startup.o.json'
c_record = json.loads(c_recipe.read_text().strip().rstrip(','))
spi_flags = ['-I', str(spi), '-mgeneral-regs-only']
compile_cpp(spi / 'GeniSpi.c', OUT / 'GeniSpi.o', spi_flags, c_record)
compile_cpp(KITS / 'Opd2515Goodix.cpp', OUT / 'Opd2515Goodix.o', spi_flags)
input_obj = OUT / 'Opd2515Input.o'
compile_cpp(KITS / 'Opd2515Input.cpp', input_obj,
            ['-I', str(include), '-idirafter', str(sdk_headers), '-mgeneral-regs-only'])
hid_slots = [(int(t, 16), int(d, 16)) for t, d in hid['slots']]
require(len(hid_slots) == 207 and int(hid['instance_size'], 16) == 208, '24A446 IOHIDDevice layout')
hid_symbols, methods = object_table(input_obj, '__ZTV12Opd2515Input', len(hid_slots))
bindings.update({name: int(target, 16) + slide for name, target in hid['bindings'].items()})
for i, (name, word) in enumerate(methods):
    target, diversity = hid_slots[i]
    require(word >> 48 == 0x8001 and (word >> 32) & 0xffff == diversity,
            f'HID slot {i} ({name}) differs from the original signature')
    if '11IOHIDDevice' in name:
        require(target != PURE_TARGET and bindings.setdefault(name, target + slide) == target + slide,
                f'Invalid inherited HID method {name}')
# Superclass calls use the discriminator of the introducing declaration.
introduced_by = {
    '__ZN11IOHIDDevice5startEP9IOService': '_ZN9IOService5startEPS_',
    '__ZN11IOHIDDevice4stopEP9IOService': '_ZN9IOService4stopEPS_',
    '__ZN11IOHIDDevice4freeEv': '_ZN8OSObject4freeEv',
}
for name, _, kind in hid_symbols:
    if kind != 1 or '11IOHIDDevice' not in name or name in bindings:
        continue
    signature = discriminator(introduced_by.get(name, name[1:]))
    matches = [t for t, d in hid_slots if d == signature]
    require(len(matches) == 1 and matches[0] != PURE_TARGET, f'Unclassified HID import {name}')
    bindings[name] = matches[0] + slide
require('__ZN11IOHIDDevice10handleOpenEP9IOServicejPv' in bindings, 'Missing HID handleOpen')
print('Verified all 207 IOHIDDevice slots and imports')

DATA = {'__ZN25IOMobileFramebufferLegacy10gMetaClassE', '__ZTV25IOMobileFramebufferLegacy',
        '__ZN11IOHIDDevice10gMetaClassE', '__ZTV11IOHIDDevice', '__ZN15IOAcceleratorES10gMetaClassE'}
text, addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(bindings.items()):
    target = f'{va:#x}'
    if name in DATA:
        addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        addresses += f'.globl {name}.original\n.set {name}.original, {target}\n'
        text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(OUT / 'original-bindings.S').write_text(text)
(OUT / 'original-addresses.S').write_text(addresses)
sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / 'original-bindings.S', '-o', OUT / 'original-bindings.o'])
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / 'original-addresses.S', '-o', OUT / 'original-addresses.o'])
llvm = Path(run(['brew', '--prefix', 'llvm'], text=True).strip()) / 'bin'
input_late = OUT / 'Opd2515Input.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_Opd2515Input.cpp',
     input_obj, input_late])
late = OUT / 'NativeLegacyDisplay.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeLegacyDisplay.cpp', obj, late])

source = KITS / 'LegacyDisplayProbe.cpp'
source_extra = ['-DOPD2515_LINK_DPU=1'] if DPU_LINK else []
if GPU_LINK:
    source_extra.append('-DOPD2515_LINK_GPU=1')
compile_cpp(source, OUT / 'LegacyDisplayProbe.o', source_extra)

support = OUT / 'LegacyDisplaySupport27.cpp'
support.write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated by build-opd2515-legacy-display-27.py.
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
extern "C" OSObject *native_legacy_surface_create(OSObject *,void *,OSDictionary *);
extern "C" IOReturn native_legacy_surface_allocate(OSObject *);
extern "C" uint64_t native_legacy_surface_width(OSObject *),native_legacy_surface_height(OSObject *);
extern "C" uint64_t native_legacy_surface_stride(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *),native_legacy_surface_planes(OSObject *);
extern "C" OSObject *native_legacy_default_surface_create(OSObject *root,uint32_t width,uint32_t height) {
    if(!root || !width || !height || width>16384 || height>16384)return nullptr;
    const uint64_t stride=(uint64_t(width)*4+127)&~uint64_t(127);
    const uint64_t bytes=(stride*height+4095)&~uint64_t(4095);
    OSDictionary *properties=OSDictionary::withCapacity(6);
    if(!properties)return nullptr;
    const char *keys[]={"IOSurfaceWidth","IOSurfaceHeight","IOSurfaceBytesPerRow",
                        "IOSurfaceBytesPerElement","IOSurfacePixelFormat","IOSurfaceAllocSize"};
    const uint64_t values[]={width,height,stride,4,0x42475241,bytes};
    bool valid=true;
    for(unsigned i=0;i<6 && valid;++i) {
        OSNumber *number=OSNumber::withNumber(values[i],64);
        valid=number && properties->setObject(keys[i],number);
        if(number)number->release();
    }
    OSObject *surface=valid?native_legacy_surface_create(root,nullptr,properties):nullptr;
    properties->release();
    if(!surface){printf("opd2515-fb: default surface factory failed\\n");return nullptr;}
    IOReturn status=native_legacy_surface_allocate(surface);
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
    valid=status==kIOReturnSuccess && memory && memory->getLength()>=bytes &&
          native_legacy_surface_width(surface)==width && native_legacy_surface_height(surface)==height &&
          native_legacy_surface_stride(surface)==stride && native_legacy_surface_format(surface)==0x42475241 &&
          native_legacy_surface_planes(surface)==0;
    printf("opd2515-fb: default surface %p status 0x%x valid %u %ux%u stride %llu bytes %llu\\n",
           surface,status,valid,width,height,stride,bytes);
    if(!valid){surface->release();return nullptr;}
    return surface;
}
extern "C" uint64_t native_legacy_surface_allocation(OSObject *surface) {
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);return memory?memory->getLength():0;
}
extern "C" {char boot_progress_ext[8][48];}
extern "C" int boot_progress_prepare_scanout(void) {return 1;}
extern "C" void boot_progress_cancel_scanout(void) {}
extern "C" void boot_progress_stage(const char *) {}
extern "C" int boot_progress_pulse_anchor(uintptr_t,uint64_t,unsigned,unsigned,unsigned) {return 0;}

// Hidden weak defaults for optional GPU/backlight hooks not built on OPD2515 bring-up.
struct NativeAdrenoSurfaceFenceInfo;
extern "C" __attribute__((weak, visibility("hidden"))) bool native_adreno_fences(uint32_t *, uint32_t *) { return false; }
extern "C" __attribute__((weak, visibility("hidden"))) bool native_adreno_fences_detail(uint32_t *, uint32_t *, uint32_t *) { return false; }
extern "C" __attribute__((weak, visibility("hidden"))) bool native_adreno_surface_fence(uint64_t, uint64_t, uint64_t, NativeAdrenoSurfaceFenceInfo *) { return false; }
extern "C" __attribute__((weak, visibility("hidden"))) void native_adreno_register_display_wake(void (*)(void *), void *) {}
extern "C" __attribute__((weak, visibility("hidden"))) void native_adreno_arm_display_watch(uint32_t, uint32_t, uint32_t, bool) {}
extern "C" __attribute__((weak, visibility("hidden"))) void native_adreno_disarm_display_watch(void) {}
extern "C" __attribute__((weak, visibility("hidden"))) void sheng_backlight_display(bool) {}
// Optional newer GopFramebuffer/ArmCpu backend hooks; safe defaults keep GOP fallback.
extern "C" __attribute__((weak, visibility("hidden"))) void sheng_gpu_note_display_wait(void) {}
extern "C" __attribute__((weak, visibility("hidden"))) int sheng_dpu_vblank_register(void (*)(void *), void *) { return -1; }
extern "C" __attribute__((weak, visibility("hidden"))) void sheng_dpu_vblank_arm(bool) {}
extern "C" __attribute__((weak, visibility("hidden"))) uint64_t sheng_dpu_vblank_last_abs(void) { return 0; }
extern "C" __attribute__((weak, visibility("hidden"))) bool native_dpu_ubwc_ready(void) { return false; }
extern "C" __attribute__((weak, visibility("hidden"))) void native_dpu_set_scanout_slot(unsigned, uint64_t) {}
extern "C" __attribute__((weak, visibility("hidden"))) bool native_dpu_retain_ubwc_companion(uint64_t, IOMemoryDescriptor **out_comp, uint32_t *, uint32_t *, uint32_t *, uint32_t *) { if (out_comp) *out_comp = nullptr; return false; }
extern "C" __attribute__((weak, visibility("hidden"))) bool native_dpu_query_ubwc_surface(uint64_t, uint32_t *, uint32_t *, uint32_t *, uint32_t *) { return false; }
extern "C" __attribute__((weak, visibility("hidden"))) bool native_dpu_ubwc_companion_matches(uint64_t, const IOMemoryDescriptor *, bool) { return false; }
extern "C" __attribute__((weak, visibility("hidden"))) uint64_t native_legacy_surface_plane_offset(OSObject *, uint32_t) { return 0; }
extern "C" __attribute__((weak, visibility("hidden"))) uint64_t native_legacy_surface_plane_stride(OSObject *, uint32_t) { return 0; }
extern "C" __attribute__((weak, visibility("hidden"))) uint64_t native_legacy_surface_plane_width(OSObject *, uint32_t) { return 0; }
extern "C" __attribute__((weak, visibility("hidden"))) uint64_t native_legacy_surface_plane_height(OSObject *, uint32_t) { return 0; }
extern "C" __attribute__((weak, visibility("hidden"))) uint64_t native_legacy_surface_plane_element(OSObject *, uint32_t) { return 0; }
extern "C" __attribute__((weak, visibility("hidden"))) uint64_t native_legacy_surface_plane_size(OSObject *, uint32_t) { return 0; }
extern "C" __attribute__((weak, visibility("hidden"))) OSObject *native_legacy_surface_copy_value(OSObject *, const char *, uint32_t *) { return nullptr; }
extern "C" __attribute__((weak, visibility("hidden"))) IOReturn qcom_dsi_backlight_set_level(int32_t) { return kIOReturnUnsupported; }
extern "C" __attribute__((weak, visibility("hidden"))) IOReturn sheng_backlight_set_level(int32_t) { return kIOReturnUnsupported; }
extern "C" __attribute__((weak, visibility("hidden"))) IOReturn qcom_dsi_backlight_set_nits(int32_t) { return kIOReturnUnsupported; }
extern "C" __attribute__((weak, visibility("hidden"))) void sheng_display_standby_notify(bool) {}
extern "C" __attribute__((weak, visibility("hidden"))) void sheng_display_standby_wait_awake(void) {}
extern "C" __attribute__((weak, visibility("hidden"))) volatile uint32_t native_external_display_active = 0u;
extern "C" __attribute__((weak, visibility("hidden"))) bool sheng_sched_has_active_gpu_render(void) { return false; }
extern "C" __attribute__((weak, visibility("hidden"))) bool native_adreno_both_rings_fences(uint32_t *, uint32_t *, uint32_t *, uint32_t *) { return false; }
extern "C" __attribute__((weak, visibility("hidden"))) bool native_adreno_ring_done_lockfree(uint32_t [2], uint32_t *) { return false; }
extern "C" __attribute__((weak, visibility("hidden"))) void native_adreno_scanout_released(void) {}
extern "C" __attribute__((weak, visibility("hidden"))) uint32_t native_ufs_dpu_map(unsigned, const uint64_t *, unsigned) { return 0; }
extern "C" __attribute__((weak, visibility("hidden"))) volatile uint32_t native_ufs_dpu_state = 0u;
''' + f'''extern "C" __attribute__((weak, visibility("hidden"))) const unsigned native_legacy_request_layout[6] = {{
    {R['rect0']}, {R['rect1']}, {R['masks']}, {R['options']}, {R['dims']}, {R['surfaces']}
}};
''')
compile_cpp(support, OUT / 'LegacyDisplaySupport27.o')

keystore_source = KITS / 'KeyStoreProbe.cpp'
compile_cpp(keystore_source, OUT / 'KeyStoreProbe.o')
# The DPU source remains provenance-only unless the explicit link experiment is enabled.
dpu_source = KITS / 'Opd2515DpuProbe.cpp'
if DPU_LINK:
    compile_cpp(dpu_source, OUT / 'Opd2515DpuProbe.o')
gpu_source = KITS / 'Opd2515GpuProbe.cpp'
gpu_fw_asm = KITS / 'Opd2515GpuFw.S'
if GPU_LINK:
    compile_cpp(gpu_source, OUT / 'Opd2515GpuProbe.o',
                ['-Wno-unused-const-variable', '-Wno-unused-function', '-Wno-unused-variable'])
    accel_source = KITS / 'Opd2515AgxAccelerator.cpp'
    compile_cpp(accel_source, OUT / 'Opd2515AgxAccelerator.o',
                ['-I', str(KITS), '-Wno-unused-const-variable', '-Wno-unused-function', '-Wno-unused-variable',
                 '-Wno-deprecated-declarations', '-Wno-deprecated-anon-enum-enum-conversion', '-Wno-sign-conversion', '-Wno-shorten-64-to-32'])
    accel_late = OUT / 'Opd2515AgxAccelerator.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
         '--globalize-symbol=__GLOBAL__sub_I_Opd2515AgxAccelerator.cpp',
         OUT / 'Opd2515AgxAccelerator.o', accel_late])
    run(['xcrun', 'clang', '-target', TRIPLE, '-c', gpu_fw_asm, '-o', OUT / 'Opd2515GpuFw.o'])
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeKeyStoreEvents'], text=True), end='')
keyevents = ROOT / 'build/apple-key-store-state'
keyevents_late = keyevents / 'NativeKeyStoreEvents.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeKeyStoreEvents.cpp',
     keyevents / 'NativeKeyStoreEvents.o', keyevents_late])

print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeGOPPresenter'], text=True), end='')
gop = ROOT / 'build/native-gop-presenter'
gop_late = gop / 'NativeGOPPresenter.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeGOPPresenter.cpp',
     gop / 'NativeGOPPresenter.o', gop_late])

archive = OUT / 'libNativeLegacyDisplay.late.a'
archive.unlink(missing_ok=True)
archive_members = [late, OUT / 'original-bindings.o', OUT / 'original-addresses.o',
                   OUT / 'LegacyDisplayProbe.o', OUT / 'LegacyDisplaySupport27.o', gop_late,
                   OUT / 'KeyStoreProbe.o', keyevents_late, input_late, OUT / 'GeniSpi.o', OUT / 'Opd2515Goodix.o']
if DPU_LINK:
    archive_members.append(OUT / 'Opd2515DpuProbe.o')
if GPU_LINK:
    archive_members += [OUT / 'Opd2515GpuProbe.o', accel_late, OUT / 'Opd2515GpuFw.o']
run(['xcrun', 'ar', 'rcs', archive, *archive_members])

sources = [
    spi / 'GeniSpi.c', spi / 'GeniSpi.h', KITS / 'Opd2515Goodix.cpp', KITS / 'Opd2515Goodix.h',
    KITS / 'goodix/Opd2515TouchProto.h', KITS / 'goodix/Opd2515TouchHbp.h',
    KITS / 'Opd2515Input.cpp', KITS / 'Opd2515Buttons.h', hid_path, local_source,
    ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp',
    ROOT / 'drivers/GopFramebuffer/NativeLegacyRequest.h',
    ROOT / 'drivers/GopFramebuffer/NativeGOPPresenter.cpp',
    ROOT / 'drivers/GopFramebuffer/NativeGOPWire.h',
    ROOT / 'drivers/GopFramebuffer/NativeHalfCodes.h',
    ROOT / 'drivers/GopFramebuffer/NativeLatchSchedule.h',
    ROOT / 'drivers/GopFramebuffer/NativeScanReturn.h',
    ROOT / 'drivers/GopFramebuffer/NativeSnapshotPin.h',
    ROOT / 'drivers/GopFramebuffer/NativeTimedPresent.h',
    source,
    ROOT / 'scripts' / ABI_PATH.name,
    keystore_source,
    ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp',
    dpu_source,
    KITS / 'Opd2515DisplayProto.h',
    KITS / 'Opd2515DpuTelemetry.h',
    KITS / 'Opd2515FrameContent.h',
    KITS / 'Opd2515GpuTelemetry.h',
    KITS / 'Opd2515Gen8Regs.h',
    KITS / 'Opd2515PowerProto.h',
    gpu_fw_asm,
    gpu_source,
    KITS / 'Opd2515AgxAccelerator.cpp',
    KITS / 'Opd2515AgxBoHold.h',
    KITS / 'OriginalAcceleratorABI.h',
]

(OUT / 'build-report.json').write_text(json.dumps(dict(
    source_sha256={str(p.relative_to(ROOT)): sha(p) for p in sources},
    generated_abi_sha256=sha(OUT / 'OriginalLegacyFramebufferABI.h'),
    kernelcache_sha256=abi['kernelcache_sha256'],
    compiled_object_sha256=sha(obj),
    archive_sha256=sha(archive),
    bindings={n: hex(v) for n, v in bindings.items()},
    virtual_entries=len(slots),
    owned_entries=owned,
    inherited_native_entries=native,
    original_bindings='fixed-collection-addresses',
    original_instructions_modified=False,
    dpu_link=DPU_LINK,
), indent=2) + '\n')
print(f'Built OPD2515 GOP Legacy Display + AppleKeyStoreState ({BUILD}): {len(owned)} owned, {len(native)} native, {len(bindings)} bindings')
