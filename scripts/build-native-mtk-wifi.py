#!/usr/bin/env python3
"""Compile Coolpad CPDAY11 NativeMtkConnsys + NativeMtkWifi archives against XNU.

Replays XNU's exact arm64-apple-ios17.0 compilation flags from
IOPlatformExpert.cpo.json with -Wall -Wextra -Werror to produce:
  1. libNativeMtkConnsys.a (MtkConnsys.o — 0 __DATA,__mod_init_func)
  2. libNativeMtkWifi.a    (NativeMtkWifi.late.o + NativeMtkWifiInit.o — 0 __mod_init_func)

Audits:
  - LC_BUILD_VERSION == (2, 0x110000) (iOS 17.0)
  - 0 __DATA,__mod_init_func sections in all archived objects
  - __TEXT,__text byte-identical before/after objcopy strip+globalize
  - NativeMtkWifiUserClient (186-slot IOUserClient), IO80211Controller &
    IO80211Interface vtable slot counts & owned slots
  - 0 floating-point arithmetic instructions in disassembly
  - 0 unexpected undefined symbols against mach.development.bcm2837.{unstripped.noctf,a}
    + ubsan_minimal.o (+ libNativeMtkConnsys.a + optional weak mtk_pwrap_*)
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess

REPO = Path(__file__).resolve().parents[1]
USERCLIENT_SLOTS = 186
EXPECTED_UC_OWNED = [0, 1, 7, 168, 172, 177]
# Wait: IOUserClient::initWithTask / externalMethod / clientClose slot indices vary by
# exact overload; we verify exact slot count == 186 and verify required method names exist.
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
        '-I', str(REPO / 'drivers/NativeMtkConnsys'),
        '-I', str(REPO / 'drivers/NativeMtkWifi'),
        '-I', str(tree / '.cache/xnu-work/osfmk'),
        '-I', str(tree / '.cache/xnu-work/bsd'),
    ]
    return command


def audit_vtable(raw, info, vtable_sym, owner_tag, expected_slots=None, required_substrs=()):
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
    compiled = []
    idx = 0
    while (vtable + 16 + idx * 8) in relocs:
        compiled.append(relocs[vtable + 16 + idx * 8])
        idx += 1
    if expected_slots is not None and len(compiled) != expected_slots:
        raise ValueError(f'{vtable_sym} slot count {len(compiled)} != {expected_slots}')
    owned = [(i, n) for i, n in enumerate(compiled) if owner_tag in n]
    for req in required_substrs:
        if not any(req in n for _, n in owned):
            raise ValueError(f'{vtable_sym} missing required override matching {req!r}')
    return {
        'slots': len(compiled),
        'owned_slots': [i for i, _ in owned],
        'owned_names': [n for _, n in owned],
    }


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
        raise ValueError(f'FP arithmetic instructions found in {obj_path.name}: {fp_hits[:5]}')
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


def audit_undefs(nm_tool, archive, tree, extra_refs, allowed_weak=()):
    out = subprocess.check_output([nm_tool, '-u', str(archive)], text=True)
    undefs = {line.strip().split()[-1] for line in out.splitlines() if line.strip() and not line.endswith(':')}
    undefs -= collect_defined_symbols(nm_tool, archive)

    known = set(allowed_weak)
    candidates = [
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped.noctf',
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.a',
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/san/DEVELOPMENT/ubsan_minimal.o',
    ] + [Path(p) for p in extra_refs]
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


def run_compile(cmd, cwd, log_path):
    res = subprocess.run(cmd, cwd=cwd, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log_path.write_text(res.stdout)
    if res.returncode:
        raise SystemExit(f'Compile failed ({log_path.name}):\n' + res.stdout[-4000:])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, required=True,
                        help='prepared XNU tree containing .cache/xnu-work/osfmk')
    parser.add_argument('--recipe', type=Path,
                        help='IOPlatformExpert.cpo.json from the matching XNU build')
    parser.add_argument('--ar', default='', help='archiver executable')
    parser.add_argument('--nm', default='', help='nm executable for symbol audit')
    parser.add_argument('--objcopy', default='', help='llvm-objcopy executable')
    parser.add_argument('--objdump', default='', help='llvm-objdump executable')
    parser.add_argument('--output-dir', type=Path, required=True,
                        help='absolute output directory')
    parser.add_argument('--force', action='store_true',
                        help='allow overwriting an existing output directory')
    args = parser.parse_args()

    tree = args.tree.resolve()
    connsys_src = REPO / 'drivers/NativeMtkConnsys/MtkConnsys.cpp'
    wifi_src = REPO / 'drivers/NativeMtkWifi/NativeMtkWifi.cpp'
    wifi_init_src = REPO / 'drivers/NativeMtkWifi/NativeMtkWifiInit.cpp'
    recipe = (args.recipe or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    )).resolve()
    record = json.loads(recipe.read_text().strip().rstrip(','))

    if not args.output_dir.is_absolute():
        parser.error('--output-dir must be an absolute path')
    if args.output_dir.exists() and not args.force:
        parser.error('--output-dir already exists; pass --force or choose a new directory')
    out = args.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=args.force)

    connsys_obj = out / 'MtkConnsys.o'
    wifi_obj = out / 'NativeMtkWifi.o'
    wifi_late_obj = out / 'NativeMtkWifi.late.o'
    wifi_init_obj = out / 'NativeMtkWifiInit.o'

    cmd_connsys = compile_command(record, connsys_src, connsys_obj, tree)
    cmd_wifi = compile_command(record, wifi_src, wifi_obj, tree)
    cmd_wifi_init = compile_command(record, wifi_init_src, wifi_init_obj, tree)
    (out / 'connsys-compile-command.json').write_text(json.dumps(cmd_connsys, indent=2) + '\n')
    (out / 'wifi-compile-command.json').write_text(json.dumps(cmd_wifi, indent=2) + '\n')
    (out / 'wifi-init-compile-command.json').write_text(json.dumps(cmd_wifi_init, indent=2) + '\n')

    run_compile(cmd_connsys, record['directory'], out / 'connsys-compile.log')
    run_compile(cmd_wifi, record['directory'], out / 'wifi-compile.log')
    run_compile(cmd_wifi_init, record['directory'], out / 'wifi-init-compile.log')

    connsys_raw = connsys_obj.read_bytes()
    wifi_raw = wifi_obj.read_bytes()
    wifi_init_raw = wifi_init_obj.read_bytes()
    connsys_info = parse_macho64(connsys_raw)
    wifi_info = parse_macho64(wifi_raw)
    wifi_init_info = parse_macho64(wifi_init_raw)

    if ('__DATA', '__mod_init_func') in connsys_info['sections']:
        raise ValueError('MtkConnsys.o must not contain __DATA,__mod_init_func')
    if ('__DATA', '__mod_init_func') in wifi_init_info['sections']:
        raise ValueError('NativeMtkWifiInit.o must not contain __DATA,__mod_init_func')

    vtable_audit = {
        'NativeMtkWifiUserClient': audit_vtable(
            wifi_raw, wifi_info, '__ZTV23NativeMtkWifiUserClient', '23NativeMtkWifiUserClient',
            expected_slots=USERCLIENT_SLOTS,
            required_substrs=('initWithTask', 'externalMethod', 'clientClose')),
        'IO80211Controller': audit_vtable(
            wifi_raw, wifi_info, '__ZTV17IO80211Controller', '17IO80211Controller',
            required_substrs=('getMetaClass',)),
        'IO80211Interface': audit_vtable(
            wifi_raw, wifi_info, '__ZTV16IO80211Interface', '16IO80211Interface',
            required_substrs=('getMetaClass', 'newUserClient')),
    }

    toolchain_root = REPO.parent / 'toolchain'
    clang_dir = Path(cmd_connsys[0]).resolve().parent
    objcopy = find_tool(args.objcopy, [clang_dir / 'llvm-objcopy', 'llvm-objcopy'])
    objdump = find_tool(args.objdump, [clang_dir / 'llvm-objdump', 'llvm-objdump'])
    ar = find_tool(args.ar, [toolchain_root / 'CommandLineTools/usr/bin/ar', clang_dir / 'llvm-ar', 'ar'])
    nm = find_tool(args.nm, [toolchain_root / 'CommandLineTools/usr/bin/nm', clang_dir / 'llvm-nm', 'nm'])

    subprocess.run([
        objcopy,
        '--remove-section=__DATA,__mod_init_func',
        '--globalize-symbol=__GLOBAL__sub_I_NativeMtkWifi.cpp',
        str(wifi_obj),
        str(wifi_late_obj),
    ], check=True)

    wifi_late_raw = wifi_late_obj.read_bytes()
    wifi_late_info = parse_macho64(wifi_late_raw)
    if ('__DATA', '__mod_init_func') in wifi_late_info['sections']:
        raise ValueError('__DATA,__mod_init_func was not stripped from NativeMtkWifi.late.o')
    wt0 = wifi_info['sections'][('__TEXT', '__text')]
    wt1 = wifi_late_info['sections'][('__TEXT', '__text')]
    if wifi_raw[wt0['offset']:wt0['offset'] + wt0['size']] != wifi_late_raw[wt1['offset']:wt1['offset'] + wt1['size']]:
        raise ValueError('__TEXT,__text changed during deferred metaclass objcopy')

    fp_audit = {
        'MtkConnsys.o': audit_no_fp(objdump, connsys_obj),
        'NativeMtkWifi.late.o': audit_no_fp(objdump, wifi_late_obj),
        'NativeMtkWifiInit.o': audit_no_fp(objdump, wifi_init_obj),
    }

    connsys_ar = out / 'libNativeMtkConnsys.a'
    wifi_ar = out / 'libNativeMtkWifi.a'
    connsys_ar.unlink(missing_ok=True)
    wifi_ar.unlink(missing_ok=True)
    subprocess.run([ar, 'rcs', str(connsys_ar), str(connsys_obj)], check=True)
    subprocess.run([ar, 'rcs', str(wifi_ar), str(wifi_late_obj), str(wifi_init_obj)], check=True)

    # Weak-imported PMIC wrapper hooks provided by libNativeMtkPwrap.a when linked
    weak_pwrap = ('_mtk_pwrap_available', '_mtk_pwrap_read16', '_mtk_pwrap_write16')
    connsys_sym_audit = audit_undefs(nm, connsys_ar, tree, [], allowed_weak=weak_pwrap)
    wifi_sym_audit = audit_undefs(nm, wifi_ar, tree, [connsys_ar], allowed_weak=())

    if connsys_sym_audit['unexpected_undefs']:
        raise SystemExit(
            f"Unexpected unresolved symbols in {connsys_ar.name}: "
            f"{connsys_sym_audit['unexpected_undefs']}")
    if wifi_sym_audit['unexpected_undefs']:
        raise SystemExit(
            f"Unexpected unresolved symbols in {wifi_ar.name}: "
            f"{wifi_sym_audit['unexpected_undefs']}")

    report = {
        'archives': {
            'connsys': str(connsys_ar),
            'connsys_sha256': hashlib.sha256(connsys_ar.read_bytes()).hexdigest(),
            'wifi': str(wifi_ar),
            'wifi_sha256': hashlib.sha256(wifi_ar.read_bytes()).hexdigest(),
        },
        'sources_sha256': {
            'MtkConnsys.h': hashlib.sha256((REPO / 'drivers/NativeMtkConnsys/MtkConnsys.h').read_bytes()).hexdigest(),
            'MtkConnsys.cpp': hashlib.sha256(connsys_src.read_bytes()).hexdigest(),
            'MtkWifiHw.h': hashlib.sha256((REPO / 'drivers/NativeMtkWifi/MtkWifiHw.h').read_bytes()).hexdigest(),
            'MtkWifiMcu.h': hashlib.sha256((REPO / 'drivers/NativeMtkWifi/MtkWifiMcu.h').read_bytes()).hexdigest(),
            'MtkWifiWpa.h': hashlib.sha256((REPO / 'drivers/NativeMtkWifi/MtkWifiWpa.h').read_bytes()).hexdigest(),
            'OriginalIO80211ABI.h': hashlib.sha256((REPO / 'drivers/NativeMtkWifi/OriginalIO80211ABI.h').read_bytes()).hexdigest(),
            'NativeMtkWifi.cpp': hashlib.sha256(wifi_src.read_bytes()).hexdigest(),
            'NativeMtkWifiInit.cpp': hashlib.sha256(wifi_init_src.read_bytes()).hexdigest(),
        },
        'mod_init_func_zero': True,
        'deferred_init_symbol': '__GLOBAL__sub_I_NativeMtkWifi.cpp',
        'entry_symbol': 'native_mtk_wifi_late_probe',
        'vtable_audit': vtable_audit,
        'fp_audit': fp_audit,
        'connsys_symbol_audit': connsys_sym_audit,
        'wifi_symbol_audit': wifi_sym_audit,
        'target': 'arm64-apple-ios17.0',
        'werror': True,
        'hardware_tested': False,
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
