#!/usr/bin/env python3
"""Compile Coolpad CPDAY11 NativeMtkCamera archive against an existing XNU tree.

Replays XNU's exact arm64-apple-ios17.0 flags with -mgeneral-regs-only
-Wall -Wextra -Werror to produce libNativeMtkCamera.a, auditing:
  - LC_BUILD_VERSION == (2, 0x110000)
  - 0 __DATA,__mod_init_func sections in all archived objects
  - __TEXT,__text byte-identical before/after objcopy strip+globalize
  - NativeMtkCameraService (168 slots, slot 21 init(OSDictionary*)) &
    NativeMtkCameraUserClient (186 slots) vtables
  - 0 FP/NEON arithmetic instructions & 0 __udivti3
  - 0 unexpected undefined symbols against mach.development.bcm2837.{a,unstripped.noctf}
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess

COMPONENT = 'NativeMtkCamera'
REPO = Path(__file__).resolve().parents[1]
SERVICE_SLOTS = 168
USERCLIENT_SLOTS = 186
FP_INSN_RE = re.compile(
    r'^\s*[0-9a-f]+:\s+[0-9a-f]+\s+'
    r'(fadd|fsub|fmul|fdiv|fmadd|fmsub|fnmadd|fnmsub|'
    r'fcmp|fcmpe|fcvt[a-z0-9]*|scvtf|ucvtf|fmov|fsqrt|fabs|fneg|fmin|fmax|fcsel|'
    r'.*\b[vqdshb]([0-9]|[12][0-9]|3[01])\b)',
    re.IGNORECASE,
)


def parse_macho64(data):
    magic, cpu, subtype, kind, ncmds, sizeofcmds = struct.unpack_from('<6I', data, 0)
    if (magic, cpu, subtype, kind) != (0xfeedfacf, 0x100000c, 0, 1):
        raise ValueError('expected an ARM64 Mach-O object')
    at = 32
    end = at + sizeofcmds
    if end > len(data):
        raise ValueError('truncated Mach-O commands')
    deployment = None
    sections = {}
    seg_sections = []
    symtab = None
    for _ in range(ncmds):
        cmd, length = struct.unpack_from('<II', data, at)
        if cmd == 0x19:
            nsects = struct.unpack_from('<I', data, at + 64)[0]
            sec_at = at + 72
            for _ in range(nsects):
                sectname = data[sec_at:sec_at + 16].split(b'\0', 1)[0].decode()
                segname = data[sec_at + 16:sec_at + 32].split(b'\0', 1)[0].decode()
                va, size, offset, _, reloff, nreloc = struct.unpack_from('<QQIIII', data, sec_at + 32)
                sec = {
                    'segname': segname, 'sectname': sectname,
                    'va': va, 'size': size, 'offset': offset,
                    'reloff': reloff, 'nreloc': nreloc,
                }
                sections[(segname, sectname)] = sec
                seg_sections.append(sec)
                sec_at += 80
        elif cmd == 0x02:
            symtab = struct.unpack_from('<4I', data, at + 8)
        elif cmd == 0x32:
            deployment = struct.unpack_from('<II', data, at + 8)
        at += length
    if at != end or deployment != (2, 0x110000):
        raise ValueError(f'expected iOS 17.0 deployment, got {deployment}')
    symbols = []
    if symtab:
        symoff, nsyms, stroff, strsize = symtab
        strtab = data[stroff:stroff + strsize]
        for i in range(nsyms):
            strx, n_type, n_sect, n_desc, n_value = struct.unpack_from('<IBBHQ', data, symoff + i * 16)
            name = strtab[strx:].split(b'\0', 1)[0].decode('utf-8', 'replace') if strx < len(strtab) else ''
            symbols.append((name, n_type, n_sect, n_desc, n_value))
    return {'sections': sections, 'seg_sections': seg_sections, 'symbols': symbols}


def find_tool(explicit, candidates):
    if explicit:
        return explicit
    for c in candidates:
        p = Path(c)
        if p.is_file():
            return str(p)
        found = shutil.which(str(c))
        if found:
            return found
    raise FileNotFoundError(f'required tool not found among {candidates}')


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
    command += [
        '-o', str(destination),
        '-mgeneral-regs-only',
        '-Wall', '-Wextra', '-Werror',
        '-Wno-unknown-warning-option', '-Wno-missing-field-initializers',
        '-Wno-macro-redefined', '-Wno-unused-parameter', '-Wno-c99-designator',
        '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
        '-Wno-unnecessary-virtual-specifier',
        '-I', str(source.parent),
        '-I', str(tree / '.cache/xnu-work/osfmk'),
        '-I', str(tree / '.cache/xnu-work/bsd'),
    ]
    return command


def audit_vtable(raw, info, vtable_sym, owner_tag, expected_slots, required_slots):
    symbols = info['symbols']
    vtable = next((va for name, _, _, _, va in symbols if name == vtable_sym), None)
    if vtable is None:
        raise ValueError(f'missing {vtable_sym}')
    relocs = {}
    for sec in info['seg_sections']:
        if sec['va'] <= vtable < sec['va'] + sec['size']:
            for i in range(sec['nreloc']):
                off, bits = struct.unpack_from('<2I', raw, sec['reloff'] + i * 8)
                if ((bits >> 27) & 1) and (bits >> 28) == 0 and ((bits >> 25) & 3) == 3:
                    relocs[sec['va'] + off] = symbols[bits & 0xFFFFFF][0]
    compiled = []
    idx = 0
    while (vtable + 16 + idx * 8) in relocs:
        compiled.append(relocs[vtable + 16 + idx * 8])
        idx += 1
    if len(compiled) != expected_slots:
        raise ValueError(f'{vtable_sym} slot count {len(compiled)} != {expected_slots}')
    owned = [(i, n) for i, n in enumerate(compiled) if owner_tag in n]
    owned_map = dict(owned)
    for slot_idx, substr in required_slots.items():
        if slot_idx not in owned_map or substr not in owned_map[slot_idx]:
            raise ValueError(f'{vtable_sym}[{slot_idx}] expected {substr!r}, got {owned_map.get(slot_idx)!r}')
    return {'slots': len(compiled), 'owned_slots': [i for i, _ in owned], 'owned_names': [n for _, n in owned]}


def audit_no_fp(objdump_tool, obj_path):
    out = subprocess.check_output([objdump_tool, '-d', str(obj_path)], text=True)
    fp_hits = []
    insn_count = 0
    for line in out.splitlines():
        if re.match(r'^\s*[0-9a-f]+:\s+[0-9a-f]+\s+', line):
            insn_count += 1
            if FP_INSN_RE.match(line):
                fp_hits.append(line.strip())
    if fp_hits:
        raise ValueError(f'FP arithmetic instructions in {obj_path.name}: {fp_hits[:5]}')
    return {'instructions': insn_count, 'fp_arithmetic_instructions': 0}


def collect_defined_symbols(nm_tool, path):
    out = subprocess.check_output([nm_tool, '-g', '-U', str(path)], text=True, stderr=subprocess.DEVNULL)
    syms = set()
    for line in out.splitlines():
        s = line.strip()
        if not s or s.endswith(':'):
            continue
        parts = s.split()
        if len(parts) >= 2 and parts[-2] != 'U':
            syms.add(parts[-1])
    return syms


def audit_undefs(nm_tool, archive, tree):
    out = subprocess.check_output([nm_tool, '-u', str(archive)], text=True)
    undefs = {line.strip().split()[-1] for line in out.splitlines() if line.strip() and not line.endswith(':')}
    undefs -= collect_defined_symbols(nm_tool, archive)
    if '___udivti3' in undefs or '__udivti3' in undefs:
        raise ValueError('forbidden 128-bit division __udivti3 referenced')

    known = set()
    candidates = [
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped.noctf',
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.a',
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/san/DEVELOPMENT/ubsan_minimal.o',
    ]
    used = []
    seen = set()
    for cand in candidates:
        rcand = cand.resolve() if cand.exists() else cand
        if rcand not in seen and rcand.is_file():
            seen.add(rcand)
            known |= collect_defined_symbols(nm_tool, rcand)
            used.append(str(rcand))
    unexpected = sorted(undefs - known) if used else sorted(undefs)
    return {'total_undefs': len(undefs), 'reference_binaries': used, 'unexpected_undefs': unexpected}


def run_compile(cmd, cwd, log_path):
    res = subprocess.run(cmd, cwd=cwd, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log_path.write_text(res.stdout)
    if res.returncode:
        raise SystemExit(f'Compile failed ({log_path.name}):\n' + res.stdout[-4000:])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, required=True)
    parser.add_argument('--recipe', type=Path)
    parser.add_argument('--ar', default='')
    parser.add_argument('--nm', default='')
    parser.add_argument('--objcopy', default='')
    parser.add_argument('--objdump', default='')
    parser.add_argument('--output-dir', type=Path, required=True)
    parser.add_argument('--force', action='store_true')
    args = parser.parse_args()

    tree = args.tree.resolve()
    src = REPO / 'drivers' / COMPONENT / (COMPONENT + '.cpp')
    init_src = REPO / 'drivers' / COMPONENT / (COMPONENT + 'Init.cpp')
    stubs_src = REPO / 'drivers' / COMPONENT / 'MtkCamI2c5Stubs.c'
    recipe = (args.recipe or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    )).resolve()
    record = json.loads(recipe.read_text().strip().rstrip(','))

    if not args.output_dir.is_absolute():
        parser.error('--output-dir must be an absolute path')
    if args.output_dir.exists() and not args.force:
        parser.error('--output-dir already exists; pass --force')
    out = args.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=args.force)

    obj = out / (COMPONENT + '.o')
    late_obj = out / (COMPONENT + '.late.o')
    init_obj = out / (COMPONENT + 'Init.o')
    stubs_obj = out / 'MtkCamI2c5Stubs.o'

    cmd = compile_command(record, src, obj, tree)
    init_cmd = compile_command(record, init_src, init_obj, tree)
    stubs_cmd = [
        cmd[0], '-target', 'arm64-apple-ios17.0', '-mgeneral-regs-only',
        '-O2', '-std=c11', '-ffreestanding', '-fno-builtin',
        '-Wall', '-Wextra', '-Werror', '-c', str(stubs_src), '-o', str(stubs_obj),
    ]
    run_compile(cmd, record['directory'], out / 'compile.log')
    run_compile(init_cmd, record['directory'], out / 'init-compile.log')
    run_compile(stubs_cmd, record['directory'], out / 'stubs-compile.log')

    raw = obj.read_bytes()
    init_raw = init_obj.read_bytes()
    stubs_raw = stubs_obj.read_bytes()
    info = parse_macho64(raw)
    init_info = parse_macho64(init_raw)
    stubs_info = parse_macho64(stubs_raw)
    if ('__DATA', '__mod_init_func') in init_info['sections']:
        raise ValueError('NativeMtkCameraInit.o must not contain __DATA,__mod_init_func')
    if ('__DATA', '__mod_init_func') in stubs_info['sections']:
        raise ValueError('MtkCamI2c5Stubs.o must not contain __DATA,__mod_init_func')

    vtable_audit = {
        'NativeMtkCameraService': audit_vtable(
            raw, info, '__ZTV22NativeMtkCameraService', '22NativeMtkCameraService',
            SERVICE_SLOTS, {7: 'getMetaClass', 14: 'free', 21: 'initEP12OSDictionary', 86: 'start', 87: 'stop', 140: 'newUserClient'}),
        'NativeMtkCameraUserClient': audit_vtable(
            raw, info, '__ZTV25NativeMtkCameraUserClient', '25NativeMtkCameraUserClient',
            USERCLIENT_SLOTS, {7: 'getMetaClass', 86: 'start', 168: 'externalMethod', 171: 'initWithTask', 172: 'clientClose', 178: 'clientMemoryForType'}),
    }

    toolchain_root = REPO.parent / 'toolchain'
    clang_dir = Path(cmd[0]).resolve().parent
    objcopy = find_tool(args.objcopy, [clang_dir / 'llvm-objcopy', 'llvm-objcopy'])
    objdump = find_tool(args.objdump, [clang_dir / 'llvm-objdump', 'llvm-objdump'])
    ar = find_tool(args.ar, [toolchain_root / 'CommandLineTools/usr/bin/ar', clang_dir / 'llvm-ar', 'ar'])
    nm = find_tool(args.nm, [toolchain_root / 'CommandLineTools/usr/bin/nm', clang_dir / 'llvm-nm', 'nm'])

    subprocess.run([
        objcopy, '--remove-section=__DATA,__mod_init_func',
        f'--globalize-symbol=__GLOBAL__sub_I_{COMPONENT}.cpp',
        str(obj), str(late_obj),
    ], check=True)

    late_raw = late_obj.read_bytes()
    late_info = parse_macho64(late_raw)
    if ('__DATA', '__mod_init_func') in late_info['sections']:
        raise ValueError('__DATA,__mod_init_func was not stripped')
    t0 = info['sections'][('__TEXT', '__text')]
    t1 = late_info['sections'][('__TEXT', '__text')]
    if raw[t0['offset']:t0['offset'] + t0['size']] != late_raw[t1['offset']:t1['offset'] + t1['size']]:
        raise ValueError('__TEXT,__text changed during objcopy')

    # Verify slot-21 init(OSDictionary*) call in NativeMtkCameraInit.o (+0xa8)
    init_dis = subprocess.check_output([objdump, '-d', str(init_obj)], text=True)
    if '#0xa8' not in init_dis.lower():
        raise ValueError('NativeMtkCameraInit.o did not emit slot-21 (#0xa8) init(OSDictionary*) dispatch')

    fp_audit = {
        'NativeMtkCamera.late.o': audit_no_fp(objdump, late_obj),
        'NativeMtkCameraInit.o': audit_no_fp(objdump, init_obj),
        'MtkCamI2c5Stubs.o': audit_no_fp(objdump, stubs_obj),
    }

    archive = out / ('lib' + COMPONENT + '.a')
    archive.unlink(missing_ok=True)
    subprocess.run([ar, 'rcs', str(archive), str(late_obj), str(init_obj), str(stubs_obj)], check=True)

    sym_audit = audit_undefs(nm, archive, tree)
    if sym_audit['unexpected_undefs']:
        raise SystemExit(f"Unexpected unresolved symbols: {sym_audit['unexpected_undefs']}")

    report = {
        'archive': str(archive),
        'archive_sha256': hashlib.sha256(archive.read_bytes()).hexdigest(),
        'sources_sha256': {
            'MtkCamHw.h': hashlib.sha256((REPO / 'drivers/NativeMtkCamera/MtkCamHw.h').read_bytes()).hexdigest(),
            'MtkCamAbi.h': hashlib.sha256((REPO / 'drivers/NativeMtkCamera/MtkCamAbi.h').read_bytes()).hexdigest(),
            'NativeMtkCamera.cpp': hashlib.sha256(src.read_bytes()).hexdigest(),
            'NativeMtkCameraInit.cpp': hashlib.sha256(init_src.read_bytes()).hexdigest(),
        },
        'mod_init_func_zero': True,
        'slot21_init_verified': True,
        'vtable_audit': vtable_audit,
        'fp_audit': fp_audit,
        'symbol_audit': sym_audit,
        'target': 'arm64-apple-ios17.0',
        'werror': True,
        'hardware_tested': False,
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
