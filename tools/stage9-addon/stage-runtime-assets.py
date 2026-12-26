#!/usr/bin/env python3
"""Stage 9 Runtime Assets & Trustcache Packager for Coolpad CPDAY11 (MT6789).

Pure-text reproducible packager (zero binaries stored in git). Outputs strictly
to --output-dir (default: /home/mahoshojohcg/cpday11/unixnu/work/stage9-assets):
  1. Extracts & SHA-256-verifies the 6 active MT6631 (1d_1) CONNSYS Wi-Fi/BT
     firmware files from local cpday11-connsys-fw.tar.xz into:
       <out>/firmware/connsys/   (staged on iPadOS Data at /private/var/unixnu/firmware/connsys/)
  2. Optionally extracts per-device factory WIFI & BT_Addr NVRAM blobs READ-ONLY
     from stock/nvdata.img via `debugfs -R` (never modifies stock/ or imgs/).
  3. Extracts verified 20-byte SHA-256 CDHashes from built Stage 9 Mach-O userspace
     binaries (Cpday11IconCpu.dylib, cloned iconservicesagent, and optional
     NativeMaliMetal.bundle executable / extra dylibs) and combines them into
     <out>/trustcache.stage9.bundle via UniXNU/scripts/trust-append-module.py.
  4. Optionally packs an NGPUADD2 zlib bundle (<out>/stage9-addon.ngpuadd2)
     matching UniXNU's zzy-native-gpu-addon-mount.patch / make-gpu-addon.py layout.
"""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tarfile
import zlib

SCRIPT_DIR = Path(__file__).resolve().parent
UNIXNU_ROOT = SCRIPT_DIR.parents[2]
WORKSPACE_ROOT = UNIXNU_ROOT.parent

DEFAULT_OUT = UNIXNU_ROOT / 'work/stage9-assets'
DEFAULT_CONNSYS_TAR = (
    WORKSPACE_ROOT / 'nura/pmaports/device/testing/device-coolpad-cpday11/cpday11-connsys-fw.tar.xz'
)
DEFAULT_BASE_TRUSTCACHE = UNIXNU_ROOT / 'ipsw_cache/ipsw/21H461/trustcache.bundle'
DEFAULT_ICON_CPU_DIR = UNIXNU_ROOT / 'work/icon-cpu'
TRUST_APPEND_SCRIPT = UNIXNU_ROOT / 'UniXNU/scripts/trust-append-module.py'

# Verified MT6631 (1d_1) stock firmware SHA-256 pins (from #215 stock vendor_a audit).
CONNSYS_1D_PINS = {
    'WMT_SOC.cfg': ('1ac1fc887ed82ae1cfe03c2784ea8e28fb6131841e7858b955ce2a810bf084b5', 195),
    'BT_FW.cfg': ('67f409a3a45b53a434d333b671e02213df2ea8f3eebb9d7422bb784ffab0d220', 999),
    'soc2_2_ram_mcu_1d_1_hdr.bin': ('2af8b5972d629c68c390a9ddccd19679135a7fc6a9a4b101cd5c86b94b67cce3', 198032),
    'soc2_2_ram_bt_1d_1_hdr.bin': ('e897a8b7a5c584f47f0a6da331fb3e112ca85739db36f03ad11c51c34b7482ea', 692004),
    'soc2_2_ram_wifi_1d_1_hdr.bin': ('db413319ba3a7526752f78ea2735bc3792607982b0971b4a7b6e742da3e12d38', 241680),
    'WIFI_RAM_CODE_soc2_2_1d_1.bin': ('5763f37062b3567a1d960371c5f28883b7596d36d74de0a3cc41443927523b8c', 713460),
}

