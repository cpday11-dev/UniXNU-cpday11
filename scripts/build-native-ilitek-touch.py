#!/usr/bin/env python3
"""Compile the Coolpad CPDAY11 NativeIlitekTouch archive against an existing XNU recipe.

Replays XNU's exact arm64-apple-ios17.0 compilation flags from IOPlatformExpert.cpo.json
against drivers/NativeIlitekTouch/NativeIlitekTouch.cpp (-Wall -Wextra -Werror), checks the
resulting Mach-O object header & iOS 17.0 deployment target, and archives libNativeIlitekTouch.a.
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

COMPONENT = 'NativeIlitekTouch'
REPO = Path(__file__).resolve().parents[1]


def macho_sections(data):
    """Return {(segname, sectname): (fileoff, size)} from a 64-bit Mach-O object."""
    magic, cpu, subtype, kind, count, commands_size = struct.unpack_from('<6I', data)
    if (magic, cpu, subtype, kind) != (0xfeedfacf, 0x100000c, 0, 1):
        raise ValueError('expected an ARM64 Mach-O object')
    sections = {}
    at = 32
    end = at + commands_size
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


def find_objcopy(explicit, clang_path):
    if explicit:
        return explicit
    sibling = Path(clang_path).resolve().with_name('llvm-objcopy')
    if sibling.is_file():
        return str(sibling)
    found = shutil.which('llvm-objcopy')
    if found:
        return found
    raise FileNotFoundError('llvm-objcopy not found; pass --objcopy PATH')


def find_objdump(clang_path):
    sibling = Path(clang_path).resolve().with_name('llvm-objdump')
    if sibling.is_file():
        return str(sibling)
    found = shutil.which('llvm-objdump')
    if found:
        return found
    raise FileNotFoundError('llvm-objdump not found')


FP_MNEM_RE = re.compile(
    r'^(f[a-z0-9_.]+|ld[1-4]r?|st[1-4]|dup|ins|umov|smov|movi|mvni|ext|tbl|tbx|zip[12]|uzp[12]|trn[12]|'
    r'cnt|addv|uaddlv|saddlv|umaxv|uminv|smaxv|sminv|cmeq|cmge|cmgt|cmle|cmlt|cmhi|cmhs|cmtst|bsl|bit|bif|'
    r'shl|ushr|sshr|sqadd|uqadd|sqsub|uqsub|pmul|pmull|aese|aesd|aesmc|aesimc|sha1|sha256)$'
)
FP_REG_RE = re.compile(r'\b[vqdshb](?:[0-9]|[12][0-9]|3[01])(?:\.[0-9]+[bhsd])?\b')


def audit_no_fp_neon(objdump_path, obj_path):
    """Fail if any ARM64 FP/NEON instruction or SIMD/FP register appears in __text."""
    dis = subprocess.check_output([objdump_path, '-d', str(obj_path)], text=True)
    total_insns = 0
    bad = []
    for line in dis.splitlines():
        if not re.match(r'^\s*[0-9a-f]+:\s+[0-9a-f]{8}\s+', line):
            continue
        total_insns += 1
        parts = line.split('\t', 2)
        if len(parts) < 2:
            continue
        mnem = parts[1].strip().lower()
        ops = parts[2].split('//', 1)[0].split(';', 1)[0].strip().lower() if len(parts) > 2 else ''
        if FP_MNEM_RE.match(mnem) or FP_REG_RE.search(ops):
            bad.append(line.strip())
    if bad:
        raise ValueError(f'{obj_path.name} emitted {len(bad)} FP/NEON instructions:\n' + '\n'.join(bad[:12]))
    return total_insns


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
    command += ['-o', str(destination), '-mgeneral-regs-only', '-Wall', '-Wextra', '-Werror',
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=REPO,
                        help='prepared XNU tree containing .cache/xnu-work/osfmk')
    parser.add_argument('--recipe', type=Path,
                        help='IOPlatformExpert.cpo.json from the matching XNU build')
    parser.add_argument('--ar', default='ar',
                        help='archiver executable (e.g. xcrun ar or toolchain llvm-ar)')
    parser.add_argument('--objcopy', default='',
                        help='llvm-objcopy executable for stripping __DATA,__mod_init_func')
    parser.add_argument('--output-dir', type=Path, required=True,
                        help='new absolute directory; existing outputs are never overwritten')
    args = parser.parse_args()
    tree = args.tree.resolve()
    source = REPO / 'drivers' / COMPONENT / (COMPONENT + '.cpp')
    recipe = args.recipe or tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    record = json.loads(recipe.read_text().strip().rstrip(','))
    if not args.output_dir.is_absolute() or args.output_dir.exists():
        parser.error('--output-dir must be a new absolute directory')
    out = args.output_dir.resolve()
    init_source = REPO / 'drivers' / COMPONENT / (COMPONENT + 'Init.cpp')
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
        raise ValueError('NativeIlitekTouchInit.o must not contain __DATA,__mod_init_func')
    objcopy = find_objcopy(args.objcopy, command[0])
    # Deferred metaclass registration (matches UniXNU/scripts/build-sheng-hid-input.py):
    # strip __DATA,__mod_init_func and globalize __GLOBAL__sub_I_NativeIlitekTouch.cpp
    # so the kernel does not construct NativeIlitekTouch::gMetaClass before prelinked
    # IOHIDFamily initializes IOHIDDevice::gMetaClass.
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
    # Generate a separate hidden weak-fallback object for shared NativeMtkPwrap
    # hooks so standalone links (without libNativeMtkPwrap.a) still resolve cleanly
    # under static ld64, while strong definitions in libNativeMtkPwrap.a override it.
    weak_src = out / (COMPONENT + '-weak-defaults.c')
    weak_obj = out / (COMPONENT + '-weak-defaults.o')
    weak_src.write_text(
        '/* Auto-generated hidden weak fallbacks for optional NativeMtkPwrap on CPDAY11. */\n'
        '#include <stdbool.h>\n'
        '#include <stdint.h>\n'
        '__attribute__((weak, visibility("hidden"))) bool mtk_pwrap_available(void) { return false; }\n'
        '__attribute__((weak, visibility("hidden"))) bool mtk_pwrap_read16(uint16_t reg, uint16_t *out_val) {\n'
        '    (void)reg;\n'
        '    (void)out_val;\n'
        '    return false;\n'
        '}\n'
    )
    subprocess.run([
        command[0], '-target', 'arm64-apple-ios17.0', '-mkernel', '-ffreestanding',
        '-mgeneral-regs-only', '-fno-builtin', '-O2', '-Wall', '-Wextra', '-Werror',
        '-c', str(weak_src), '-o', str(weak_obj),
    ], check=True)
    weak_bytes = weak_obj.read_bytes()
    verify_object(weak_bytes)
    if ('__DATA', '__mod_init_func') in macho_sections(weak_bytes):
        raise ValueError('weak defaults object must not contain __DATA,__mod_init_func')
    objdump = find_objdump(command[0])
    total_insns = (
        audit_no_fp_neon(objdump, late_destination)
        + audit_no_fp_neon(objdump, init_destination)
        + audit_no_fp_neon(objdump, weak_obj)
    )
    archive = out / ('lib' + COMPONENT + '.a')
    ar_cmd = args.ar.split() + ['rcs', str(archive), str(late_destination), str(init_destination), str(weak_obj)]
    subprocess.run(ar_cmd, check=True)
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
        'general_regs_only': True,
        'total_insns': total_insns,
        'fp_neon_insns': 0,
        'deferred_init_symbol': f'__GLOBAL__sub_I_{COMPONENT}.cpp',
        'entry_symbol': 'native_ilitek_touch_late_probe',
        'target': 'arm64-apple-ios17.0',
        'werror': True,
        'hardware_tested': False,
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
