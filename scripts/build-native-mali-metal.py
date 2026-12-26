#!/usr/bin/env python3
"""Cross-build & 4 KiB ad-hoc sign NativeMaliMetal.bundle on Linux (zero Xcode).

Produces a genuine arm64 iOS/iPadOS 17.0 (21H461) Mach-O MH_BUNDLE plugin:
  <out>/NativeMaliMetal.bundle/NativeMaliMetal
  <out>/NativeMaliMetal.bundle/Info.plist
  <out>/trust.json  (20-byte SHA-256 CDHash ready for UniXNU/scripts/trust-append-module.py)

Build pipeline (all outputs under /home/mahoshojohcg/cpday11/unixnu/work/mali-metal/):
  1. Generates minimal TAPI TBD v4 stubs for Apple's 21H461 arm64 frameworks:
     libSystem.B, libobjc.A, CoreFoundation, Foundation, IOKit, IOSurface, Metal.
  2. Cross-compiles drivers/NativeMtkMali/UserMetal/NativeMaliMetalPlugin.m using
     toolchain/llvm/bin/clang-24 (-target arm64-apple-ios17.0 -fobjc-runtime=ios-17.0
     -fno-objc-arc -O2 -Wall -Wextra -Werror).
  3. Links NativeMaliMetal.bundle/NativeMaliMetal as Mach-O MH_BUNDLE (0x8) via
     /usr/bin/ld64.lld (-arch arm64 -platform_version ios 17.0 17.0 -bundle -dead_strip).
  4. Emits Info.plist (NSPrincipalClass=NativeMaliDevice, CFBundlePackageType=BNDL,
     MinimumOSVersion=17.0).
  5. Attaches a spec-compliant 4 KiB-paged SHA-256 CS_ADHOC LC_CODE_SIGNATURE
     (CodeDirectory v0x20400, page_shift=12, hashType=2) and verifies every
     load command, dylib dependency, ObjC class/superclass binding, and every
     4 KiB code-directory page hash.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import shutil
import struct
import subprocess

REPO = Path(__file__).resolve().parents[1]
DEFAULT_OUT = REPO.parent / 'work/mali-metal'
DEFAULT_CLANG = REPO.parent / 'toolchain/llvm/bin/clang-24'
DEFAULT_LLD = Path('/usr/bin/ld64.lld')

BUNDLE_ID = 'org.cpday11.NativeMaliMetal'
BUNDLE_EXEC = 'NativeMaliMetal'
PRINCIPAL_CLASS = 'NativeMaliDevice'

MH_MAGIC_64 = 0xfeedfacf
CPU_TYPE_ARM64 = 0x0100000c
MH_BUNDLE = 0x8

LC_SEGMENT_64 = 0x19
LC_LOAD_DYLIB = 0x0c
LC_UUID = 0x1b
LC_CODE_SIGNATURE = 0x1d
LC_BUILD_VERSION = 0x32
LC_DYLD_EXPORTS_TRIE = 0x80000033
LC_DYLD_CHAINED_FIXUPS = 0x80000034

CSMAGIC_EMBEDDED_SIGNATURE = 0xfade0cc0
CSMAGIC_CODEDIRECTORY = 0xfade0c02
CSMAGIC_REQUIREMENTS = 0xfade0c01
CSSLOT_CODEDIRECTORY = 0
CSSLOT_REQUIREMENTS = 2
CS_ADHOC = 0x00000002


def require(cond: bool, msg: str) -> None:
    if not cond:
        raise ValueError(msg)


def align_up(value: int, align: int) -> int:
    return (value + align - 1) & ~(align - 1)


def write_tbd_v4(path: Path, install_name: str,
                 symbols: list[str] | None = None,
                 objc_classes: list[str] | None = None) -> None:
    lines = [
        '--- !tapi-tbd',
        'tbd-version:     4',
        'targets:         [ arm64-ios ]',
        f"install-name:    '{install_name}'",
        'exports:',
        '  - targets:     [ arm64-ios ]',
    ]
    if symbols:
        lines.append(f"    symbols:         [ {', '.join(sorted(symbols))} ]")
    if objc_classes:
        lines.append(f"    objc-classes:    [ {', '.join(sorted(objc_classes))} ]")
    lines.append('...')
    path.write_text('\n'.join(lines) + '\n')


def generate_ios17_tbd_stubs(tbd_dir: Path) -> list[Path]:
    tbd_dir.mkdir(parents=True, exist_ok=True)
    specs = [
        ('libSystem.B.tbd', '/usr/lib/libSystem.B.dylib', [
            '__Block_copy', '__Block_release',
            '_calloc', '_free', '_malloc', '_memcmp', '_memcpy', '_memset', '_bzero',
            '_mach_absolute_time', '_mach_task_self', '_mach_task_self_',
            '_pthread_mutex_destroy', '_pthread_mutex_init',
            '_pthread_mutex_lock', '_pthread_mutex_unlock',
            '_snprintf', '_strcmp', '_strlen', '_strstr', '_sysctlbyname',
            '___stack_chk_fail', '___stack_chk_guard',
        ], None),
        ('libobjc.A.tbd', '/usr/lib/libobjc.A.dylib', [
            '__objc_empty_cache',
            '_objc_alloc', '_objc_alloc_init', '_objc_autorelease',
            '_objc_autoreleaseReturnValue', '_objc_getClass',
            '_objc_msgSend', '_objc_msgSendSuper2',
            '_objc_opt_respondsToSelector',
            '_objc_release', '_objc_retain', '_objc_retainAutoreleasedReturnValue',
            '_objc_storeStrong', '_protocol_getName',
        ], ['NSObject']),
        ('CoreFoundation.tbd', '/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation', [
            '___CFConstantStringClassReference',
            '_CFPreferencesSetAppValue', '_CFRelease', '_CFRetain',
            '_CFStringCreateWithCString',
            '_kCFBooleanFalse', '_kCFPreferencesCurrentApplication',
        ], None),
        ('Foundation.tbd', '/System/Library/Frameworks/Foundation.framework/Foundation', None, [
            'NSArray', 'NSData', 'NSDictionary', 'NSError', 'NSString',
        ]),
        ('IOKit.tbd', '/System/Library/Frameworks/IOKit.framework/IOKit', [
            '_IOConnectCallStructMethod', '_IOConnectMapMemory64',
            '_IOConnectUnmapMemory64', '_IOObjectConformsTo',
            '_IOObjectRelease', '_IOObjectRetain',
            '_IORegistryEntryGetRegistryEntryID',
            '_IOServiceClose', '_IOServiceOpen',
        ], None),
        ('IOSurface.tbd', '/System/Library/Frameworks/IOSurface.framework/IOSurface', [
            '_IOSurfaceGetAllocSize', '_IOSurfaceGetBaseAddress',
            '_IOSurfaceGetBaseAddressOfPlane', '_IOSurfaceGetBytesPerRow',
            '_IOSurfaceGetBytesPerRowOfPlane', '_IOSurfaceGetHeight',
            '_IOSurfaceGetID', '_IOSurfaceGetWidth',
            '_IOSurfaceLock', '_IOSurfaceUnlock',
        ], None),
        ('Metal.tbd', '/System/Library/Frameworks/Metal.framework/Metal', None, [
            '_MTLDevice',
        ]),
    ]
    paths = []
    for fname, install_name, syms, classes in specs:
        p = tbd_dir / fname
        write_tbd_v4(p, install_name, syms, classes)
        paths.append(p)
    return paths


def parse_macho(data: bytes) -> dict:
    require(len(data) >= 32, 'Mach-O truncated')
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, _ = (
        struct.unpack_from('<8I', data, 0)
    )
    require((magic, cputype, cpusubtype) == (MH_MAGIC_64, CPU_TYPE_ARM64, 0),
            f'expected non-PAC arm64 Mach-O, got {(hex(magic), hex(cputype), hex(cpusubtype))}')
    require(32 + sizeofcmds <= len(data), 'truncated Mach-O load commands')
    cmds = []
    segments = {}
    first_sect_off = len(data)
    at = 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from('<II', data, at)
        require(cmdsize >= 8 and at + cmdsize <= 32 + sizeofcmds, 'invalid load command')
        cmds.append((cmd, at, cmdsize))
        if cmd == LC_SEGMENT_64:
            segname = data[at + 8:at + 24].split(b'\0', 1)[0].decode('ascii')
            vmaddr, vmsize, fileoff, filesize, maxp, initp, nsects, sflags = (
                struct.unpack_from('<QQQQIIII', data, at + 24)
            )
            segments[segname] = {
                'lc_off': at, 'vmaddr': vmaddr, 'vmsize': vmsize,
                'fileoff': fileoff, 'filesize': filesize, 'nsects': nsects,
            }
            sat = at + 72
            for _ in range(nsects):
                soff = struct.unpack_from('<I', data, sat + 48)[0]
                if soff and soff < first_sect_off:
                    first_sect_off = soff
                sat += 80
        at += cmdsize
    require(at == 32 + sizeofcmds, 'load command size mismatch')
    return {
        'filetype': filetype, 'ncmds': ncmds, 'sizeofcmds': sizeofcmds,
        'flags': flags, 'cmds': cmds, 'segments': segments,
        'first_sect_off': first_sect_off,
    }


def build_adhoc_superblob(code_bytes: bytes, identifier: str,
                          exec_seg_base: int, exec_seg_limit: int) -> tuple[bytes, str]:
    """Build 4 KiB-paged SHA-256 CS_ADHOC SuperBlob (CodeDirectory v0x20400)."""
    page_shift = 12
    page_size = 1 << page_shift
    code_limit = len(code_bytes)
    n_code_slots = (code_limit + page_size - 1) // page_size

    req_blob = struct.pack('>III', CSMAGIC_REQUIREMENTS, 12, 0)
    max_special = CSSLOT_REQUIREMENTS
    ident_bytes = identifier.encode('utf-8') + b'\x00'

    cd_header_size = 88
    ident_off = cd_header_size
    special_hashes_off = ident_off + len(ident_bytes)
    hash_off = special_hashes_off + max_special * 32
    cd_length = hash_off + n_code_slots * 32

    special_hashes = bytearray()
    for slot in range(max_special, 0, -1):
        if slot == CSSLOT_REQUIREMENTS:
            special_hashes += hashlib.sha256(req_blob).digest()
        else:
            special_hashes += b'\x00' * 32

    code_hashes = bytearray()
    for idx in range(n_code_slots):
        s = idx * page_size
        e = min(s + page_size, code_limit)
        code_hashes += hashlib.sha256(code_bytes[s:e]).digest()

    cd_header = struct.pack(
        '>IIIIIIIIIBBBBIIIIQQQQ',
        CSMAGIC_CODEDIRECTORY,
        cd_length,
        0x20400,
        CS_ADHOC,
        hash_off,
        ident_off,
        max_special,
        n_code_slots,
        code_limit,
        32,         # hashSize = SHA-256
        2,          # hashType = SHA-256
        0,          # platform
        page_shift, # 12 -> 4 KiB pages
        0, 0, 0, 0, 0,
        exec_seg_base,
        exec_seg_limit,
        0,          # execSegFlags = 0 (MH_BUNDLE, not main executable)
    )
    assert len(cd_header) == cd_header_size
    cd_blob = cd_header + ident_bytes + bytes(special_hashes) + bytes(code_hashes)
    assert len(cd_blob) == cd_length
    cdhash20 = hashlib.sha256(cd_blob).digest()[:20].hex()

    slots = [(CSSLOT_CODEDIRECTORY, cd_blob), (CSSLOT_REQUIREMENTS, req_blob)]
    super_hdr_sz = 12 + 8 * len(slots)
    cur = super_hdr_sz
    idx_bytes = bytearray()
    body_bytes = bytearray()
    for slot, raw in slots:
        idx_bytes += struct.pack('>II', slot, cur)
        body_bytes += raw
        cur += len(raw)

    superblob = (
        struct.pack('>III', CSMAGIC_EMBEDDED_SIGNATURE, cur, len(slots))
        + bytes(idx_bytes) + bytes(body_bytes)
    )
    return superblob, cdhash20


def sign_macho_adhoc_4k(data: bytes, identifier: str) -> tuple[bytes, str]:
    info = parse_macho(data)
    text_seg = info['segments']['__TEXT']
    linkedit = info['segments']['__LINKEDIT']
    buf = bytearray(data)

    existing = [c for c in info['cmds'] if c[0] == LC_CODE_SIGNATURE]
    if existing:
        _, cs_lc_off, _ = existing[0]
        old_off, _ = struct.unpack_from('<II', buf, cs_lc_off + 8)
        code_end = align_up(old_off, 16)
        buf = buf[:old_off]
    else:
        cs_lc_off = 32 + info['sizeofcmds']
        require(cs_lc_off + 16 <= info['first_sect_off'],
                'no spare Mach-O header space for LC_CODE_SIGNATURE')
        struct.pack_into('<II', buf, 16, info['ncmds'] + 1, info['sizeofcmds'] + 16)
        code_end = align_up(len(buf), 16)
    if len(buf) < code_end:
        buf += b'\x00' * (code_end - len(buf))

    dummy_sig, _ = build_adhoc_superblob(bytes(buf), identifier,
                                         text_seg['fileoff'], text_seg['filesize'])
    sig_size = align_up(len(dummy_sig), 16)
    new_len = code_end + sig_size
    new_le_fsz = new_len - linkedit['fileoff']
    new_le_vsz = align_up(new_le_fsz, 0x4000)

    struct.pack_into('<IIII', buf, cs_lc_off, LC_CODE_SIGNATURE, 16, code_end, sig_size)
    struct.pack_into('<Q', buf, linkedit['lc_off'] + 32, new_le_vsz)
    struct.pack_into('<Q', buf, linkedit['lc_off'] + 48, new_le_fsz)

    final_sig, cdhash20 = build_adhoc_superblob(bytes(buf), identifier,
                                                text_seg['fileoff'], text_seg['filesize'])
    require(len(final_sig) <= sig_size, 'signature grew after header patch')
    signed = bytes(buf) + final_sig + b'\x00' * (sig_size - len(final_sig))
    require(len(signed) == new_len, 'signed Mach-O length mismatch')
    return signed, cdhash20


def verify_signed_bundle(exe_path: Path, expected_id: str, objdump: str) -> dict:
    data = exe_path.read_bytes()
    info = parse_macho(data)
    require(info['filetype'] == MH_BUNDLE, f'expected MH_BUNDLE (8), got {info["filetype"]}')

    uuid_hex = None
    build_ver = None
    dylibs = []
    cs_loc = None
    has_chained = False
    for cmd, at, cmdsize in info['cmds']:
        if cmd == LC_UUID:
            uuid_hex = data[at + 8:at + 24].hex()
        elif cmd == LC_BUILD_VERSION:
            build_ver = struct.unpack_from('<III', data, at + 8)
        elif cmd == LC_LOAD_DYLIB:
            off = struct.unpack_from('<I', data, at + 8)[0]
            dylibs.append(data[at + off:at + cmdsize].split(b'\0', 1)[0].decode('utf-8'))
        elif cmd == LC_CODE_SIGNATURE:
            cs_loc = struct.unpack_from('<II', data, at + 8)
        elif cmd == LC_DYLD_CHAINED_FIXUPS:
            has_chained = True

    require(uuid_hex is not None, 'missing LC_UUID')
    require(build_ver == (2, 0x110000, 0x110000), f'unexpected LC_BUILD_VERSION: {build_ver}')
    require(cs_loc is not None, 'missing LC_CODE_SIGNATURE')

    # Verify SuperBlob, CodeDirectory header, identifier, and EVERY 4 KiB page hash!
    cs_off, cs_sz = cs_loc
    cs = data[cs_off:cs_off + cs_sz]
    smagic, slen, scnt = struct.unpack_from('>III', cs, 0)
    require(smagic == CSMAGIC_EMBEDDED_SIGNATURE and slen <= cs_sz and scnt >= 1,
            'corrupt CS SuperBlob')
    cd_blob = None
    for i in range(scnt):
        slot, boff = struct.unpack_from('>II', cs, 12 + i * 8)
        _, blen = struct.unpack_from('>II', cs, boff)
        if slot == CSSLOT_CODEDIRECTORY:
            cd_blob = cs[boff:boff + blen]
    require(cd_blob is not None, 'missing CSSLOT_CODEDIRECTORY')

    (magic, cd_len, version, flags, hash_off, ident_off, n_special, n_code,
     code_limit, hash_sz, hash_type, _plat, page_shift) = struct.unpack_from(
        '>IIIIIIIIIBBBB', cd_blob, 0
    )
    require((magic, version, flags, hash_sz, hash_type, page_shift) ==
            (CSMAGIC_CODEDIRECTORY, 0x20400, CS_ADHOC, 32, 2, 12),
            'unexpected CodeDirectory parameters')
    require(code_limit == cs_off, f'codeLimit {code_limit} != cs_off {cs_off}')
    ident = cd_blob[ident_off:cd_blob.index(b'\0', ident_off)].decode('utf-8')
    require(ident == expected_id, f'CodeDirectory identifier {ident!r} != {expected_id!r}')

    page_size = 1 << page_shift
    for idx in range(n_code):
        s = idx * page_size
        e = min(s + page_size, code_limit)
        got = cd_blob[hash_off + idx * 32:hash_off + (idx + 1) * 32]
        want = hashlib.sha256(data[s:e]).digest()
        require(got == want, f'SHA-256 mismatch on code page {idx}')
    cdhash20 = hashlib.sha256(cd_blob).digest()[:20].hex()

    # Verify ObjC metadata & chained-fixup superclass binding:
    # _OBJC_CLASS_$_NativeMaliDevice.superclass MUST bind directly to _OBJC_CLASS_$__MTLDevice!
    objc_out = subprocess.check_output(
        [objdump, '--macho', '--objc-meta-data', str(exe_path)], text=True
    )
    sym_out = subprocess.check_output(
        [objdump, '--macho', '--exports-trie', '--chained-fixups' if has_chained else '--bind',
         str(exe_path)], text=True
    )
    require('_OBJC_CLASS_$_NativeMaliDevice' in objc_out,
            'missing _OBJC_CLASS_$_NativeMaliDevice in __objc_classlist')
    if has_chained:
        import re
        m_sup = re.search(
            r'_OBJC_CLASS_\$_NativeMaliDevice\s+isa\s+0x[0-9a-f]+\s+superclass\s+0x([0-9a-f]+)',
            objc_out,
        )
        require(m_sup is not None, 'could not parse NativeMaliDevice superclass word')
        sup_word = int(m_sup.group(1), 16)
        require((sup_word >> 63) == 1, 'NativeMaliDevice superclass is not a chained bind')
        sup_ord = sup_word & 0xFFFFFF
        # Map chained import ordinal -> symbol name
        imports = {}
        cur_ord = None
        for line in sym_out.splitlines():
            mi = re.match(r'\s*dyld chained import\[(\d+)\]', line)
            if mi:
                cur_ord = int(mi.group(1))
            elif cur_ord is not None:
                mn = re.search(r'name_offset\s*=\s*\d+\s*\(([^)]+)\)', line)
                if mn:
                    imports[cur_ord] = mn.group(1)
        require(imports.get(sup_ord) == '_OBJC_CLASS_$__MTLDevice',
                f'NativeMaliDevice superclass ordinal {sup_ord} bound to {imports.get(sup_ord)!r}, '
                f'expected _OBJC_CLASS_$__MTLDevice')
    else:
        require('_OBJC_CLASS_$__MTLDevice' in objc_out,
                'NativeMaliDevice : _MTLDevice ObjC metadata missing')

    for req_sym in ('_OBJC_CLASS_$__MTLDevice', '_OBJC_METACLASS_$__MTLDevice',
                    '_IOServiceOpen', '_IOConnectCallStructMethod',
                    '_IOConnectMapMemory64', '_IOSurfaceGetBaseAddress',
                    '_native_mali_register_shader_compiler',
                    '_valhall_builtin_shader_compiler_ops'):
        require(req_sym in sym_out, f'missing expected symbol/import {req_sym}')

    return {
        'filetype': 'MH_BUNDLE',
        'uuid': uuid_hex,
        'build_version': [hex(x) for x in build_ver],
        'has_chained_fixups': has_chained,
        'dylibs': dylibs,
        'code_limit': code_limit,
        'page_size': page_size,
        'n_code_slots': n_code,
        'identifier': ident,
        'cdhash20': cdhash20,
        'verified_all_page_hashes': True,
        'verified_principal_superclass_MTLDevice': True,
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output-dir', type=Path, default=DEFAULT_OUT,
                        help='output directory (default: unixnu/work/mali-metal)')
    parser.add_argument('--clang', type=Path, default=DEFAULT_CLANG,
                        help='arm64-apple-ios17.0 clang executable')
    parser.add_argument('--lld', type=Path, default=DEFAULT_LLD,
                        help='ld64.lld executable')
    args = parser.parse_args()

    out = args.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    src_dir = REPO / 'drivers/NativeMtkMali/UserMetal'
    plugin_src = src_dir / 'NativeMaliMetalPlugin.m'
    shader_bridge_src = src_dir / 'ValhallShaderBridge.c'
    air_hdr = src_dir / 'AirMetallib.h'
    shaders_hdr = src_dir / 'ValhallShaders.h'
    valhall_hdr = src_dir / 'ValhallDesc.h'
    bridge_hdr = src_dir / 'MaliKernelBridge.h'
    metal_hdr = src_dir / 'MetalAbiDecl.h'
    abi_hdr = REPO / 'drivers/NativeMtkMali/MtkMaliAbi.h'

    clang = str(args.clang if args.clang.is_file() else shutil.which('clang'))
    lld = str(args.lld if args.lld.is_file() else shutil.which('ld64.lld'))
    objdump = shutil.which('llvm-objdump') or 'llvm-objdump'
    require(bool(clang) and bool(lld), 'clang-24 and ld64.lld are required')

    # 1. Generate Apple 21H461 arm64 TBD v4 stubs.
    tbd_dir = out / 'tbd'
    tbds = generate_ios17_tbd_stubs(tbd_dir)

    # 2a. Cross-compile Phase-4 Valhall v9 Shader Bridge (pure C11, -Wall -Wextra -Werror).
    bridge_obj = out / 'ValhallShaderBridge.o'
    bridge_cmd = [
        clang,
        '-target', 'arm64-apple-ios17.0',
        '-std=c11',
        '-nostdlibinc',
        '-DCPDAY11_MALI_NO_STDLIB_HDRS',
        '-O2',
        '-Wall', '-Wextra', '-Werror',
        '-I', str(src_dir),
        '-I', str(src_dir.parent),
        '-c', str(shader_bridge_src),
        '-o', str(bridge_obj),
    ]
    subprocess.run(bridge_cmd, check=True)

    # 2b. Cross-compile Objective-C plugin (-Wall -Wextra -Werror).
    obj_path = out / 'NativeMaliMetalPlugin.o'
    compile_cmd = [
        clang,
        '-target', 'arm64-apple-ios17.0',
        '-fobjc-runtime=ios-17.0',
        '-fno-objc-arc',
        '-nostdlibinc',
        '-DCPDAY11_MALI_NO_STDLIB_HDRS',
        '-O2',
        '-Wall', '-Wextra', '-Werror',
        '-Wno-objc-root-class',
        '-I', str(src_dir),
        '-I', str(src_dir.parent),
        '-c', str(plugin_src),
        '-o', str(obj_path),
    ]
    subprocess.run(compile_cmd, check=True)

    # 3. Link MH_BUNDLE via ld64.lld.
    bundle_dir = out / f'{BUNDLE_EXEC}.bundle'
    bundle_dir.mkdir(parents=True, exist_ok=True)
    exe_path = bundle_dir / BUNDLE_EXEC
    raw_exe = out / f'{BUNDLE_EXEC}.unsigned'
    link_cmd = [
        lld,
        '-arch', 'arm64',
        '-platform_version', 'ios', '17.0', '17.0',
        '-bundle',
        '-dead_strip',
        '-headerpad', '0x100',
        '-o', str(raw_exe),
        str(obj_path),
        str(bridge_obj),
        *[str(p) for p in tbds],
    ]
    subprocess.run(link_cmd, check=True)

    # 4. Write 21H461 iOS flat-bundle Info.plist.
    info_plist = bundle_dir / 'Info.plist'
    info_plist.write_bytes(plistlib.dumps({
        'CFBundleIdentifier': BUNDLE_ID,
        'CFBundleName': BUNDLE_EXEC,
        'CFBundleExecutable': BUNDLE_EXEC,
        'CFBundlePackageType': 'BNDL',
        'CFBundleVersion': '1',
        'CFBundleShortVersionString': '1.0',
        'MinimumOSVersion': '17.0',
        'NSPrincipalClass': PRINCIPAL_CLASS,
    }, fmt=plistlib.FMT_XML))

    # 5. Sign Mach-O MH_BUNDLE with 4 KiB-paged CS_ADHOC SHA-256 LC_CODE_SIGNATURE.
    signed_bytes, cdhash20 = sign_macho_adhoc_4k(raw_exe.read_bytes(), BUNDLE_ID)
    exe_path.write_bytes(signed_bytes)
    os.chmod(exe_path, 0o755)
    os.chmod(info_plist, 0o644)

    # 6. Strictly verify signed MH_BUNDLE.
    verify = verify_signed_bundle(exe_path, BUNDLE_ID, objdump)
    require(verify['cdhash20'] == cdhash20, 'CDHash verification mismatch')

    trust_report = {
        'bundle': f'{BUNDLE_EXEC}.bundle',
        'bundle_path': str(bundle_dir),
        'executable': str(exe_path),
        'executable_bytes': len(signed_bytes),
        'executable_sha256': hashlib.sha256(signed_bytes).hexdigest(),
        'info_plist_sha256': hashlib.sha256(info_plist.read_bytes()).hexdigest(),
        'cdhash20': cdhash20,
        'principal_class': PRINCIPAL_CLASS,
        'staging_target': '/private/var/ngpu/addons/NativeMaliMetal.bundle',
        'union_mount_view': '/System/Library/Extensions/NativeMaliMetal.bundle',
        'source_sha256': {
            plugin_src.name: hashlib.sha256(plugin_src.read_bytes()).hexdigest(),
            shader_bridge_src.name: hashlib.sha256(shader_bridge_src.read_bytes()).hexdigest(),
            air_hdr.name: hashlib.sha256(air_hdr.read_bytes()).hexdigest(),
            shaders_hdr.name: hashlib.sha256(shaders_hdr.read_bytes()).hexdigest(),
            valhall_hdr.name: hashlib.sha256(valhall_hdr.read_bytes()).hexdigest(),
            bridge_hdr.name: hashlib.sha256(bridge_hdr.read_bytes()).hexdigest(),
            metal_hdr.name: hashlib.sha256(metal_hdr.read_bytes()).hexdigest(),
            abi_hdr.name: hashlib.sha256(abi_hdr.read_bytes()).hexdigest(),
        },
        'macho_verification': verify,
        'hardware_tested': False,
    }
    (out / 'trust.json').write_text(json.dumps(trust_report, indent=2) + '\n')
    print(json.dumps(trust_report, indent=2))


if __name__ == '__main__':
    main()
