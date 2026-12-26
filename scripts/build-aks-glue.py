#!/usr/bin/env python3
"""Build Coolpad CPDAY11 Stage 7 libCpday11Aks.a (AppleKeyStoreState + AksGlue).

Compiles UniXNU/drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp and
UniXNU-cpday11/drivers/AksGlue/AksGlue.cpp against the active XNU recipe
(-Wall -Wextra -Werror, arm64-apple-ios17.0), strips __DATA,__mod_init_func
and globalizes __GLOBAL__sub_I_NativeKeyStoreEvents.cpp so AppleKeyStore
metaclasses register lazily via OSKextRegisterBoardClasses(kOSKextKernelIdentifier, ...),
emits hidden weak defaults for optional native_owner_data_* globals so static
ld64 links cleanly even when CONFIG_XNU_OWNER_DATA_MOUNT is unset, and archives
libCpday11Aks.a + build-report.json.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess

REPO = Path(__file__).resolve().parents[1]

WEAK_DEFAULTS_SRC = '''/* Hidden weak fallbacks when CONFIG_XNU_OWNER_DATA_MOUNT is disabled. */
__attribute__((weak, visibility("hidden"))) volatile int native_owner_data_device = -1;
__attribute__((weak, visibility("hidden"))) volatile int native_owner_data_stage = 0;
__attribute__((weak, visibility("hidden"))) volatile int native_owner_data_status = -1;
'''


def require(cond, why):
    if not cond:
        raise SystemExit(why)


def sha256_file(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def parse_macho64(data):
    magic, cpu, subtype, kind, ncmds, sizeofcmds = struct.unpack_from('<6I', data, 0)
    require((magic, cpu, subtype, kind) == (0xFEEDFACF, 0x100000C, 0, 1),
            f'expected ARM64 Mach-O object, got {(hex(magic), hex(cpu), subtype, kind)}')
    at = 32
    end = at + sizeofcmds
    require(end <= len(data), 'truncated Mach-O load commands')
    sections = {}
    commands = []
    deployment = None
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from('<II', data, at)
        require(cmdsize >= 8 and at + cmdsize <= end, 'invalid load command')
        commands.append((cmd, at, cmdsize))
        if cmd == 0x19:  # LC_SEGMENT_64
            nsects = struct.unpack_from('<I', data, at + 64)[0]
            sec_at = at + 72
            for _ in range(nsects):
                sectname = data[sec_at:sec_at + 16].split(b'\0', 1)[0].decode()
                segname = data[sec_at + 16:sec_at + 32].split(b'\0', 1)[0].decode()
                size, off = struct.unpack_from('<QI', data, sec_at + 40)
                sections[(segname, sectname)] = (off, size)
                sec_at += 80
        elif cmd == 0x32:
            require(cmdsize >= 24, 'truncated LC_BUILD_VERSION')
            deployment = struct.unpack_from('<II', data, at + 8)
        at += cmdsize
    require(at == end, 'Mach-O load command size mismatch')
    require(deployment == (2, 0x110000), f'expected iOS 17.0 deployment, got {deployment}')
    return {'sections': sections, 'commands': commands}


def read_symbols(data, info):
    symtab = next((p for c, p, _ in info['commands'] if c == 0x2), None)
    require(symtab is not None, 'missing LC_SYMTAB')
    symoff, nsyms, stroff, _ = struct.unpack_from('<4I', data, symtab + 8)
    out = []
    for i in range(nsyms):
        strx, n_type, n_sect, n_desc, n_value = struct.unpack_from('<IBBHQ', data, symoff + i * 16)
        end = data.index(b'\0', stroff + strx)
        name = data[stroff + strx:end].decode()
        out.append((name, n_type, n_sect, n_desc, n_value))
    return out


def find_tool(explicit, candidates):
    if explicit:
        return explicit
    for cand in candidates:
        p = Path(cand)
        if p.is_file():
            return str(p)
        found = shutil.which(str(cand))
        if found:
            return found
    raise FileNotFoundError(f'tool not found; tried {candidates}')


def compile_command(record, source, destination, tree, extra_includes):
    arguments = record['arguments']
    cmd = []
    skip_value = {'-o', '-MF', '-MT', '-MQ', '-MJ', '-dependency-file', '-serialize-diagnostics'}
    i = 0
    replaced = False
    while i < len(arguments):
        val = arguments[i]
        if val == record['file']:
            cmd.append(str(source))
            replaced = True
        elif val in skip_value:
            i += 1
        elif val in ('-MD', '-MMD', '-MP', '-MG'):
            pass
        elif val == '-Xclang' and i + 1 < len(arguments) and arguments[i + 1].startswith('-W'):
            i += 1
        elif not val.startswith('-W'):
            cmd.append(val)
        i += 1
    require(replaced, 'recipe file is not present in compiler arguments')
    cmd += [
        '-o', str(destination),
        '-Wall', '-Wextra', '-Werror',
        '-Wno-unknown-warning-option', '-Wno-missing-field-initializers',
        '-Wno-macro-redefined', '-Wno-unused-parameter', '-Wno-c99-designator',
        '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
        '-Wno-unnecessary-virtual-specifier',
    ]
    for inc in extra_includes:
        cmd += ['-I', str(inc)]
    cmd += ['-I', str(tree / '.cache/xnu-work/osfmk')]
    return cmd


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, required=True,
                        help='prepared XNU tree containing .cache/xnu-work/osfmk')
    parser.add_argument('--unixnu', type=Path, default=REPO.parent / 'UniXNU',
                        help='UniXNU checkout containing drivers/AppleKeyStoreState/')
    parser.add_argument('--recipe', type=Path,
                        help='IOPlatformExpert.cpo.json from the matching XNU build')
    parser.add_argument('--ar', default='',
                        help='archiver executable (auto-detected if omitted)')
    parser.add_argument('--objcopy', default='',
                        help='llvm-objcopy executable (auto-detected if omitted)')
    parser.add_argument('--output-dir', type=Path, required=True,
                        help='absolute output directory (e.g. <tree>/build/apple-key-store-state)')
    parser.add_argument('--force', action='store_true',
                        help='allow rebuilding into an existing output directory')
    args = parser.parse_args()

    tree = args.tree.resolve()
    unixnu = args.unixnu.resolve()
    recipe = (args.recipe or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    )).resolve()
    if not args.output_dir.is_absolute():
        parser.error('--output-dir must be an absolute path')
    if args.output_dir.exists() and not args.force:
        parser.error('--output-dir already exists; pass --force or choose a new directory')
    out = args.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=args.force)

    aks_dir = (tree / 'drivers/AppleKeyStoreState') if (tree / 'drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp').is_file() else (unixnu / 'drivers/AppleKeyStoreState')
    events_source = aks_dir / 'NativeKeyStoreEvents.cpp'
    glue_source = REPO / 'drivers/AksGlue/AksGlue.cpp'
    for p in (recipe, events_source, glue_source):
        require(p.is_file(), f'missing required input: {p}')

    record = json.loads(recipe.read_text().strip().rstrip(','))
    events_obj = out / 'NativeKeyStoreEvents.o'
    events_late = out / 'NativeKeyStoreEvents.late.o'
    glue_obj = out / 'AksGlue.o'

    vnode_h = tree / '.cache/xnu-work/bsd/sys/vnode.h'
    extra_defs = []
    if vnode_h.is_file() and 'VNODE_LOOKUP_NOFOLLOW_ANY' not in vnode_h.read_text(errors='ignore'):
        # XNU 10063.141.1 (iPadOS 17.7.11) vnode_open() predates VNODE_LOOKUP_NOFOLLOW_ANY;
        # map to VNODE_LOOKUP_NOFOLLOW without modifying upstream AppleKeyStoreState headers.
        extra_defs.append('-DVNODE_LOOKUP_NOFOLLOW_ANY=VNODE_LOOKUP_NOFOLLOW')

    # 1. Compile NativeKeyStoreEvents.cpp -> NativeKeyStoreEvents.o.
    events_cmd = compile_command(record, events_source, events_obj, tree, [aks_dir]) + extra_defs
    (out / 'events-compile-command.json').write_text(json.dumps(events_cmd, indent=2) + '\n')
    res = subprocess.run(events_cmd, cwd=record['directory'], text=True,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out / 'events-compile.log').write_text(res.stdout)
    if res.returncode:
        raise SystemExit(res.stdout[-4000:])
    events_raw = events_obj.read_bytes()
    events_info = parse_macho64(events_raw)

    # 2. Strip __DATA,__mod_init_func and globalize __GLOBAL__sub_I_NativeKeyStoreEvents.cpp.
    clang = events_cmd[0]
    toolchain_root = REPO.parent / 'toolchain'
    objcopy = find_tool(args.objcopy, [
        Path(clang).resolve().with_name('llvm-objcopy'),
        'llvm-objcopy',
    ])
    subprocess.run([
        objcopy,
        '--remove-section=__DATA,__mod_init_func',
        '--globalize-symbol=__GLOBAL__sub_I_NativeKeyStoreEvents.cpp',
        str(events_obj),
        str(events_late),
    ], check=True)
    late_raw = events_late.read_bytes()
    late_info = parse_macho64(late_raw)
    require(('__DATA', '__mod_init_func') not in late_info['sections'],
            '__DATA,__mod_init_func was not stripped from NativeKeyStoreEvents.late.o')
    ro, rs = events_info['sections'][('__TEXT', '__text')]
    lo, ls = late_info['sections'][('__TEXT', '__text')]
    require(events_raw[ro:ro + rs] == late_raw[lo:lo + ls],
            '__TEXT,__text changed during deferred AKS objcopy')

    # 3. Compile AksGlue.cpp -> AksGlue.o (must have 0 __mod_init_func).
    glue_cmd = compile_command(record, glue_source, glue_obj, tree, [glue_source.parent, aks_dir]) + extra_defs
    (out / 'glue-compile-command.json').write_text(json.dumps(glue_cmd, indent=2) + '\n')
    gres = subprocess.run(glue_cmd, cwd=record['directory'], text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out / 'glue-compile.log').write_text(gres.stdout)
    if gres.returncode:
        raise SystemExit(gres.stdout[-4000:])
    glue_raw = glue_obj.read_bytes()
    glue_info = parse_macho64(glue_raw)
    require(('__DATA', '__mod_init_func') not in glue_info['sections'],
            'AksGlue.o must not contain __DATA,__mod_init_func')

    # 4. Cross-check required 6 board symbols + late init constructor match across TUs.
    late_syms = {n: (t, d) for n, t, _, d, _ in read_symbols(late_raw, late_info) if (t & 0xE0) == 0}
    glue_syms = {n: (t, d) for n, t, _, d, _ in read_symbols(glue_raw, glue_info) if (t & 0xE0) == 0}
    required_board_syms = [
        '_native_aks_state_enabled',
        '_native_aks_lock_state',
        '_native_aks_device_id',
        '_native_aks_opened',
        '_native_aks_call',
        '_native_keyevents_open_refused',
    ]
    for sym in required_board_syms:
        require(sym in glue_syms and (glue_syms[sym][0] & 0x0E) != 0 and (glue_syms[sym][0] & 0x01),
                f'AksGlue.o missing external definition of {sym}')
    ctor = '__GLOBAL__sub_I_NativeKeyStoreEvents.cpp'
    require(ctor in late_syms and (late_syms[ctor][0] & 0x0E) != 0 and (late_syms[ctor][0] & 0x01),
            f'NativeKeyStoreEvents.late.o missing external {ctor}')
    require('_native_keyevents_allocate' in late_syms and (late_syms['_native_keyevents_allocate'][0] & 0x0E) != 0,
            'NativeKeyStoreEvents.late.o missing _native_keyevents_allocate')
    require('_native_keystore_probe' in glue_syms and (glue_syms['_native_keystore_probe'][0] & 0x0E) != 0,
            'AksGlue.o missing _native_keystore_probe')

    # 5. Compile weak defaults for optional native_owner_data_* symbols.
    weak_src = out / 'AksGlue-weak-defaults.c'
    weak_obj = out / 'AksGlue-weak-defaults.o'
    weak_src.write_text(WEAK_DEFAULTS_SRC)
    subprocess.run([
        clang, '-target', 'arm64-apple-ios17.0', '-mkernel', '-ffreestanding',
        '-fno-builtin', '-O2', '-Wall', '-Wextra', '-Werror',
        '-c', str(weak_src), '-o', str(weak_obj),
    ], check=True)
    weak_info = parse_macho64(weak_obj.read_bytes())
    require(('__DATA', '__mod_init_func') not in weak_info['sections'],
            'AksGlue-weak-defaults.o must not contain __DATA,__mod_init_func')

    # 6. Archive libCpday11Aks.a.
    ar = find_tool(args.ar, [
        toolchain_root / 'CommandLineTools/usr/bin/ar',
        Path(clang).resolve().with_name('llvm-ar'),
        'llvm-ar',
        'ar',
    ])
    archive = out / 'libCpday11Aks.a'
    archive.unlink(missing_ok=True)
    subprocess.run([ar, 'rcs', str(archive), str(events_late), str(glue_obj), str(weak_obj)],
                   check=True)

    report = {
        'events_source': str(events_source),
        'glue_source': str(glue_source),
        'recipe': str(recipe),
        'events_source_sha256': sha256_file(events_source),
        'glue_source_sha256': sha256_file(glue_source),
        'late_object_sha256': sha256_file(events_late),
        'glue_object_sha256': sha256_file(glue_obj),
        'weak_defaults_object_sha256': sha256_file(weak_obj),
        'archive': str(archive),
        'archive_sha256': sha256_file(archive),
        'required_board_symbols': required_board_syms,
        'deferred_init_symbol': ctor,
        'entry_symbol': 'native_keystore_probe',
        'mod_init_func_count': 0,
        'target': 'arm64-apple-ios17.0',
        'werror': True,
        'hardware_tested': False,
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
