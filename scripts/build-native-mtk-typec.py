#!/usr/bin/env python3
"""Build and verify NativeMtkTypec (UPM7610 Type-C / USB-PD TCPCi) for UniXNU arm64.

Compiles MtkTypecI2c5Stubs.c, NativeMtkTypec.cpp, and NativeMtkTypecInit.cpp
using the Stage 7 XNU Darwin arm64-apple-ios17.0 toolchain (-mgeneral-regs-only
-Wall -Wextra -Werror), strips __DATA,__mod_init_func for deferred metaclass
registration, verifies 0 FP/NEON instructions, verifies IOService::init slot 21
(+0xA8) dispatch, checks standalone symbols against mach.development.bcm2837.a,
and performs a real /usr/bin/ld64.lld joint Mach-O link against
libNativeMtkCharger.a confirming strong override of all 4 shared i2c5/charger
symbols with 0 duplicate symbols.
"""

import argparse
import hashlib
import json
import re
import shutil
import struct
import subprocess
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
COMPONENT = 'NativeMtkTypec'
DEFAULT_STAGE7_TREE = Path(
    '/home/mahoshojohcg/cpday11/unixnu/build_cache/stage7/out/cpday11/'
    'ipados-17.7.11-21H461/cpday11/tree'
)

EXPECTED_WEAK_STUBS = sorted([
    '_mtk_i2c5_read_reg8',
    '_mtk_i2c5_write_reg8',
    '_mtk_charger_set_input_limit_ma',
    '_mtk_charger_set_otg_vbus',
    '_native_mtk_usb_vbus',
])

EXPECTED_CHARGER_OVERRIDES = sorted([
    '_mtk_i2c5_read_reg8',
    '_mtk_i2c5_write_reg8',
    '_mtk_charger_set_input_limit_ma',
    '_mtk_charger_set_otg_vbus',
])


def require(cond, msg):
    if not cond:
        raise ValueError(msg)


def macho_sections(data):
    magic, cputype, _, filetype, ncmds, _, _, _ = struct.unpack_from('<IIIIIIII', data, 0)
    require(magic == 0xFEEDFACF and cputype == 0x0100000C and filetype == 1,
            f'unexpected Mach-O header: magic=0x{magic:x} cpu=0x{cputype:x} type={filetype}')
    sections = {}
    off = 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from('<II', data, off)
        if cmd == 0x19:
            nsects = struct.unpack_from('<I', data, off + 64)[0]
            soff = off + 72
            for _ in range(nsects):
                sname = data[soff:soff + 16].split(b'\0', 1)[0].decode()
                segname = data[soff + 16:soff + 32].split(b'\0', 1)[0].decode()
                size, foff = struct.unpack_from('<QI', data, soff + 40)
                sections[(segname, sname)] = (foff, size)
                soff += 80
        off += cmdsize
    return sections


def verify_object(data, label):
    magic, cputype, _, filetype, ncmds, _, _, _ = struct.unpack_from('<IIIIIIII', data, 0)
    require(magic == 0xFEEDFACF, f'{label}: bad magic 0x{magic:x}')
    require(cputype == 0x0100000C, f'{label}: bad cputype 0x{cputype:x}')
    require(filetype == 1, f'{label}: expected MH_OBJECT')
    build_ver = None
    off = 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from('<II', data, off)
        if cmd == 0x32:
            platform, minos, _ = struct.unpack_from('<III', data, off + 8)
            build_ver = (platform, minos)
        off += cmdsize
    require(build_ver == (2, 0x110000), f'{label}: bad LC_BUILD_VERSION {build_ver}')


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


def compile_command(record, source, destination, tree, is_c):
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
    require(replaced, 'recipe file not present in compiler arguments')
    command += [
        '-o', str(destination),
        '-mgeneral-regs-only',
        '-Wall', '-Wextra', '-Werror',
        '-Wno-unknown-warning-option', '-Wno-missing-field-initializers',
        '-Wno-macro-redefined', '-Wno-unused-parameter',
        '-I', str(source.parent),
    ]
    if not is_c:
        command += [
            '-Wno-c99-designator', '-Wno-reorder-init-list',
            '-Wno-deprecated-enum-enum-conversion', '-Wno-unnecessary-virtual-specifier',
            '-I', str(tree / '.cache/xnu-work/osfmk'),
        ]
    return command