MH_MAGIC_64 = 0xfeedfacf
LC_CODE_SIGNATURE = 0x1d
CSMAGIC_EMBEDDED_SIGNATURE = 0xfade0cc0
CSMAGIC_CODEDIRECTORY = 0xfade0c02


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def extract_cdhash20(macho_path: Path) -> dict:
    """Parse LC_CODE_SIGNATURE CodeDirectory and return verified 20-byte SHA-256 CDHash."""
    data = macho_path.read_bytes()
    magic, cputype, cpusub, filetype, ncmds, sizeofcmds, _flags, _res = struct.unpack_from('<8I', data, 0)
    if (magic, cputype) != (MH_MAGIC_64, 0x0100000c):
        raise ValueError(f'{macho_path}: not a 64-bit ARM64 Mach-O')
    at = 32
    cs_off = cs_sz = 0
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from('<II', data, at)
        if cmd == LC_CODE_SIGNATURE:
            cs_off, cs_sz = struct.unpack_from('<II', data, at + 8)
            break
        at += cmdsize
    if not cs_off or cs_off + cs_sz > len(data):
        raise ValueError(f'{macho_path}: missing or invalid LC_CODE_SIGNATURE')
    cs = data[cs_off:cs_off + cs_sz]
    smagic, slen, scnt = struct.unpack_from('>III', cs, 0)
    if smagic != CSMAGIC_EMBEDDED_SIGNATURE or slen > len(cs):
        raise ValueError(f'{macho_path}: corrupt SuperBlob')
    for i in range(scnt):
        btype, boff = struct.unpack_from('>II', cs, 12 + i * 8)
        bmagic, blen = struct.unpack_from('>II', cs, boff)
        if btype == 0 and bmagic == CSMAGIC_CODEDIRECTORY:
            cd = cs[boff:boff + blen]
            ident_off = struct.unpack_from('>I', cd, 20)[0]
            ident = cd[ident_off:cd.index(b'\0', ident_off)].decode('utf-8')
            return {
                'path': str(macho_path),
                'name': macho_path.name,
                'size': len(data),
                'sha256': sha256_bytes(data),
                'cs_identifier': ident,
                'cdhash20': hashlib.sha256(cd).digest()[:20].hex(),
            }
    raise ValueError(f'{macho_path}: CodeDirectory slot 0 not found')


def pad8(b: bytes) -> bytes:
    """8-byte zero padding required by UniXNU make-gpu-addon.py & zzy-native-gpu-addon-mount.patch."""
    return b + bytes(-len(b) % 8)


def build_ngpuadd2(entries: list[tuple[str, int, bytes]]) -> bytes:
    """Pack an NGPUADD2 blob matching UniXNU scripts/make-gpu-addon.py (8-byte aligned)."""
    body = bytearray()
    for relpath, mode, raw in entries:
        encoded = relpath.encode('utf-8') + b'\x00'
        if len(encoded) < 2 or len(encoded) > 160 or '..' in relpath or relpath.startswith('/') or (mode & ~0o777):
            raise ValueError(f'bad NGPUADD2 entry path/mode: {relpath} ({oct(mode)})')
        packed = zlib.compress(raw, 9)
        body += struct.pack('<IIQQ', len(encoded), mode, len(raw), len(packed))
        body += pad8(encoded) + pad8(packed)
    blob = b'NGPUADD2' + struct.pack('<IIQ', len(entries), 0, 24 + len(body)) + bytes(body)
    verify_ngpuadd2(blob, entries)
    return blob


def verify_ngpuadd2(blob: bytes, expected: list[tuple[str, int, bytes]]) -> None:
    """Round-trip verify NGPUADD2 matching kernel zzy-native-gpu-addon-mount.patch 8-byte cursor."""
    if len(blob) < 24 or blob[:8] != b'NGPUADD2':
        raise ValueError('bad NGPUADD2 magic')
    count, reserved, total = struct.unpack_from('<IIQ', blob, 8)
    if reserved != 0 or total != len(blob) or count != len(expected):
        raise ValueError(f'bad NGPUADD2 header: count={count} total={total}/{len(blob)}')
    at = 24
    for exp_path, exp_mode, exp_raw in expected:
        if at + 24 > total:
            raise ValueError('truncated NGPUADD2 entry header')
        plen, mode, raw_sz, comp_sz = struct.unpack_from('<IIQQ', blob, at)
        at += 24
        p_pad = (plen + 7) & ~7
        c_pad = (comp_sz + 7) & ~7
        if (plen < 2 or plen > 160 or (mode & ~0o777) or comp_sz == 0 or
                at + p_pad + c_pad > total):
            raise ValueError('bad NGPUADD2 entry bounds')
        path_bytes = blob[at:at + plen]
        if path_bytes[-1:] != b'\x00' or b'\x00' in path_bytes[:-1] or path_bytes[0] == ord('/'):
            raise ValueError('NGPUADD2 path malformed')
        got_path = path_bytes[:-1].decode('utf-8')
        if '..' in got_path:
            raise ValueError(f'NGPUADD2 path traversal rejected: {got_path}')
        at += p_pad
        got_raw = zlib.decompress(blob[at:at + comp_sz])
        at += c_pad
        if got_path != exp_path or mode != exp_mode or len(got_raw) != raw_sz or got_raw != exp_raw:
            raise ValueError(f'NGPUADD2 round-trip mismatch for {exp_path}')
    if at != total:
        raise ValueError(f'NGPUADD2 trailing bytes: {at} != {total}')


