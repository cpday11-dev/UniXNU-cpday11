#!/usr/bin/env python3
"""Pack & verify Coolpad CPDAY11 MT6631 (1d_1) CONNSYS firmware into an MTKFWPK1 bundle.

Produces a single self-verifying archive (`connsys-fw.bin`) consumed directly by
`drivers/NativeMtkConnsys/` (either from DT `/chosen/memory-map/ConnsysFw` or
extracted from FAT32 ESP `kernel.macho.gpuaddon` `NGPUADD2` into
`/private/var/ngpu/firmware/connsys/connsys-fw.bin`) with ZERO macOS/APFS tools.

Binary layout (little-endian, matching MtkConnsys.h):
  Header (24 B):
    magic[8]      = "MTKFWPK1"
    version       = 1 (u32)
    file_count    = N (u32, 1..64)
    total_size    = exact archive bytes (u32, <= 16 MiB)
    header_crc32  = IEEE 802.3 CRC-32 of header[0..19] + entry_table[N * 64 B]
  Entry table (N * 64 B):
    name[48]      = NUL-terminated ASCII basename (no '/', no '..')
    data_offset   = 4-byte aligned byte offset from start of archive (u32)
    data_size     = payload bytes (u32, 1..4 MiB)
    crc32         = IEEE 802.3 CRC-32 of payload (u32)
    reserved      = 0 (u32)
  Payloads:
    each file payload padded to 4 bytes with 0x00.
"""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys
import zlib

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[1]
UNIXNU_ROOT = REPO_ROOT.parent

DEFAULT_INPUT_DIR = UNIXNU_ROOT / 'work/stage9-assets/firmware/connsys'
DEFAULT_OUTPUT = UNIXNU_ROOT / 'work/stage9-assets/connsys-fw.bin'

MAGIC = b'MTKFWPK1'
VERSION = 1
MAX_FILES = 64
NAME_MAX = 48
MAX_FILE_BYTES = 4 * 1024 * 1024
MAX_TOTAL_BYTES = 16 * 1024 * 1024

# Verified MT6631 (1d_1) stock firmware SHA-256 pins (matching stage-runtime-assets.py).
CONNSYS_1D_PINS = {
    'WMT_SOC.cfg': ('1ac1fc887ed82ae1cfe03c2784ea8e28fb6131841e7858b955ce2a810bf084b5', 195),
    'BT_FW.cfg': ('67f409a3a45b53a434d333b671e02213df2ea8f3eebb9d7422bb784ffab0d220', 999),
    'soc2_2_ram_mcu_1d_1_hdr.bin': ('2af8b5972d629c68c390a9ddccd19679135a7fc6a9a4b101cd5c86b94b67cce3', 198032),
    'soc2_2_ram_bt_1d_1_hdr.bin': ('e897a8b7a5c584f47f0a6da331fb3e112ca85739db36f03ad11c51c34b7482ea', 692004),
    'soc2_2_ram_wifi_1d_1_hdr.bin': ('db413319ba3a7526752f78ea2735bc3792607982b0971b4a7b6e742da3e12d38', 241680),
    'WIFI_RAM_CODE_soc2_2_1d_1.bin': ('5763f37062b3567a1d960371c5f28883b7596d36d74de0a3cc41443927523b8c', 713460),
}


def crc32_u32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def validate_name(name: str) -> bytes:
    raw = name.encode('ascii')
    if not raw or len(raw) >= NAME_MAX:
        raise ValueError(f'invalid filename length: {name!r}')
    if '/' in name or '\\' in name or '..' in name:
        raise ValueError(f'unsafe filename: {name!r}')
    if any(b < 0x21 or b > 0x7E for b in raw):
        raise ValueError(f'non-printable filename: {name!r}')
    return raw + b'\x00' * (NAME_MAX - len(raw))


def pack_bundle(files: list[tuple[str, bytes]]) -> bytes:
    if not files or len(files) > MAX_FILES:
        raise ValueError(f'file count must be 1..{MAX_FILES}, got {len(files)}')
    seen = set()
    table_end = 24 + len(files) * 64
    cursor = table_end
    table = bytearray()
    payload = bytearray()

    for name, data in files:
        if name in seen:
            raise ValueError(f'duplicate filename: {name}')
        seen.add(name)
        if not data or len(data) > MAX_FILE_BYTES:
            raise ValueError(f'{name}: bad size {len(data)}')
        name_field = validate_name(name)
        crc = crc32_u32(data)
        table += name_field + struct.pack('<IIII', cursor, len(data), crc, 0)
        payload += data
        pad = (-len(data)) & 3
        if pad:
            payload += b'\x00' * pad
        cursor += len(data) + pad

    total_size = 24 + len(table) + len(payload)
    if total_size > MAX_TOTAL_BYTES:
        raise ValueError(f'bundle exceeds {MAX_TOTAL_BYTES} bytes: {total_size}')

    hdr_prefix = MAGIC + struct.pack('<III', VERSION, len(files), total_size)
    hdr_crc = crc32_u32(hdr_prefix + bytes(table))
    return hdr_prefix + struct.pack('<I', hdr_crc) + bytes(table) + bytes(payload)


