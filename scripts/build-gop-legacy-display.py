#!/usr/bin/env python3
"""Build Coolpad CPDAY11 Stage 7 libNativeLegacyDisplay.late.a on Linux/macOS.

Audits the unmodified iPadOS 17.7.11 (21H461) prelinked kernel.macho directly
for IOMobileFramebufferLegacy (358-slot vtable, 0x18a0 instance extent),
IOSurface getters, vsync_notify, and setDisplayRefreshProperties fingerprints,
generates OriginalLegacyFramebufferABI.h, compiles UniXNU/drivers/GopFramebuffer/
NativeLegacyDisplay.cpp + UniXNU-cpday11/drivers/LegacyDisplayProbe/
LegacyDisplayProbe.cpp + original-bindings.S + safe weak defaults against the
active XNU recipe (-Wall -Wextra -Werror, arm64-apple-ios17.0), strips
__DATA,__mod_init_func from NativeLegacyDisplay.o, archives
libNativeLegacyDisplay.late.a, and emits build-report.json matching the exact
validation schema checked by UniXNU/scripts/build-xnu-4k-baseline.sh.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess

REPO = Path(__file__).resolve().parents[1]

# Verified iPadOS 17.7.11 (21H461) arm64 prelinked kernel addresses.
LEGACY_VPTR = 0xFFFFFFF005F38570
LEGACY_C2 = 0xFFFFFFF0057865CC
LEGACY_D2 = 0xFFFFFFF005786618
LEGACY_GMETACLASS = 0xFFFFFFF006B35940
LEGACY_SLOTS = 358
EXPECTED_PURE = [211, 213, 245, 246, 306, 307, 337, 338, 345]

SURFACE_GETTERS = [
    ('descriptor', 0xFFFFFFF004B9EAD0, 48, True),
    ('width', 0xFFFFFFF004B9EBBC, 88, True),
    ('height', 0xFFFFFFF004B9EBC4, 96, True),
    ('stride', 0xFFFFFFF004B9EBD4, 104, True),
    ('allocation', 0xFFFFFFF004B9EBFC, 144, True),
    ('format', 0xFFFFFFF004B9EBAC, 128, False),
    ('planes', 0xFFFFFFF004B9EBF4, 152, False),
]

VSYNC_NOTIFY = 0xFFFFFFF005796720
SET_REFRESH_PROPS = 0xFFFFFFF00579EBB8

# Safe hidden weak defaults for optional peer drivers (Adreno/DPU/QCOM backlight/
# BootProgress/AksGlue) so static ld64 (-pie -static) links cleanly on CPDAY11
# without distorting NativeLegacyDisplay's CPU GOP fallback logic.
WEAK_DEFAULT_OVERRIDES = {
    '_sheng_dpu_vblank_register': (
        '__attribute__((weak, visibility("hidden"))) int sheng_dpu_vblank_register(void (*cb)(void *), void *ctx) '
        '{ (void)cb; (void)ctx; return -1; }'
    ),
    '_native_dpu_ubwc_companion_matches': (
        '__attribute__((weak, visibility("hidden"))) unsigned char native_dpu_ubwc_companion_matches('
        'unsigned long long a, const void *b, unsigned char c) { (void)a; (void)b; (void)c; return 1; }'
    ),
    '_boot_progress_prepare_scanout': (
        '__attribute__((weak, visibility("hidden"))) int boot_progress_prepare_scanout(void) { return 1; }'
    ),
    '_qcom_dsi_backlight_set_level': (
        'extern int sheng_backlight_set_level(int v);\n'
        '__attribute__((weak, visibility("hidden"))) int qcom_dsi_backlight_set_level(int v) '
        '{ return sheng_backlight_set_level(v); }'
    ),
    '_sheng_backlight_set_level': (
        '__attribute__((weak, visibility("hidden"))) int sheng_backlight_set_level(int v) '
        '{ (void)v; return (int)0xe00002c7U; }'
    ),
    '_sheng_display_standby_notify': (
        '__attribute__((weak, visibility("hidden"))) void sheng_display_standby_notify(unsigned char off) '
        '{ (void)off; }'
    ),
    '_qcom_dsi_backlight_set_nits': (
        '__attribute__((weak, visibility("hidden"))) int qcom_dsi_backlight_set_nits(int v) '
        '{ (void)v; return (int)0xe00002c7U; }'
    ),
    '_native_ufs_dpu_state': (
        '__attribute__((weak, visibility("hidden"))) volatile unsigned int native_ufs_dpu_state = 0;'
    ),
    '_native_keystore_probe': (
        '__attribute__((weak, visibility("hidden"))) void native_keystore_probe(void) {}'
    ),
    '_native_mtk_backlight_late_probe': (
        '__attribute__((weak, visibility("hidden"))) void native_mtk_backlight_late_probe(void) {}'
    ),
    '_native_mtk_battery_late_probe': (
        '__attribute__((weak, visibility("hidden"))) void native_mtk_battery_late_probe(void) {}'
    ),
    '_native_mtk_sensors_late_probe': (
        '__attribute__((weak, visibility("hidden"))) void native_mtk_sensors_late_probe(void) {}'
    ),
    '_native_mtk_audio_late_probe': (
        '__attribute__((weak, visibility("hidden"))) void native_mtk_audio_late_probe(void) {}'
    ),
}

DATA_WEAK_SYMS = {'_native_ufs_dpu_state'}


def require(cond, why):
    if not cond:
        raise SystemExit(why)


def sha256_file(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def parse_macho64(data):
    magic, cpu, subtype, kind, ncmds, sizeofcmds = struct.unpack_from('<6I', data, 0)
    require((magic, cpu, subtype) == (0xFEEDFACF, 0x100000C, 0),
            f'expected ARM64 Mach-O, got {(hex(magic), hex(cpu), subtype)}')
    at = 32
    end = at + sizeofcmds
    require(end <= len(data), 'truncated Mach-O load commands')
    segments = []
    commands = []
    deployment = None
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from('<II', data, at)
        require(cmdsize >= 8 and at + cmdsize <= end, 'invalid load command')
        commands.append((cmd, at, cmdsize))
        if cmd == 0x19:  # LC_SEGMENT_64
            segname = data[at + 8:at + 24].split(b'\0', 1)[0].decode()
            vmaddr, vmsize, fileoff, filesize = struct.unpack_from('<4Q', data, at + 24)
            nsects = struct.unpack_from('<I', data, at + 64)[0]
            sections = []
            sec_at = at + 72
            for _ in range(nsects):
                sectname = data[sec_at:sec_at + 16].split(b'\0', 1)[0].decode()
                ssegname = data[sec_at + 16:sec_at + 32].split(b'\0', 1)[0].decode()
                addr, size = struct.unpack_from('<2Q', data, sec_at + 32)
                off, align, reloff, nreloc = struct.unpack_from('<4I', data, sec_at + 48)
                sections.append({
                    'name': sectname,
                    'segname': ssegname,
                    'va': addr,
                    'size': size,
                    'fileoff': off,
                    'reloff': reloff,
                    'nreloc': nreloc,
                })
                sec_at += 80
            segments.append({
                'name': segname,
                'va': vmaddr,
                'vmsize': vmsize,
                'fileoff': fileoff,
                'filesize': filesize,
                'sections': sections,
            })
        elif cmd == 0x32:  # LC_BUILD_VERSION
            require(cmdsize >= 24, 'truncated LC_BUILD_VERSION')
            deployment = struct.unpack_from('<II', data, at + 8)
        at += cmdsize
    require(at == end, 'Mach-O load command size mismatch')
    return {
        'kind': kind,
        'segments': segments,
        'commands': commands,
        'deployment': deployment,
    }


def read_va(data, info, va, size):
    for seg in info['segments']:
        if seg['va'] <= va and va + size <= seg['va'] + seg['filesize']:
            off = seg['fileoff'] + (va - seg['va'])
            require(off + size <= len(data), f'out-of-bounds read at {va:#x}')
            return data[off:off + size]
    raise SystemExit(f'unmapped VA {va:#x} ({size} bytes)')


def read_symbols(data, info):
    symtab = next((p for c, p, _ in info['commands'] if c == 0x2), None)
    require(symtab is not None, 'missing LC_SYMTAB')
    symoff, nsyms, stroff, _ = struct.unpack_from('<4I', data, symtab + 8)
    out = []
    for i in range(nsyms):
        strx, n_type, n_sect, n_desc, n_value = struct.unpack_from('<IBBHQ', data, symoff + i * 16)
        end = data.index(b'\0', stroff + strx)
        name = data[stroff + strx:end].decode()
        out.append((name, n_type, n_sect, n_desc, n_value))
    return out


def read_exports_and_symtab(data, info):
    """Map exported symbol name -> VA from LC_SYMTAB and LC_DYLD_EXPORTS_TRIE/LC_DYLD_INFO."""
    name_to_va = {}
    for name, n_type, n_sect, _, n_value in read_symbols(data, info):
        if (n_type & 0xE0) == 0 and (n_type & 0x0E) in (0x0E, 0x02) and n_value:
            name_to_va.setdefault(name, n_value)
    text_base = next((s['va'] for s in info['segments'] if s['name'] == '__TEXT'), 0)

    def parse_uleb(buf, pos):
        val = 0
        shift = 0
        while True:
            b = buf[pos]
            pos += 1
            val |= (b & 0x7F) << shift
            if not (b & 0x80):
                return val, pos
            shift += 7

    def walk_trie(trie, offset, prefix):
        term_size, pos = parse_uleb(trie, offset)
        if term_size:
            flags, tpos = parse_uleb(trie, pos)
            if (flags & 0x03) == 0 and not (flags & 0x08):
                addr, _ = parse_uleb(trie, tpos)
                name_to_va[prefix] = text_base + addr
        pos += term_size
        children = trie[pos]
        pos += 1
        for _ in range(children):
            end = trie.index(b'\0', pos)
            edge = trie[pos:end].decode()
            pos = end + 1
            child_off, pos = parse_uleb(trie, pos)
            walk_trie(trie, child_off, prefix + edge)

    for cmd, pos, _ in info['commands']:
        if cmd in (0x22, 0x80000022):  # LC_DYLD_INFO(_ONLY)
            exp_off, exp_size = struct.unpack_from('<2I', data, pos + 40)
            if exp_off and exp_size:
                walk_trie(data[exp_off:exp_off + exp_size], 0, '')
        elif cmd == 0x80000033:  # LC_DYLD_EXPORTS_TRIE
            exp_off, exp_size = struct.unpack_from('<2I', data, pos + 8)
            if exp_off and exp_size:
                walk_trie(data[exp_off:exp_off + exp_size], 0, '')
    return name_to_va


def find_tool(explicit, candidates):
    if explicit:
        return explicit
    for cand in candidates:
        p = Path(cand)
        if p.is_file():
            return str(p)
        found = shutil.which(str(cand))
        if found:
            return found
    raise FileNotFoundError(f'tool not found; tried {candidates}')


def compile_command(record, source, destination, tree, extra_includes):
    arguments = record['arguments']
    cmd = []
    skip_value = {'-o', '-MF', '-MT', '-MQ', '-MJ', '-dependency-file', '-serialize-diagnostics'}
    i = 0
    replaced = False
    while i < len(arguments):
        val = arguments[i]
        if val == record['file']:
            cmd.append(str(source))
            replaced = True
        elif val in skip_value:
            i += 1
        elif val in ('-MD', '-MMD', '-MP', '-MG'):
            pass
        elif val == '-Xclang' and i + 1 < len(arguments) and arguments[i + 1].startswith('-W'):
            i += 1
        elif not val.startswith('-W'):
            cmd.append(val)
        i += 1
    require(replaced, 'recipe source file not present in compiler arguments')
    cmd += [
        '-o', str(destination),
        '-Wall', '-Wextra', '-Werror',
        '-Wno-unknown-warning-option', '-Wno-missing-field-initializers',
        '-Wno-macro-redefined', '-Wno-unused-parameter', '-Wno-c99-designator',
        '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
        '-Wno-unnecessary-virtual-specifier',
    ]
    for inc in extra_includes:
        cmd += ['-I', str(inc)]
    cmd += ['-I', str(tree / '.cache/xnu-work/osfmk')]
    return cmd


def generate_abi_header(pure):
    header = '''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated by UniXNU-cpday11/scripts/build-gop-legacy-display.py for iPadOS 17.7.11 (21H461).
// Opaque ABI storage for the exact original IOMobileFramebufferLegacy class.
#pragma once
#include <IOKit/IOService.h>
#include <libkern/libkern.h>
struct OriginalLegacySwapRequest;
struct OriginalLegacyStateRequest { uint32_t skipRequested, requested, skipPowered, powered; uint8_t changed; uint8_t pad[11]; };
static constexpr unsigned kLegacyVsyncClients = 5592;
static constexpr unsigned kRequestRect0 = 17, kRequestRect1 = 81, kRequestMasks = 792, kRequestOptions = 804, kRequestDims = 816, kRequestSurfaces = 2624;
#define NATIVE_LEGACY_LEAVES(LEAF) LEAF(211) LEAF(245) LEAF(246) LEAF(306) LEAF(307) LEAF(338)
class IOMobileFramebufferLegacy : public IOService {
 OSDeclareAbstractStructors(IOMobileFramebufferLegacy)
 unsigned char originalPrivate[0x18a0 - sizeof(IOService)];
public:
 void installBootDimensions(uint32_t width, uint32_t height) {
  *reinterpret_cast<uint32_t *>(reinterpret_cast<unsigned char *>(this) + 5808) = width;
  *reinterpret_cast<uint32_t *>(reinterpret_cast<unsigned char *>(this) + 5812) = height;
 }
 const OriginalLegacySwapRequest *pendingSwapRequest() const {
  const OriginalLegacySwapRequest *request = nullptr;
  memcpy(&request, reinterpret_cast<const unsigned char *>(this) + 5480, sizeof(request));
  return request;
 }
 const OriginalLegacySwapRequest *queuedAfter(const OriginalLegacySwapRequest *request) const {
  const OriginalLegacySwapRequest *next = nullptr;
  if (request) memcpy(&next, reinterpret_cast<const unsigned char *>(request) + 2960, sizeof(next));
  return next;
 }
 bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *request) {
  auto self = reinterpret_cast<unsigned char *>(this);
  auto bytes = reinterpret_cast<const unsigned char *>(request);
  const void *current = nullptr, *head = nullptr, *tail = nullptr, *next = nullptr, *previous = nullptr;
  memcpy(&current, self + 5472, 8);
  memcpy(&head, self + 5480, 8);
  memcpy(&tail, self + 5488, 8);
  if (!request || current || head != request) return false;
  memcpy(&next, bytes + 2960, 8);
  memcpy(&previous, bytes + 2968, 8);
  if (previous != self + 5480) return false;
  if (next) {
   const void *link = self + 5480;
   memcpy(const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(next)) + 2968, &link, 8);
  } else if (tail != bytes + 2960) {
   return false;
  }
  memcpy(self + 5472, &request, 8);
  if (next) {
   memcpy(self + 5480, &next, 8);
  } else {
   const void *empty = nullptr, *emptyTail = self + 5480;
   memcpy(self + 5480, &empty, 8);
   memcpy(self + 5488, &emptyTail, 8);
  }
  return true;
 }
 void free() override;
 bool init(OSDictionary *properties = nullptr) override;
 IOReturn setProperties(OSObject *) override;
 void systemWillShutdown(IOOptionBits) override;
 IOService *probe(IOService *, SInt32 *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn newUserClient(task_t, void *, UInt32, IOUserClient **) override;
 IOReturn setPowerState(unsigned long, IOService *) override;
'''
    for i in range(168, LEGACY_SLOTS):
        if i == 184:
            header += ' virtual bool isMainDisplay();\n'
        elif i == 188:
            header += ' virtual IOReturn getDotPitch(uint32_t *);\n'
        elif i == 213:
            header += ' virtual IOReturn supportedFrameInfo(uint32_t, uint32_t *, char *, uint32_t *) = 0;\n'
        elif i == 249:
            header += ' virtual void getDisplayDimensions(uint32_t *, uint32_t *);\n'
        elif i == 288:
            header += ' virtual bool startHardware();\n'
        elif i == 290:
            header += ' virtual void kickSwapQueue();\n'
        elif i == 295:
            header += ' virtual void completeCurrentSwap();\n'
        elif i == 296:
            header += ' virtual bool validateSwap(const OriginalLegacySwapRequest *);\n'
        elif i == 301:
            header += ' virtual bool getRefreshAttributes(uint64_t *, bool);\n'
        elif i == 337:
            header += ' virtual IOReturn collectCompletionReports(uint32_t, void *, uint32_t *, uint32_t) = 0;\n'
        elif i == 345:
            header += ' virtual bool cancelSwapsAfterTimeout() = 0;\n'
        elif i == 354:
            header += ' virtual int applyStateRequest(OriginalLegacyStateRequest *, bool);\n'
        elif i in pure:
            header += f' virtual __attribute__((noreturn)) void opaque{i}() = 0;\n'
        else:
            header += f' virtual __attribute__((deprecated("Unclassified ABI: never call from source"))) void opaque{i}();\n'
    header += '};\nstatic_assert(sizeof(IOMobileFramebufferLegacy) == 0x18a0, "Actual original instance extent");\n'
    return header


def sections_map(info):
    return {(s['segname'], s['name']): s for g in info['segments'] for s in g['sections']}


def verify_ios17_object(data, label):
    info = parse_macho64(data)
    require(info['kind'] == 1, f'{label}: expected MH_OBJECT')
    require(info['deployment'] == (2, 0x110000),
            f'{label}: expected iOS 17.0 deployment, got {info["deployment"]}')
    return info


def collect_weak_undefs(objects):
    """Collect undefined N_WEAK_REF (0x40) external symbols not defined strongly in objects."""
    defined = set()
    weak_undef = set()
    for obj_path in objects:
        raw = obj_path.read_bytes()
        info = parse_macho64(raw)
        for name, n_type, _, n_desc, _ in read_symbols(raw, info):
            if (n_type & 0xE0) != 0:
                continue
            sym_type = n_type & 0x0E
            if sym_type != 0:
                defined.add(name)
            elif (n_desc & 0x0040) and name.startswith('_'):
                weak_undef.add(name)
    return sorted(weak_undef - defined)


def relative_or_abs(path, root):
    try:
        return str(path.resolve().relative_to(root.resolve()))
    except ValueError:
        return str(path.resolve())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, required=True,
                        help='prepared XNU tree containing .cache/xnu-work/osfmk')
    parser.add_argument('--unixnu', type=Path, default=REPO.parent / 'UniXNU',
                        help='UniXNU checkout containing drivers/GopFramebuffer/')
    parser.add_argument('--kernel', type=Path, required=True,
                        help='21H461 prelinked kernel.macho to audit and bind against')
    parser.add_argument('--recipe', type=Path,
                        help='IOPlatformExpert.cpo.json from the matching XNU build')
    parser.add_argument('--ar', default='',
                        help='archiver executable (auto-detected if omitted)')
    parser.add_argument('--objcopy', default='',
                        help='llvm-objcopy executable (auto-detected if omitted)')
    parser.add_argument('--output-dir', type=Path, required=True,
                        help='absolute output directory (e.g. <tree>/build/native-legacy-display)')
    parser.add_argument('--force', action='store_true',
                        help='allow rebuilding into an existing output directory')
    args = parser.parse_args()

    tree = args.tree.resolve()
    unixnu = args.unixnu.resolve()
    kernel = args.kernel.resolve()
    recipe = (args.recipe or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    )).resolve()
    if not args.output_dir.is_absolute():
        parser.error('--output-dir must be an absolute path')
    if args.output_dir.exists() and not args.force:
        parser.error('--output-dir already exists; pass --force or choose a new directory')
    out = args.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=args.force)

    gop_dir = (tree / 'drivers/GopFramebuffer') if (tree / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp').is_file() else (unixnu / 'drivers/GopFramebuffer')
    gop_source = gop_dir / 'NativeLegacyDisplay.cpp'
    gop_req_header = gop_dir / 'NativeLegacyRequest.h'
    probe_source = REPO / 'drivers/LegacyDisplayProbe/LegacyDisplayProbe.cpp'
    for p in (kernel, recipe, gop_source, gop_req_header, probe_source):
        require(p.is_file(), f'missing required input: {p}')

    # 1. Audit 21H461 prelinked kernel.macho byte-for-byte.
    old = kernel.read_bytes()
    old_info = parse_macho64(old)
    names = read_exports_and_symtab(old, old_info)
    pure_target = names.get('___cxa_pure_virtual')
    require(pure_target, 'missing ___cxa_pure_virtual in kernel.macho')

    methods = list(struct.unpack_from(f'<{LEGACY_SLOTS}Q', read_va(old, old_info, LEGACY_VPTR, LEGACY_SLOTS * 8)))
    pure = [i for i, addr in enumerate(methods) if addr == pure_target]
    require(pure == EXPECTED_PURE, f'unexpected pure slots: {pure} != {EXPECTED_PURE}')

    def branch_target(pc):
        word = struct.unpack('<I', read_va(old, old_info, pc, 4))[0]
        require((word & 0xFC000000) == 0x94000000, f'expected BL at {pc:#x}')
        imm = word & 0x3FFFFFF
        if imm & (1 << 25):
            imm -= 1 << 26
        return pc + 4 * imm

    require(branch_target(0xFFFFFFF0057865FC) == 0xFFFFFFF00577B510 and
            branch_target(0xFFFFFFF005786630) == 0xFFFFFFF00577B55C,
            'Original protected Legacy C2/D2 base call mismatch')
    require(read_va(old, old_info, 0xFFFFFFF005787EF8, 16) == bytes.fromhex('080040f9088144f900013fd6e0000037'),
            'Original startHardware call fingerprint mismatch')
    getter = methods[249]
    for off, field in [(0x30, 5808), (0x58, 5812)]:
        expected_insn = 0xB9400000 | ((field // 4) << 10) | (8 << 5) | 8
        actual_insn = struct.unpack('<I', read_va(old, old_info, getter + off, 4))[0]
        require(actual_insn == expected_insn, f'slot-249 getter field {field} mismatch')
    require(methods[295] == 0xFFFFFFF005795B88 and
            read_va(old, old_info, 0xFFFFFFF005795B98, 16) == bytes.fromhex('e00740f9280080520101001272d3ff97'),
            'Original slot-295 completion fingerprint mismatch')
    require(read_va(old, old_info, 0xFFFFFFF00578AA7C, 24) == bytes.fromhex('080040f9084545f9030080d2e20303aa0400805200013fd6'),
            'Original slot-337 report call fingerprint mismatch')
    require(read_va(old, old_info, 0xFFFFFFF005777E9C, 16) == bytes.fromhex('080040f908e142f900013fd6c0000036'),
            'Original isMainDisplay call fingerprint mismatch')
    require(read_va(old, old_info, VSYNC_NOTIFY, 16) == bytes.fromhex('ff0302d1fd7b07a9fdc30191a0831ff8') and
            read_va(old, old_info, 0xFFFFFFF005796830, 4) == bytes.fromhex('08ed4af9') and
            read_va(old, old_info, 0xFFFFFFF00579685C, 16) == bytes.fromhex('e2230091c3008052240080521684ff97') and
            read_va(old, old_info, 0xFFFFFFF005795FBC, 4) == bytes.fromhex('0ab182d2'),
            'Original vsync_notify fingerprint mismatch')
    require(methods[301] == 0xFFFFFFF00579EA5C and
            read_va(old, old_info, 0xFFFFFFF00579EA68, 8) == bytes.fromhex('888888d28888a0f2') and
            read_va(old, old_info, 0xFFFFFFF00579EC54, 4) == bytes.fromhex('08b544f9'),
            'Original slot-301 refresh words fingerprint mismatch')
    require(read_va(old, old_info, SET_REFRESH_PROPS, 16) == bytes.fromhex('ff0302d1fd7b07a9fdc30191a0031ff8') and
            read_va(old, old_info, 0xFFFFFFF00579ED54, 16) == bytes.fromhex('086540f90173ff90218c0c9100013fd6'),
            'Original setDisplayRefreshProperties fingerprint mismatch')

    # 2. Generate OriginalLegacyFramebufferABI.h.
    abi_header = out / 'OriginalLegacyFramebufferABI.h'
    abi_header.write_text(generate_abi_header(pure))

    # 3. Compile NativeLegacyDisplay.cpp against the active XNU recipe.
    record = json.loads(recipe.read_text().strip().rstrip(','))
    obj = out / 'NativeLegacyDisplay.o'
    display_cmd = compile_command(record, gop_source, obj, tree, [out, gop_dir])
    display_cmd.append('-DNATIVE_LEGACY_CANCEL_SWAPS=1')
    (out / 'display-compile-command.json').write_text(json.dumps(display_cmd, indent=2) + '\n')
    res = subprocess.run(display_cmd, cwd=record['directory'], text=True,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out / 'display-compile.log').write_text(res.stdout)
    if res.returncode:
        raise SystemExit(res.stdout[-4000:])
    raw = obj.read_bytes()
    img = verify_ios17_object(raw, obj.name)

    # 4. Audit compiled 358-slot __ZTV19NativeLegacyDisplay vtable & build bindings.
    symbols = read_symbols(raw, img)
    vtable = next((va for name, _, _, _, va in symbols if name == '__ZTV19NativeLegacyDisplay'), None)
    require(vtable is not None, 'missing __ZTV19NativeLegacyDisplay in compiled object')
    relocations = {}
    for seg in img['segments']:
        for sec in seg['sections']:
            if sec['va'] <= vtable < sec['va'] + sec['size']:
                for i in range(sec['nreloc']):
                    off, bits = struct.unpack_from('<2I', raw, sec['reloff'] + i * 8)
                    if ((bits >> 27) & 1) and (bits >> 28) == 0 and ((bits >> 25) & 3) == 3:
                        relocations[sec['va'] + off] = symbols[bits & 0xFFFFFF][0]
    compiled = [relocations.get(vtable + 16 + i * 8) for i in range(LEGACY_SLOTS)]
    require(all(compiled) and (vtable + 16 + LEGACY_SLOTS * 8) not in relocations,
            'NativeLegacyDisplay vtable is not exactly 358 entries')

    bindings = {
        '__ZN25IOMobileFramebufferLegacyC2EPK11OSMetaClass': LEGACY_C2,
        '__ZN25IOMobileFramebufferLegacyD2Ev': LEGACY_D2,
        '__ZN25IOMobileFramebufferLegacy10gMetaClassE': LEGACY_GMETACLASS,
        '__ZTV25IOMobileFramebufferLegacy': LEGACY_VPTR - 16,
    }
    owned = []
    native = []
    expected_owned = sorted([0, 1, 7, 14, 44, 84, 86, 87, 141, 155, 184, 188, 288, 290, 296, 301] + pure)
    for i, name in enumerate(compiled):
        expected = methods[i]
        if name.startswith(('__ZN19NativeLegacyDisplay', '__ZNK19NativeLegacyDisplay')):
            owned.append(i)
            require(i in expected_owned, f'unexpected override at slot {i}: {name}')
        elif '25IOMobileFramebufferLegacy' in name:
            require(i not in pure, f'unresolved abstract slot {i}: {name}')
            bindings[name] = expected
        else:
            require(i < 168 and names.get(name) == expected,
                    f'inherited base slot {i} mismatch: {name} -> {names.get(name)} vs {expected:#x}')
            native.append(i)
    require(owned == expected_owned, f'owned vtable slot mismatch: {owned} != {expected_owned}')
    require(compiled[345] == '__ZN19NativeLegacyDisplay23cancelSwapsAfterTimeoutEv',
            f'slot 345 must bind cancelSwapsAfterTimeout, got {compiled[345]}')

    undefined_legacy = {n for n, t, _, _, _ in symbols if (t & 0x0E) == 0 and 'IOMobileFramebufferLegacy' in n}
    require(undefined_legacy == set(bindings),
            f'Legacy symbol binding mismatch: extra={undefined_legacy - set(bindings)} missing={set(bindings) - undefined_legacy}')

    for sname, addr, field, wide in SURFACE_GETTERS:
        expected_ldr = (0xF9400000 if wide else 0xB9400000) | ((field // (8 if wide else 4)) << 10)
        require(read_va(old, old_info, addr, 8) == struct.pack('<2I', expected_ldr, 0xD65F03C0),
                f'Original IOSurface getter {sname} mismatch at {addr:#x}')
        bindings['_native_legacy_surface_' + sname] = addr
    bindings['_native_legacy_vsync_notify'] = VSYNC_NOTIFY
    bindings['_native_legacy_set_refresh_properties'] = SET_REFRESH_PROPS

    # 5. Assemble original-bindings.S -> original-bindings.o with the recipe clang.
    clang = display_cmd[0]
    asm = out / 'original-bindings.S'
    asm.write_text(''.join(f'.globl {n}\n.set {n}, {va:#x}\n' for n, va in sorted(bindings.items())))
    bindings_obj = out / 'original-bindings.o'
    subprocess.run([clang, '-target', 'arm64-apple-ios17.0', '-c', str(asm), '-o', str(bindings_obj)],
                   check=True)
    bindings_info = parse_macho64(bindings_obj.read_bytes())
    require(bindings_info['kind'] == 1, 'original-bindings.o is not MH_OBJECT')
    require(('__DATA', '__mod_init_func') not in sections_map(bindings_info),
            'original-bindings.o must not contain __DATA,__mod_init_func')

    # 6. Strip __DATA,__mod_init_func and globalize constructor on NativeLegacyDisplay.o.
    toolchain_root = REPO.parent / 'toolchain'
    objcopy = find_tool(args.objcopy, [
        Path(clang).resolve().with_name('llvm-objcopy'),
        'llvm-objcopy',
    ])
    late = out / 'NativeLegacyDisplay.late.o'
    subprocess.run([
        objcopy,
        '--remove-section=__DATA,__mod_init_func',
        '--globalize-symbol=__GLOBAL__sub_I_NativeLegacyDisplay.cpp',
        str(obj),
        str(late),
    ], check=True)
    late_raw = late.read_bytes()
    late_info = verify_ios17_object(late_raw, late.name)
    raw_secs = sections_map(img)
    late_secs = sections_map(late_info)
    require(('__DATA', '__mod_init_func') not in late_secs,
            '__DATA,__mod_init_func was not stripped from NativeLegacyDisplay.late.o')
    rt = raw_secs[('__TEXT', '__text')]
    lt = late_secs[('__TEXT', '__text')]
    require(raw[rt['fileoff']:rt['fileoff'] + rt['size']] ==
            late_raw[lt['fileoff']:lt['fileoff'] + lt['size']],
            '__TEXT,__text changed during late-init objcopy')

    # 7. Compile LegacyDisplayProbe.cpp -> LegacyDisplayProbe.o (must have 0 __mod_init_func).
    probe_obj = out / 'LegacyDisplayProbe.o'
    probe_cmd = compile_command(record, probe_source, probe_obj, tree, [probe_source.parent])
    (out / 'probe-compile-command.json').write_text(json.dumps(probe_cmd, indent=2) + '\n')
    pres = subprocess.run(probe_cmd, cwd=record['directory'], text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out / 'probe-compile.log').write_text(pres.stdout)
    if pres.returncode:
        raise SystemExit(pres.stdout[-4000:])
    probe_raw = probe_obj.read_bytes()
    probe_info = verify_ios17_object(probe_raw, probe_obj.name)
    require(('__DATA', '__mod_init_func') not in sections_map(probe_info),
            'LegacyDisplayProbe.o must not contain __DATA,__mod_init_func')

    # 8. Generate safe weak defaults for optional weak_import symbols so static ld64 links cleanly.
    weak_syms = collect_weak_undefs([late, probe_obj])
    archive_members = [late, bindings_obj, probe_obj]
    weak_obj = None
    if weak_syms:
        stub_lines = [
            '/* Auto-generated hidden weak fallbacks for optional peer drivers on CPDAY11. */',
        ]
        for sym in weak_syms:
            if sym in WEAK_DEFAULT_OVERRIDES:
                stub_lines.append(WEAK_DEFAULT_OVERRIDES[sym])
            else:
                cname = sym[1:]
                require(cname.isidentifier(), f'unexpected weak symbol name: {sym}')
                if sym in DATA_WEAK_SYMS:
                    stub_lines.append(f'__attribute__((weak, visibility("hidden"))) unsigned long long {cname} = 0;')
                else:
                    stub_lines.append(f'__attribute__((weak, visibility("hidden"))) unsigned long long {cname}(void) {{ return 0; }}')
        weak_src = out / 'NativeLegacyDisplay-weak-defaults.c'
        weak_obj = out / 'NativeLegacyDisplay-weak-defaults.o'
        weak_src.write_text('\n'.join(stub_lines) + '\n')
        subprocess.run([
            clang, '-target', 'arm64-apple-ios17.0', '-mkernel', '-ffreestanding',
            '-fno-builtin', '-O2', '-Wall', '-Wextra', '-Werror',
            '-c', str(weak_src), '-o', str(weak_obj),
        ], check=True)
        weak_info = verify_ios17_object(weak_obj.read_bytes(), weak_obj.name)
        require(('__DATA', '__mod_init_func') not in sections_map(weak_info),
                'weak defaults object must not contain __DATA,__mod_init_func')
        archive_members.append(weak_obj)

    # 9. Archive libNativeLegacyDisplay.late.a.
    ar = find_tool(args.ar, [
        toolchain_root / 'CommandLineTools/usr/bin/ar',
        Path(clang).resolve().with_name('llvm-ar'),
        'llvm-ar',
        'ar',
    ])
    archive = out / 'libNativeLegacyDisplay.late.a'
    archive.unlink(missing_ok=True)
    subprocess.run([ar, 'rcs', str(archive), *(str(m) for m in archive_members)], check=True)

    # 10. Emit build-report.json conforming to UniXNU/scripts/build-xnu-4k-baseline.sh:718-727.
    sources = [gop_source, gop_req_header, probe_source]
    report = {
        'source_sha256': {relative_or_abs(p, tree): sha256_file(p) for p in sources},
        'generated_abi_sha256': sha256_file(abi_header),
        'original_candidate_sha256': sha256_file(kernel),
        'compiled_object_sha256': sha256_file(obj),
        'late_object_sha256': sha256_file(late),
        'probe_object_sha256': sha256_file(probe_obj),
        'bindings_object_sha256': sha256_file(bindings_obj),
        'weak_defaults_object_sha256': sha256_file(weak_obj) if weak_obj else None,
        'archive_sha256': sha256_file(archive),
        'bindings': {n: hex(v) for n, v in sorted(bindings.items())},
        'weak_default_symbols': weak_syms,
        'virtual_entries': LEGACY_SLOTS,
        'owned_entries': owned,
        'inherited_native_entries': native,
        'guarded_backend_leaves': [i for i in pure if i not in (213, 337)],
        'mod_init_func_count': 0,
        'original_instructions_modified': False,
        'target': 'arm64-apple-ios17.0',
        'werror': True,
        'hardware_tested': False,
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({
        'archive': str(archive),
        'archive_sha256': report['archive_sha256'],
        'virtual_entries': report['virtual_entries'],
        'owned_count': len(owned),
        'inherited_native_count': len(native),
        'binding_count': len(bindings),
        'weak_default_count': len(weak_syms),
        'mod_init_func_count': 0,
    }, indent=2))


if __name__ == '__main__':
    main()