def stage_connsys_firmware(tar_path: Path, fw_dir: Path) -> dict:
    fw_dir.mkdir(parents=True, exist_ok=True)
    staged = {}
    with tarfile.open(tar_path, 'r:xz') as tf:
        members = {Path(m.name).name: m for m in tf.getmembers() if m.isfile()}
        for filename, (expected_sha, expected_size) in CONNSYS_1D_PINS.items():
            if filename not in members:
                raise FileNotFoundError(f'{filename} missing in {tar_path}')
            fobj = tf.extractfile(members[filename])
            assert fobj is not None
            raw = fobj.read()
            actual_sha = sha256_bytes(raw)
            if len(raw) != expected_size or actual_sha != expected_sha:
                raise ValueError(
                    f'{filename} pin mismatch: got {len(raw)}B/{actual_sha}, '
                    f'want {expected_size}B/{expected_sha}'
                )
            dest = fw_dir / filename
            dest.write_bytes(raw)
            dest.chmod(0o644)
            staged[filename] = {'size': len(raw), 'sha256': actual_sha, 'verified_pin': True}
    return staged


def extract_nvdata_readonly(nvdata_img: Path, fw_dir: Path) -> dict:
    """Strictly read-only extraction of /APCFG/APRDEB/{WIFI,BT_Addr} via debugfs -R."""
    debugfs = shutil.which('debugfs')
    if not debugfs:
        raise FileNotFoundError('debugfs not installed (needed for --nvdata)')
    extracted = {}
    for name in ('WIFI', 'BT_Addr'):
        dest = fw_dir / name
        if dest.exists():
            dest.unlink()
        subprocess.run(
            [debugfs, '-R', f'dump /APCFG/APRDEB/{name} {dest}', str(nvdata_img)],
            check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        if not dest.is_file() or dest.stat().st_size == 0:
            raise RuntimeError(f'failed to extract /APCFG/APRDEB/{name} from {nvdata_img}')
        dest.chmod(0o644)
        raw = dest.read_bytes()
        extracted[name] = {
            'size': len(raw),
            'sha256': sha256_bytes(raw),
            'device_specific': True,
            'never_commit': True,
        }
    return extracted


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output-dir', type=Path, default=DEFAULT_OUT)
    parser.add_argument('--connsys-tar', type=Path, default=DEFAULT_CONNSYS_TAR)
    parser.add_argument('--nvdata', type=Path,
                        help='optional read-only stock/nvdata.img for per-device WIFI & BT_Addr')
    parser.add_argument('--base-trustcache', type=Path, default=DEFAULT_BASE_TRUSTCACHE)
    parser.add_argument('--icon-cpu-dir', type=Path, default=DEFAULT_ICON_CPU_DIR)
    parser.add_argument('--metal-bundle', type=Path,
                        help='optional NativeMaliMetal.bundle directory to include in trustcache + NGPUADD2')
    parser.add_argument('--extra-macho', type=Path, action='append', default=[],
                        help='additional signed arm64 Mach-O files to include in trustcache.stage9.bundle')
    parser.add_argument('--pack-connsys-fw', action='store_true', default=True,
                        help='pack firmware/connsys/ into MTKFWPK1 connsys-fw.bin & include in NGPUADD2')
    parser.add_argument('--no-pack-connsys-fw', dest='pack_connsys_fw', action='store_false')
    parser.add_argument('--force', action='store_true')
    args = parser.parse_args()

    out_dir = args.output_dir.resolve()
    if SCRIPT_DIR.parents[1] in out_dir.parents or out_dir == SCRIPT_DIR.parents[1]:
        sys.exit('ERROR: --output-dir must be outside the UniXNU-cpday11 git repo')
    if out_dir.exists():
        if not args.force:
            parser.error(f'{out_dir} exists; pass --force to replace')
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    # 1. Stage verified MT6631 (1d_1) CONNSYS firmware.
    fw_dir = out_dir / 'firmware/connsys'
    fw_manifest = stage_connsys_firmware(args.connsys_tar.resolve(), fw_dir)
    nvdata_manifest = {}
    if args.nvdata:
        nvdata_manifest = extract_nvdata_readonly(args.nvdata.resolve(), fw_dir)

    # 2. Gather Mach-O binaries + CDHashes for Stage 9 combined trustcache & NGPUADD2.
    macho_entries = []
    addon_files: list[tuple[str, int, bytes]] = []

    icon_dir = args.icon_cpu_dir.resolve()
    for name in ('Cpday11IconCpu.dylib', 'iconservicesagent'):
        p = icon_dir / name
        if p.is_file():
            macho_entries.append(extract_cdhash20(p))
            addon_files.append((f'CoreServices/{name}', 0o755, p.read_bytes()))

    if args.metal_bundle:
        mb = args.metal_bundle.resolve()
        if not mb.is_dir():
            raise FileNotFoundError(f'metal bundle not found: {mb}')
        for f in sorted(p for p in mb.rglob('*') if p.is_file()):
            # UniXNU zzy-native-gpu-addon-mount.patch mounts /private/var/ngpu/addons -> /System/Library/Extensions
            rel = f'addons/{mb.name}/' + f.relative_to(mb).as_posix()
            raw = f.read_bytes()
            is_macho = len(raw) >= 4 and struct.unpack_from('<I', raw, 0)[0] == MH_MAGIC_64
            if is_macho:
                macho_entries.append(extract_cdhash20(f))
            addon_files.append((rel, 0o755 if is_macho else 0o644, raw))

    connsys_pack_script = SCRIPT_DIR.parents[1] / 'drivers/NativeMtkConnsys/pack-connsys-fw.py'
    connsys_pack_info = None
    if args.pack_connsys_fw and connsys_pack_script.is_file():
        pack_out = out_dir / 'connsys-fw.bin'
        subprocess.run(
            [sys.executable, str(connsys_pack_script),
             '--input-dir', str(fw_dir), '--output', str(pack_out)],
            check=True,
        )
        pack_raw = pack_out.read_bytes()
        addon_files.append(('firmware/connsys/connsys-fw.bin', 0o644, pack_raw))
        connsys_pack_info = {
            'path': str(pack_out),
            'size': len(pack_raw),
            'sha256': sha256_bytes(pack_raw),
        }

    for extra in args.extra_macho:
        macho_entries.append(extract_cdhash20(extra.resolve()))

    # 3. Build combined Stage 9 trustcache bundle.
    trust_info = None
    if macho_entries and args.base_trustcache.is_file():
        tc_out = out_dir / 'trustcache.stage9.bundle'
        cdhashes = sorted({e['cdhash20'] for e in macho_entries})
        subprocess.run(
            [sys.executable, str(TRUST_APPEND_SCRIPT),
             str(args.base_trustcache.resolve()), str(tc_out), *cdhashes],
            check=True,
        )
        trust_info = {
            'path': str(tc_out),
            'size': tc_out.stat().st_size,
            'sha256': sha256_bytes(tc_out.read_bytes()),
            'cdhashes': cdhashes,
        }

    # 4. Pack NGPUADD2 runtime addon image (CoreServices icon shim + optional Metal bundle).
    addon_info = None
    if addon_files:
        addon_out = out_dir / 'stage9-addon.ngpuadd2'
        blob = build_ngpuadd2(addon_files)
        addon_out.write_bytes(blob)
        addon_info = {
            'path': str(addon_out),
            'size': len(blob),
            'sha256': sha256_bytes(blob),
            'files': [{'path': n, 'mode': oct(m), 'size': len(d)} for n, m, d in addon_files],
        }

    # 5. Write SHA256SUMS.txt & manifest.json.
    sums = []
    for p in sorted(out_dir.rglob('*')):
        if p.is_file() and p.name not in ('SHA256SUMS.txt', 'manifest.json'):
            sums.append(f'{sha256_bytes(p.read_bytes())}  {p.relative_to(out_dir).as_posix()}')
    (out_dir / 'SHA256SUMS.txt').write_text('\n'.join(sums) + '\n')

    manifest = {
        'output_dir': str(out_dir),
        'target_data_firmware_dir': '/private/var/ngpu/firmware/connsys',
        'fallback_data_firmware_dir': '/private/var/unixnu/firmware/connsys',
        'connsys_1d_firmware': fw_manifest,
        'connsys_fw_pack': connsys_pack_info,
        'nvdata_calibration': nvdata_manifest,
        'macho_binaries': macho_entries,
        'trustcache': trust_info,
        'ngpuadd2_addon': addon_info,
    }
    (out_dir / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(json.dumps(manifest, indent=2))


if __name__ == '__main__':
    main()
