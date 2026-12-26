#!/usr/bin/env python3
"""Compile the Coolpad CPDAY11 NativeMtkBattery archive against an existing XNU recipe.

Replays XNU's exact arm64-apple-ios17.0 compilation flags from IOPlatformExpert.cpo.json
against drivers/NativeMtkBattery/NativeMtkBattery.cpp and NativeMtkBatteryInit.cpp
(-Wall -Wextra -Werror), strips __DATA,__mod_init_func and globalizes
__GLOBAL__sub_I_NativeMtkBattery.cpp into NativeMtkBattery.late.o, archives
libNativeMtkBattery.a, and verifies:
  - ARM64 Mach-O object headers and iOS 17.0 deployment target
  - Zero __DATA,__mod_init_func sections in the final archive
  - Unresolved symbols checked against XNU mach.a (ONLY expected external symbols:
    _mtk_pwrap_available, _mtk_pwrap_read16, _mtk_pwrap_write16, and optionally
    _OSKextRegisterBoardClasses)

Does not prepare XNU, link a kernel, or access any device.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess

COMPONENT = 'NativeMtkBattery'
REPO = Path(__file__).resolve().parents[1]
DEFAULT_STAGE7_TREE = (
    REPO.parent
    / 'build_cache/stage7/out/cpday11/ipados-17.7.11-21H461/cpday11/tree'
)
ALLOWED_EXTERNAL_UNDEFS = frozenset({
    '_mtk_pwrap_available',
    '_mtk_pwrap_read16',
    '_mtk_pwrap_write16',
    '_OSKextRegisterBoardClasses',
})


def macho_sections(data):
    """Return {(segname, sectname): (fileoff, size)} from a 64-bit Mach-O object."""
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


def find_tool(explicit, name, clang_path):
    if explicit:
        return explicit
    sibling = Path(clang_path).resolve().with_name(name)
    if sibling.is_file():
        return str(sibling)
    found = shutil.which(name)
    if found:
        return found
    raise FileNotFoundError(f'{name} not found; pass explicit path')


def compile_command(record, source, destination, tree):
    """Replay the target ABI while redirecting all compiler output files."""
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
    if end > len(data):
        raise ValueError('truncated Mach-O commands')
    deployment = None
    for _ in range(count):
        if at + 8 > end:
            raise ValueError('truncated load command')
        command, length = struct.unpack_from('<II', data, at)
        if length < 8 or at + length > end:
            raise ValueError('invalid load command size')
        if command == 0x32:
            if length < 24:
                raise ValueError('truncated build version')
            deployment = struct.unpack_from('<II', data, at + 8)
        at += length
    if at != end or deployment != (2, 0x110000):
        raise ValueError(f'expected iOS 17.0 deployment, got {deployment}')


def read_nm_symbols(nm_tool, path):
    """Return (defined_set, undefined_set) using llvm-nm -g."""
    proc = subprocess.run([nm_tool, '-g', str(path)], check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    defined = set()
    undefined = set()
    for line in proc.stdout.splitlines():
        parts = line.split()
        if not parts:
            continue
        if len(parts) == 2 and parts[0] == 'U':
            undefined.add(parts[1])
        elif len(parts) >= 3:
            sym_type = parts[1]
            sym_name = parts[2]
            if sym_type == 'U':
                undefined.add(sym_name)
            elif sym_type.isupper():
                defined.add(sym_name)
    return defined, undefined


def check_symbols(nm_tool, archive, mach_archive):
    """Verify every undefined symbol in archive resolves in archive, mach.a, or allowed list."""
    arch_def, arch_undef = read_nm_symbols(nm_tool, archive)
    required_defs = {
        '_native_mtk_battery_late_probe',
        f'__GLOBAL__sub_I_{COMPONENT}.cpp',
    }
    missing_defs = sorted(required_defs - arch_def)
    if missing_defs:
        raise ValueError(f'missing required exported symbols in {archive.name}: {missing_defs}')
    still_undef = arch_undef - arch_def
    if not mach_archive.is_file():
        raise FileNotFoundError(f'XNU mach archive not found: {mach_archive}')
    mach_def, _ = read_nm_symbols(nm_tool, mach_archive)
    external_undef = sorted(still_undef - mach_def)
    unexpected = sorted(set(external_undef) - ALLOWED_EXTERNAL_UNDEFS)
    if unexpected:
        raise ValueError(f'unexpected unresolved symbols vs {mach_archive.name}: {unexpected}')
    return {
        'archive_defined': sorted(arch_def),
        'archive_unresolved_total': len(still_undef),
        'resolved_in_mach_a': len(still_undef & mach_def),
        'external_unresolved': external_undef,
        'unexpected_unresolved': unexpected,
        'mach_archive': str(mach_archive),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=DEFAULT_STAGE7_TREE,
                        help='prepared XNU tree containing .cache/xnu-work/osfmk')
    parser.add_argument('--recipe', type=Path,
                        help='IOPlatformExpert.cpo.json from the matching XNU build')
    parser.add_argument('--mach-archive', type=Path,
                        help='mach.development.bcm2837.a for unresolved symbol verification')
    parser.add_argument('--skip-symbol-check', action='store_true',
                        help='skip unresolved symbol check against mach.a')
    parser.add_argument('--ar', default='',
                        help='archiver executable (default: llvm-ar or ar)')
    parser.add_argument('--objcopy', default='',
                        help='llvm-objcopy executable for stripping __DATA,__mod_init_func')
    parser.add_argument('--nm', default='',
                        help='llvm-nm executable for symbol verification')
    parser.add_argument('--output-dir', type=Path, required=True,
                        help='new absolute directory; existing outputs are never overwritten')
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

    if not args.output_dir.is_absolute() or args.output_dir.exists():
        parser.error('--output-dir must be a new absolute directory')
    out = args.output_dir.resolve()
    destination = out / (COMPONENT + '.o')
    late_destination = out / (COMPONENT + '.late.o')
    init_destination = out / (COMPONENT + 'Init.o')

    command = compile_command(record, source, destination, tree)
    init_command = compile_command(record, init_source, init_destination, tree)

    out.mkdir(parents=True, exist_ok=False)
    (out / 'compile-command.json').write_text(json.dumps(command, indent=2) + '\n')
    (out / 'init-compile-command.json').write_text(json.dumps(init_command, indent=2) + '\n')

    result = subprocess.run(command, cwd=record['directory'], text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out / 'compile.log').write_text(result.stdout)
    if result.returncode:
        raise SystemExit(result.stdout[-4000:])

    init_result = subprocess.run(init_command, cwd=record['directory'], text=True,
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out / 'init-compile.log').write_text(init_result.stdout)
    if init_result.returncode:
        raise SystemExit(init_result.stdout[-4000:])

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
        raise ValueError('__DATA,__mod_init_func was not stripped from .late.o')
    raw_text_off, raw_text_sz = raw_secs[('__TEXT', '__text')]
    late_text_off, late_text_sz = late_secs[('__TEXT', '__text')]
    if raw_obj[raw_text_off:raw_text_off + raw_text_sz] != late_obj[late_text_off:late_text_off + late_text_sz]:
        raise ValueError('__TEXT,__text changed during deferred metaclass objcopy')

    ar_tool = args.ar if args.ar else (shutil.which('llvm-ar') or shutil.which('ar') or 'ar')
    archive = out / ('lib' + COMPONENT + '.a')
    ar_cmd = ar_tool.split() + ['rcs', str(archive), str(late_destination), str(init_destination)]
    subprocess.run(ar_cmd, check=True)

    symbol_report = None
    if not args.skip_symbol_check:
        nm_tool = find_tool(args.nm, 'llvm-nm', command[0])
        symbol_report = check_symbols(nm_tool, archive, mach_archive)

    report = {
        'source': str(source),
        'init_source': str(init_source),
        'recipe': str(recipe),
        'object': str(destination),
        'late_object': str(late_destination),
        'init_object': str(init_destination),
        'archive': str(archive),
        'source_sha256': hashlib.sha256(source.read_bytes()).hexdigest(),
        'init_source_sha256': hashlib.sha256(init_source.read_bytes()).hexdigest(),
        'late_object_sha256': hashlib.sha256(late_obj).hexdigest(),
        'init_object_sha256': hashlib.sha256(init_obj).hexdigest(),
        'archive_sha256': hashlib.sha256(archive.read_bytes()).hexdigest(),
        'mod_init_func_stripped': True,
        'deferred_init_symbol': f'__GLOBAL__sub_I_{COMPONENT}.cpp',
        'entry_symbol': 'native_mtk_battery_late_probe',
        'target': 'arm64-apple-ios17.0',
        'werror': True,
        'symbol_check': symbol_report,
        'hardware_tested': False,
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