def verify_bundle(blob: bytes) -> list[dict]:
    if len(blob) < 24 or len(blob) > MAX_TOTAL_BYTES:
        raise ValueError(f'invalid bundle size: {len(blob)}')
    magic = blob[:8]
    version, file_count, total_size, hdr_crc = struct.unpack_from('<IIII', blob, 8)
    if magic != MAGIC or version != VERSION or not (1 <= file_count <= MAX_FILES) or total_size != len(blob):
        raise ValueError(f'invalid MTKFWPK1 header: magic={magic!r} ver={version} count={file_count} size={total_size}')
    table_end = 24 + file_count * 64
    if table_end > len(blob):
        raise ValueError('truncated entry table')
    actual_hdr_crc = crc32_u32(blob[:20] + blob[24:table_end])
    if actual_hdr_crc != hdr_crc:
        raise ValueError(f'header CRC-32 mismatch: 0x{actual_hdr_crc:08x} != 0x{hdr_crc:08x}')

    entries = []
    for i in range(file_count):
        off = 24 + i * 64
        name_raw = blob[off:off + NAME_MAX]
        nul = name_raw.find(b'\x00')
        if nul <= 0:
            raise ValueError(f'entry {i}: missing NUL-terminated name')
        name = name_raw[:nul].decode('ascii')
        validate_name(name)
        data_off, data_sz, crc, reserved = struct.unpack_from('<IIII', blob, off + NAME_MAX)
        if reserved != 0 or data_sz == 0 or data_sz > MAX_FILE_BYTES:
            raise ValueError(f'entry {name}: invalid metadata')
        if data_off < table_end or data_off + data_sz > len(blob):
            raise ValueError(f'entry {name}: out-of-bounds payload')
        chunk = blob[data_off:data_off + data_sz]
        actual_crc = crc32_u32(chunk)
        if actual_crc != crc:
            raise ValueError(f'entry {name}: CRC-32 mismatch 0x{actual_crc:08x} != 0x{crc:08x}')
        entries.append({
            'name': name,
            'offset': data_off,
            'size': data_sz,
            'crc32': f'0x{crc:08x}',
            'sha256': hashlib.sha256(chunk).hexdigest(),
        })
    return entries


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--input-dir', type=Path, default=DEFAULT_INPUT_DIR,
                        help='directory containing staged CONNSYS firmware (+ optional WIFI/BT_Addr)')
    parser.add_argument('--output', type=Path, default=DEFAULT_OUTPUT,
                        help='output MTKFWPK1 .bin path (must be outside UniXNU-cpday11 git repo)')
    parser.add_argument('--verify', type=Path,
                        help='verify an existing MTKFWPK1 bundle without writing')
    parser.add_argument('--skip-pins', action='store_true',
                        help='skip MT6631 (1d_1) stock SHA-256 pin verification (for synthetic tests)')
    args = parser.parse_args()

    if args.verify:
        blob = args.verify.resolve().read_bytes()
        entries = verify_bundle(blob)
        print(json.dumps({
            'verified': str(args.verify.resolve()),
            'total_size': len(blob),
            'sha256': hashlib.sha256(blob).hexdigest(),
            'file_count': len(entries),
            'entries': entries,
        }, indent=2))
        return

    out = args.output.resolve()
    if REPO_ROOT in out.parents or out == REPO_ROOT:
        sys.exit('ERROR: --output must be outside the UniXNU-cpday11 git repo (zero binaries in git)')

    in_dir = args.input_dir.resolve()
    if not in_dir.is_dir():
        sys.exit(f'ERROR: input directory not found: {in_dir}')

    files: list[tuple[str, bytes]] = []
    for p in sorted(in_dir.iterdir()):
        if not p.is_file() or p.name == 'connsys-fw.bin':
            continue
        raw = p.read_bytes()
        if not args.skip_pins and p.name in CONNSYS_1D_PINS:
            exp_sha, exp_sz = CONNSYS_1D_PINS[p.name]
            got_sha = hashlib.sha256(raw).hexdigest()
            if len(raw) != exp_sz or got_sha != exp_sha:
                sys.exit(f'ERROR: {p.name} pin mismatch ({len(raw)}B/{got_sha} != {exp_sz}B/{exp_sha})')
        files.append((p.name, raw))

    if not args.skip_pins:
        present = {n for n, _ in files}
        missing = sorted(set(CONNSYS_1D_PINS) - present)
        if missing:
            sys.exit(f'ERROR: missing required MT6631 1d_1 firmware files: {missing}')

    blob = pack_bundle(files)
    entries = verify_bundle(blob)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(blob)

    compressed_est = len(zlib.compress(blob, 9))
    print(json.dumps({
        'output': str(out),
        'total_size': len(blob),
        'zlib_compressed_size': compressed_est,
        'sha256': hashlib.sha256(blob).hexdigest(),
        'file_count': len(entries),
        'entries': entries,
    }, indent=2))


if __name__ == '__main__':
    main()
