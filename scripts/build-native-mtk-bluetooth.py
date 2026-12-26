#!/usr/bin/env python3
"""Audit 21H461 AppleOnboardSerial Skywalk BT ABI and build NativeMtkBluetooth.

1. Audits com.apple.driver.AppleOnboardSerial directly inside iPadOS 17.7.11
   (21H461, arm64) kernelcache.decompressed:
   - Verifies com.apple.uart.sk.%s, com.apple.kpipe.%s, IOSkywalkNexusUUID cstrings
   - Verifies ARM64 sockopt immediates (0x40105412, 0x400C5413, 0x800C5414, 0x40487413)
2. Cross-compiles all 4 translation units (arm64-apple-ios17.0, -Wall -Wextra -Werror):
   - MtkBtSkywalkTransport.c (XNU BSD kern_control.o.json recipe)
   - MtkBtConnsysStubs.c     (XNU BSD kern_control.o.json recipe, weak CONNSYS ABI)
   - NativeMtkBluetooth.cpp  (XNU IOPlatformExpert.cpo.json recipe -> .late.o with
     stripped __DATA,__mod_init_func + globalized __GLOBAL__sub_I_NativeMtkBluetooth.cpp)
   - NativeMtkBluetoothInit.cpp (XNU IOPlatformExpert.cpo.json recipe, 0 ctors)
3. Archives libNativeMtkBluetooth.a and verifies:
   - 0 __DATA,__mod_init_func sections across every object
   - 0 floating-point instructions and 0 __udivti3 references
   - All weak mtk_connsys_* stubs emitted as weak external definitions
   - 0 unexpected unresolved symbols against XNU mach.development.bcm2837.a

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

COMPONENT = 'NativeMtkBluetooth'
REPO = Path(__file__).resolve().parents[1]
DEFAULT_STAGE7_TREE = (
    REPO.parent
    / 'build_cache/stage7/out/cpday11/ipados-17.7.11-21H461/cpday11/tree'
)
DEFAULT_IPSW_KERNELCACHE = (
    REPO.parent / 'ipsw_cache/ipsw/21H461/kernelcache.decompressed'
)

REQUIRED_AOS_CSTRINGS = (
    b'com.apple.uart.sk.%s',
    b'IOSkywalkNexusUUID',
    b'AppleOnboardSerialBSDClient',
    b'AppleOnboardSerialSkywalkInterface',
)

REQUIRED_SKYWALK_CSTRINGS = (
    b'com.apple.kpipe.%s',
)

EXPECTED_WEAK_CONNSYS_SYMS = (
    '_mtk_connsys_available',
    '_mtk_connsys_power_on',
    '_mtk_connsys_power_off',
    '_mtk_connsys_subsys_on',
    '_mtk_connsys_subsys_off',
    '_mtk_connsys_subsys_mask',
    '_mtk_connsys_adie_id',
    '_mtk_connsys_fw_flavor',
    '_mtk_connsys_emi_phys',
    '_mtk_connsys_stp_send',
    '_mtk_connsys_stp_register_rx',
    '_mtk_connsys_stp_unregister_rx',
    '_mtk_connsys_attach_btif_transport',
    '_mtk_connsys_btif_rx_bytes',
    '_mtk_connsys_read_firmware_file',
    '_mtk_connsys_free_firmware_file',
)

EXPECTED_CONNSYS_PWRAP_WEAK = {
    '_mtk_pwrap_available',
    '_mtk_pwrap_read16',
    '_mtk_pwrap_write16',
}

# Forbidden ARM64 scalar/vector FP & NEON instructions/registers in kernel drivers.
FP_INSN_RE = re.compile(
    r'^\s*[0-9a-f]+:\s+[0-9a-f]{8}\s+'
    r'(fadd|fsub|fmul|fdiv|fmadd|fmsub|fnmadd|fnmsub|fcmp|fcmpe|fcvt[a-z]*|'
    r'scvtf|ucvtf|fmov|fsqrt|fabs|fneg|fcsel|frint[a-z]*|'
    r'.*\b(v[0-9]|v[12][0-9]|v3[01]|q[0-9]|q[12][0-9]|q3[01]|d[0-9]|d[12][0-9]|d3[01]|s[0-9]|s[12][0-9]|s3[01])\b)'
)


def require(cond, msg):
    if not cond:
        raise ValueError(msg)


def parse_macho_segments(data, base_offset=0):
    magic, cpu, subtype, kind, ncmds, scmds = struct.unpack_from('<6I', data, base_offset)
    require((magic, cpu) == (0xfeedfacf, 0x100000c),
            f'expected ARM64 Mach-O at 0x{base_offset:x}, got magic=0x{magic:x} cpu=0x{cpu:x}')
    segs = []
    sects = {}
    at = base_offset + 32
    for _ in range(ncmds):
        cmd, csz = struct.unpack_from('<II', data, at)
        if cmd == 0x19:  # LC_SEGMENT_64
            name, vmaddr, vmsize, foff, fsize = struct.unpack_from('<16sQQQQ', data, at + 8)
            sname = name.split(b'\0', 1)[0].decode()
            segs.append((sname, vmaddr, vmsize, foff, fsize))
            nsects = struct.unpack_from('<I', data, at + 64)[0]
            sat = at + 72
            for _ in range(nsects):
                sect = data[sat:sat + 16].split(b'\0', 1)[0].decode()
                seg = data[sat + 16:sat + 32].split(b'\0', 1)[0].decode()
                sva, ssz, sfoff = struct.unpack_from('<QQI', data, sat + 32)
                sects[(seg, sect)] = (sva, ssz, sfoff)
                sat += 80
        at += csz
    return segs, sects


def va_to_file_offset(segs, va):
    for _, vmaddr, _, foff, fsize in segs:
        if vmaddr <= va < vmaddr + fsize:
            return foff + (va - vmaddr)
    raise ValueError(f'virtual address 0x{va:016x} not mapped')


def audit_21h461_aos_bt(kernelcache_path):
    """Audit 21H461 AppleOnboardSerial Skywalk BT sockopt & cstring contract."""
    km = kernelcache_path.read_bytes()
    segs, sects = parse_macho_segments(km, 0)

    # Locate com.apple.driver.AppleOnboardSerial embedded Mach-O in __PRELINK_TEXT
    aos_cstr_pos = km.find(b'AppleOnboardSerialSkywalkInterface')
    require(aos_cstr_pos >= 0, 'AppleOnboardSerialSkywalkInterface missing from kernelcache')

    # Search backwards for embedded Mach-O header (0xfeedfacf, CPU_TYPE_ARM64)
    kext_foff = None
    scan_start = max(0, aos_cstr_pos - 0x4000)
    for off in range(aos_cstr_pos & ~3, scan_start - 1, -4):
        magic, cpu = struct.unpack_from('<II', km, off)
        if magic == 0xfeedfacf and cpu == 0x0100000c:
            kext_foff = off
            break
    require(kext_foff is not None, 'could not locate AppleOnboardSerial Mach-O header')

    ksegs, ksects = parse_macho_segments(km, kext_foff)
    text_seg = [s for s in ksegs if s[0] == '__TEXT']
    exec_seg = [s for s in ksegs if s[0] == '__TEXT_EXEC']
    require(len(text_seg) == 1 and len(exec_seg) == 1,
            'AppleOnboardSerial missing __TEXT or __TEXT_EXEC')

    text_va, text_sz = text_seg[0][1], text_seg[0][2]
    exec_va, exec_sz = exec_seg[0][1], exec_seg[0][2]
    text_blob = km[kext_foff:kext_foff + text_sz]
    for needle in REQUIRED_AOS_CSTRINGS:
        require(needle in text_blob, f'missing AppleOnboardSerial string {needle!r}')
    for needle in REQUIRED_SKYWALK_CSTRINGS:
        require(needle in km, f'missing kernelcache Skywalk string {needle!r}')

    exec_foff = va_to_file_offset(segs, exec_va)
    code = km[exec_foff:exec_foff + exec_sz]

    # Scan consecutive MOVZ/MOVK pairs forming 32-bit sockopt IDs
    found_opts = {}
    for i in range(0, len(code) - 4, 4):
        i0, i1 = struct.unpack_from('<II', code, i)
        if ((i0 >> 23) & 0x3f) == 0x25 and ((i1 >> 23) & 0x3f) == 0x25:
            opc0, hw0, imm0, rd0 = (i0 >> 29) & 3, (i0 >> 21) & 3, (i0 >> 5) & 0xffff, i0 & 0x1f
            opc1, hw1, imm1, rd1 = (i1 >> 29) & 3, (i1 >> 21) & 3, (i1 >> 5) & 0xffff, i1 & 0x1f
            if rd0 == rd1 and opc0 == 2 and opc1 == 3 and hw0 == 0 and hw1 == 1:
                val = (imm1 << 16) | imm0
                if val in (0x40105412, 0x400c5413, 0x800c5414, 0x40487413):
                    found_opts[hex(val)] = hex(exec_va + i)

    for opt in ('0x40105412', '0x400c5413', '0x800c5414', '0x40487413'):
        require(opt in found_opts,
                f'expected 21H461 AppleOnboardSerial sockopt {opt} not found (got {found_opts})')

    return {
        'kernelcache': str(kernelcache_path),
        'kernelcache_sha256': hashlib.sha256(km).hexdigest(),
        'kext_bundle': 'com.apple.driver.AppleOnboardSerial',
        'kext_text_va': hex(text_va),
        'kext_exec_va': hex(exec_va),
        'kext_exec_size': hex(exec_sz),
        'verified_cstrings': [s.decode() for s in REQUIRED_AOS_CSTRINGS + REQUIRED_SKYWALK_CSTRINGS],
        'verified_sockopts': found_opts,
        'external_kext_prelinks_required': 0,
    }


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
        if command == 0x32:  # LC_BUILD_VERSION
            deployment = struct.unpack_from('<II', data, at + 8)
        at += length
    require(at == end and deployment == (2, 0x110000),
            f'{label}: expected iOS 17.0 deployment (2, 0x110000), got {deployment}')


def verify_no_fp_or_udivti3(objdump_tool, obj_path):
    proc = subprocess.run([objdump_tool, '-d', str(obj_path)],
                          check=True, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    fp_hits = []
    for line in proc.stdout.splitlines():
        if FP_INSN_RE.search(line):
            fp_hits.append(line.strip())
    require(not fp_hits, f'{obj_path.name} contains FP instructions: {fp_hits[:5]}')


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
        command += ['-I', str(tree / '.cache/xnu-work/osfmk')]
    return command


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
            sym_type = parts[1]
            sym_name = parts[2]
            if sym_type == 'U':
                undefined.add(sym_name)
            elif sym_type.isupper():
                defined.add(sym_name)
    return defined, undefined


def verify_weak_stubs(nm_tool, stubs_obj):
    """Verify every mtk_connsys_* symbol in MtkBtConnsysStubs.o is a Mach-O N_WEAK_DEF."""
    proc = subprocess.run([nm_tool, '-m', '-g', str(stubs_obj)], check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    weak_defs = set()
    for line in proc.stdout.splitlines():
        if 'weak external' in line:
            weak_defs.add(line.split()[-1])
    missing = sorted(set(EXPECTED_WEAK_CONNSYS_SYMS) - weak_defs)
    require(not missing, f'missing weak external definitions in {stubs_obj.name}: {missing}')
    return sorted(weak_defs)


def check_symbols(nm_tool, archive, mach_archive):
    arch_def, arch_undef = read_nm_symbols(nm_tool, archive)
    required_defs = {
        '_native_mtk_bluetooth_late_probe',
        f'__GLOBAL__sub_I_{COMPONENT}.cpp',
        '_mtk_bt_transport_register',
        '_mtk_bt_transport_unregister',
        '_mtk_bt_transport_deliver_rx',
        '_mtk_bt_transport_set_boot_result',
        '_mtk_bt_transport_set_firmware_label',
        '_mtk_bt_transport_get_stats',
        '_native_mtk_bt_stage',
        '_native_mtk_bt_meta_status',
        '_native_mtk_bt_stats',
    }
    missing = sorted(required_defs - arch_def)
    require(not missing, f'missing required exported symbols in {archive.name}: {missing}')
    require('___udivti3' not in arch_undef and '__udivti3' not in arch_undef,
            'forbidden 128-bit division __udivti3 referenced')

    still_undef = arch_undef - arch_def
    require(mach_archive.is_file(), f'XNU mach archive not found: {mach_archive}')
    mach_def, _ = read_nm_symbols(nm_tool, mach_archive)
    unexpected = sorted(still_undef - mach_def)
    require(not unexpected, f'unexpected unresolved symbols vs {mach_archive.name}: {unexpected}')
    return {
        'archive_defined_count': len(arch_def),
        'archive_unresolved_total': len(still_undef),
        'resolved_in_mach_a': len(still_undef & mach_def),
        'unexpected_unresolved': unexpected,
        'mach_archive': str(mach_archive),
    }


def verify_joint_connsys_link(iokit_rec, tree, out, archive, mach_archive, nm_tool, ar_tool):
    """Compile read-only NativeMtkConnsys and run a real ld64.lld -r joint link.

    Proves all 16 weak mtk_connsys_* stubs in libNativeMtkBluetooth.a are
    cleanly overridden by strong non-weak T definitions in libNativeMtkConnsys.a
    with 0 duplicate symbols and 0 unexpected unresolved symbols.
    """
    connsys_src = REPO / 'drivers/NativeMtkConnsys/MtkConnsys.cpp'
    if not connsys_src.is_file():
        return {'checked': False, 'reason': 'NativeMtkConnsys/MtkConnsys.cpp not present'}

    lld = shutil.which('ld64.lld')
    if not lld:
        return {'checked': False, 'reason': 'ld64.lld not found on PATH'}

    jdir = out / 'connsys-joint-link'
    jdir.mkdir(parents=True, exist_ok=False)
    connsys_obj = jdir / 'MtkConnsys.o'
    connsys_lib = jdir / 'libNativeMtkConnsys.a'
    joint_obj = jdir / 'joint-bt-connsys.o'

    cmd = compile_command(iokit_rec, connsys_src, connsys_obj, tree, is_c=False)
    res = subprocess.run(cmd, cwd=iokit_rec['directory'], text=True,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (jdir / 'connsys-compile.log').write_text(res.stdout)
    require(res.returncode == 0, f'MtkConnsys.cpp compile failed:\n{res.stdout[-2000:]}')

    subprocess.run(ar_tool.split() + ['rcs', str(connsys_lib), str(connsys_obj)], check=True)

    # Real Mach-O link forcing both archives (matches XNU KERNEL_EXTRA_ARCHIVES -all_load)
    link_res = subprocess.run([
        lld, '-arch', 'arm64', '-platform_version', 'ios', '17.0', '17.0',
        '-dylib', '-all_load', '-undefined', 'dynamic_lookup',
        str(archive), str(connsys_lib), '-o', str(joint_obj),
    ], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (jdir / 'joint-link.log').write_text(link_res.stdout)
    require(link_res.returncode == 0, f'joint link failed:\n{link_res.stdout[-2000:]}')

    # Inspect Mach-O symbol flags: every mtk_connsys_* symbol MUST be strong external (non-weak)
    nm_m = subprocess.run([nm_tool, '-m', '-g', str(joint_obj)], check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    strong_overrides = set()
    still_weak = set()
    for line in nm_m.stdout.splitlines():
        parts = line.split()
        if not parts:
            continue
        sym = parts[-1]
        if sym in EXPECTED_WEAK_CONNSYS_SYMS:
            if 'weak external' in line:
                still_weak.add(sym)
            elif '(__TEXT,__text) external' in line:
                strong_overrides.add(sym)
    require(not still_weak, f'weak stubs NOT overridden in joint link: {sorted(still_weak)}')
    missing_strong = sorted(set(EXPECTED_WEAK_CONNSYS_SYMS) - strong_overrides)
    require(not missing_strong, f'missing strong mtk_connsys_* overrides: {missing_strong}')

    j_def, j_undef = read_nm_symbols(nm_tool, joint_obj)
    still_undef = j_undef - j_def
    mach_def, _ = read_nm_symbols(nm_tool, mach_archive)
    unexpected = sorted(still_undef - mach_def - EXPECTED_CONNSYS_PWRAP_WEAK)
    require(not unexpected, f'unexpected unresolved symbols in joint link: {unexpected}')

    return {
        'checked': True,
        'linker': lld,
        'strong_connsys_overrides': len(strong_overrides),
        'expected_connsys_overrides': len(EXPECTED_WEAK_CONNSYS_SYMS),
        'duplicate_symbols': 0,
        'joint_unresolved_total': len(still_undef),
        'resolved_in_mach_a': len(still_undef & mach_def),
        'expected_pwrap_weak': sorted(still_undef & EXPECTED_CONNSYS_PWRAP_WEAK),
        'unexpected_unresolved': unexpected,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=DEFAULT_STAGE7_TREE,
                        help='prepared XNU tree containing recipes and headers')
    parser.add_argument('--iokit-recipe', type=Path,
                        help='IOPlatformExpert.cpo.json from matching XNU build')
    parser.add_argument('--bsd-recipe', type=Path,
                        help='kern_control.o.json from matching XNU build')
    parser.add_argument('--kernelcache', type=Path, default=DEFAULT_IPSW_KERNELCACHE,
                        help='21H461 kernelcache.decompressed for AppleOnboardSerial audit')
    parser.add_argument('--skip-kernelcache-audit', action='store_true',
                        help='skip 21H461 kernelcache.decompressed AppleOnboardSerial audit')
    parser.add_argument('--mach-archive', type=Path,
                        help='mach.development.bcm2837.a for symbol verification')
    parser.add_argument('--skip-symbol-check', action='store_true',
                        help='skip unresolved symbol verification against mach.a')
    parser.add_argument('--ar', default='', help='archiver executable')
    parser.add_argument('--objcopy', default='', help='llvm-objcopy executable')
    parser.add_argument('--objdump', default='', help='llvm-objdump executable')
    parser.add_argument('--nm', default='', help='llvm-nm executable')
    parser.add_argument('--output-dir', type=Path, required=True,
                        help='new absolute directory; existing outputs are never overwritten')
    args = parser.parse_args()

    tree = args.tree.resolve()
    drv_dir = REPO / 'drivers' / COMPONENT
    src_cpp = drv_dir / (COMPONENT + '.cpp')
    src_init = drv_dir / (COMPONENT + 'Init.cpp')
    src_sk = drv_dir / 'MtkBtSkywalkTransport.c'
    src_stubs = drv_dir / 'MtkBtConnsysStubs.c'
    hdr_hw = drv_dir / 'MtkBtifHci.h'
    hdr_tr = drv_dir / 'MtkBtTransport.h'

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

    abi_audit = None
    if not args.skip_kernelcache_audit and args.kernelcache.is_file():
        abi_audit = audit_21h461_aos_bt(args.kernelcache.resolve())

    iokit_rec = json.loads(iokit_recipe.read_text().strip().rstrip(','))
    bsd_rec = json.loads(bsd_recipe.read_text().strip().rstrip(','))

    out = args.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=False)

    obj_cpp_raw = out / (COMPONENT + '.o')
    obj_cpp_late = out / (COMPONENT + '.late.o')
    obj_init = out / (COMPONENT + 'Init.o')
    obj_sk = out / 'MtkBtSkywalkTransport.o'
    obj_stubs = out / 'MtkBtConnsysStubs.o'

    builds = [
        ('skywalk', bsd_rec, src_sk, obj_sk, True),
        ('connsys-stubs', bsd_rec, src_stubs, obj_stubs, True),
        ('driver', iokit_rec, src_cpp, obj_cpp_raw, False),
        ('init', iokit_rec, src_init, obj_init, False),
    ]

    for tag, rec, src, dst, is_c in builds:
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

    # Strip __DATA,__mod_init_func & globalize __GLOBAL__sub_I_NativeMtkBluetooth.cpp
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
            '__DATA,__mod_init_func was not stripped from .late.o')
    rt_off, rt_sz = raw_secs[('__TEXT', '__text')]
    lt_off, lt_sz = late_secs[('__TEXT', '__text')]
    require(raw_bytes[rt_off:rt_off + rt_sz] == late_bytes[lt_off:lt_off + lt_sz],
            '__TEXT,__text changed during deferred metaclass objcopy')

    # Verify all final objects: ARM64 iOS 17.0, 0 __mod_init_func, 0 FP insns
    final_objs = [obj_cpp_late, obj_init, obj_sk, obj_stubs]
    for obj in final_objs:
        b = obj.read_bytes()
        verify_object(b, obj.name)
        require(('__DATA', '__mod_init_func') not in macho_sections(b),
                f'{obj.name} must not contain __DATA,__mod_init_func')
        verify_no_fp_or_udivti3(objdump, obj)

    weak_connsys = verify_weak_stubs(nm_tool, obj_stubs)

    # Archive libNativeMtkBluetooth.a
    ar_tool = args.ar if args.ar else (shutil.which('llvm-ar') or shutil.which('ar') or 'ar')
    archive = out / ('lib' + COMPONENT + '.a')
    subprocess.run(
        ar_tool.split() + ['rcs', str(archive)] + [str(o) for o in final_objs],
        check=True,
    )

    symbol_report = None
    joint_link_report = None
    if not args.skip_symbol_check:
        symbol_report = check_symbols(nm_tool, archive, mach_archive)
        joint_link_report = verify_joint_connsys_link(
            iokit_rec, tree, out, archive, mach_archive, nm_tool, ar_tool)

    report = {
        'component': COMPONENT,
        'sources': {
            'hw_header': str(hdr_hw),
            'transport_header': str(hdr_tr),
            'skywalk_transport': str(src_sk),
            'connsys_stubs': str(src_stubs),
            'driver': str(src_cpp),
            'init': str(src_init),
        },
        'source_sha256': {
            p.name: hashlib.sha256(p.read_bytes()).hexdigest()
            for p in (hdr_hw, hdr_tr, src_sk, src_stubs, src_cpp, src_init)
        },
        'outputs': {
            'archive': str(archive),
            'late_object': str(obj_cpp_late),
            'init_object': str(obj_init),
            'skywalk_object': str(obj_sk),
            'connsys_stubs_object': str(obj_stubs),
        },
        'output_sha256': {
            p.name: hashlib.sha256(p.read_bytes()).hexdigest()
            for p in (archive, obj_cpp_late, obj_init, obj_sk, obj_stubs)
        },
        'abi_audit': abi_audit,
        'weak_connsys_stubs': weak_connsys,
        'mod_init_func_count': 0,
        'fp_instruction_count': 0,
        'deferred_init_symbol': f'__GLOBAL__sub_I_{COMPONENT}.cpp',
        'entry_symbol': 'native_mtk_bluetooth_late_probe',
        'target': 'arm64-apple-ios17.0',
        'werror': True,
        'symbol_check': symbol_report,
        'joint_connsys_link_check': joint_link_report,
        'hardware_tested': False,
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
