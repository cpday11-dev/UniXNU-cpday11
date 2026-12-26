#!/usr/bin/env python3
"""Rootless Linux builder for Coolpad CPDAY11's 21H461 IconServices CPU shim.

Builds Cpday11IconCpu.dylib (arm64-apple-ios17.7) purely on Linux using clang +
ld64.lld + generated TBD v4 stubs, applies a spec-compliant ad-hoc SHA-256
LC_CODE_SIGNATURE, optionally clones/patches 21H461 iconservicesagent with an
LC_LOAD_DYLIB dependency (preserving its original entitlements XML/DER), and
verifies Mach-O headers, load commands, symbol bindings, and code-directory
page hashes.

All build outputs are written strictly under --output-dir (default:
/home/mahoshojohcg/cpday11/unixnu/work/icon-cpu); zero binaries are written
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
DEFAULT_OUT = UNIXNU_ROOT / 'work/icon-cpu'
DEFAULT_CLANG = UNIXNU_ROOT / 'toolchain/llvm/bin/clang'
DEFAULT_AGENT_DMG = UNIXNU_ROOT / 'ipsw_cache/ipsw/21H461/044-76040-038.dmg'
DEFAULT_TRUSTCACHE = UNIXNU_ROOT / 'ipsw_cache/ipsw/21H461/trustcache.bundle'
TRUST_APPEND_SCRIPT = UNIXNU_ROOT / 'UniXNU/scripts/trust-append-module.py'

INSTALL_NAME = '/System/Library/CoreServices/Cpday11IconCpu.dylib'
DYLIB_IDENTIFIER = 'org.cpday11.Cpday11IconCpu'

# Exact allowed dynamic imports of Cpday11IconCpu.dylib (zero stray host symbols).
TBD_STUBS = {
    'libSystem.B.tbd': {
        'install_name': '/usr/lib/libSystem.B.dylib',
        'symbols': [
            '___stack_chk_fail',
            '___stack_chk_guard',
            '__dyld_get_image_header',
            '__dyld_get_image_name',
            '__dyld_get_image_vmaddr_slide',
            '__dyld_image_count',
            '_close',
            '_dlopen',
            '_getenv',
            '_getprogname',
            '_memcmp',
            '_open',
            '_strcmp',
            '_strlen',
            '_write',
        ],
    },
    'libobjc.A.tbd': {
        'install_name': '/usr/lib/libobjc.A.dylib',
        'symbols': [
            '_class_getInstanceMethod',
            '_class_getSuperclass',
            '_method_getImplementation',
            '_method_getNumberOfArguments',
            '_method_getTypeEncoding',
            '_method_setImplementation',
            '_objc_getClass',
            '_object_getClass',
            '_sel_registerName',
        ],
    },
    'CoreFoundation.tbd': {
        'install_name': '/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation',
        'symbols': [
            '_CFGetTypeID',
        ],
    },
    'CoreGraphics.tbd': {
        'install_name': '/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics',
        'symbols': [
            '_CGBitmapContextCreate',
            '_CGBitmapContextCreateImage',
            '_CGColorCreate',
            '_CGColorGetTypeID',
            '_CGColorRelease',
            '_CGColorSpaceCreateWithName',
            '_CGColorSpaceGetModel',
            '_CGColorSpaceRelease',
            '_CGColorSpaceRetain',
            '_CGContextClearRect',
            '_CGContextClipToMask',
            '_CGContextDrawImage',
            '_CGContextFillRect',
            '_CGContextRelease',
            '_CGContextRestoreGState',
            '_CGContextSaveGState',
            '_CGContextSetBlendMode',
            '_CGContextSetFillColorWithColor',
            '_CGContextSetInterpolationQuality',
            '_CGImageGetColorSpace',
            '_CGImageGetHeight',
            '_CGImageGetWidth',
            '_kCGColorSpaceSRGB',
        ],
    },
}

MH_MAGIC_64 = 0xfeedfacf
CPU_TYPE_ARM64 = 0x0100000c
MH_EXECUTE = 2
MH_DYLIB = 6

LC_SEGMENT_64 = 0x19
LC_SYMTAB = 0x02
LC_DYSYMTAB = 0x0b
LC_LOAD_DYLIB = 0x0c
LC_ID_DYLIB = 0x0d
LC_UUID = 0x1b
LC_CODE_SIGNATURE = 0x1d
LC_BUILD_VERSION = 0x32
LC_DYLD_EXPORTS_TRIE = 0x80000033
LC_DYLD_CHAINED_FIXUPS = 0x80000034

CSMAGIC_EMBEDDED_SIGNATURE = 0xfade0cc0
CSMAGIC_CODEDIRECTORY = 0xfade0c02
CSMAGIC_EMBEDDED_ENTITLEMENTS = 0xfade7171
CSMAGIC_EMBEDDED_DER_ENTITLEMENTS = 0xfade7172
CSMAGIC_REQUIREMENTS = 0xfade0c01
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


def parse_macho(data: bytes) -> dict:
    if len(data) < 32:
        raise ValueError('Mach-O too short')
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved = (
        struct.unpack_from('<8I', data, 0)
    )
    if (magic, cputype, cpusubtype) != (MH_MAGIC_64, CPU_TYPE_ARM64, 0):
        raise ValueError(f'expected plain arm64 Mach-O, got {(hex(magic), hex(cputype), hex(cpusubtype))}')
    if 32 + sizeofcmds > len(data):
        raise ValueError('truncated load commands')
    cmds = []
    segments = {}
    first_sect_off = len(data)
    at = 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from('<II', data, at)
        if cmdsize < 8 or at + cmdsize > 32 + sizeofcmds:
            raise ValueError('invalid load command size')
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
        'filetype': filetype,
        'ncmds': ncmds,
        'sizeofcmds': sizeofcmds,
        'flags': flags,
        'cmds': cmds,
        'segments': segments,
        'first_sect_off': first_sect_off,
    }


def extract_entitlements_blobs(data: bytes) -> dict[int, bytes]:
    """Extract raw CSSLOT_ENTITLEMENTS (5) and CSSLOT_DER_ENTITLEMENTS (7) blobs."""
    info = parse_macho(data)
    cs_cmd = [c for c in info['cmds'] if c[0] == LC_CODE_SIGNATURE]
    if not cs_cmd:
        return {}
    _, at, _ = cs_cmd[0]
    dataoff, datasize = struct.unpack_from('<II', data, at + 8)
    cs = data[dataoff:dataoff + datasize]
    smagic, slen, scnt = struct.unpack_from('>III', cs, 0)
    if smagic != CSMAGIC_EMBEDDED_SIGNATURE or slen > len(cs):
        raise ValueError('invalid SuperBlob in source Mach-O')
    out = {}
    for i in range(scnt):
        btype, boff = struct.unpack_from('>II', cs, 12 + i * 8)
        bmagic, blen = struct.unpack_from('>II', cs, boff)
        if btype in (CSSLOT_ENTITLEMENTS, CSSLOT_DER_ENTITLEMENTS):
            if btype == CSSLOT_ENTITLEMENTS and bmagic != CSMAGIC_EMBEDDED_ENTITLEMENTS:
                raise ValueError('unexpected entitlements blob magic')
            if btype == CSSLOT_DER_ENTITLEMENTS and bmagic != CSMAGIC_EMBEDDED_DER_ENTITLEMENTS:
                raise ValueError('unexpected DER entitlements blob magic')
            out[btype] = cs[boff:boff + blen]
    return out


def build_adhoc_superblob(code_bytes: bytes, identifier: str,
                          exec_seg_base: int, exec_seg_limit: int,
                          exec_seg_flags: int,
                          extra_blobs: dict[int, bytes] | None = None) -> tuple[bytes, str]:
    """Construct a spec-compliant SHA-256 ad-hoc CS SuperBlob and return (blob, cdhash20_hex)."""
    page_shift = 12
    page_size = 1 << page_shift
    code_limit = len(code_bytes)
    n_code_slots = (code_limit + page_size - 1) // page_size

    blobs: dict[int, bytes] = {}
    # Empty internal requirements blob (standard for ad-hoc signed binaries).
    blobs[CSSLOT_REQUIREMENTS] = struct.pack('>III', CSMAGIC_REQUIREMENTS, 12, 0)
    if extra_blobs:
        for slot, raw in extra_blobs.items():
            blobs[slot] = raw

    max_special = max(blobs.keys()) if blobs else 0
    ident_bytes = identifier.encode('utf-8') + b'\x00'

    # CodeDirectory v0x20400 header size is 88 bytes (version through execSegFlags).
    cd_header_size = 88
    ident_off = cd_header_size
    special_hashes_off = ident_off + len(ident_bytes)
    hash_off = special_hashes_off + max_special * 32
    cd_length = hash_off + n_code_slots * 32

    special_hashes = bytearray()
    for slot in range(max_special, 0, -1):
        if slot in blobs:
            special_hashes += hashlib.sha256(blobs[slot]).digest()
        else:
            special_hashes += b'\x00' * 32

    code_hashes = bytearray()
    for idx in range(n_code_slots):
        start = idx * page_size
        end = min(start + page_size, code_limit)
        code_hashes += hashlib.sha256(code_bytes[start:end]).digest()

    # Exact CS_CodeDirectory v0x20400 binary layout (Apple cs_blobs.h):
    #  0: u32 magic           4: u32 length         8: u32 version
    # 12: u32 flags          16: u32 hashOffset    20: u32 identOffset
    # 24: u32 nSpecialSlots  28: u32 nCodeSlots    32: u32 codeLimit
    # 36: u8  hashSize       37: u8  hashType      38: u8  platform
    # 39: u8  pageSize       40: u32 spare2        44: u32 scatterOffset
    # 48: u32 teamOffset     52: u32 spare3        56: u64 codeLimit64
    # 64: u64 execSegBase    72: u64 execSegLimit  80: u64 execSegFlags
    # Total = 88 bytes.
    cd_header = struct.pack(
        '>IIIIIIIIIBBBBIIIIQQQQ',
        CSMAGIC_CODEDIRECTORY,
        cd_length,
        0x20400,
        CS_ADHOC,
        hash_off,
        ident_off,
        max_special,
        n_code_slots,
        code_limit,
        32,
        2,
        0,
        page_shift,
        0,
        0,
        0,
        0,
        0,
        exec_seg_base,
        exec_seg_limit,
        exec_seg_flags,
    )
    assert len(cd_header) == cd_header_size
    cd_blob = cd_header + ident_bytes + bytes(special_hashes) + bytes(code_hashes)
    assert len(cd_blob) == cd_length
    cdhash20 = hashlib.sha256(cd_blob).digest()[:20].hex()

    ordered_slots = [(CSSLOT_CODEDIRECTORY, cd_blob)]
    for slot in sorted(blobs.keys()):
        ordered_slots.append((slot, blobs[slot]))

    super_hdr_size = 12 + 8 * len(ordered_slots)
    cur_off = super_hdr_size
    index = bytearray()
    body = bytearray()
    for slot, raw in ordered_slots:
        index += struct.pack('>II', slot, cur_off)
        body += raw
        cur_off += len(raw)

    superblob = struct.pack('>III', CSMAGIC_EMBEDDED_SIGNATURE, cur_off, len(ordered_slots)) + bytes(index) + bytes(body)
    return superblob, cdhash20


def sign_macho_adhoc(data: bytes, identifier: str,
                     extra_blobs: dict[int, bytes] | None = None) -> tuple[bytes, str]:
    """Attach or replace LC_CODE_SIGNATURE on a 64-bit arm64 Mach-O."""
    info = parse_macho(data)
    text_seg = info['segments']['__TEXT']
    linkedit = info['segments']['__LINKEDIT']
    exec_flags = CS_EXECSEG_MAIN_BINARY if info['filetype'] == MH_EXECUTE else 0

    existing_cs = [c for c in info['cmds'] if c[0] == LC_CODE_SIGNATURE]
    buf = bytearray(data)
    if existing_cs:
        _, cs_lc_off, _ = existing_cs[0]
        old_off, old_sz = struct.unpack_from('<II', buf, cs_lc_off + 8)
        if old_off + old_sz != len(buf):
            # Truncate only if LC_CODE_SIGNATURE is at file tail (standard Mach-O layout).
            if old_off < linkedit['fileoff'] or old_off > len(buf):
                raise ValueError('existing LC_CODE_SIGNATURE is not at __LINKEDIT tail')
        code_end = align_up(old_off, 16)
        buf = buf[:old_off]
        if len(buf) < code_end:
            buf += b'\x00' * (code_end - len(buf))
    else:
        # Append a new 16-byte LC_CODE_SIGNATURE command into header padding.
        new_lc_off = 32 + info['sizeofcmds']
        if new_lc_off + 16 > info['first_sect_off']:
            raise ValueError('no spare Mach-O header space for LC_CODE_SIGNATURE')
        cs_lc_off = new_lc_off
        struct.pack_into('<II', buf, 16, info['ncmds'] + 1, info['sizeofcmds'] + 16)
        code_end = align_up(len(buf), 16)
        if len(buf) < code_end:
            buf += b'\x00' * (code_end - len(buf))

    # First pass: compute exact signature size, patch Mach-O headers (LC_CODE_SIGNATURE + __LINKEDIT),
    # then compute final page hashes over the finalized Mach-O bytes before code_end!
    dummy_sig, _ = build_adhoc_superblob(
        bytes(buf), identifier, text_seg['fileoff'], text_seg['filesize'], exec_flags, extra_blobs
    )
    sig_size = align_up(len(dummy_sig), 16)
    new_file_len = code_end + sig_size
    new_le_filesize = new_file_len - linkedit['fileoff']
    new_le_vmsize = align_up(new_le_filesize, 0x4000)

    # Patch LC_CODE_SIGNATURE and __LINKEDIT before hashing page 0!
    struct.pack_into('<IIII', buf, cs_lc_off, LC_CODE_SIGNATURE, 16, code_end, sig_size)
    le_off = linkedit['lc_off']
    struct.pack_into('<Q', buf, le_off + 32, new_le_vmsize)
    struct.pack_into('<Q', buf, le_off + 48, new_le_filesize)

    final_sig, cdhash20 = build_adhoc_superblob(
        bytes(buf), identifier, text_seg['fileoff'], text_seg['filesize'], exec_flags, extra_blobs
    )
    assert len(final_sig) <= sig_size
    signed = bytes(buf) + final_sig + b'\x00' * (sig_size - len(final_sig))
    assert len(signed) == new_file_len
    return signed, cdhash20


def verify_signed_macho(data: bytes, expected_filetype: int,
                        expected_dylibs: list[str] | None = None,
                        expected_id_dylib: str | None = None) -> dict:
    """Strictly verify Mach-O headers, load commands, and every SHA-256 CS slot."""
    info = parse_macho(data)
    if info['filetype'] != expected_filetype:
        raise ValueError(f'unexpected filetype {info["filetype"]}, want {expected_filetype}')

    found_uuid = None
    found_id_dylib = None
    found_dylibs = []
    found_build = None
    cs_loc = None
    has_chained = False

    for cmd, at, cmdsize in info['cmds']:
        if cmd == LC_UUID:
            found_uuid = data[at + 8:at + 24].hex()
        elif cmd == LC_ID_DYLIB:
            name_off = struct.unpack_from('<I', data, at + 8)[0]
            found_id_dylib = data[at + name_off:at + cmdsize].split(b'\0', 1)[0].decode('utf-8')
        elif cmd == LC_LOAD_DYLIB:
            name_off = struct.unpack_from('<I', data, at + 8)[0]
            found_dylibs.append(data[at + name_off:at + cmdsize].split(b'\0', 1)[0].decode('utf-8'))
        elif cmd == LC_BUILD_VERSION:
            platform, minos, sdk = struct.unpack_from('<III', data, at + 8)
            found_build = (platform, minos, sdk)
        elif cmd == LC_CODE_SIGNATURE:
            cs_loc = struct.unpack_from('<II', data, at + 8)
        elif cmd == LC_DYLD_CHAINED_FIXUPS:
            has_chained = True

    if not found_uuid:
        raise ValueError('missing LC_UUID')
    if not found_build or found_build[0] != 2:
        raise ValueError(f'expected iOS LC_BUILD_VERSION (platform=2), got {found_build}')
    if expected_id_dylib and found_id_dylib != expected_id_dylib:
        raise ValueError(f'unexpected LC_ID_DYLIB {found_id_dylib!r}')
    if expected_dylibs is not None and sorted(found_dylibs) != sorted(expected_dylibs):
        raise ValueError(f'LC_LOAD_DYLIB mismatch: got {found_dylibs}, want {expected_dylibs}')
    if not cs_loc:
        raise ValueError('missing LC_CODE_SIGNATURE')

    cs_off, cs_sz = cs_loc
    if cs_off + cs_sz != len(data):
        raise ValueError('LC_CODE_SIGNATURE does not terminate Mach-O cleanly')
    cs = data[cs_off:cs_off + cs_sz]
    smagic, slen, scnt = struct.unpack_from('>III', cs, 0)
    if smagic != CSMAGIC_EMBEDDED_SIGNATURE or slen > cs_sz:
        raise ValueError('corrupt SuperBlob')

    slot_map = {}
    for i in range(scnt):
        btype, boff = struct.unpack_from('>II', cs, 12 + i * 8)
        _, blen = struct.unpack_from('>II', cs, boff)
        slot_map[btype] = cs[boff:boff + blen]
    if CSSLOT_CODEDIRECTORY not in slot_map:
        raise ValueError('missing CodeDirectory blob')

    cd = slot_map[CSSLOT_CODEDIRECTORY]
    (magic, length, version, flags, hash_off, ident_off, n_special, n_code,
     code_limit, hash_sz, hash_type, _plat, page_shift) = struct.unpack_from('>IIIIIIIIIBBBB', cd, 0)
    if (magic, version, hash_sz, hash_type, page_shift) != (CSMAGIC_CODEDIRECTORY, 0x20400, 32, 2, 12):
        raise ValueError('unexpected CodeDirectory parameters')
    if code_limit != cs_off:
        raise ValueError(f'codeLimit 0x{code_limit:x} != cs_off 0x{cs_off:x}')

    # Verify every special slot hash and every 4 KiB code page hash.
    for slot in range(1, n_special + 1):
        entry = cd[hash_off - slot * 32:hash_off - (slot - 1) * 32]
        expected = hashlib.sha256(slot_map[slot]).digest() if slot in slot_map else b'\x00' * 32
        if entry != expected:
            raise ValueError(f'special slot -{slot} SHA-256 mismatch')
    page_size = 1 << page_shift
    for idx in range(n_code):
        start = idx * page_size
        end = min(start + page_size, code_limit)
        got = cd[hash_off + idx * 32:hash_off + (idx + 1) * 32]
        if got != hashlib.sha256(data[start:end]).digest():
            raise ValueError(f'code page {idx} SHA-256 mismatch')

    ident = cd[ident_off:cd.index(b'\0', ident_off)].decode('utf-8')
    cdhash20 = hashlib.sha256(cd).digest()[:20].hex()
    return {
        'size': len(data),
        'sha256': hashlib.sha256(data).hexdigest(),
        'uuid': found_uuid,
        'id_dylib': found_id_dylib,
        'load_dylibs': found_dylibs,
        'build_version': {
            'platform': found_build[0],
            'minos': f'{(found_build[1] >> 16) & 0xff}.{(found_build[1] >> 8) & 0xff}',
        },
        'chained_fixups': has_chained,
        'cs_identifier': ident,
        'cs_flags': f'0x{flags:x}',
        'cs_code_pages_verified': n_code,
        'cs_special_slots_verified': n_special,
        'entitlements_preserved': CSSLOT_ENTITLEMENTS in slot_map,
        'cdhash20': cdhash20,
    }


def inject_load_dylib(macho: bytes, dylib_path: str) -> bytes:
    """Append one LC_LOAD_DYLIB into spare Mach-O header padding without moving sections."""
    info = parse_macho(macho)
    path_bytes = dylib_path.encode('utf-8') + b'\x00'
    cmdsize = align_up(24 + len(path_bytes), 8)
    new_lc_off = 32 + info['sizeofcmds']
    if new_lc_off + cmdsize > info['first_sect_off']:
        raise ValueError(
            f'insufficient header padding: need {new_lc_off + cmdsize}, first section at {info["first_sect_off"]}'
        )
    lc = struct.pack('<IIIIII', LC_LOAD_DYLIB, cmdsize, 24, 2, 0x10000, 0x10000)
    lc += path_bytes + b'\x00' * (cmdsize - 24 - len(path_bytes))
    assert len(lc) == cmdsize

    buf = bytearray(macho)
    buf[new_lc_off:new_lc_off + cmdsize] = lc
    struct.pack_into('<II', buf, 16, info['ncmds'] + 1, info['sizeofcmds'] + cmdsize)
    return bytes(buf)


def verify_dylib_imports(nm_tool: str, dylib_path: Path) -> list[str]:
    proc = subprocess.run([nm_tool, '-u', str(dylib_path)], check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    imports = sorted({line.strip().split()[-1] for line in proc.stdout.splitlines() if line.strip()})
    allowed = set()
    for spec in TBD_STUBS.values():
        allowed.update(spec['symbols'])
    unexpected = sorted(set(imports) - allowed)
    if unexpected:
        raise ValueError(f'unexpected dynamic imports in {dylib_path.name}: {unexpected}')
    return imports


def run_host_unit_tests(out_dir: Path, source: Path) -> dict:
    """Compile and run placement-math unit tests on host under ASan+UBSan."""
    harness = out_dir / 'test_placement.c'
    harness.write_text(
        '#define CPDAY11_ICON_HOST_TEST 1\n'
        f'#include "{source}"\n'
        '#include <assert.h>\n'
        '#include <math.h>\n'
        'int main(void) {\n'
        '    CpRect out = {0};\n'
        '    assert(cpday11_graphic_variant_calc_placement(60, 60, 40, 40, (CpRect){{5.0, 5.0}, {20.0, 20.0}}, 2.0, 2.0, &out) == 0);\n'
        '    assert(fabs(out.origin.x - 10.0) < 1e-9 && fabs(out.origin.y - 10.0) < 1e-9);\n'
        '    assert(fabs(out.size.width - 40.0) < 1e-9 && fabs(out.size.height - 40.0) < 1e-9);\n'
        '    assert(cpday11_graphic_variant_calc_placement(87, 87, 50, 44, (CpRect){{6.0, 7.0}, {25.0, 22.0}}, 2.0, 3.0, &out) == 0);\n'
        '    assert(fabs(out.origin.x - 18.0) < 1e-9 && fabs(out.origin.y - 21.0) < 1e-9);\n'
        '    assert(fabs(out.size.width - 75.0) < 1e-9 && fabs(out.size.height - 66.0) < 1e-9);\n'
        '    assert(cpday11_graphic_variant_calc_placement(0, 60, 40, 40, (CpRect){{0, 0}, {1, 1}}, 2.0, 2.0, &out) != 0);\n'
        '    assert(cpday11_graphic_variant_calc_placement(4097, 60, 40, 40, (CpRect){{0, 0}, {1, 1}}, 2.0, 2.0, &out) != 0);\n'
        '    assert(cpday11_graphic_variant_calc_placement(60, 60, 40, 40, (CpRect){{NAN, 0}, {1, 1}}, 2.0, 2.0, &out) != 0);\n'
        '    assert(cpday11_graphic_variant_calc_placement(60, 60, 40, 40, (CpRect){{0, 0}, {-1, 1}}, 2.0, 2.0, &out) != 0);\n'
        '    assert(cpday11_graphic_variant_calc_placement(60, 60, 40, 40, (CpRect){{0, 0}, {1, 1}}, 0.0, 2.0, &out) != 0);\n'
        '    assert(cpday11_graphic_variant_calc_placement(60, 60, 40, 40, (CpRect){{0, 0}, {1, 1}}, 2.0, 65.0, &out) != 0);\n'
        '    return 0;\n'
        '}\n'
    )
    results = {}
    for cc in ('clang', 'gcc'):
        exe = shutil.which(cc)
        if not exe:
            continue
        bin_path = out_dir / f'test_placement_{cc}'
        subprocess.run(
            [exe, '-std=c99', '-O2', '-Wall', '-Wextra', '-Werror',
             '-fsanitize=address,undefined', str(harness), '-lm', '-o', str(bin_path)],
            check=True,
        )
        subprocess.run([str(bin_path)], check=True)
        results[cc] = 'PASS'
    return results


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output-dir', type=Path, default=DEFAULT_OUT,
                        help=f'output directory (default: {DEFAULT_OUT})')
    parser.add_argument('--clang', type=Path, default=DEFAULT_CLANG,
                        help=f'clang executable (default: {DEFAULT_CLANG})')
    parser.add_argument('--lld', default=shutil.which('ld64.lld') or 'ld64.lld',
                        help='ld64.lld executable')
    parser.add_argument('--nm', default=shutil.which('llvm-nm') or 'llvm-nm',
                        help='llvm-nm executable')
    parser.add_argument('--clone-agent', type=Path,
                        help='optional 21H461 iconservicesagent binary or APFS DMG to clone with LC_LOAD_DYLIB')
    parser.add_argument('--append-trustcache', type=Path,
                        help='optional 21H461 trustcache.bundle to copy and append CDHashes to')
    args = parser.parse_args()

    out_dir = args.output_dir.resolve()
    if SCRIPT_DIR in out_dir.parents or out_dir == SCRIPT_DIR:
        sys.exit('ERROR: --output-dir must be outside the UniXNU-cpday11 source repository')
    out_dir.mkdir(parents=True, exist_ok=True)
    tbd_dir = out_dir / 'tbd'
    tbd_dir.mkdir(parents=True, exist_ok=True)

    source = SCRIPT_DIR / 'Cpday11IconCpu.c'
    tbd_paths = []
    for filename, spec in TBD_STUBS.items():
        p = tbd_dir / filename
        write_tbd_v4(p, spec['install_name'], spec['symbols'])
        tbd_paths.append(p)

    obj_path = out_dir / 'Cpday11IconCpu.o'
    unsigned_dylib = out_dir / 'Cpday11IconCpu.unsigned.dylib'
    signed_dylib = out_dir / 'Cpday11IconCpu.dylib'

    compile_cmd = [
        str(args.clang),
        '-target', 'arm64-apple-ios17.7',
        '-std=c99',
        '-nostdlibinc',
        '-O2',
        '-fPIC',
        '-fvisibility=hidden',
        '-Wall', '-Wextra', '-Werror',
        '-c', str(source),
        '-o', str(obj_path),
    ]
    subprocess.run(compile_cmd, check=True)

    link_cmd = [
        str(args.lld),
        '-arch', 'arm64',
        '-platform_version', 'ios', '17.7', '17.7',
        '-dylib',
        '-install_name', INSTALL_NAME,
        '-compatibility_version', '1.0',
        '-current_version', '1.0',
        '-fixup_chains',
        '-dead_strip',
        str(obj_path),
        *[str(p) for p in tbd_paths],
        '-o', str(unsigned_dylib),
    ]
    subprocess.run(link_cmd, check=True)

    signed_bytes, dylib_cdhash = sign_macho_adhoc(unsigned_dylib.read_bytes(), DYLIB_IDENTIFIER)
    signed_dylib.write_bytes(signed_bytes)
    signed_dylib.chmod(0o755)

    expected_dylibs = [spec['install_name'] for spec in TBD_STUBS.values()]
    dylib_report = verify_signed_macho(
        signed_bytes,
        expected_filetype=MH_DYLIB,
        expected_dylibs=expected_dylibs,
        expected_id_dylib=INSTALL_NAME,
    )
    dylib_report['imports_verified'] = verify_dylib_imports(args.nm, signed_dylib)
    assert dylib_report['cdhash20'] == dylib_cdhash

    host_tests = run_host_unit_tests(out_dir, source)

    agent_report = None
    cdhashes = [dylib_cdhash]
    if args.clone_agent:
        agent_src = args.clone_agent.resolve()
        if agent_src.suffix == '.dmg':
            ext_dir = out_dir / 'extracted'
            ext_dir.mkdir(exist_ok=True)
            subprocess.run(
                ['7z', 'e', '-y', f'-o{ext_dir}', str(agent_src),
                 'System/Library/CoreServices/iconservicesagent'],
                check=True, stdout=subprocess.DEVNULL,
            )
            agent_raw = (ext_dir / 'iconservicesagent').read_bytes()
        else:
            agent_raw = agent_src.read_bytes()

        ent_blobs = extract_entitlements_blobs(agent_raw)
        if CSSLOT_ENTITLEMENTS not in ent_blobs:
            raise ValueError('source iconservicesagent missing entitlements blob')
        patched_agent = inject_load_dylib(agent_raw, INSTALL_NAME)
        signed_agent, agent_cdhash = sign_macho_adhoc(
            patched_agent, 'com.apple.iconservicesagent', extra_blobs=ent_blobs
        )
        agent_out = out_dir / 'iconservicesagent'
        agent_out.write_bytes(signed_agent)
        agent_out.chmod(0o755)
        agent_report = verify_signed_macho(signed_agent, expected_filetype=MH_EXECUTE)
        if INSTALL_NAME not in agent_report['load_dylibs']:
            raise ValueError('cloned iconservicesagent missing injected LC_LOAD_DYLIB')
        assert agent_report['cdhash20'] == agent_cdhash
        cdhashes.append(agent_cdhash)

    trust_report = None
    if args.append_trustcache and TRUST_APPEND_SCRIPT.is_file():
        tc_out = out_dir / 'trustcache.icon-cpu.bundle'
        subprocess.run(
            [sys.executable, str(TRUST_APPEND_SCRIPT),
             str(args.append_trustcache.resolve()), str(tc_out), *cdhashes],
            check=True,
        )
        trust_report = {
            'path': str(tc_out),
            'sha256': hashlib.sha256(tc_out.read_bytes()).hexdigest(),
            'cdhashes_appended': cdhashes,
        }

    report = {
        'source': str(source),
        'source_sha256': hashlib.sha256(source.read_bytes()).hexdigest(),
        'output_dir': str(out_dir),
        'dylib_path': str(signed_dylib),
        'dylib': dylib_report,
        'cloned_agent': agent_report,
        'trustcache': trust_report,
        'host_tests': host_tests,
        'hardware_tested': False,
    }
    (out_dir / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