def audit_disasm_no_fp_and_slot21(objdump, objs, init_obj):
    fp_reg_re = re.compile(r'\b[vqdsb][0-9]{1,2}\b|\bh[0-9]{1,2}\b')
    fp_prefixes = ('f', 'movi', 'dup', 'ins', 'umov', 'smov', 'cnt', 'uzp', 'zip', 'trn', 'tbl', 'ext', 'pmul')
    total_insns = 0
    fp_neon_insns = 0
    init_disasm = ''
    for path in objs:
        out = subprocess.check_output([objdump, '-d', str(path)], text=True)
        if path == init_obj:
            init_disasm = out
        for line in out.splitlines():
            parts = line.split('\t')
            if len(parts) >= 3:
                total_insns += 1
                body = parts[2].strip()
                mnem = body.split()[0]
                ops = body[len(mnem):]
                if mnem.startswith(fp_prefixes) or fp_reg_re.search(ops):
                    fp_neon_insns += 1
    require(fp_neon_insns == 0, f'found {fp_neon_insns} FP/NEON instructions in kernel objects')
    require('#0xa8]' in init_disasm,
            'NativeMtkTypecInit.o did not dispatch slot 21 (+0xa8) init(OSDictionary*)')
    return {'total_insns': total_insns, 'fp_neon_insns': fp_neon_insns, 'init_slot21_verified': True}


def verify_vtable_slot21(obj_bytes):
    _, _, _, _, ncmds, _, _, _ = struct.unpack_from('<IIIIIIII', obj_bytes, 0)
    off = 32
    sect_list = []
    symoff = nsyms = stroff = 0
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from('<II', obj_bytes, off)
        if cmd == 0x19:
            nsects = struct.unpack_from('<I', obj_bytes, off + 64)[0]
            soff = off + 72
            for _ in range(nsects):
                sname = obj_bytes[soff:soff + 16].split(b'\0', 1)[0].decode()
                segname = obj_bytes[soff + 16:soff + 32].split(b'\0', 1)[0].decode()
                addr, size, foff, _, reloff, nreloc = struct.unpack_from('<QQIIII', obj_bytes, soff + 32)
                sect_list.append((segname, sname, addr, size, foff, reloff, nreloc))
                soff += 80
        elif cmd == 0x02:
            symoff, nsyms, stroff, _ = struct.unpack_from('<IIII', obj_bytes, off + 8)
        off += cmdsize

    symbols = []
    vt_addr = vt_sect = None
    for i in range(nsyms):
        strx, _, nsect, _, nval = struct.unpack_from('<IBBHQ', obj_bytes, symoff + i * 16)
        end = obj_bytes.find(b'\0', stroff + strx)
        sname = obj_bytes[stroff + strx:end].decode()
        symbols.append(sname)
        if sname == '__ZTV14NativeMtkTypec':
            vt_addr = nval
            vt_sect = nsect
    require(vt_addr is not None and vt_sect, '__ZTV14NativeMtkTypec symbol not found')

    _, _, c_addr, _, _, reloff, nreloc = sect_list[vt_sect - 1]
    vt_off = vt_addr - c_addr
    slot_syms = {}
    for r in range(nreloc):
        r_addr, r_info = struct.unpack_from('<II', obj_bytes, reloff + r * 8)
        r_symnum = r_info & 0x00ffffff
        r_extern = (r_info >> 27) & 1
        if r_extern and r_addr >= vt_off + 16:
            slot = (r_addr - (vt_off + 16)) // 8
            slot_syms[slot] = symbols[r_symnum]
    require(slot_syms.get(7) == '__ZNK14NativeMtkTypec12getMetaClassEv',
            f'slot 7 mismatch: {slot_syms.get(7)}')
    require(slot_syms.get(21) == '__ZN14NativeMtkTypec4initEP12OSDictionary',
            f'slot 21 mismatch: {slot_syms.get(21)}')
    return {'total_slots': len(slot_syms), 'slot7': slot_syms[7], 'slot21': slot_syms[21]}


def read_nm_symbols(nm_tool, path):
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
            if parts[1] == 'U':
                undefined.add(parts[2])
            elif parts[1].isupper():
                defined.add(parts[2])
    return defined, undefined


def verify_weak_stubs(nm_tool, stubs_obj):
    out = subprocess.check_output([nm_tool, '-m', '-g', str(stubs_obj)], text=True)
    weak_syms = set()
    for line in out.splitlines():
        parts = line.split()
        if parts and 'weak external' in line:
            weak_syms.add(parts[-1])
    require(sorted(weak_syms) == EXPECTED_WEAK_STUBS,
            f'weak stubs mismatch: got {sorted(weak_syms)}, expected {EXPECTED_WEAK_STUBS}')
    return sorted(weak_syms)


