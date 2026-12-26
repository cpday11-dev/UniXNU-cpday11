#!/usr/bin/env python3
"""Compile the Coolpad CPDAY11 NativeMtkPlatformMisc archive against an existing XNU recipe."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess

COMPONENT = 'NativeMtkPlatformMisc'
REPO = Path(__file__).resolve().parents[1]
DEFAULT_STAGE7_TREE = (
    REPO.parent
    / 'build_cache/stage7/out/cpday11/ipados-17.7.11-21H461/cpday11/tree'
)
ALLOWED_EXTERNAL_UNDEFS = frozenset({
    '_OSKextRegisterBoardClasses',
})
FP_INSN_RE = re.compile(
    r'^\s*[0-9a-f]+:\s+[0-9a-f ]+\t.*('
    r'\b[vqds][0-9]{1,2}\b|'
    r'\b(fadd|fsub|fmul|fdiv|fmadd|fmsub|fnmadd|fnmsub|'
    r'fcmp|fcmpe|fcvt[a-z]*|scvtf|ucvtf|fmov|fneg|fabs|fsqrt|fmin|fmax|frint[a-z]*|movi)\b)',
    re.IGNORECASE,
)


def macho_sections(data):
    magic, cpu, subtype, kind, count, commands_size = struct.unpack_from('<6I', data)
    if (magic, cpu, subtype, kind) != (0xfeedfacf, 0x100000c, 0, 1):
        raise ValueError('expected an ARM64 Mach-O object')
    sections = {}
    at = 32
    end = at + commands_size
    if end > len(data):
        raise ValueError('truncated Mach-O commands')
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


def compile_command(record, source, destination, tree):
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
        raise ValueError('recipe file is not present in compiler arguments')
    command += ['-o', str(destination), '-Wall', '-Wextra', '-Werror',
                '-mgeneral-regs-only',
                '-Wno-unknown-warning-option', '-Wno-missing-field-initializers',
                '-Wno-macro-redefined', '-Wno-unused-parameter', '-Wno-c99-designator',
                '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
                '-Wno-unnecessary-virtual-specifier',
                '-I', str(source.parent),
                '-I', str(tree / '.cache/xnu-work/osfmk')]
    return command


def verify_object(data):
    magic, cpu, subtype, kind, count, commands_size = struct.unpack_from('<6I', data)
    if (magic, cpu, subtype, kind) != (0xfeedfacf, 0x100000c, 0, 1):
        raise ValueError('expected an ARM64 Mach-O object')
    at = 32
    end = at + commands_size
    deployment = None
    for _ in range(count):
        command, length = struct.unpack_from('<II', data, at)
        if command == 0x32:
            deployment = struct.unpack_from('<II', data, at + 8)
        at += length
    if at != end or deployment != (2, 0x110000):
        raise ValueError(f'expected iOS 17.0 deployment, got {deployment}')


def check_no_fp(objdump_tool, obj_path):
    proc = subprocess.run([objdump_tool, '-d', str(obj_path)], check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    fp_hits = [line.strip() for line in proc.stdout.splitlines() if FP_INSN_RE.match(line)]
    if fp_hits:
        raise ValueError(f'unexpected FP instructions in {obj_path.name}: {fp_hits[:5]}')
    return 0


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


def check_symbols(nm_tool, archive, mach_archive):
    arch_def, arch_undef = read_nm_symbols(nm_tool, archive)
    required = {
        '_native_mtk_misc_late_probe',
        '_native_mtk_misc_reseed_entropy',
        '_native_mtk_misc_set_torch',
        '_native_mtk_misc_side_switch_pressed',
        f'__GLOBAL__sub_I_{COMPONENT}.cpp',
    }
    missing = sorted(required - arch_def)
    if missing:
        raise ValueError(f'missing required exported symbols: {missing}')
    if '___udivti3' in arch_undef:
        raise ValueError('forbidden ___udivti3 referenced')
    still_undef = arch_undef - arch_def
    mach_def, _ = read_nm_symbols(nm_tool, mach_archive)
    external_undef = sorted(still_undef - mach_def)
    unexpected = sorted(set(external_undef) - ALLOWED_EXTERNAL_UNDEFS)
    if unexpected:
        raise ValueError(f'unexpected unresolved symbols vs {mach_archive.name}: {unexpected}')
    return {
        'archive_unresolved_total': len(still_undef),
        'resolved_in_mach_a': len(still_undef & mach_def),
        'external_unresolved': external_undef,
        'unexpected_unresolved': unexpected,
        'mach_archive': str(mach_archive),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=DEFAULT_STAGE7_TREE)
    parser.add_argument('--recipe', type=Path)
    parser.add_argument('--mach-archive', type=Path)
    parser.add_argument('--skip-symbol-check', action='store_true')
    parser.add_argument('--ar', default='')
    parser.add_argument('--objcopy', default='')
    parser.add_argument('--objdump', default='')
    parser.add_argument('--nm', default='')
    parser.add_argument('--output-dir', type=Path, required=True)
    parser.add_argument('--force', action='store_true')
    args = parser.parse_args()

    tree = args.tree.resolve()
    source = REPO / 'drivers' / COMPONENT / (COMPONENT + '.cpp')
    init_source = REPO / 'drivers' / COMPONENT / (COMPONENT + 'Init.cpp')
    recipe = args.recipe or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    )
    mach_archive = args.mach_archive or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.link/mach.development.bcm2837.a'
    )
    record = json.loads(recipe.read_text().strip().rstrip(','))

    out = args.output_dir.resolve()
    if not args.output_dir.is_absolute():
        parser.error('--output-dir must be an absolute path')
    if out.exists():
        if not args.force:
            parser.error('--output-dir exists; pass --force')
        shutil.rmtree(out)

    destination = out / (COMPONENT + '.o')
    late_destination = out / (COMPONENT + '.late.o')
    init_destination = out / (COMPONENT + 'Init.o')

    command = compile_command(record, source, destination, tree)
    init_command = compile_command(record, init_source, init_destination, tree)

    out.mkdir(parents=True, exist_ok=False)
    for cmd, log_name in ((command, 'compile.log'), (init_command, 'init-compile.log')):
        res = subprocess.run(cmd, cwd=record['directory'], text=True,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / log_name).write_text(res.stdout)
        if res.returncode:
            raise SystemExit(res.stdout[-4000:])

    raw_obj = destination.read_bytes()
    init_obj = init_destination.read_bytes()
    verify_object(raw_obj)
    verify_object(init_obj)
    if ('__DATA', '__mod_init_func') in macho_sections(init_obj):
        raise ValueError(f'{COMPONENT}Init.o must not contain __DATA,__mod_init_func')

    objcopy = find_tool(args.objcopy, 'llvm-objcopy', command[0])
    subprocess.run([
        objcopy,
        '--remove-section=__DATA,__mod_init_func',
        f'--globalize-symbol=__GLOBAL__sub_I_{COMPONENT}.cpp',
        str(destination),
        str(late_destination),
    ], check=True)

    late_obj = late_destination.read_bytes()
    verify_object(late_obj)
    raw_secs = macho_sections(raw_obj)
    late_secs = macho_sections(late_obj)
    if ('__DATA', '__mod_init_func') in late_secs:
        raise ValueError('__DATA,__mod_init_func not stripped')
    r_off, r_sz = raw_secs[('__TEXT', '__text')]
    l_off, l_sz = late_secs[('__TEXT', '__text')]
    if raw_obj[r_off:r_off + r_sz] != late_obj[l_off:l_off + l_sz]:
        raise ValueError('__TEXT,__text mutated by objcopy')

    objdump = find_tool(args.objdump, 'llvm-objdump', command[0])
    fp_cnt = check_no_fp(objdump, late_destination) + check_no_fp(objdump, init_destination)

    ar_tool = args.ar if args.ar else (shutil.which('llvm-ar') or shutil.which('ar') or 'ar')
    archive = out / ('lib' + COMPONENT + '.a')
    subprocess.run(ar_tool.split() + ['rcs', str(archive), str(late_destination), str(init_destination)],
                   check=True)

    symbol_report = None
    if not args.skip_symbol_check:
        nm_tool = find_tool(args.nm, 'llvm-nm', command[0])
        symbol_report = check_symbols(nm_tool, archive, mach_archive)

    report = {
        'header_sha256': hashlib.sha256((REPO / 'drivers' / COMPONENT / 'MtkMiscHw.h').read_bytes()).hexdigest(),
        'source_sha256': hashlib.sha256(source.read_bytes()).hexdigest(),
        'init_source_sha256': hashlib.sha256(init_source.read_bytes()).hexdigest(),
        'archive': str(archive),
        'archive_sha256': hashlib.sha256(archive.read_bytes()).hexdigest(),
        'mod_init_func_stripped': True,
        'fp_instructions': fp_cnt,
        'target': 'arm64-apple-ios17.0',
        'werror': True,
        'symbol_check': symbol_report,
        'hardware_tested': False,
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
