#!/usr/bin/env python3
"""Rootless Linux cross-builder for Coolpad CPDAY11's on-device cpday11-ctl CLI.

Cross-compiles cpday11-ctl (arm64-apple-ios17.7 MH_EXECUTE) purely on Linux
using clang + ld64.lld + generated TBD v4 stubs (libSystem.B, CoreFoundation,
IOKit), embeds XML + DER entitlements blobs and a spec-compliant 4 KiB SHA-256
ad-hoc LC_CODE_SIGNATURE (v0x20400, CS_EXECSEG_MAIN_BINARY), verifies every
Mach-O load command, dynamic import, and page hash, and runs host C11 ASan/UBSan
tests.

All build outputs are written strictly under --output-dir (default:
/home/mahoshojohcg/cpday11/unixnu/work/cpday11-diag); zero binaries are written
inside the UniXNU-cpday11 source repository.
"""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys

SCRIPT_DIR = Path(__file__).resolve().parent
UNIXNU_ROOT = SCRIPT_DIR.parents[2]
DEFAULT_OUT = UNIXNU_ROOT / 'work/cpday11-diag'
DEFAULT_CLANG = UNIXNU_ROOT / 'toolchain/llvm/bin/clang'

CLI_IDENTIFIER = 'org.cpday11.cpday11-ctl'

TBD_STUBS = {
    'libSystem.B.tbd': {
        'install_name': '/usr/lib/libSystem.B.dylib',
        'symbols': [
            '___stack_chk_fail',
            '___stack_chk_guard',
            '_bzero',
            '_free',
            '_mach_task_self_',
            '_malloc',
            '_memcpy',
            '_memset',
            '_sysctlbyname',
            '_write',
        ],
    },
    'CoreFoundation.tbd': {
        'install_name': '/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation',
        'symbols': [
            '_CFArrayGetCount',
            '_CFArrayGetTypeID',
            '_CFBooleanGetTypeID',
            '_CFBooleanGetValue',
            '_CFDataGetLength',
            '_CFDataGetTypeID',
            '_CFDictionaryGetCount',
            '_CFDictionaryGetKeysAndValues',
            '_CFDictionaryGetTypeID',
            '_CFGetTypeID',
            '_CFNumberGetTypeID',
            '_CFNumberGetValue',
            '_CFRelease',
            '_CFStringGetCString',
            '_CFStringGetTypeID',
            '_kCFAllocatorDefault',
        ],
    },
    'IOKit.tbd': {
        'install_name': '/System/Library/Frameworks/IOKit.framework/Versions/A/IOKit',
        'symbols': [
            '_IOConnectCallStructMethod',
            '_IOIteratorNext',
            '_IOObjectRelease',
            '_IORegistryEntryCreateCFProperties',
            '_IORegistryEntryGetName',
            '_IOServiceClose',
            '_IOServiceGetMatchingServices',
            '_IOServiceMatching',
            '_IOServiceOpen',
        ],
    },
}

ENTITLEMENTS_KEYS = [
    'com.apple.camera.iokit-user-access',
    'com.apple.private.security.no-sandbox',
    'platform-application',
]

MH_MAGIC_64 = 0xfeedfacf
CPU_TYPE_ARM64 = 0x0100000c
MH_EXECUTE = 2

LC_SEGMENT_64 = 0x19
LC_LOAD_DYLIB = 0x0c
LC_UUID = 0x1b
LC_CODE_SIGNATURE = 0x1d
LC_BUILD_VERSION = 0x32
LC_DYLD_CHAINED_FIXUPS = 0x80000034

CSMAGIC_EMBEDDED_SIGNATURE = 0xfade0cc0
CSMAGIC_CODEDIRECTORY = 0xfade0c02
CSMAGIC_REQUIREMENTS = 0xfade0c01
CSMAGIC_EMBEDDED_ENTITLEMENTS = 0xfade7171
CSMAGIC_EMBEDDED_DER_ENTITLEMENTS = 0xfade7172
CSSLOT_CODEDIRECTORY = 0
CSSLOT_REQUIREMENTS = 2
CSSLOT_ENTITLEMENTS = 5
CSSLOT_DER_ENTITLEMENTS = 7
CS_ADHOC = 0x00000002
CS_EXECSEG_MAIN_BINARY = 0x1


def align_up(value: int, align: int) -> int:
    return (value + align - 1) & ~(align - 1)