def verify_joint_charger_link(tree, out, archive, mach_archive, nm_tool):
    charger_builder = REPO / 'scripts/build-native-mtk-charger.py'
    if not charger_builder.is_file():
        return {'checked': False, 'reason': 'build-native-mtk-charger.py not present'}
    lld = shutil.which('ld64.lld')
    if not lld:
        return {'checked': False, 'reason': 'ld64.lld not found'}

    jdir = out / 'charger-joint-link'
    chg_out = jdir / 'charger-build'
    jdir.mkdir(parents=True, exist_ok=False)

    res = subprocess.run([
        'python3', str(charger_builder),
        '--tree', str(tree),
        '--output-dir', str(chg_out),
    ], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    require(res.returncode == 0, f'NativeMtkCharger build failed:\n{res.stdout[-2000:]}')
    chg_lib = chg_out / 'libNativeMtkCharger.a'
    require(chg_lib.is_file(), f'libNativeMtkCharger.a not produced at {chg_lib}')

    joint_dylib = jdir / 'joint-typec-charger.dylib'
    link_res = subprocess.run([
        lld, '-arch', 'arm64', '-platform_version', 'ios', '17.0', '17.0',
        '-dylib', '-all_load', '-undefined', 'dynamic_lookup',
        str(archive), str(chg_lib), '-o', str(joint_dylib),
    ], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    require(link_res.returncode == 0, f'joint link failed:\n{link_res.stdout[-2000:]}')

    nm_m = subprocess.check_output([nm_tool, '-m', '-g', str(joint_dylib)], text=True)
    strong = set()
    for line in nm_m.splitlines():
        parts = line.split()
        if parts and parts[-1] in EXPECTED_CHARGER_OVERRIDES:
            require('weak external' not in line, f'weak stub not overridden by Charger: {line}')
            if '(__TEXT,__text) external' in line:
                strong.add(parts[-1])
    require(sorted(strong) == EXPECTED_CHARGER_OVERRIDES,
            f'missing strong Charger overrides: {sorted(set(EXPECTED_CHARGER_OVERRIDES) - strong)}')

    j_def, j_undef = read_nm_symbols(nm_tool, joint_dylib)
    still_undef = j_undef - j_def
    mach_def, _ = read_nm_symbols(nm_tool, mach_archive)
    unexpected = sorted(still_undef - mach_def)
    require(not unexpected, f'unexpected unresolved symbols in joint link: {unexpected}')

    return {
        'checked': True,
        'linker': lld,
        'charger_lib_sha256': hashlib.sha256(chg_lib.read_bytes()).hexdigest(),
        'strong_charger_overrides': sorted(strong),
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
    parser.add_argument('--skip-joint-link', action='store_true')
    parser.add_argument('--ar', default='')
    parser.add_argument('--objcopy', default='')
    parser.add_argument('--objdump', default='')
    parser.add_argument('--nm', default='')
    parser.add_argument('--output-dir', type=Path, required=True)
    args = parser.parse_args()

    tree = args.tree.resolve()
    drv_dir = REPO / 'drivers' / COMPONENT
    hdr_hw = drv_dir / 'MtkTypecHw.h'
    src_stubs = drv_dir / 'MtkTypecI2c5Stubs.c'
    src_cpp = drv_dir / (COMPONENT + '.cpp')
    src_init = drv_dir / (COMPONENT + 'Init.cpp')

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

    obj_stubs = out / 'MtkTypecI2c5Stubs.o'
    obj_cpp_raw = out / (COMPONENT + '.o')
    obj_cpp_late = out / (COMPONENT + '.late.o')
    obj_init = out / (COMPONENT + 'Init.o')

    for tag, rec, src, dst, is_c in (
        ('i2c5-stubs', bsd_rec, src_stubs, obj_stubs, True),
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

    vtable_audit = verify_vtable_slot21(late_bytes)
    disasm_audit = audit_disasm_no_fp_and_slot21(objdump, final_objs, obj_init)
    weak_stubs = verify_weak_stubs(nm_tool, obj_stubs)

    archive = out / ('lib' + COMPONENT + '.a')
    subprocess.run(ar_tool.split() + ['rcs', str(archive)] + [str(o) for o in final_objs], check=True)

    symbol_report = None
    joint_charger = None
    if not args.skip_symbol_check:
        arch_def, arch_undef = read_nm_symbols(nm_tool, archive)
        require('___udivti3' not in arch_undef and '__udivti3' not in arch_undef,
                'forbidden __udivti3 referenced')
        required_defs = {
            '_native_mtk_typec_late_probe',
            f'__GLOBAL__sub_I_{COMPONENT}.cpp',
            '_mtk_typec_available',
            '_mtk_typec_get_state',
            '_native_mtk_typec_stage',
            '_native_mtk_typec_stats',
        }
        missing = sorted(required_defs - arch_def)
        require(not missing, f'missing required exported symbols: {missing}')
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
        if not args.skip_joint_link:
            joint_charger = verify_joint_charger_link(tree, out, archive, mach_archive, nm_tool)

    report = {
        'component': COMPONENT,
        'target': 'arm64-apple-ios17.0',
        'werror': True,
        'mod_init_func_stripped': True,
        'deferred_init_symbol': f'__GLOBAL__sub_I_{COMPONENT}.cpp',
        'entry_symbol': 'native_mtk_typec_late_probe',
        'files_sha256': {
            p.name: hashlib.sha256(p.read_bytes()).hexdigest()
            for p in (hdr_hw, src_stubs, src_cpp, src_init, archive)
        },
        'weak_stubs': weak_stubs,
        'vtable_audit': vtable_audit,
        'disasm_audit': disasm_audit,
        'symbol_check': symbol_report,
        'joint_charger_link_check': joint_charger,
        'hardware_tested': False,
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
