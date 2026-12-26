#!/usr/bin/env python3
"""Compile the Coolpad CPDAY11 NativeMtkBattery archive against an existing XNU recipe.

Replays XNU's exact arm64-apple-ios17.0 compilation flags from IOPlatformExpert.cpo.json
with -mgeneral-regs-only against:
  - drivers/NativeMtkBattery/NativeMtkBattery.cpp
  - drivers/NativeMtkBattery/NativeMtkBatteryInit.cpp
  - drivers/NativeMtkBattery/MtkBatteryPeerStubs.c (weak fallbacks for optional
    NativeMtkCharger / NativeMtkTypec Stage 9B hooks)
strips __DATA,__mod_init_func and globalizes __GLOBAL__sub_I_NativeMtkBattery.cpp
into NativeMtkBattery.late.o, archives libNativeMtkBattery.a, and verifies:
  - ARM64 Mach-O object headers and iOS 17.0 deployment target
  - Zero __DATA,__mod_init_func sections in the final archive
  - Zero FP/NEON instructions or vector/FP registers across all archived objects
  - Zero 128-bit runtime division helpers (__udivti3 / __divti3)
  - Preserved IOPMPowerSource::init(void) slot-13 (+0x68) dispatch in NativeMtkBatteryInit.o
  - Unresolved symbols checked against XNU mach.a (ONLY expected external symbols:
    _mtk_pwrap_available, _mtk_pwrap_read16, _mtk_pwrap_write16, and optionally
    _OSKextRegisterBoardClasses)
  - Optional real ld64.lld joint-link check against libNativeMtkCharger.a /
    libNativeMtkTypec.a verifying strong overrides with 0 duplicate symbols

Does not prepare XNU, link a kernel, or access any device.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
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
WEAK_PEER_SYMBOLS = frozenset({
    '_mtk_charger_available',
    '_mtk_charger_get_status',
    '_mtk_typec_available',
    '_mtk_typec_get_state',
})
FORBIDDEN_FP_OPCODE_RE = re.compile(
    r'^(?:f[a-z0-9]+|movi|mvni|fmov|dup|ins|umov|smov|ext|tbl|tbx|zip[12]|uzp[12]|trn[12]|'
    r'ld[1-4]r?|st[1-4]|cnt|addv|addp|uaddlv|saddlv|smin|smax|umin|umax|cmeq|cmgt|cmge|cmhi|cmhs|'
    r'shl|ushr|sshr|sli|sri|usra|ssra|bic|orr|eor|bsl|bit|bif)\b'
)
FORBIDDEN_FP_REG_RE = re.compile(r'\b(?:[vqdshb][0-9]|[vqdshb][12][0-9]|[vqdshb]3[01])\b')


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


def compile_command(record, source, destination, tree, is_c=False):
    """Replay the target ABI while redirecting all compiler output files."""
    arguments = record['arguments']
    command = []
    skip_value = {'-o', '-MF', '-MT', '-MQ', '-MJ', '-dependency-file', '-serialize-diagnostics'}
    if is_c:
        skip_value = skip_value | {'-x', '-stdlib'}
    index = 0
    replaced = False
    while index < len(arguments):
        value = arguments[index]
        if value == record['file']:
            if is_c:
                command += ['-x', 'c']
            command.append(str(source))
            replaced = True
        elif value in skip_value:
            index += 1
        elif value in ('-MD', '-MMD', '-MP', '-MG'):
            pass
        elif is_c and (value.startswith('-std=') or value in (
                '-fno-rtti', '-fno-exceptions', '-fapple-kext', '-mkernel',
                '-fno-c++-static-destructors', '-fsized-deallocation',
                '-fno-sized-deallocation', '-faligned-allocation',
                '-fno-aligned-allocation')):
            pass
        elif value == '-Xclang' and index + 1 < len(arguments) and arguments[index + 1].startswith('-W'):
            index += 1
        elif not value.startswith('-W'):
            command.append(value)
        index += 1
    if not replaced:
        raise ValueError('recipe file is not present in compiler arguments')
    if is_c:
        command += ['-std=gnu11', '-fno-builtin']
    command += ['-mgeneral-regs-only', '-o', str(destination), '-Wall', '-Wextra', '-Werror',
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


def audit_disassembly(objdump_tool, objects, init_obj_path):
    """Audit 0 FP/NEON, 0 __udivti3/__divti3, and preserved slot-13 (+0x68) init dispatch."""
    total_insns = 0
    fp_hits = []
    udivti3_hits = []
    init_saw_slot13 = False
    init_saw_slot21 = False

    for obj in objects:
        proc = subprocess.run([objdump_tool, '-d', str(obj)], check=True, text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        for line in proc.stdout.splitlines():
            m = re.match(r'^\s*[0-9a-f]+:\s+[0-9a-f]{8}\s+(\S+)(?:\s+(.*))?$', line)
            if not m:
                continue
            total_insns += 1
            mnemonic = m.group(1).lower()
            operands = (m.group(2) or '').split('//', 1)[0].split(';', 1)[0].strip().lower()
            if '__udivti3' in operands or '__divti3' in operands:
                udivti3_hits.append(f'{obj.name}: {line.strip()}')
            is_fp_op = bool(FORBIDDEN_FP_OPCODE_RE.match(mnemonic)) and (
                mnemonic.startswith('f') or bool(FORBIDDEN_FP_REG_RE.search(operands))
            )
            is_fp_reg = bool(FORBIDDEN_FP_REG_RE.search(operands))
            if is_fp_op or is_fp_reg:
                fp_hits.append(f'{obj.name}: {line.strip()}')
            if obj == init_obj_path and mnemonic == 'ldr':
                if '#0x68]' in operands:
                    init_saw_slot13 = True
                if '#0xa8]' in operands:
                    init_saw_slot21 = True

    if fp_hits:
        raise ValueError(f'FP/NEON instructions emitted in kernel driver: {fp_hits[:8]}')
    if udivti3_hits:
        raise ValueError(f'128-bit division helpers emitted: {udivti3_hits[:4]}')
    if not init_saw_slot13 or init_saw_slot21:
        raise ValueError(
            f'NativeMtkBatteryInit.o slot-13 check failed (slot13=#0x68:{init_saw_slot13}, '
            f'slot21=#0xa8:{init_saw_slot21}) — must dispatch IOPMPowerSource::init(void)!'
        )
    return {
        'total_instructions': total_insns,
        'fp_neon_instructions': 0,
        'udivti3_calls': 0,
        'init_slot13_verified': True,
    }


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


def verify_weak_stubs(nm_tool, stubs_obj):
    proc = subprocess.run([nm_tool, '-m', str(stubs_obj)], check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    weak_found = set()
    for line in proc.stdout.splitlines():
        if 'weak external' in line:
            sym = line.strip().split()[-1]
            weak_found.add(sym)
    missing = sorted(WEAK_PEER_SYMBOLS - weak_found)
    if missing:
        raise ValueError(f'MtkBatteryPeerStubs.o missing weak definitions: {missing}')
    return sorted(weak_found)


def check_symbols(nm_tool, archive, mach_archive):
    """Verify every undefined symbol in archive resolves in archive, mach.a, or allowed list."""
    arch_def, arch_undef = read_nm_symbols(nm_tool, archive)
    required_defs = {
        '_native_mtk_battery_late_probe',
        f'__GLOBAL__sub_I_{COMPONENT}.cpp',
    } | WEAK_PEER_SYMBOLS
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


def verify_joint_link(lld_tool, nm_tool, out_dir, battery_archive, charger_archive, typec_archive):
    """Test real ld64.lld -force_load joint link of Battery + Charger (+ optional Typec)."""
    peers = []
    if charger_archive and charger_archive.is_file():
        peers.append(('charger', charger_archive))
    if typec_archive and typec_archive.is_file():
        peers.append(('typec', typec_archive))
    if not peers:
        return None

    # Test BOTH link orders (Battery before peers — matching build-xnu-4k-baseline.sh —
    # and peers before Battery) to prove strong defs override weak stubs regardless of order.
    orders = [
        ('battery-first', [battery_archive] + [p for _, p in peers]),
        ('peers-first', [p for _, p in peers] + [battery_archive]),
    ]
    results = {}
    for label, archives in orders:
        out_dylib = out_dir / f'joint-link-{label}.dylib'
        cmd = [
            lld_tool, '-arch', 'arm64', '-platform_version', 'ios', '17.0', '17.0',
            '-dylib', '-undefined', 'dynamic_lookup', '-o', str(out_dylib),
        ]
        for ar in archives:
            cmd += ['-force_load', str(ar)]
        proc = subprocess.run(cmd, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if proc.returncode != 0:
            raise ValueError(f'joint link ({label}) failed:\n{proc.stdout}')
        nm_proc = subprocess.run([nm_tool, '-m', str(out_dylib)], check=True, text=True,
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        strong_overrides = {}
        for line in nm_proc.stdout.splitlines():
            for sym in WEAK_PEER_SYMBOLS:
                if line.endswith(' ' + sym) or line.strip().endswith(sym):
                    if 'external' in line and 'undefined' not in line:
                        strong_overrides[sym] = ('weak external' not in line)
        expected_strong = set()
        if any(k == 'charger' for k, _ in peers):
            expected_strong |= {'_mtk_charger_available', '_mtk_charger_get_status'}
        if any(k == 'typec' for k, _ in peers):
            expected_strong |= {'_mtk_typec_available', '_mtk_typec_get_state'}
        not_strong = sorted(s for s in expected_strong if not strong_overrides.get(s, False))
        if not_strong:
            raise ValueError(f'joint link ({label}) did not override weak stubs: {not_strong}')
        out_dylib.unlink(missing_ok=True)
        results[label] = {
            'status': 'PASS',
            'strong_overrides': sorted(expected_strong),
        }
    return {
        'peers': {k: str(p) for k, p in peers},
        'orders': results,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=DEFAULT_STAGE7_TREE,
                        help='prepared XNU tree containing .cache/xnu-work/osfmk')
    parser.add_argument('--recipe', type=Path,
                        help='IOPlatformExpert.cpo.json from the matching XNU build')
    parser.add_argument('--mach-archive', type=Path,
                        help='mach.development.bcm2837.a for unresolved symbol verification')
    parser.add_argument('--charger-archive', type=Path,
                        help='optional libNativeMtkCharger.a for ld64.lld joint-link check')
    parser.add_argument('--typec-archive', type=Path,
                        help='optional libNativeMtkTypec.a for ld64.lld joint-link check')
    parser.add_argument('--skip-symbol-check', action='store_true',
                        help='skip unresolved symbol check against mach.a')
    parser.add_argument('--skip-joint-link', action='store_true',
                        help='skip optional ld64.lld joint-link check against Charger/Typec')
    parser.add_argument('--force', action='store_true',
                        help='allow overwriting an existing output directory')
    parser.add_argument('--ar', default='',
                        help='archiver executable (default: llvm-ar or ar)')
    parser.add_argument('--objcopy', default='',
                        help='llvm-objcopy executable for stripping __DATA,__mod_init_func')
    parser.add_argument('--objdump', default='',
                        help='llvm-objdump executable for FP/NEON and slot-13 verification')
    parser.add_argument('--nm', default='',
                        help='llvm-nm executable for symbol verification')
    parser.add_argument('--lld', default='',
                        help='ld64.lld executable for joint-link verification')
    parser.add_argument('--output-dir', type=Path, required=True,
                        help='absolute directory for build artifacts')
    args = parser.parse_args()

    tree = args.tree.resolve()
    source = REPO / 'drivers' / COMPONENT / (COMPONENT + '.cpp')
    init_source = REPO / 'drivers' / COMPONENT / (COMPONENT + 'Init.cpp')
    stubs_source = REPO / 'drivers' / COMPONENT / 'MtkBatteryPeerStubs.c'
    recipe = args.recipe or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    )
    mach_archive = args.mach_archive or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.link/mach.development.bcm2837.a'
    )
    record = json.loads(recipe.read_text().strip().rstrip(','))

    if not args.output_dir.is_absolute():
        parser.error('--output-dir must be an absolute directory')
    if args.output_dir.exists() and not args.force:
        parser.error('--output-dir must be a new absolute directory (pass --force to overwrite)')
    out = args.output_dir.resolve()
    destination = out / (COMPONENT + '.o')
    late_destination = out / (COMPONENT + '.late.o')
    init_destination = out / (COMPONENT + 'Init.o')
    stubs_destination = out / 'MtkBatteryPeerStubs.o'

    command = compile_command(record, source, destination, tree, is_c=False)
    init_command = compile_command(record, init_source, init_destination, tree, is_c=False)
    stubs_command = compile_command(record, stubs_source, stubs_destination, tree, is_c=True)

    out.mkdir(parents=True, exist_ok=args.force)
    (out / 'compile-command.json').write_text(json.dumps(command, indent=2) + '\n')
    (out / 'init-compile-command.json').write_text(json.dumps(init_command, indent=2) + '\n')
    (out / 'stubs-compile-command.json').write_text(json.dumps(stubs_command, indent=2) + '\n')

    for cmd, log_name in (
        (command, 'compile.log'),
        (init_command, 'init-compile.log'),
        (stubs_command, 'stubs-compile.log'),
    ):
        result = subprocess.run(cmd, cwd=record['directory'], text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / log_name).write_text(result.stdout)
        if result.returncode:
            raise SystemExit(f'{log_name} failed:\n' + result.stdout[-4000:])

    raw_obj = destination.read_bytes()
    init_obj = init_destination.read_bytes()
    stubs_obj = stubs_destination.read_bytes()
    verify_object(raw_obj)
    verify_object(init_obj)
    verify_object(stubs_obj)
    if ('__DATA', '__mod_init_func') in macho_sections(init_obj):
        raise ValueError(f'{COMPONENT}Init.o must not contain __DATA,__mod_init_func')
    if ('__DATA', '__mod_init_func') in macho_sections(stubs_obj):
        raise ValueError('MtkBatteryPeerStubs.o must not contain __DATA,__mod_init_func')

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

    objdump = find_tool(args.objdump, 'llvm-objdump', command[0])
    disasm_report = audit_disassembly(
        objdump, [late_destination, init_destination, stubs_destination], init_destination
    )

    nm_tool = find_tool(args.nm, 'llvm-nm', command[0])
    weak_stubs = verify_weak_stubs(nm_tool, stubs_destination)

    ar_tool = args.ar if args.ar else (shutil.which('llvm-ar') or shutil.which('ar') or 'ar')
    archive = out / ('lib' + COMPONENT + '.a')
    if archive.exists():
        archive.unlink()
    ar_cmd = ar_tool.split() + [
        'rcs', str(archive), str(late_destination), str(init_destination), str(stubs_destination)
    ]
    subprocess.run(ar_cmd, check=True)

    symbol_report = None
    if not args.skip_symbol_check:
        symbol_report = check_symbols(nm_tool, archive, mach_archive)

    joint_report = None
    if not args.skip_joint_link:
        charger_ar = args.charger_archive or (
            REPO.parent / 'work/native-mtk-charger/libNativeMtkCharger.a'
        )
        typec_ar = args.typec_archive or (
            REPO.parent / 'work/native-mtk-typec/libNativeMtkTypec.a'
        )
        if not charger_ar.is_file():
            alt = tree / 'build/native-mtk-charger/libNativeMtkCharger.a'
            if alt.is_file():
                charger_ar = alt
        if not typec_ar.is_file():
            alt = tree / 'build/native-mtk-typec/libNativeMtkTypec.a'
            if alt.is_file():
                typec_ar = alt
        lld_tool = args.lld or shutil.which('ld64.lld') or '/usr/bin/ld64.lld'
        if Path(lld_tool).is_file() or shutil.which(lld_tool):
            joint_report = verify_joint_link(
                lld_tool, nm_tool, out, archive, charger_ar, typec_ar
            )

    report = {
        'source': str(source),
        'init_source': str(init_source),
        'stubs_source': str(stubs_source),
        'recipe': str(recipe),
        'object': str(destination),
        'late_object': str(late_destination),
        'init_object': str(init_destination),
        'stubs_object': str(stubs_destination),
        'archive': str(archive),
        'source_sha256': hashlib.sha256(source.read_bytes()).hexdigest(),
        'init_source_sha256': hashlib.sha256(init_source.read_bytes()).hexdigest(),
        'stubs_source_sha256': hashlib.sha256(stubs_source.read_bytes()).hexdigest(),
        'late_object_sha256': hashlib.sha256(late_obj).hexdigest(),
        'init_object_sha256': hashlib.sha256(init_obj).hexdigest(),
        'stubs_object_sha256': hashlib.sha256(stubs_obj).hexdigest(),
        'archive_sha256': hashlib.sha256(archive.read_bytes()).hexdigest(),
        'mod_init_func_stripped': True,
        'general_regs_only': True,
        'disassembly_audit': disasm_report,
        'weak_peer_stubs': weak_stubs,
        'deferred_init_symbol': f'__GLOBAL__sub_I_{COMPONENT}.cpp',
        'entry_symbol': 'native_mtk_battery_late_probe',
        'target': 'arm64-apple-ios17.0',
        'werror': True,
        'symbol_check': symbol_report,
        'joint_link_check': joint_report,
        'hardware_tested': False,
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