def write_tbd_v4(path: Path, install_name: str, symbols: list[str]) -> None:
    sym_list = ', '.join(sorted(symbols))
    text = (
        '--- !tapi-tbd\n'
        'tbd-version:     4\n'
        'targets:         [ arm64-ios ]\n'
        f'install-name:    \'{install_name}\'\n'
        'exports:\n'
        '  - targets:         [ arm64-ios ]\n'
        f'    symbols:         [ {sym_list} ]\n'
        '...\n'
    )
    path.write_text(text)


def der_len(n: int) -> bytes:
    if n < 0x80:
        return bytes([n])
    enc = n.to_bytes((n.bit_length() + 7) // 8, 'big')
    return bytes([0x80 | len(enc)]) + enc


def der_tlv(tag: int, body: bytes) -> bytes:
    return bytes([tag]) + der_len(len(body)) + body


def build_entitlements_blobs(keys: list[str]) -> dict[int, bytes]:
    """Construct matching XML (slot -5) and Apple DER (slot -7) boolean-true entitlements."""
    xml_lines = [
        '<?xml version="1.0" encoding="UTF-8"?>',
        '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" '
        '"http://www.apple.com/DTDs/PropertyList-1.0.dtd">',
        '<plist version="1.0">',
        '<dict>',
    ]
    for k in sorted(keys):
        xml_lines.append(f'    <key>{k}</key>')
        xml_lines.append('    <true/>')
    xml_lines += ['</dict>', '</plist>', '']
    xml_bytes = '\n'.join(xml_lines).encode('utf-8')
    xml_blob = struct.pack('>II', CSMAGIC_EMBEDDED_ENTITLEMENTS, 8 + len(xml_bytes)) + xml_bytes

    # Apple DER entitlements format: APPLICATION 16 [ INTEGER 1, SET { SEQUENCE { UTF8String, BOOLEAN true } ... } ]
    entries = b''
    for k in sorted(keys):
        kb = k.encode('utf-8')
        entries += der_tlv(0x30, der_tlv(0x0C, kb) + der_tlv(0x01, b'\xFF'))
    der_payload = der_tlv(0x70, der_tlv(0x02, b'\x01') + der_tlv(0x31, entries))
    der_blob = struct.pack('>II', CSMAGIC_EMBEDDED_DER_ENTITLEMENTS, 8 + len(der_payload)) + der_payload
    return {
        CSSLOT_ENTITLEMENTS: xml_blob,
        CSSLOT_DER_ENTITLEMENTS: der_blob,
    }


def parse_macho(data: bytes) -> dict:
    if len(data) < 32:
        raise ValueError('Mach-O too short')
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved = (
        struct.unpack_from('<8I', data, 0)
    )
    if (magic, cputype, cpusubtype) != (MH_MAGIC_64, CPU_TYPE_ARM64, 0):
        raise ValueError(f'expected arm64 Mach-O, got {(hex(magic), hex(cputype), hex(cpusubtype))}')
    cmds = []
    segments = {}
    first_sect_off = len(data)
    at = 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from('<II', data, at)
        cmds.append((cmd, at, cmdsize))
        if cmd == LC_SEGMENT_64:
            segname = data[at + 8:at + 24].split(b'\0', 1)[0].decode('ascii')
            vmaddr, vmsize, fileoff, filesize, maxp, initp, nsects, sflags = (
                struct.unpack_from('<QQQQIIII', data, at + 24)
            )
            segments[segname] = {
                'lc_off': at, 'vmaddr': vmaddr, 'vmsize': vmsize,
                'fileoff': fileoff, 'filesize': filesize, 'nsects': nsects,
            }
            sat = at + 72
            for _ in range(nsects):
                soff = struct.unpack_from('<I', data, sat + 48)[0]
                if soff and soff < first_sect_off:
                    first_sect_off = soff
                sat += 80
        at += cmdsize
    if at != 32 + sizeofcmds:
        raise ValueError('load command traversal mismatch')
    return {
        'filetype': filetype, 'ncmds': ncmds, 'sizeofcmds': sizeofcmds,
        'flags': flags, 'cmds': cmds, 'segments': segments,
        'first_sect_off': first_sect_off,
    }


def build_adhoc_superblob(code_bytes: bytes, identifier: str,
                          exec_seg_base: int, exec_seg_limit: int,
                          exec_seg_flags: int,
                          extra_blobs: dict[int, bytes]) -> tuple[bytes, str]:
    page_shift = 12
    page_size = 1 << page_shift
    code_limit = len(code_bytes)
    n_code_slots = (code_limit + page_size - 1) // page_size

    blobs: dict[int, bytes] = {
        CSSLOT_REQUIREMENTS: struct.pack('>III', CSMAGIC_REQUIREMENTS, 12, 0),
    }
    blobs.update(extra_blobs)
    max_special = max(blobs.keys())
    ident_bytes = identifier.encode('utf-8') + b'\x00'

    cd_header_size = 88
    ident_off = cd_header_size
    special_hashes_off = ident_off + len(ident_bytes)
    hash_off = special_hashes_off + max_special * 32
    cd_length = hash_off + n_code_slots * 32

    special_hashes = bytearray()
    for slot in range(max_special, 0, -1):
        special_hashes += hashlib.sha256(blobs[slot]).digest() if slot in blobs else (b'\x00' * 32)

    code_hashes = bytearray()
    for idx in range(n_code_slots):
        start = idx * page_size
        end = min(start + page_size, code_limit)
        code_hashes += hashlib.sha256(code_bytes[start:end]).digest()

    cd_header = struct.pack(
        '>IIIIIIIIIBBBBIIIIQQQQ',
        CSMAGIC_CODEDIRECTORY, cd_length, 0x20400, CS_ADHOC,
        hash_off, ident_off, max_special, n_code_slots, code_limit,
        32, 2, 0, page_shift, 0, 0, 0, 0, 0,
        exec_seg_base, exec_seg_limit, exec_seg_flags,
    )
    cd_blob = cd_header + ident_bytes + bytes(special_hashes) + bytes(code_hashes)
    assert len(cd_blob) == cd_length
    cdhash20 = hashlib.sha256(cd_blob).digest()[:20].hex()

    ordered_slots = [(CSSLOT_CODEDIRECTORY, cd_blob)] + [(s, blobs[s]) for s in sorted(blobs)]
    cur_off = 12 + 8 * len(ordered_slots)
    index, body = bytearray(), bytearray()
    for slot, raw in ordered_slots:
        index += struct.pack('>II', slot, cur_off)
        body += raw
        cur_off += len(raw)

    superblob = struct.pack('>III', CSMAGIC_EMBEDDED_SIGNATURE, cur_off, len(ordered_slots)) + bytes(index) + bytes(body)
    return superblob, cdhash20


def sign_macho_adhoc(data: bytes, identifier: str, extra_blobs: dict[int, bytes]) -> tuple[bytes, str]:
    info = parse_macho(data)
    text_seg = info['segments']['__TEXT']
    linkedit = info['segments']['__LINKEDIT']
    exec_flags = CS_EXECSEG_MAIN_BINARY if info['filetype'] == MH_EXECUTE else 0

    existing_cs = [c for c in info['cmds'] if c[0] == LC_CODE_SIGNATURE]
    buf = bytearray(data)
    if existing_cs:
        _, cs_lc_off, _ = existing_cs[0]
        old_off, _ = struct.unpack_from('<II', buf, cs_lc_off + 8)
        code_end = align_up(old_off, 16)
        buf = buf[:old_off]
        if len(buf) < code_end:
            buf += b'\x00' * (code_end - len(buf))
    else:
        new_lc_off = 32 + info['sizeofcmds']
        if new_lc_off + 16 > info['first_sect_off']:
            raise ValueError('no spare Mach-O header space for LC_CODE_SIGNATURE')
        cs_lc_off = new_lc_off
        struct.pack_into('<II', buf, 16, info['ncmds'] + 1, info['sizeofcmds'] + 16)
        code_end = align_up(len(buf), 16)
        if len(buf) < code_end:
            buf += b'\x00' * (code_end - len(buf))

    dummy_sig, _ = build_adhoc_superblob(
        bytes(buf), identifier, text_seg['fileoff'], text_seg['filesize'], exec_flags, extra_blobs
    )
    sig_size = align_up(len(dummy_sig), 16)
    new_file_len = code_end + sig_size
    new_le_filesize = new_file_len - linkedit['fileoff']
    new_le_vmsize = align_up(new_le_filesize, 0x4000)

    struct.pack_into('<IIII', buf, cs_lc_off, LC_CODE_SIGNATURE, 16, code_end, sig_size)
    le_off = linkedit['lc_off']
    struct.pack_into('<Q', buf, le_off + 32, new_le_vmsize)
    struct.pack_into('<Q', buf, le_off + 48, new_le_filesize)

    final_sig, cdhash20 = build_adhoc_superblob(
        bytes(buf), identifier, text_seg['fileoff'], text_seg['filesize'], exec_flags, extra_blobs
    )
    signed = bytes(buf) + final_sig + b'\x00' * (sig_size - len(final_sig))
    assert len(signed) == new_file_len
    return signed, cdhash20


def verify_signed_exe(data: bytes, expected_dylibs: list[str]) -> dict:
    info = parse_macho(data)
    if info['filetype'] != MH_EXECUTE:
        raise ValueError(f'expected MH_EXECUTE (2), got {info["filetype"]}')

    found_dylibs = []
    found_uuid = None
    found_build = None
    cs_loc = None
    has_chained = False
    for cmd, at, cmdsize in info['cmds']:
        if cmd == LC_UUID:
            found_uuid = data[at + 8:at + 24].hex()
        elif cmd == LC_LOAD_DYLIB:
            name_off = struct.unpack_from('<I', data, at + 8)[0]
            found_dylibs.append(data[at + name_off:at + cmdsize].split(b'\0', 1)[0].decode('ascii'))
        elif cmd == LC_BUILD_VERSION:
            plat, minos, sdk = struct.unpack_from('<III', data, at + 8)
            found_build = {'platform': plat, 'minos': hex(minos), 'sdk': hex(sdk)}
        elif cmd == LC_DYLD_CHAINED_FIXUPS:
            has_chained = True
        elif cmd == LC_CODE_SIGNATURE:
            cs_loc = struct.unpack_from('<II', data, at + 8)

    if found_dylibs != expected_dylibs:
        raise ValueError(f'dylib mismatch: got {found_dylibs}, expected {expected_dylibs}')
    if not has_chained or not found_uuid or not cs_loc:
        raise ValueError('missing required LC_UUID / LC_DYLD_CHAINED_FIXUPS / LC_CODE_SIGNATURE')

    cs_off, cs_size = cs_loc
    cs = data[cs_off:cs_off + cs_size]
    smagic, slen, scnt = struct.unpack_from('>III', cs, 0)
    if smagic != CSMAGIC_EMBEDDED_SIGNATURE or slen > cs_size:
        raise ValueError('invalid SuperBlob')
    slots = {}
    for i in range(scnt):
        btype, boff = struct.unpack_from('>II', cs, 12 + i * 8)
        _, blen = struct.unpack_from('>II', cs, boff)
        slots[btype] = cs[boff:boff + blen]

    cd = slots[CSSLOT_CODEDIRECTORY]
    cd_magic, cd_len, cd_ver, cd_flags, hash_off, ident_off, n_spec, n_code, code_limit = (
        struct.unpack_from('>9I', cd, 0)
    )
    hash_size, hash_type, _, page_shift = struct.unpack_from('>4B', cd, 36)
    assert (cd_magic, cd_ver, hash_size, hash_type, page_shift) == (CSMAGIC_CODEDIRECTORY, 0x20400, 32, 2, 12)
    assert code_limit == cs_off

    for s in range(1, n_spec + 1):
        got = cd[hash_off - s * 32:hash_off - (s - 1) * 32]
        exp = hashlib.sha256(slots[s]).digest() if s in slots else (b'\x00' * 32)
        if got != exp:
            raise ValueError(f'special slot -{s} SHA-256 mismatch')

    page_size = 1 << page_shift
    for idx in range(n_code):
        start = idx * page_size
        end = min(start + page_size, code_limit)
        got = cd[hash_off + idx * 32:hash_off + (idx + 1) * 32]
        exp = hashlib.sha256(data[start:end]).digest()
        if got != exp:
            raise ValueError(f'code page {idx} SHA-256 mismatch')

    return {
        'size_bytes': len(data),
        'sha256': hashlib.sha256(data).hexdigest(),
        'uuid': found_uuid,
        'build_version': found_build,
        'dylibs': found_dylibs,
        'code_pages_verified': n_code,
        'special_slots_verified': sorted(s for s in slots if s != CSSLOT_CODEDIRECTORY),
        'cdhash20': hashlib.sha256(cd).digest()[:20].hex(),
    }


def verify_imports(nm_tool: str, exe_path: Path) -> list[str]:
    proc = subprocess.run([nm_tool, '-u', str(exe_path)], check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    imports = sorted({line.strip().split()[-1] for line in proc.stdout.splitlines() if line.strip()})
    allowed = set()
    for spec in TBD_STUBS.values():
        allowed.update(spec['symbols'])
    unexpected = sorted(set(imports) - allowed)
    if unexpected:
        raise ValueError(f'unexpected dynamic imports in {exe_path.name}: {unexpected}')
    return imports


def run_host_tests(out_dir: Path) -> dict:
    test_src = SCRIPT_DIR / 'Test/diag-core-test.c'
    results = {}
    for cc in ('gcc', 'clang'):
        exe = shutil.which(cc)
        if not exe:
            continue
        bin_path = out_dir / f'diag_core_test_{cc}'
        subprocess.run(
            [exe, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wconversion', '-pedantic',
             '-fsanitize=address,undefined', str(test_src), '-o', str(bin_path)],
            check=True,
        )
        subprocess.run([str(bin_path)], check=True)
        results[cc] = 'PASS'
    return results


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output-dir', type=Path, default=DEFAULT_OUT,
                        help=f'output directory outside git repo (default: {DEFAULT_OUT})')
    parser.add_argument('--clang', type=Path, default=DEFAULT_CLANG)
    parser.add_argument('--lld', default=shutil.which('ld64.lld') or 'ld64.lld')
    parser.add_argument('--nm', default=shutil.which('llvm-nm') or 'llvm-nm')
    parser.add_argument('--force', action='store_true')
    args = parser.parse_args()

    out_dir = args.output_dir.resolve()
    if SCRIPT_DIR in out_dir.parents or out_dir == SCRIPT_DIR:
        sys.exit('ERROR: --output-dir must be outside the UniXNU-cpday11 source repository')
    if out_dir.exists() and args.force:
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    tbd_dir = out_dir / 'tbd'
    tbd_dir.mkdir(exist_ok=True)

    tbd_paths = []
    for filename, spec in TBD_STUBS.items():
        p = tbd_dir / filename
        write_tbd_v4(p, spec['install_name'], spec['symbols'])
        tbd_paths.append(p)

    src = SCRIPT_DIR / 'cpday11-ctl.c'
    obj = out_dir / 'cpday11-ctl.o'
    unsigned_exe = out_dir / 'cpday11-ctl.unsigned'
    signed_exe = out_dir / 'cpday11-ctl'

    subprocess.run([
        str(args.clang),
        '-target', 'arm64-apple-ios17.7',
        '-std=c11',
        '-nostdlibinc',
        '-O2',
        '-fPIE',
        '-Wall', '-Wextra', '-Werror', '-Wconversion',
        '-c', str(src),
        '-o', str(obj),
    ], check=True)

    subprocess.run([
        str(args.lld),
        '-arch', 'arm64',
        '-platform_version', 'ios', '17.7', '17.7',
        '-execute',
        '-pie',
        '-fixup_chains',
        '-dead_strip',
        str(obj),
        *[str(p) for p in tbd_paths],
        '-o', str(unsigned_exe),
    ], check=True)

    ent_blobs = build_entitlements_blobs(ENTITLEMENTS_KEYS)
    signed_bytes, cdhash20 = sign_macho_adhoc(unsigned_exe.read_bytes(), CLI_IDENTIFIER, ent_blobs)
    signed_exe.write_bytes(signed_bytes)
    signed_exe.chmod(0o755)

    expected_dylibs = [spec['install_name'] for spec in TBD_STUBS.values()]
    report = verify_signed_exe(signed_bytes, expected_dylibs)
    assert report['cdhash20'] == cdhash20
    report['imports_verified'] = verify_imports(args.nm, signed_exe)
    report['import_count'] = len(report['imports_verified'])
    report['host_tests'] = run_host_tests(out_dir)
    report['hardware_tested'] = False

    (out_dir / 'trust.json').write_text(json.dumps({
        'identifier': CLI_IDENTIFIER,
        'binary': str(signed_exe),
        'cdhash20': cdhash20,
        'sha256': report['sha256'],
    }, indent=2) + '\n')
    (out_dir / 'manifest.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
