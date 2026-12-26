#!/usr/bin/env python3
"""Compile the Coolpad CPDAY11 NativeMtkSensors archive against an existing XNU recipe.

Replays XNU's exact arm64-apple-ios17.0 compilation flags from IOPlatformExpert.cpo.json
against drivers/NativeMtkSensors/NativeMtkSensors{,Init}.cpp (-Wall -Wextra -Werror),
strips __DATA,__mod_init_func + globalizes __GLOBAL__sub_I_NativeMtkSensors.cpp,
audits the 207-slot IOHIDDevice vtable of NativeMtkSensorDevice, archives
libNativeMtkSensors.a, and checks all undefined symbols against the XNU kernel
+ hid-original-bindings.o.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess

COMPONENT = 'NativeMtkSensors'
REPO = Path(__file__).resolve().parents[1]
HID_SLOTS = 207
# Owned NativeMtkSensorDevice vtable slots (verified against 21H461 __ZTV11IOHIDDevice):
#   0/1 dtors, 7 getMetaClass, 14 free, 86 start, 87 stop, 91 handleOpen,
#   140 newUserClient, 171 newTransportString, 173 newProductString, 180 newReportDescriptor
EXPECTED_OWNED_SLOTS = [0, 1, 7, 14, 86, 87, 91, 140, 171, 173, 180]
SPU_CLIENT_SLOTS = 186
# Owned NativeMtkSpuClient vtable slots (verified against 21H461 __ZTV12IOUserClient):
#   0/1 dtors, 7 getMetaClass, 168 externalMethod, 172 clientClose
EXPECTED_SPU_OWNED_SLOTS = [0, 1, 7, 168, 172]
EXPECTED_WEAK_PWRAP_SYMS = (
    '_mtk_pwrap_available',
    '_mtk_pwrap_read16',
    '_mtk_pwrap_write16',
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
        if cmd == 0x19:  # LC_SEGMENT_64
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
        elif cmd == 0x02:  # LC_SYMTAB
            symtab = struct.unpack_from('<4I', data, at + 8)
        elif cmd == 0x32:  # LC_BUILD_VERSION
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
    ]
    if not is_c:
        command += [
            '-I', str(REPO / 'drivers/NativeIlitekTouch'),
            '-I', str(tree / '.cache/xnu-work/osfmk'),
        ]
    return command


def audit_vtable(raw, info, vtable_sym, owner_tag, expected_slots, expected_owned):
    symbols = info['symbols']
    vtable = next((va for name, _, _, _, va in symbols if name == vtable_sym), None)
    if vtable is None:
        raise ValueError(f'missing {vtable_sym} in compiled object')
    relocs = {}
    for sec in info['seg_sections']:
        if sec['va'] <= vtable < sec['va'] + sec['size']:
            for i in range(sec['nreloc']):
                off, bits = struct.unpack_from('<2I', raw, sec['reloff'] + i * 8)
                if ((bits >> 27) & 1) and (bits >> 28) == 0 and ((bits >> 25) & 3) == 3:
                    relocs[sec['va'] + off] = symbols[bits & 0xFFFFFF][0]
    compiled = [relocs.get(vtable + 16 + i * 8) for i in range(expected_slots)]
    if not all(compiled) or (vtable + 16 + expected_slots * 8) in relocs:
        raise ValueError(f'{vtable_sym} is not exactly {expected_slots} entries')
    owned = [i for i, n in enumerate(compiled) if owner_tag in n]
    if owned != expected_owned:
        raise ValueError(f'{vtable_sym} owned slot mismatch: {owned} != {expected_owned}')
    return compiled, owned


def audit_sensor_vtable(raw, info):
    compiled, owned = audit_vtable(
        raw, info, '__ZTV21NativeMtkSensorDevice', '21NativeMtkSensorDevice',
        HID_SLOTS, EXPECTED_OWNED_SLOTS)
    _, spu_owned = audit_vtable(
        raw, info, '__ZTV18NativeMtkSpuClient', '18NativeMtkSpuClient',
        SPU_CLIENT_SLOTS, EXPECTED_SPU_OWNED_SLOTS)
    hid_bindings = sorted({n for n in compiled if '11IOHIDDevice' in n})
    return {
        'sensor_slots': HID_SLOTS,
        'sensor_owned_slots': owned,
        'hid_bindings_count': len(hid_bindings),
        'spu_client_slots': SPU_CLIENT_SLOTS,
        'spu_client_owned_slots': spu_owned,
    }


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


def audit_weak_pwrap_stubs(nm_tool, stubs_obj):
    out = subprocess.check_output([nm_tool, '-m', '-g', str(stubs_obj)], text=True)
    weak_defs = {ln.split()[-1] for ln in out.splitlines() if 'weak external' in ln}
    missing = sorted(set(EXPECTED_WEAK_PWRAP_SYMS) - weak_defs)
    if missing:
        raise SystemExit(f'Missing weak external definitions in {stubs_obj.name}: {missing}')
    return sorted(weak_defs)


def audit_no_fp(objdump_tool, obj_path):
    out = subprocess.check_output([objdump_tool, '-d', str(obj_path)], text=True)
    insn_re = re.compile(r'^\s*[0-9a-f]+:\s+[0-9a-f]{8}\s+(\S+)(.*)$')
    fp_reg_re = re.compile(r'\b[vqdshb]([0-9]|[12][0-9]|3[01])\b')
    fp_mnems = (
        'fadd', 'fsub', 'fmul', 'fdiv', 'fcmp', 'fcmpe', 'fcvt', 'scvtf', 'ucvtf',
        'fmov', 'fmadd', 'fmsub', 'fnmadd', 'fnmsub', 'fsqrt', 'fabs', 'fneg', 'fcsel', 'frint',
    )
    total = 0
    bad = []
    for line in out.splitlines():
        m = insn_re.match(line)
        if not m:
            continue
        total += 1
        mnem = m.group(1).lower()
        rest = m.group(2).lower()
        if mnem.startswith(fp_mnems) or fp_reg_re.search(rest):
            bad.append(line.strip())
    if bad:
        raise SystemExit(f'FP/NEON instructions found in {obj_path.name}: {bad[:8]}')
    return {'instructions': total, 'fp_neon_instructions': 0}


def audit_undefs(nm_tool, archive, tree, extra_objs):
    out = subprocess.check_output([nm_tool, '-u', str(archive)], text=True)
    undefs = {line.strip().split()[-1] for line in out.splitlines() if line.strip() and not line.endswith(':')}
    defined_in_archive = collect_defined_symbols(nm_tool, archive)
    undefs -= defined_in_archive

    known = set()
    candidates = [
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped.noctf',
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.a',
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/san/DEVELOPMENT/ubsan_minimal.o',
        tree / 'build/native-ilitek-touch/hid-original-bindings.o',
    ] + [Path(p) for p in extra_objs]
    used_sources = []
    seen = set()
    for cand in candidates:
        rcand = cand.resolve() if cand.exists() else cand
        if rcand in seen:
            continue
        if rcand.is_file():
            seen.add(rcand)
            known |= collect_defined_symbols(nm_tool, rcand)
            used_sources.append(str(rcand))

    unexpected = sorted(undefs - known) if used_sources else sorted(undefs)
    return {
        'total_undefs': len(undefs),
        'reference_binaries': used_sources,
        'unexpected_undefs': unexpected,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, required=True,
                        help='prepared XNU tree containing .cache/xnu-work/osfmk')
    parser.add_argument('--recipe', type=Path,
                        help='IOPlatformExpert.cpo.json from the matching XNU build')
    parser.add_argument('--bsd-recipe', type=Path,
                        help='kern_control.o.json C recipe from the matching XNU build')
    parser.add_argument('--ar', default='', help='archiver executable')
    parser.add_argument('--nm', default='', help='nm executable for symbol audit')
    parser.add_argument('--objcopy', default='', help='llvm-objcopy executable')
    parser.add_argument('--hid-bindings', type=Path,
                        help='optional hid-original-bindings.o for symbol resolution audit')
    parser.add_argument('--output-dir', type=Path, required=True,
                        help='absolute output directory')
    parser.add_argument('--force', action='store_true',
                        help='allow overwriting an existing output directory')
    args = parser.parse_args()

    tree = args.tree.resolve()
    source = REPO / 'drivers' / COMPONENT / (COMPONENT + '.cpp')
    init_source = REPO / 'drivers' / COMPONENT / (COMPONENT + 'Init.cpp')
    stubs_source = REPO / 'drivers' / COMPONENT / 'MtkSensorsPwrapStubs.c'
    recipe = (args.recipe or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    )).resolve()
    bsd_recipe = (args.bsd_recipe or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/kern_control.o.json'
    )).resolve()
    record = json.loads(recipe.read_text().strip().rstrip(','))
    bsd_record = json.loads(bsd_recipe.read_text().strip().rstrip(','))

    if not args.output_dir.is_absolute():
        parser.error('--output-dir must be an absolute path')
    if args.output_dir.exists() and not args.force:
        parser.error('--output-dir already exists; pass --force or choose a new directory')
    out = args.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=args.force)

    destination = out / (COMPONENT + '.o')
    late_destination = out / (COMPONENT + '.late.o')
    init_destination = out / (COMPONENT + 'Init.o')
    stubs_destination = out / 'MtkSensorsPwrapStubs.o'

    command = compile_command(record, source, destination, tree, is_c=False)
    init_command = compile_command(record, init_source, init_destination, tree, is_c=False)
    stubs_command = compile_command(bsd_record, stubs_source, stubs_destination, tree, is_c=True)
    (out / 'compile-command.json').write_text(json.dumps(command, indent=2) + '\n')
    (out / 'init-compile-command.json').write_text(json.dumps(init_command, indent=2) + '\n')
    (out / 'stubs-compile-command.json').write_text(json.dumps(stubs_command, indent=2) + '\n')

    res = subprocess.run(command, cwd=record['directory'], text=True,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out / 'compile.log').write_text(res.stdout)
    if res.returncode:
        raise SystemExit(res.stdout[-4000:])

    init_res = subprocess.run(init_command, cwd=record['directory'], text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out / 'init-compile.log').write_text(init_res.stdout)
    if init_res.returncode:
        raise SystemExit(init_res.stdout[-4000:])

    stubs_res = subprocess.run(stubs_command, cwd=bsd_record['directory'], text=True,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out / 'stubs-compile.log').write_text(stubs_res.stdout)
    if stubs_res.returncode:
        raise SystemExit(stubs_res.stdout[-4000:])

    raw_obj = destination.read_bytes()
    init_obj = init_destination.read_bytes()
    stubs_obj = stubs_destination.read_bytes()
    raw_info = parse_macho64(raw_obj)
    init_info = parse_macho64(init_obj)
    stubs_info = parse_macho64(stubs_obj)
    if ('__DATA', '__mod_init_func') in init_info['sections']:
        raise ValueError('NativeMtkSensorsInit.o must not contain __DATA,__mod_init_func')
    if ('__DATA', '__mod_init_func') in stubs_info['sections']:
        raise ValueError('MtkSensorsPwrapStubs.o must not contain __DATA,__mod_init_func')

    vtable_audit = audit_sensor_vtable(raw_obj, raw_info)

    toolchain_root = REPO.parent / 'toolchain'
    clang_dir = Path(command[0]).resolve().parent
    objcopy = find_tool(args.objcopy, [clang_dir / 'llvm-objcopy', 'llvm-objcopy'])
    objdump = find_tool('', [clang_dir / 'llvm-objdump', 'llvm-objdump'])
    ar = find_tool(args.ar, [toolchain_root / 'CommandLineTools/usr/bin/ar', clang_dir / 'llvm-ar', 'ar'])
    nm = find_tool(args.nm, [toolchain_root / 'CommandLineTools/usr/bin/nm', clang_dir / 'llvm-nm', 'nm'])

    subprocess.run([
        objcopy,
        '--remove-section=__DATA,__mod_init_func',
        f'--globalize-symbol=__GLOBAL__sub_I_{COMPONENT}.cpp',
        str(destination),
        str(late_destination),
    ], check=True)

    late_obj = late_destination.read_bytes()
    late_info = parse_macho64(late_obj)
    if ('__DATA', '__mod_init_func') in late_info['sections']:
        raise ValueError('__DATA,__mod_init_func was not stripped from .late.o')
    rt = raw_info['sections'][('__TEXT', '__text')]
    lt = late_info['sections'][('__TEXT', '__text')]
    if raw_obj[rt['offset']:rt['offset'] + rt['size']] != late_obj[lt['offset']:lt['offset'] + lt['size']]:
        raise ValueError('__TEXT,__text changed during deferred metaclass objcopy')

    weak_pwrap_stubs = audit_weak_pwrap_stubs(nm, stubs_destination)

    archive = out / ('lib' + COMPONENT + '.a')
    archive.unlink(missing_ok=True)
    subprocess.run([
        ar, 'rcs', str(archive),
        str(late_destination), str(init_destination), str(stubs_destination),
    ], check=True)

    extra_refs = [args.hid_bindings] if args.hid_bindings else []
    sym_audit = audit_undefs(nm, archive, tree, extra_refs)
    if sym_audit['unexpected_undefs']:
        raise SystemExit(f"Unexpected unresolved symbols in {archive.name}: {sym_audit['unexpected_undefs']}")
    if '___udivti3' in subprocess.check_output([nm, '-u', str(archive)], text=True):
        raise SystemExit(f'Forbidden ___udivti3 reference in {archive.name}')

    fp_audit = {
        late_destination.name: audit_no_fp(objdump, late_destination),
        init_destination.name: audit_no_fp(objdump, init_destination),
        stubs_destination.name: audit_no_fp(objdump, stubs_destination),
    }

    report = {
        'source': str(source),
        'init_source': str(init_source),
        'stubs_source': str(stubs_source),
        'archive': str(archive),
        'source_sha256': hashlib.sha256(source.read_bytes()).hexdigest(),
        'init_source_sha256': hashlib.sha256(init_source.read_bytes()).hexdigest(),
        'stubs_source_sha256': hashlib.sha256(stubs_source.read_bytes()).hexdigest(),
        'late_object_sha256': hashlib.sha256(late_obj).hexdigest(),
        'init_object_sha256': hashlib.sha256(init_obj).hexdigest(),
        'stubs_object_sha256': hashlib.sha256(stubs_obj).hexdigest(),
        'archive_sha256': hashlib.sha256(archive.read_bytes()).hexdigest(),
        'weak_pwrap_stubs': weak_pwrap_stubs,
        'mod_init_func_stripped': True,
        'deferred_init_symbol': f'__GLOBAL__sub_I_{COMPONENT}.cpp',
        'entry_symbol': 'native_mtk_sensors_late_probe',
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
