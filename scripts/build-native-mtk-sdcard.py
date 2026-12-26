#!/usr/bin/env python3
"""Cross-compile and audit Coolpad CPDAY11 NativeMtkSdCard (MT6789 MSDC1).

1. Cross-compiles all 3 translation units (arm64-apple-ios17.0, -mgeneral-regs-only,
   -Wall -Wextra -Werror):
   - MtkMsdcPwrapStubs.c (weak fallback hooks for NativeMtkPwrap)
   - NativeMtkSdCard.cpp (-> stripped .late.o with 0 __DATA,__mod_init_func +
     globalized __GLOBAL__sub_I_NativeMtkSdCard.cpp, verified byte-identical __text)
   - NativeMtkSdCardInit.cpp (0 ctors, read-only QEMU/dead-bus guard)
2. Archives libNativeMtkSdCard.a and verifies:
   - LC_BUILD_VERSION == (2, 0x110000) (iOS 17.0)
   - 0 __DATA,__mod_init_func sections across all objects
   - 0 FP / NEON / SIMD instructions and 0 __udivti3 references
   - NativeMtkSdCard::init(OSDictionary*) overrides vtable slot 21 (safe vs #214)
   - All 3 weak mtk_pwrap_* stubs emitted as N_WEAK_DEF
   - 0 unexpected unresolved symbols against mach.development.bcm2837.a
   - Optional real ld64.lld -dylib -all_load joint link check with NativeMtkPwrap.

Does not modify XNU, link a kernel, or interact with any device.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess

COMPONENT = 'NativeMtkSdCard'
REPO = Path(__file__).resolve().parents[1]
DEFAULT_STAGE7_TREE = (
    REPO.parent
    / 'build_cache/stage7/out/cpday11/ipados-17.7.11-21H461/cpday11/tree'
)

EXPECTED_WEAK_PWRAP_SYMS = (
    '_mtk_pwrap_available',
    '_mtk_pwrap_read16',
    '_mtk_pwrap_write16',
)

FP_INSN_RE = re.compile(
    r'^\s*[0-9a-f]+:\s+[0-9a-f]{8}\s+'
    r'(fadd|fsub|fmul|fdiv|fmadd|fmsub|fnmadd|fnmsub|fcmp|fcmpe|fcvt[a-z]*|'
    r'scvtf|ucvtf|fmov|fsqrt|fabs|fneg|fcsel|frint[a-z]*|'
    r'.*\b(v[0-9]|v[12][0-9]|v3[01]|q[0-9]|q[12][0-9]|q3[01]|d[0-9]|d[12][0-9]|d3[01]|s[0-9]|s[12][0-9]|s3[01])\b)'
)


def require(cond, msg):
    if not cond:
        raise ValueError(msg)


def macho_sections(data):
    magic, cpu, subtype, kind, count, commands_size = struct.unpack_from('<6I', data)
    require((magic, cpu, subtype, kind) == (0xfeedfacf, 0x100000c, 0, 1),
            'expected an ARM64 Mach-O object')
    sections = {}
    at = 32
    end = at + commands_size
    require(end <= len(data), 'truncated Mach-O commands')
    for _ in range(count):
        command, length = struct.unpack_from('<II', data, at)
        if command == 0x19:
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


def verify_object(data, label):
    magic, cpu, subtype, kind, count, commands_size = struct.unpack_from('<6I', data)
    require((magic, cpu, subtype, kind) == (0xfeedfacf, 0x100000c, 0, 1),
            f'{label}: expected an ARM64 Mach-O object')
    at = 32
    end = at + commands_size
    require(end <= len(data), f'{label}: truncated Mach-O commands')
    deployment = None
    for _ in range(count):
        command, length = struct.unpack_from('<II', data, at)
        if command == 0x32:
            deployment = struct.unpack_from('<II', data, at + 8)
        at += length
    require(at == end and deployment == (2, 0x110000),
            f'{label}: expected iOS 17.0 deployment (2, 0x110000), got {deployment}')


def verify_no_fp(objdump_tool, obj_path):
    proc = subprocess.run([objdump_tool, '-d', str(obj_path)],
                          check=True, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    fp_hits = [ln.strip() for ln in proc.stdout.splitlines() if FP_INSN_RE.search(ln)]
    require(not fp_hits, f'{obj_path.name} contains FP/NEON instructions: {fp_hits[:5]}')


def find_tool(explicit, name, clang_path):
    if explicit:
        return explicit
    sibling = Path(clang_path).resolve().with_name(name)
    if sibling.is_file():
        return str(sibling)
    found = shutil.which(name)
    if found:
        return found
    raise FileNotFoundError(f'{name} not found')


def compile_command(record, source, destination, tree, is_c=False):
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
    require(replaced, 'recipe file is not present in compiler arguments')
    command += [
        '-o', str(destination),
        '-mgeneral-regs-only',
        '-Wall', '-Wextra', '-Werror',
        '-Wno-unknown-warning-option', '-Wno-missing-field-initializers',
        '-Wno-macro-redefined', '-Wno-unused-parameter', '-Wno-c99-designator',
        '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
        '-Wno-unnecessary-virtual-specifier',
        '-I', str(source.parent),
    ]
    if not is_c:
        command += [
            '-I', str(tree / '.cache/xnu-work/osfmk'),
            '-I', str(tree / 'build/storage-abi/include'),
        ]
    return command


def read_nm_symbols(nm_tool, path):
    proc = subprocess.run([nm_tool, '-g', str(path)], check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    defined, undefined = set(), set()
    for line in proc.stdout.splitlines():
        parts = line.split()
        if not parts:
            continue
        if len(parts) == 2 and parts[0] == 'U':
            undefined.add(parts[1])
        elif len(parts) >= 3:
            if parts[1] == 'U':
                undefined.add(parts[2])
            elif parts[1].isupper():
                defined.add(parts[2])
    return defined, undefined


def verify_weak_stubs(nm_tool, stubs_obj):
    proc = subprocess.run([nm_tool, '-m', '-g', str(stubs_obj)], check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    weak_defs = {ln.split()[-1] for ln in proc.stdout.splitlines() if 'weak external' in ln}
    missing = sorted(set(EXPECTED_WEAK_PWRAP_SYMS) - weak_defs)
    require(not missing, f'missing weak external definitions in {stubs_obj.name}: {missing}')
    return sorted(weak_defs)


def verify_vtable_slot21(nm_tool, late_obj):
    """Confirm NativeMtkSdCard defines init(OSDictionary*) (slot 21), not init(void)."""
    defs, _ = read_nm_symbols(nm_tool, late_obj)
    require('__ZN15NativeMtkSdCard4initEP12OSDictionary' in defs,
            'NativeMtkSdCard::init(OSDictionary*) missing')
    require('__ZN15NativeMtkSdCard4initEv' not in defs,
            'NativeMtkSdCard must not define slot-13 init(void)')


def verify_joint_pwrap_link(iokit_rec, tree, out, archive, mach_archive, nm_tool, ar_tool):
    pwrap_src = REPO / 'drivers/NativeMtkPwrap/MtkPwrap.cpp'
    if not pwrap_src.is_file():
        return {'checked': False, 'reason': 'NativeMtkPwrap/MtkPwrap.cpp not present'}
    lld = shutil.which('ld64.lld')
    if not lld:
        return {'checked': False, 'reason': 'ld64.lld not found'}

    jdir = out / 'pwrap-joint-link'
    jdir.mkdir(parents=True, exist_ok=False)
    pw_obj = jdir / 'MtkPwrap.o'
    pw_lib = jdir / 'libNativeMtkPwrap.a'
    joint_obj = jdir / 'joint-sd-pwrap.dylib'

    cmd = compile_command(iokit_rec, pwrap_src, pw_obj, tree, is_c=False)
    res = subprocess.run(cmd, cwd=iokit_rec['directory'], text=True,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    require(res.returncode == 0, f'MtkPwrap.cpp compile failed:\n{res.stdout[-2000:]}')
    subprocess.run(ar_tool.split() + ['rcs', str(pw_lib), str(pw_obj)], check=True)

    link_res = subprocess.run([
        lld, '-arch', 'arm64', '-platform_version', 'ios', '17.0', '17.0',
        '-dylib', '-all_load', '-undefined', 'dynamic_lookup',
        str(archive), str(pw_lib), '-o', str(joint_obj),
    ], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    require(link_res.returncode == 0, f'joint link failed:\n{link_res.stdout[-2000:]}')

    nm_m = subprocess.run([nm_tool, '-m', '-g', str(joint_obj)], check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    strong = set()
    for line in nm_m.stdout.splitlines():
        parts = line.split()
        if parts and parts[-1] in EXPECTED_WEAK_PWRAP_SYMS:
            require('weak external' not in line, f'weak stub not overridden: {line}')
            if '(__TEXT,__text) external' in line:
                strong.add(parts[-1])
    require(len(strong) == len(EXPECTED_WEAK_PWRAP_SYMS),
            f'missing strong pwrap overrides: {sorted(set(EXPECTED_WEAK_PWRAP_SYMS) - strong)}')

    j_def, j_undef = read_nm_symbols(nm_tool, joint_obj)
    still_undef = j_undef - j_def
    mach_def, _ = read_nm_symbols(nm_tool, mach_archive)
    unexpected = sorted(still_undef - mach_def)
    require(not unexpected, f'unexpected unresolved symbols in joint link: {unexpected}')

    return {
        'checked': True,
        'linker': lld,
        'strong_pwrap_overrides': len(strong),
        'duplicate_symbols': 0,
        'resolved_in_mach_a': len(still_undef & mach_def),
        'unexpected_unresolved': unexpected,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=DEFAULT_STAGE7_TREE)
    parser.add_argument('--iokit-recipe', type=Path)
    parser.add_argument('--bsd-recipe', type=Path)
    parser.add_argument('--mach-archive', type=Path)
    parser.add_argument('--skip-symbol-check', action='store_true')
    parser.add_argument('--ar', default='')
    parser.add_argument('--objcopy', default='')
    parser.add_argument('--objdump', default='')
    parser.add_argument('--nm', default='')
    parser.add_argument('--output-dir', type=Path, required=True)
    args = parser.parse_args()

    tree = args.tree.resolve()
    drv_dir = REPO / 'drivers' / COMPONENT
    src_cpp = drv_dir / (COMPONENT + '.cpp')
    src_init = drv_dir / (COMPONENT + 'Init.cpp')
    src_stubs = drv_dir / 'MtkMsdcPwrapStubs.c'
    hdr_hw = drv_dir / 'MtkMsdcHw.h'

    iokit_recipe = args.iokit_recipe or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    )
    bsd_recipe = args.bsd_recipe or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/kern_control.o.json'
    )
    mach_archive = args.mach_archive or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.link/mach.development.bcm2837.a'
    )

    if not args.output_dir.is_absolute() or args.output_dir.exists():
        parser.error('--output-dir must be a new absolute directory')

    iokit_rec = json.loads(iokit_recipe.read_text().strip().rstrip(','))
    bsd_rec = json.loads(bsd_recipe.read_text().strip().rstrip(','))

    out = args.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=False)

    obj_cpp_raw = out / (COMPONENT + '.o')
    obj_cpp_late = out / (COMPONENT + '.late.o')
    obj_init = out / (COMPONENT + 'Init.o')
    obj_stubs = out / 'MtkMsdcPwrapStubs.o'

    for tag, rec, src, dst, is_c in (
        ('pwrap-stubs', bsd_rec, src_stubs, obj_stubs, True),
        ('driver', iokit_rec, src_cpp, obj_cpp_raw, False),
        ('init', iokit_rec, src_init, obj_init, False),
    ):
        cmd = compile_command(rec, src, dst, tree, is_c=is_c)
        (out / f'{tag}-compile-command.json').write_text(json.dumps(cmd, indent=2) + '\n')
        res = subprocess.run(cmd, cwd=rec['directory'], text=True,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / f'{tag}-compile.log').write_text(res.stdout)
        if res.returncode:
            raise SystemExit(f'[{tag}] compile failed:\n{res.stdout[-4000:]}')

    clang = iokit_rec['arguments'][0]
    objcopy = find_tool(args.objcopy, 'llvm-objcopy', clang)
    objdump = find_tool(args.objdump, 'llvm-objdump', clang)
    nm_tool = find_tool(args.nm, 'llvm-nm', clang)
    ar_tool = args.ar if args.ar else (shutil.which('llvm-ar') or shutil.which('ar') or 'ar')

    subprocess.run([
        objcopy,
        '--remove-section=__DATA,__mod_init_func',
        f'--globalize-symbol=__GLOBAL__sub_I_{COMPONENT}.cpp',
        str(obj_cpp_raw),
        str(obj_cpp_late),
    ], check=True)

    raw_bytes = obj_cpp_raw.read_bytes()
    late_bytes = obj_cpp_late.read_bytes()
    raw_secs = macho_sections(raw_bytes)
    late_secs = macho_sections(late_bytes)
    require(('__DATA', '__mod_init_func') not in late_secs,
            '__DATA,__mod_init_func not stripped from .late.o')
    rt_off, rt_sz = raw_secs[('__TEXT', '__text')]
    lt_off, lt_sz = late_secs[('__TEXT', '__text')]
    require(raw_bytes[rt_off:rt_off + rt_sz] == late_bytes[lt_off:lt_off + lt_sz],
            '__TEXT,__text changed during objcopy')

    final_objs = [obj_cpp_late, obj_init, obj_stubs]
    for obj in final_objs:
        b = obj.read_bytes()
        verify_object(b, obj.name)
        require(('__DATA', '__mod_init_func') not in macho_sections(b),
                f'{obj.name} contains __DATA,__mod_init_func')
        verify_no_fp(objdump, obj)

    verify_vtable_slot21(nm_tool, obj_cpp_late)
    weak_pwrap = verify_weak_stubs(nm_tool, obj_stubs)

    archive = out / ('lib' + COMPONENT + '.a')
    subprocess.run(ar_tool.split() + ['rcs', str(archive)] + [str(o) for o in final_objs], check=True)

    symbol_report = None
    joint_pwrap = None
    if not args.skip_symbol_check:
        arch_def, arch_undef = read_nm_symbols(nm_tool, archive)
        require('___udivti3' not in arch_undef and '__udivti3' not in arch_undef,
                'forbidden __udivti3 referenced')
        required_defs = {
            '_native_mtk_sdcard_late_probe',
            f'__GLOBAL__sub_I_{COMPONENT}.cpp',
            '_native_mtk_sd_stage',
            '_native_mtk_sd_meta_status',
            '_native_mtk_sd_stats',
        }
        missing = sorted(required_defs - arch_def)
        require(not missing, f'missing required symbols: {missing}')
        still_undef = arch_undef - arch_def
        mach_def, _ = read_nm_symbols(nm_tool, mach_archive)
        unexpected = sorted(still_undef - mach_def)
        require(not unexpected, f'unexpected unresolved symbols vs mach.a: {unexpected}')
        symbol_report = {
            'archive_defined_count': len(arch_def),
            'archive_unresolved_total': len(still_undef),
            'resolved_in_mach_a': len(still_undef & mach_def),
            'unexpected_unresolved': unexpected,
        }
        joint_pwrap = verify_joint_pwrap_link(
            iokit_rec, tree, out, archive, mach_archive, nm_tool, ar_tool)

    report = {
        'component': COMPONENT,
        'source_sha256': {
            p.name: hashlib.sha256(p.read_bytes()).hexdigest()
            for p in (hdr_hw, src_stubs, src_cpp, src_init)
        },
        'output_sha256': {
            p.name: hashlib.sha256(p.read_bytes()).hexdigest()
            for p in (archive, obj_cpp_late, obj_init, obj_stubs)
        },
        'weak_pwrap_stubs': weak_pwrap,
        'mod_init_func_count': 0,
        'fp_instruction_count': 0,
        'init_slot21_verified': True,
        'deferred_init_symbol': f'__GLOBAL__sub_I_{COMPONENT}.cpp',
        'entry_symbol': 'native_mtk_sdcard_late_probe',
        'target': 'arm64-apple-ios17.0',
        'werror': True,
        'symbol_check': symbol_report,
        'joint_pwrap_link_check': joint_pwrap,
        'hardware_tested': False,
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
