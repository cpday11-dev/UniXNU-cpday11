#!/usr/bin/env python3
"""Compile & audit the Coolpad CPDAY11 NativeMtkModem archive against an existing XNU recipe."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess

COMPONENT = 'NativeMtkModem'
REPO = Path(__file__).resolve().parents[1]
DEFAULT_STAGE7_TREE = (
    REPO.parent
    / 'build_cache/stage7_snapshot/out/cpday11/ipados-17.7.11-21H461/cpday11/tree'
)
FALLBACK_STAGE7_TREE = (
    REPO.parent
    / 'build_cache/stage7/out/cpday11/ipados-17.7.11-21H461/cpday11/tree'
)
ALLOWED_EXTERNAL_UNDEFS = frozenset({
    '_OSKextRegisterBoardClasses',
})
FP_INSN_RE = re.compile(
    r'^\s*[0-9a-f]+:\s+[0-9a-f ]+\t(fadd|fsub|fmul|fdiv|fmadd|fmsub|fnmadd|fnmsub|'
    r'fcmp|fcmpe|fcvt[a-z]*|scvtf|ucvtf|fmov|fneg|fabs|fsqrt|fmin|fmax|frint[a-z]*)\b',
    re.IGNORECASE,
)
INSN_LINE_RE = re.compile(r'^\s*[0-9a-f]+:\s+[0-9a-f ]+\t[a-z]')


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


def audit_disassembly(objdump_tool, obj_path):
    proc = subprocess.run([objdump_tool, '-d', str(obj_path)], check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    lines = proc.stdout.splitlines()
    fp_hits = [line.strip() for line in lines if FP_INSN_RE.match(line)]
    if fp_hits:
        raise ValueError(f'unexpected FP instructions in {obj_path.name}: {fp_hits[:5]}')
    insns = sum(1 for line in lines if INSN_LINE_RE.match(line))
    return insns, proc.stdout


def strip_mod_init_and_globalize(objcopy_tool, nm_tool, src_obj, dst_obj, out_dir):
    before = src_obj.read_bytes()
    before_secs = macho_sections(before)
    before_text = before_secs[('__TEXT', '__text')]

    nm_proc = subprocess.run([nm_tool, '-n', str(src_obj)], check=True, text=True,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    ctor_syms = []
    for line in nm_proc.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[1] == 't' and '_GLOBAL__sub_I_' in parts[2]:
            ctor_syms.append(parts[2])
    if len(ctor_syms) != 1:
        raise ValueError(f'expected 1 _GLOBAL__sub_I_ ctor in {src_obj.name}, got {ctor_syms}')
    ctor_sym = ctor_syms[0]

    redefine = out_dir / 'redefine.txt'
    redefine.write_text(f'{ctor_sym} _native_mtk_modem_register_classes\n')
    subprocess.run([
        objcopy_tool,
        '--remove-section=__DATA,__mod_init_func',
        f'--globalize-symbol={ctor_sym}',
        f'--redefine-syms={redefine}',
        str(src_obj), str(dst_obj),
    ], check=True)

    after = dst_obj.read_bytes()
    after_secs = macho_sections(after)
    if ('__DATA', '__mod_init_func') in after_secs:
        raise ValueError('__DATA,__mod_init_func was not removed')
    after_text = after_secs[('__TEXT', '__text')]
    if before[before_text[0]:before_text[0] + before_text[1]] != after[after_text[0]:after_text[0] + after_text[1]]:
        raise ValueError('__TEXT,__text mutated during objcopy strip')
    return ctor_sym


def check_slot21(init_disasm):
    # NativeMtkModemInit.o must invoke IOService::init(OSDictionary*) via slot 21 (+0xa8)
    for line in init_disasm.splitlines():
        if '[x8, #0xa8]' in line or '[x9, #0xa8]' in line or '#0xa8]' in line:
            return line.strip()
    raise ValueError('slot-21 (+0xa8) IOService::init(OSDictionary*) call not found in NativeMtkModemInit.o')


def check_symbols(nm_tool, archive, mach_a):
    def run_nm(args):
        return subprocess.run([nm_tool, *args], check=True, text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE).stdout

    undefs = sorted({
        line.strip().split()[-1]
        for line in run_nm(['-u', '-j', str(archive)]).splitlines()
        if line.strip() and not line.endswith(':')
    })
    defined_local = set()
    for line in run_nm(['--defined-only', '-g', str(archive)]).splitlines():
        parts = line.split()
        if len(parts) >= 3:
            defined_local.add(parts[-1])

    if '___udivti3' in undefs or '__udivti3' in undefs:
        raise ValueError('unexpected 128-bit division helper __udivti3 in archive')

    unresolved = [s for s in undefs if s not in defined_local]
    mach_defined = set()
    if mach_a.is_file():
        for line in run_nm(['--defined-only', '-g', str(mach_a)]).splitlines():
            parts = line.split()
            if len(parts) >= 3:
                mach_defined.add(parts[-1])
        missing = sorted(s for s in unresolved if s not in mach_defined and s not in ALLOWED_EXTERNAL_UNDEFS)
        if missing:
            raise ValueError(f'unexpected undefined symbols vs mach.a: {missing}')
        return len(unresolved), len([s for s in unresolved if s in mach_defined]), missing
    return len(unresolved), 0, []


def main():
    default_tree = DEFAULT_STAGE7_TREE if DEFAULT_STAGE7_TREE.is_dir() else FALLBACK_STAGE7_TREE
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=default_tree)
    parser.add_argument('--out-dir', type=Path,
                        default=REPO.parent / 'work/native-mtk-modem')
    parser.add_argument('--ar', default='')
    parser.add_argument('--nm', default='')
    parser.add_argument('--objcopy', default='')
    parser.add_argument('--objdump', default='')
    args = parser.parse_args()

    tree = args.tree.resolve()
    compile_db = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/compile_commands.json'
    if not compile_db.is_file():
        raise FileNotFoundError(f'compile_commands.json not found at {compile_db}')

    records = json.loads(compile_db.read_text())
    record = next(
        (r for r in records if r['file'].endswith('/IOPlatformExpert.cpp')),
        None,
    )
    if record is None:
        raise RuntimeError('IOPlatformExpert.cpp recipe not found in compile_commands.json')

    clang_path = record['arguments'][0]
    ar_tool = find_tool(args.ar, 'llvm-ar', clang_path)
    nm_tool = find_tool(args.nm, 'llvm-nm', clang_path)
    objcopy_tool = find_tool(args.objcopy, 'llvm-objcopy', clang_path)
    objdump_tool = find_tool(args.objdump, 'llvm-objdump', clang_path)

    out_dir = args.out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    drv_dir = REPO / 'drivers' / COMPONENT
    main_src = drv_dir / 'NativeMtkModem.cpp'
    init_src = drv_dir / 'NativeMtkModemInit.cpp'

    raw_main_obj = out_dir / 'NativeMtkModem.raw.o'
    main_obj = out_dir / 'NativeMtkModem.o'
    init_obj = out_dir / 'NativeMtkModemInit.o'
    archive = out_dir / f'lib{COMPONENT}.a'

    subprocess.run(compile_command(record, main_src, raw_main_obj, tree),
                   cwd=record['directory'], check=True)
    subprocess.run(compile_command(record, init_src, init_obj, tree),
                   cwd=record['directory'], check=True)

    verify_object(raw_main_obj.read_bytes())
    verify_object(init_obj.read_bytes())

    ctor_sym = strip_mod_init_and_globalize(objcopy_tool, nm_tool, raw_main_obj, main_obj, out_dir)
    if ('__DATA', '__mod_init_func') in macho_sections(init_obj.read_bytes()):
        raise ValueError('NativeMtkModemInit.o must not contain __DATA,__mod_init_func')

    main_insns, _ = audit_disassembly(objdump_tool, main_obj)
    init_insns, init_disasm = audit_disassembly(objdump_tool, init_obj)
    slot21_line = check_slot21(init_disasm)

    if archive.exists():
        archive.unlink()
    subprocess.run([ar_tool, 'rcs', str(archive), str(main_obj), str(init_obj)], check=True)

    mach_a = (
        tree
        / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.link'
        / 'mach.development.bcm2837.a'
    )
    total_undef, resolved_mach, missing = check_symbols(nm_tool, archive, mach_a)

    report = {
        'component': COMPONENT,
        'archive': str(archive),
        'archive_size': archive.stat().st_size,
        'archive_sha256': hashlib.sha256(archive.read_bytes()).hexdigest(),
        'globalized_ctor': ctor_sym,
        'mod_init_func_count': 0,
        'fp_instructions': 0,
        'total_instructions': main_insns + init_insns,
        'main_instructions': main_insns,
        'init_instructions': init_insns,
        'slot21_init_proof': slot21_line,
        'mach_a': str(mach_a),
        'undefs_total': total_undef,
        'undefs_resolved_in_mach_a': resolved_mach,
        'unexpected_undefs': missing,
    }
    (out_dir / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
