#!/usr/bin/env python3
"""Compile Coolpad CPDAY11 Tier-1 MediaTek kernel driver archives against an XNU recipe.

Replays XNU's exact arm64-apple-ios17.0 compilation flags from IOPlatformExpert.cpo.json
(-Wall -Wextra -Werror) to build and verify:
  1. libNativeMtkPwrap.a     (0 __DATA,__mod_init_func; shared pwrap@10026000 SWINF2 C ABI)
  2. libNativeMtkRtc.a       (early static ctor -> armdt_platform_clock_register, 0 OSMetaClass)
  3. libNativeMtkBacklight.a (deferred metaclass: __DATA,__mod_init_func stripped on
                              NativeMtkBacklight.late.o + 0 __mod_init_func on
                              NativeMtkBacklightInit.o; strong GopFramebuffer hooks)

Optionally cross-checks all undefined symbols across all three archives against
mach.development.bcm2837.a to verify zero unexpected unresolved symbols before linking.
Does not modify the XNU tree, link a kernel, or access any physical device.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess

REPO = Path(__file__).resolve().parents[1]

# Symbols resolved by optional peer archives (ArmDTPlatform) or XNU OSKext
# prelink helpers that may sit outside mach.development.bcm2837.a if linked
# via separate archives; verified explicitly so real typos never slip through.
ALLOWED_EXTERNAL_UNDEFS = {
    '_armdt_platform_clock_register',
}


def macho_sections(data):
    """Return {(segname, sectname): (fileoff, size)} from a 64-bit ARM64 Mach-O object."""
    magic, cpu, subtype, kind, count, commands_size = struct.unpack_from('<6I', data)
    if (magic, cpu, subtype, kind) != (0xfeedfacf, 0x100000c, 0, 1):
        raise ValueError('expected an ARM64 Mach-O object')
    sections = {}
    at = 32
    end = at + commands_size
    if end > len(data):
        raise ValueError('truncated Mach-O load commands')
    for _ in range(count):
        command, length = struct.unpack_from('<II', data, at)
        if command == 0x19:  # LC_SEGMENT_64
            nsects = struct.unpack_from('<I', data, at + 64)[0]
            sec_at = at + 72
            for _ in range(nsects):
                sectname = data[sec_at:sec_at + 16].split(b'\0', 1)[0].decode()
                segname = data[sec_at + 16:sec_at + 32].split(b'\0', 1)[0].decode()
                size, offset = struct.unpack_from('<QI', data, sec_at + 40)
                sections[(segname, sectname)] = (offset, size)
                sec_at += 80
        at += length
    return sections


def verify_ios17_object(data, label):
    magic, cpu, subtype, kind, count, commands_size = struct.unpack_from('<6I', data)
    if (magic, cpu, subtype, kind) != (0xfeedfacf, 0x100000c, 0, 1):
        raise ValueError(f'{label}: expected an ARM64 Mach-O object')
    at = 32
    end = at + commands_size
    if end > len(data):
        raise ValueError(f'{label}: truncated Mach-O commands')
    deployment = None
    for _ in range(count):
        if at + 8 > end:
            raise ValueError(f'{label}: truncated load command')
        command, length = struct.unpack_from('<II', data, at)
        if length < 8 or at + length > end:
            raise ValueError(f'{label}: invalid load command size')
        if command == 0x32:  # LC_BUILD_VERSION
            if length < 24:
                raise ValueError(f'{label}: truncated LC_BUILD_VERSION')
            deployment = struct.unpack_from('<II', data, at + 8)
        at += length
    if at != end or deployment != (2, 0x110000):
        raise ValueError(f'{label}: expected iOS 17.0 deployment, got {deployment}')


def verify_backlight_vtable_slot7(data):
    """Verify NativeMtkBacklight vtable slot 7 is getMetaClass and fits within 320 slots."""
    magic, cpu, subtype, kind, count, commands_size = struct.unpack_from('<6I', data)
    if (magic, cpu, subtype, kind) != (0xfeedfacf, 0x100000c, 0, 1):
        raise ValueError('expected an ARM64 Mach-O object')
    at = 32
    symtab = None
    secs = []
    for _ in range(count):
        command, length = struct.unpack_from('<II', data, at)
        if command == 0x19:
            nsects = struct.unpack_from('<I', data, at + 64)[0]
            sa = at + 72
            for _ in range(nsects):
                va, sz, off, align, reloff, nreloc = struct.unpack_from('<QQIIII', data, sa + 32)
                secs.append((va, sz, reloff, nreloc))
                sa += 80
        elif command == 0x2:
            symtab = struct.unpack_from('<4I', data, at + 8)
        at += length
    if symtab is None:
        raise ValueError('missing LC_SYMTAB in NativeMtkBacklight.late.o')
    symoff, nsyms, stroff, _ = symtab
    syms = []
    for i in range(nsyms):
        strx, typ, sect, desc, val = struct.unpack_from('<IBBHQ', data, symoff + i * 16)
        end = data.index(b'\0', stroff + strx)
        syms.append((data[stroff + strx:end].decode(), val))
    vtable = next((val for name, val in syms if name == '__ZTV18NativeMtkBacklight'), None)
    if vtable is None:
        raise ValueError('missing __ZTV18NativeMtkBacklight symbol')
    for va, sz, reloff, nreloc in secs:
        if va <= vtable < va + sz:
            rels = {}
            for i in range(nreloc):
                raddr, rbits = struct.unpack_from('<2I', data, reloff + i * 8)
                if ((rbits >> 27) & 1) and ((rbits >> 28) == 0) and (((rbits >> 25) & 3) == 3):
                    rels[va + raddr] = syms[rbits & 0xFFFFFF][0]
            slot7 = rels.get(vtable + 16 + 7 * 8)
            if slot7 != '__ZNK18NativeMtkBacklight12getMetaClassEv':
                raise ValueError(f'NativeMtkBacklight vtable[7] mismatch: {slot7}')
            slots = [
                (addr - (vtable + 16)) // 8
                for addr in rels
                if addr >= vtable + 16 and (addr - (vtable + 16)) % 8 == 0 and addr < vtable + 16 + 400 * 8
            ]
            max_slot = max(slots)
            if max_slot >= 320:
                raise ValueError(f'NativeMtkBacklight vtable max_slot {max_slot} >= 320')
            return {'slot7': slot7, 'max_slot': max_slot, 'cloned_slots': 320}
    raise ValueError('section containing __ZTV18NativeMtkBacklight not found')


def find_tool(explicit, name, clang_path):
    if explicit:
        return explicit
    sibling = Path(clang_path).resolve().with_name(name)
    if sibling.is_file():
        return str(sibling)
    found = shutil.which(name)
    if found:
        return found
    raise FileNotFoundError(f'{name} not found; pass --{name.replace("llvm-", "")} PATH')


def compile_command(record, source, destination, tree, extra_includes=()):
    """Replay the exact XNU target ABI while redirecting all outputs."""
    arguments = record['arguments']
    command = []
    skip_value = {'-o', '-MF', '-MT', '-MQ', '-MJ', '-dependency-file', '-serialize-diagnostics'}
    index = 0
    replaced = False
    while index < len(arguments):
        value = arguments[index]
        if value == record['file']:
            command.append(str(source))
            replaced = True
        elif value in skip_value:
            index += 1
        elif value in ('-MD', '-MMD', '-MP', '-MG'):
            pass
        elif value == '-Xclang' and index + 1 < len(arguments) and arguments[index + 1].startswith('-W'):
            index += 1
        elif not value.startswith('-W'):
            command.append(value)
        index += 1
    if not replaced:
        raise ValueError('recipe source file is not present in compiler arguments')
    command += [
        '-o', str(destination),
        '-Wall', '-Wextra', '-Werror',
        '-Wno-unknown-warning-option', '-Wno-missing-field-initializers',
        '-Wno-macro-redefined', '-Wno-unused-parameter', '-Wno-c99-designator',
        '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
        '-Wno-unnecessary-virtual-specifier',
        '-I', str(source.parent),
        '-I', str(tree / '.cache/xnu-work/osfmk'),
    ]
    for inc in extra_includes:
        command += ['-I', str(inc)]
    return command


def run_compile(command, cwd, log_path):
    res = subprocess.run(command, cwd=cwd, text=True,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log_path.write_text(res.stdout)
    if res.returncode != 0:
        raise SystemExit(f'compile failed ({log_path.name}):\n' + res.stdout[-4000:])


def nm_symbols(nm_tool, path, extra_args=()):
    res = subprocess.run([nm_tool, *extra_args, str(path)],
                         text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True)
    syms = set()
    for line in res.stdout.splitlines():
        parts = line.strip().split()
        if not parts:
            continue
        if len(parts) == 1 and parts[0].endswith(':'):
            continue
        syms.add(parts[-1])
    return syms


def sha256_file(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=REPO,
                        help='prepared XNU tree containing .cache/xnu-work/osfmk')
    parser.add_argument('--recipe', type=Path,
                        help='IOPlatformExpert.cpo.json from the matching XNU build')
    parser.add_argument('--ar', default='',
                        help='archiver executable (default: sibling llvm-ar or ar)')
    parser.add_argument('--objcopy', default='',
                        help='llvm-objcopy executable for stripping __DATA,__mod_init_func')
    parser.add_argument('--nm', default='',
                        help='llvm-nm executable for symbol verification')
    parser.add_argument('--mach-a', type=Path,
                        help='optional mach.development.bcm2837.a for undefined symbol audit')
    parser.add_argument('--output-dir', type=Path, required=True,
                        help='new absolute directory; existing outputs are never overwritten')
    args = parser.parse_args()

    tree = args.tree.resolve()
    recipe = args.recipe or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    )
    record = json.loads(recipe.read_text().strip().rstrip(','))
    clang = record['arguments'][0]
    ar = find_tool(args.ar, 'llvm-ar', clang) if not args.ar else args.ar
    objcopy = find_tool(args.objcopy, 'llvm-objcopy', clang)
    nm = find_tool(args.nm, 'llvm-nm', clang)

    if not args.output_dir.is_absolute() or args.output_dir.exists():
        parser.error('--output-dir must be a new absolute directory')
    out = args.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=False)

    pwrap_dir = REPO / 'drivers/NativeMtkPwrap'
    rtc_dir = REPO / 'drivers/NativeMtkRtc'
    bl_dir = REPO / 'drivers/NativeMtkBacklight'

    # 1. NativeMtkPwrap (0 __DATA,__mod_init_func).
    pwrap_src = pwrap_dir / 'MtkPwrap.cpp'
    pwrap_obj = out / 'MtkPwrap.o'
    pwrap_cmd = compile_command(record, pwrap_src, pwrap_obj, tree)
    (out / 'pwrap-compile-command.json').write_text(json.dumps(pwrap_cmd, indent=2) + '\n')
    run_compile(pwrap_cmd, record['directory'], out / 'pwrap-compile.log')
    pwrap_raw = pwrap_obj.read_bytes()
    verify_ios17_object(pwrap_raw, pwrap_obj.name)
    if ('__DATA', '__mod_init_func') in macho_sections(pwrap_raw):
        raise ValueError('MtkPwrap.o must not contain __DATA,__mod_init_func')
    pwrap_archive = out / 'libNativeMtkPwrap.a'
    subprocess.run(ar.split() + ['rcs', str(pwrap_archive), str(pwrap_obj)], check=True)

    # 2. NativeMtkRtc (early static ctor -> armdt_platform_clock_register; 0 OSMetaClass).
    rtc_src = rtc_dir / 'NativeMtkRtc.cpp'
    rtc_obj = out / 'NativeMtkRtc.o'
    rtc_cmd = compile_command(record, rtc_src, rtc_obj, tree, extra_includes=[pwrap_dir])
    (out / 'rtc-compile-command.json').write_text(json.dumps(rtc_cmd, indent=2) + '\n')
    run_compile(rtc_cmd, record['directory'], out / 'rtc-compile.log')
    rtc_raw = rtc_obj.read_bytes()
    verify_ios17_object(rtc_raw, rtc_obj.name)
    rtc_secs = macho_sections(rtc_raw)
    if ('__DATA', '__mod_init_func') not in rtc_secs:
        raise ValueError('NativeMtkRtc.o expected early __DATA,__mod_init_func registration')
    rtc_undefs = nm_symbols(nm, rtc_obj, ['-gu'])
    if any('OSMetaClass' in s for s in rtc_undefs):
        raise ValueError('NativeMtkRtc.o must not depend on OSMetaClass')
    rtc_archive = out / 'libNativeMtkRtc.a'
    subprocess.run(ar.split() + ['rcs', str(rtc_archive), str(rtc_obj)], check=True)

    # 3. NativeMtkBacklight (deferred metaclass + strong GopFramebuffer hooks).
    bl_src = bl_dir / 'NativeMtkBacklight.cpp'
    bl_init_src = bl_dir / 'NativeMtkBacklightInit.cpp'
    bl_obj = out / 'NativeMtkBacklight.o'
    bl_late_obj = out / 'NativeMtkBacklight.late.o'
    bl_init_obj = out / 'NativeMtkBacklightInit.o'

    bl_cmd = compile_command(record, bl_src, bl_obj, tree)
    bl_init_cmd = compile_command(record, bl_init_src, bl_init_obj, tree)
    (out / 'backlight-compile-command.json').write_text(json.dumps(bl_cmd, indent=2) + '\n')
    (out / 'backlight-init-compile-command.json').write_text(json.dumps(bl_init_cmd, indent=2) + '\n')
    run_compile(bl_cmd, record['directory'], out / 'backlight-compile.log')
    run_compile(bl_init_cmd, record['directory'], out / 'backlight-init-compile.log')

    bl_raw = bl_obj.read_bytes()
    bl_init_raw = bl_init_obj.read_bytes()
    verify_ios17_object(bl_raw, bl_obj.name)
    verify_ios17_object(bl_init_raw, bl_init_obj.name)
    if ('__DATA', '__mod_init_func') in macho_sections(bl_init_raw):
        raise ValueError('NativeMtkBacklightInit.o must not contain __DATA,__mod_init_func')

    subprocess.run([
        objcopy,
        '--remove-section=__DATA,__mod_init_func',
        '--globalize-symbol=__GLOBAL__sub_I_NativeMtkBacklight.cpp',
        str(bl_obj),
        str(bl_late_obj),
    ], check=True)
    bl_late_raw = bl_late_obj.read_bytes()
    verify_ios17_object(bl_late_raw, bl_late_obj.name)
    raw_secs = macho_sections(bl_raw)
    late_secs = macho_sections(bl_late_raw)
    if ('__DATA', '__mod_init_func') in late_secs:
        raise ValueError('__DATA,__mod_init_func was not stripped from NativeMtkBacklight.late.o')
    rt_off, rt_sz = raw_secs[('__TEXT', '__text')]
    lt_off, lt_sz = late_secs[('__TEXT', '__text')]
    if bl_raw[rt_off:rt_off + rt_sz] != bl_late_raw[lt_off:lt_off + lt_sz]:
        raise ValueError('__TEXT,__text changed during NativeMtkBacklight objcopy')
    vtable_audit = verify_backlight_vtable_slot7(bl_late_raw)

    bl_archive = out / 'libNativeMtkBacklight.a'
    subprocess.run(ar.split() + ['rcs', str(bl_archive), str(bl_late_obj), str(bl_init_obj)], check=True)

    # 4. Exported symbol verification across all 3 archives.
    pwrap_defs = nm_symbols(nm, pwrap_archive, ['-g', '--defined-only'])
    rtc_defs = nm_symbols(nm, rtc_archive, ['-g', '--defined-only'])
    bl_defs = nm_symbols(nm, bl_archive, ['-g', '--defined-only'])

    for req in ('_mtk_pwrap_available', '_mtk_pwrap_read16', '_mtk_pwrap_write16', '_native_mtk_pwrap_stats'):
        if req not in pwrap_defs:
            raise ValueError(f'libNativeMtkPwrap.a missing required export {req}')
    for req in ('_native_mtk_rtc_probe', '_native_mtk_rtc_stats'):
        if req not in rtc_defs:
            raise ValueError(f'libNativeMtkRtc.a missing required export {req}')
    for req in (
        '_native_mtk_backlight_late_probe',
        '_sheng_backlight_set_level',
        '_sheng_display_standby_notify',
        '_native_mtk_backlight_stats',
        '__GLOBAL__sub_I_NativeMtkBacklight.cpp',
    ):
        if req not in bl_defs:
            raise ValueError(f'libNativeMtkBacklight.a missing required export {req}')

    # 5. Optional unresolved symbol audit against mach.development.bcm2837.a.
    mach_a = args.mach_a
    if mach_a is None:
        default_mach = (
            tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.link/mach.development.bcm2837.a'
        )
        if default_mach.is_file():
            mach_a = default_mach

    undef_audit = None
    if mach_a is not None:
        all_undefs = (
            nm_symbols(nm, pwrap_archive, ['-gu'])
            | nm_symbols(nm, rtc_archive, ['-gu'])
            | nm_symbols(nm, bl_archive, ['-gu'])
        )
        local_defs = pwrap_defs | rtc_defs | bl_defs
        mach_defs = nm_symbols(nm, mach_a, ['-g', '--defined-only'])
        unresolved = sorted(all_undefs - local_defs - mach_defs - ALLOWED_EXTERNAL_UNDEFS)
        undef_audit = {
            'mach_a': str(mach_a),
            'total_undefs': len(all_undefs),
            'resolved_internally': sorted(all_undefs & local_defs),
            'allowed_external': sorted(all_undefs & ALLOWED_EXTERNAL_UNDEFS),
            'unexpected_undefs': unresolved,
        }
        if unresolved:
            raise ValueError(f'unexpected unresolved symbols: {unresolved}')

    report = {
        'recipe': str(recipe),
        'target': 'arm64-apple-ios17.0',
        'werror': True,
        'archives': {
            'NativeMtkPwrap': {
                'path': str(pwrap_archive),
                'sha256': sha256_file(pwrap_archive),
                'mod_init_func': False,
                'exports': sorted(pwrap_defs),
            },
            'NativeMtkRtc': {
                'path': str(rtc_archive),
                'sha256': sha256_file(rtc_archive),
                'mod_init_func': True,
                'exports': sorted(rtc_defs),
            },
            'NativeMtkBacklight': {
                'path': str(bl_archive),
                'sha256': sha256_file(bl_archive),
                'late_mod_init_func': False,
                'init_mod_init_func': False,
                'vtable_audit': vtable_audit,
                'exports': sorted(bl_defs),
            },
        },
        'undef_audit': undef_audit,
        'hardware_tested': False,
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
