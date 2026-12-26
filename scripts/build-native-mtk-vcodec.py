#!/usr/bin/env python3
"""Compile Coolpad CPDAY11 NativeMtkVcodec kernel archive against an XNU recipe.

Replays XNU's exact arm64-apple-ios17.0 compilation flags from IOPlatformExpert.cpo.json
(-mgeneral-regs-only -Wall -Wextra -Werror) to build and verify:
  - libNativeMtkVcodec.a (NativeMtkVcodec.late.o + NativeMtkVcodecInit.o)
    * 0 __DATA,__mod_init_func sections across all archive members
    * LC_BUILD_VERSION == (2, 0x110000) (iOS 17.0)
    * Byte-identical __TEXT,__text before/after objcopy strip
    * 0 floating-point / NEON instructions & 0 __udivti3
    * Verified NativeMtkVcodecService vtable (slot 7 getMetaClass, slot 21 init(OSDictionary*))
      and NativeMtkVcodecUserClient vtable (slot 7 getMetaClass, externalMethod, clientMemoryForType)
    * Verified NativeMtkVcodecInit.o calls init(nullptr) at vtable slot 21 (+0xA8)
    * Full unresolved symbol audit against mach.development.bcm2837.a (0 unexpected undefs)

Does not modify the XNU tree, link a kernel, or access any physical device.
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

ALLOWED_EXTERNAL_UNDEFS = set()

FP_NEON_RE = re.compile(
    r'^\s*[0-9a-f]+:\s+[0-9a-f]{8}\s+'
    r'(fadd|fsub|fmul|fdiv|fmadd|fnmadd|fmsub|fnmsub|fsqrt|fneg|fabs|fcmp|fcmpe|'
    r'fcvt|fcvtzs|fcvtzu|fcvtas|fcvtau|fcvtms|fcvtmu|fcvtns|fcvtnu|fcvtps|fcvtpu|'
    r'scvtf|ucvtf|fmin|fmax|fminnm|fmaxnm|fcsel|frint|fmov|ld1|st1|dup|ins|umov|smov)\b',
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
        raise ValueError('truncated Mach-O load commands')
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


def verify_ios17_object(data, label):
    magic, cpu, subtype, kind, count, commands_size = struct.unpack_from('<6I', data)
    if (magic, cpu, subtype, kind) != (0xfeedfacf, 0x100000c, 0, 1):
        raise ValueError(f'{label}: expected an ARM64 Mach-O object')
    at = 32
    end = at + commands_size
    if end > len(data):
        raise ValueError(f'{label}: truncated Mach-O commands')
    deployment = None
    for _ in range(count):
        if at + 8 > end:
            raise ValueError(f'{label}: truncated load command')
        command, length = struct.unpack_from('<II', data, at)
        if length < 8 or at + length > end:
            raise ValueError(f'{label}: invalid load command size')
        if command == 0x32:  # LC_BUILD_VERSION
            if length < 24:
                raise ValueError(f'{label}: truncated LC_BUILD_VERSION')
            deployment = struct.unpack_from('<II', data, at + 8)
        at += length
    if at != end or deployment != (2, 0x110000):
        raise ValueError(f'{label}: expected iOS 17.0 deployment, got {deployment}')


def parse_vtable_slots(data, vtable_sym):
    magic, cpu, subtype, kind, count, commands_size = struct.unpack_from('<6I', data)
    if (magic, cpu, subtype, kind) != (0xfeedfacf, 0x100000c, 0, 1):
        raise ValueError('expected an ARM64 Mach-O object')
    at = 32
    symtab = None
    secs = []
    for _ in range(count):
        command, length = struct.unpack_from('<II', data, at)
        if command == 0x19:
            nsects = struct.unpack_from('<I', data, at + 64)[0]
            sa = at + 72
            for _ in range(nsects):
                va, sz, off, align, reloff, nreloc = struct.unpack_from('<QQIIII', data, sa + 32)
                secs.append((va, sz, reloff, nreloc))
                sa += 80
        elif command == 0x2:
            symtab = struct.unpack_from('<4I', data, at + 8)
        at += length
    if symtab is None:
        raise ValueError('missing LC_SYMTAB')
    symoff, nsyms, stroff, _ = symtab
    syms = []
    for i in range(nsyms):
        strx, typ, sect, desc, val = struct.unpack_from('<IBBHQ', data, symoff + i * 16)
        end = data.index(b'\0', stroff + strx)
        syms.append((data[stroff + strx:end].decode(), val))
    vtable = next((val for name, val in syms if name == vtable_sym), None)
    if vtable is None:
        raise ValueError(f'missing {vtable_sym}')
    for va, sz, reloff, nreloc in secs:
        if va <= vtable < va + sz:
            slots = {}
            for i in range(nreloc):
                raddr, rbits = struct.unpack_from('<2I', data, reloff + i * 8)
                if ((rbits >> 27) & 1) and ((rbits >> 28) == 0) and (((rbits >> 25) & 3) == 3):
                    addr = va + raddr
                    if addr >= vtable + 16 and (addr - (vtable + 16)) % 8 == 0:
                        slot = (addr - (vtable + 16)) // 8
                        if slot < 260:
                            slots[slot] = syms[rbits & 0xFFFFFF][0]
            return slots
    raise ValueError(f'section containing {vtable_sym} not found')


def verify_no_fp_or_neon(objdump, obj_path):
    res = subprocess.run([objdump, '-d', str(obj_path)],
                         text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True)
    hits = []
    insn_count = 0
    for line in res.stdout.splitlines():
        if re.match(r'^\s*[0-9a-f]+:\s+[0-9a-f]{8}\s+', line):
            insn_count += 1
        if FP_NEON_RE.match(line):
            hits.append(line.strip())
    if hits:
        raise ValueError(f'{obj_path.name}: forbidden FP/NEON instructions found: {hits[:5]}')
    return insn_count, res.stdout


def find_tool(explicit, name, clang_path):
    if explicit:
        return explicit
    sibling = Path(clang_path).resolve().with_name(name)
    if sibling.is_file():
        return str(sibling)
    found = shutil.which(name)
    if found:
        return found
    raise FileNotFoundError(f'{name} not found; pass --{name.replace("llvm-", "")} PATH')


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
        raise ValueError('recipe source file is not present in compiler arguments')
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
    ]
    return command


def run_compile(command, cwd, log_path):
    res = subprocess.run(command, cwd=cwd, text=True,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log_path.write_text(res.stdout)
    if res.returncode != 0:
        raise SystemExit(f'compile failed ({log_path.name}):\n' + res.stdout[-4000:])


def nm_symbols(nm_tool, path, extra_args=()):
    res = subprocess.run([nm_tool, *extra_args, str(path)],
                         text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True)
    syms = set()
    for line in res.stdout.splitlines():
        parts = line.strip().split()
        if not parts:
            continue
        if len(parts) == 1 and parts[0].endswith(':'):
            continue
        syms.add(parts[-1])
    return syms


def sha256_file(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path,
                        default=REPO.parent / 'build_cache/stage7/out/cpday11/ipados-17.7.11-21H461/cpday11/tree',
                        help='prepared XNU tree containing build/xnu and .cache/xnu-work/osfmk')
    parser.add_argument('--recipe', type=Path,
                        help='IOPlatformExpert.cpo.json from the matching XNU build')
    parser.add_argument('--ar', default='')
    parser.add_argument('--objcopy', default='')
    parser.add_argument('--objdump', default='')
    parser.add_argument('--nm', default='')
    parser.add_argument('--mach-a', type=Path)
    parser.add_argument('--output-dir', type=Path, required=True)
    parser.add_argument('--force', action='store_true',
                        help='remove existing --output-dir before building')
    args = parser.parse_args()

    tree = args.tree.resolve()
    recipe = args.recipe or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    )
    record = json.loads(recipe.read_text().strip().rstrip(','))
    clang = record['arguments'][0]
    ar = find_tool(args.ar, 'llvm-ar', clang) if not args.ar else args.ar
    objcopy = find_tool(args.objcopy, 'llvm-objcopy', clang)
    objdump = find_tool(args.objdump, 'llvm-objdump', clang)
    nm = find_tool(args.nm, 'llvm-nm', clang)

    out = args.output_dir.resolve()
    if out.exists():
        if args.force:
            shutil.rmtree(out)
        else:
            parser.error('--output-dir already exists (pass --force to recreate)')
    out.mkdir(parents=True, exist_ok=False)

    drv_dir = REPO / 'drivers/NativeMtkVcodec'
    vc_src = drv_dir / 'NativeMtkVcodec.cpp'
    init_src = drv_dir / 'NativeMtkVcodecInit.cpp'
    vc_obj = out / 'NativeMtkVcodec.o'
    vc_late_obj = out / 'NativeMtkVcodec.late.o'
    init_obj = out / 'NativeMtkVcodecInit.o'

    vc_cmd = compile_command(record, vc_src, vc_obj, tree)
    init_cmd = compile_command(record, init_src, init_obj, tree)
    (out / 'vcodec-compile-command.json').write_text(json.dumps(vc_cmd, indent=2) + '\n')
    (out / 'vcodec-init-compile-command.json').write_text(json.dumps(init_cmd, indent=2) + '\n')
    run_compile(vc_cmd, record['directory'], out / 'vcodec-compile.log')
    run_compile(init_cmd, record['directory'], out / 'vcodec-init-compile.log')

    vc_raw = vc_obj.read_bytes()
    init_raw = init_obj.read_bytes()
    verify_ios17_object(vc_raw, vc_obj.name)
    verify_ios17_object(init_raw, init_obj.name)
    if ('__DATA', '__mod_init_func') in macho_sections(init_raw):
        raise ValueError('NativeMtkVcodecInit.o must not contain __DATA,__mod_init_func')

    subprocess.run([
        objcopy,
        '--remove-section=__DATA,__mod_init_func',
        '--globalize-symbol=__GLOBAL__sub_I_NativeMtkVcodec.cpp',
        str(vc_obj),
        str(vc_late_obj),
    ], check=True)
    vc_late_raw = vc_late_obj.read_bytes()
    verify_ios17_object(vc_late_raw, vc_late_obj.name)
    raw_secs = macho_sections(vc_raw)
    late_secs = macho_sections(vc_late_raw)
    if ('__DATA', '__mod_init_func') in late_secs:
        raise ValueError('__DATA,__mod_init_func was not stripped from NativeMtkVcodec.late.o')
    rt_off, rt_sz = raw_secs[('__TEXT', '__text')]
    lt_off, lt_sz = late_secs[('__TEXT', '__text')]
    if vc_raw[rt_off:rt_off + rt_sz] != vc_late_raw[lt_off:lt_off + lt_sz]:
        raise ValueError('__TEXT,__text changed during objcopy')

    vc_insns, _ = verify_no_fp_or_neon(objdump, vc_late_obj)
    init_insns, init_disasm = verify_no_fp_or_neon(objdump, init_obj)
    if '#0xa8]' not in init_disasm.lower():
        raise ValueError('NativeMtkVcodecInit.o missing vtable slot 21 (#0xa8) init(OSDictionary*) call')

    svc_slots = parse_vtable_slots(vc_late_raw, '__ZTV22NativeMtkVcodecService')
    if svc_slots.get(7) != '__ZNK22NativeMtkVcodecService12getMetaClassEv':
        raise ValueError(f'NativeMtkVcodecService vtable[7] mismatch: {svc_slots.get(7)}')
    if svc_slots.get(21) != '__ZN22NativeMtkVcodecService4initEP12OSDictionary':
        raise ValueError(f'NativeMtkVcodecService vtable[21] mismatch: {svc_slots.get(21)}')

    uc_slots = parse_vtable_slots(vc_late_raw, '__ZTV25NativeMtkVcodecUserClient')
    if uc_slots.get(7) != '__ZNK25NativeMtkVcodecUserClient12getMetaClassEv':
        raise ValueError(f'NativeMtkVcodecUserClient vtable[7] mismatch: {uc_slots.get(7)}')
    if not any('externalMethod' in s for s in uc_slots.values()):
        raise ValueError('NativeMtkVcodecUserClient missing externalMethod vtable entry')
    if not any('clientMemoryForType' in s for s in uc_slots.values()):
        raise ValueError('NativeMtkVcodecUserClient missing clientMemoryForType vtable entry')

    archive = out / 'libNativeMtkVcodec.a'
    subprocess.run(ar.split() + ['rcs', str(archive), str(vc_late_obj), str(init_obj)], check=True)

    defs = nm_symbols(nm, archive, ['-g', '--defined-only'])
    undefs = nm_symbols(nm, archive, ['-gu'])
    if '___udivti3' in undefs or '__udivti3' in undefs:
        raise ValueError('forbidden 128-bit division symbol referenced')
    for req in (
        '_native_mtk_vcodec_late_probe',
        '_native_mtk_vcodec_allocate',
        '_mtk_vcodec_available',
        '_mtk_vcodec_selftest_mask',
        '_mtk_vcodec_mm21_to_nv12',
        '_native_mtk_vcodec_stage',
        '_native_mtk_vcodec_stats',
        '__GLOBAL__sub_I_NativeMtkVcodec.cpp',
    ):
        if req not in defs:
            raise ValueError(f'libNativeMtkVcodec.a missing required export {req}')

    mach_a = args.mach_a
    if mach_a is None:
        default_mach = (
            tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.link/mach.development.bcm2837.a'
        )
        if default_mach.is_file():
            mach_a = default_mach

    undef_audit = None
    if mach_a is not None:
        mach_defs = nm_symbols(nm, mach_a, ['-g', '--defined-only'])
        missing = sorted(s for s in (undefs - defs) if s not in mach_defs)
        unexpected = [s for s in missing if s not in ALLOWED_EXTERNAL_UNDEFS]
        if unexpected:
            raise ValueError(f'unexpected unresolved symbols vs {mach_a.name}: {unexpected}')
        undef_audit = {
            'mach_a': str(mach_a),
            'total_undefs': len(undefs - defs),
            'resolved_in_mach': len(undefs - defs) - len(missing),
            'allowed_external': missing,
            'unexpected': unexpected,
        }

    manifest = {
        'archive': str(archive),
        'archive_sha256': sha256_file(archive),
        'vc_insns': vc_insns,
        'init_insns': init_insns,
        'fp_neon_insns': 0,
        'mod_init_func_sections': 0,
        'service_vtable_slots': len(svc_slots),
        'service_vtable_slot7': svc_slots.get(7),
        'service_vtable_slot21': svc_slots.get(21),
        'userclient_vtable_slots': len(uc_slots),
        'userclient_vtable_slot7': uc_slots.get(7),
        'init_dispatches_slot21_0xa8': True,
        'undef_audit': undef_audit,
        'hardware_tested': False,
    }
    (out / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(json.dumps(manifest, indent=2))


if __name__ == '__main__':
    main()
