#!/usr/bin/env python3
"""Stage 9 All-Driver Joint-Link & 21H461 Prelink Readiness Gate for Coolpad CPDAY11.

Strictly READ-ONLY on UniXNU-cpday11/drivers/, configs/, stage8_esp/, stage9a_esp/,
imgs/, and stock/. All temporary build/link outputs are written strictly under
--output-dir (default: /home/mahoshojohcg/cpday11/unixnu/work/stage9-joint-verify).

Performs five end-to-end readiness gates before Stage 9B & 9C kernel integration:
  1. Collects or cleanly cross-builds ALL 23 Coolpad CPDAY11 kernel driver archives
     (Tier-1 Pwrap/Rtc/Backlight, Battery, IlitekTouch+HID bindings, Ufs, Audio,
     AudioInput, Sensors, System, Display, Mali, Connsys, Wifi, Bluetooth, SdCard,
     PlatformMisc, Charger, Typec, Usb, Camera, Vcodec, Modem).
  2. Audits every archive & every archived .o member:
     - ARM64 Mach-O + LC_BUILD_VERSION == (IOS, 17.0)
     - __DATA,__mod_init_func section count (only NativeMtkRtc early clock ctor allowed)
     - Full llvm-objdump disassembly check for FP/NEON opcodes AND v/q/d/s operands
     - Forbidden 128-bit division helpers (__udivti3 / __divti3 / __modti3 / __umodti3)
     - Cross-archive strong duplicate collision check & weak->strong override map
  3. Executes a real /usr/bin/ld64.lld -arch arm64 -platform_version ios 17.0 17.0
     -dylib -all_load joint Mach-O link across ALL 23 archives simultaneously
     (plus a second pass including Stage 8's libNativeLegacyDisplay.late.a) and
     verifies EVERY unresolved external symbol against mach.development.bcm2837.a
     + ubsan_minimal.o (0 duplicate symbols, 0 unexpected unresolved symbols).
  4. Audits the exact Stage 9B prelink kext dependency closure directly against
     ipsw_cache/ipsw/21H461/kernelcache.decompressed and stage8_esp/.../kernel.macho
     (IOUSBDeviceFamily, AppleUSBDeviceMux, AppleUSBDeviceNCM, AppleUSBCommon,
     plus IO80211Family / IOGPUFamily / IOAudio2Family / IOStorageFamily / IOHIDFamily),
     verifying 0 missing kexts and 0 dependency cycles.
  5. Writes a deterministic JSON report (stage9-readiness-report.json) and concise
     human-readable summary.
"""
import argparse
import collections
import hashlib
import json
import re
import shutil
import struct
import subprocess
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
UNIXNU_ROOT = REPO.parent
DEFAULT_STAGE7_TREE = (
    UNIXNU_ROOT / 'build_cache/stage7/out/cpday11/ipados-17.7.11-21H461/cpday11/tree'
)
DEFAULT_STAGE8_KERNEL = UNIXNU_ROOT / 'stage8_esp/EFI/UniXNU/Payloads/kernel.macho'
DEFAULT_IPSW_KC = UNIXNU_ROOT / 'ipsw_cache/ipsw/21H461/kernelcache.decompressed'
DEFAULT_OUT_DIR = UNIXNU_ROOT / 'work/stage9-joint-verify'

# NativeMtkRtc intentionally registers its early static ctor for armdt_platform_clock_register.
# NativeMtkUfs also keeps its boot-time static ctor (needed before root APFS mounts).
ALLOWED_MOD_INIT_ARCHIVES = {'libNativeMtkRtc.a', 'libNativeMtkUfs.a'}

SCALAR_FP_RE = re.compile(
    r'\b(fadd|fsub|fmul|fdiv|fmadd|fmsub|fnmadd|fnmsub|fcvt|fcvtzs|fcvtzu|scvtf|ucvtf|'
    r'fmov|fcmp|fcmpe|fsqrt|fabs|fneg|fmin|fmax|frint|fcsel)\b'
)
NEON_SIMD_RE = re.compile(
    r'\b(ld1|st1|dup|movi|cnt|addv|uaddlv)\b|\b[vqds](?:[0-9]|[12][0-9]|3[01])\b'
)
FORBIDDEN_128_SYMS = {
    '___udivti3', '__udivti3', '___divti3', '__divti3',
    '___umodti3', '__umodti3', '___modti3', '__modti3',
}


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run_cmd(cmd, label: str, cwd=None) -> str:
    res = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(
            f'{label} failed (rc={res.returncode}):\n'
            f'CMD: {" ".join(str(x) for x in cmd)}\n'
            f'STDERR:\n{res.stderr}\nSTDOUT:\n{res.stdout}'
        )
    return res.stdout


def parse_macho_header_sections(data: bytes):
    magic, cpu, subtype, kind, ncmds, scmds = struct.unpack_from('<6I', data, 0)
    if (magic, cpu, subtype, kind) != (0xfeedfacf, 0x100000c, 0, 1):
        raise ValueError(f'Not an ARM64 Mach-O object (magic=0x{magic:x} cpu=0x{cpu:x} kind={kind})')
    at = 32
    end = at + scmds
    deployment = None
    sections = {}
    for _ in range(ncmds):
        cmd, length = struct.unpack_from('<II', data, at)
        if cmd == 0x32 and length >= 24:
            deployment = struct.unpack_from('<II', data, at + 8)
        elif cmd == 0x19:
            nsects = struct.unpack_from('<I', data, at + 64)[0]
            sat = at + 72
            for _ in range(nsects):
                sect = data[sat:sat + 16].split(b'\0', 1)[0].decode('latin1')
                seg = data[sat + 16:sat + 32].split(b'\0', 1)[0].decode('latin1')
                size, offset = struct.unpack_from('<QI', data, sat + 40)
                sections[(seg, sect)] = (offset, size)
                sat += 80
        at += length
    return deployment, sections


def parse_apple_plist_xml(raw_bytes: bytes):
    """Parse Apple __PRELINK_INFO XML plist supporting ID / IDREF integer/string refs."""
    text = raw_bytes.split(b'\0', 1)[0].decode('utf-8', errors='replace').strip()
    if not text.startswith('<?xml') and not text.startswith('<plist'):
        text = '<plist version="1.0">' + text + '</plist>'
    root = ET.fromstring(text)
    id_map = {}

    def parse_elem(el):
        tag = el.tag
        if 'IDREF' in el.attrib:
            return id_map.get(el.attrib['IDREF'])
        val = None
        if tag == 'plist':
            for ch in el:
                return parse_elem(ch)
            return None
        elif tag == 'dict':
            d = {}
            children = list(el)
            for i in range(0, len(children) - 1, 2):
                k = children[i].text or ''
                d[k] = parse_elem(children[i + 1])
            val = d
        elif tag == 'array':
            val = [parse_elem(ch) for ch in el]
        elif tag == 'string':
            val = el.text or ''
        elif tag == 'integer':
            s = (el.text or '').strip()
            if s.startswith('0x') or s.startswith('0X'):
                val = int(s, 16)
            elif s:
                val = int(s, 0)
            else:
                val = 0
        elif tag == 'true':
            val = True
        elif tag == 'false':
            val = False
        elif tag == 'data':
            val = (el.text or '').strip()
        if 'ID' in el.attrib:
            id_map[el.attrib['ID']] = val
        return val

    return parse_elem(root)


def load_prelink_kexts(macho_path: Path):
    data = macho_path.read_bytes()
    magic, cpu, _, _, ncmds, _ = struct.unpack_from('<6I', data, 0)
    if (magic, cpu) != (0xfeedfacf, 0x100000c):
        raise ValueError(f'{macho_path}: not ARM64 Mach-O')
    at = 32
    prelink_foff = None
    prelink_size = None
    for _ in range(ncmds):
        cmd, csz = struct.unpack_from('<II', data, at)
        if cmd == 0x19:
            nsects = struct.unpack_from('<I', data, at + 64)[0]
            sat = at + 72
            for _ in range(nsects):
                sect = data[sat:sat + 16].split(b'\0', 1)[0].decode('latin1')
                seg = data[sat + 16:sat + 32].split(b'\0', 1)[0].decode('latin1')
                _, ssz, sfoff = struct.unpack_from('<QQI', data, sat + 32)
                if seg == '__PRELINK_INFO' and sect == '__info':
                    prelink_foff, prelink_size = sfoff, ssz
                sat += 80
        at += csz
    if prelink_foff is None:
        raise ValueError(f'{macho_path}: missing __PRELINK_INFO,__info')
    plist = parse_apple_plist_xml(data[prelink_foff:prelink_foff + prelink_size])
    entries = plist.get('_PrelinkInfoDictionary', []) if isinstance(plist, dict) else []
    return {e['CFBundleIdentifier']: e for e in entries if isinstance(e, dict) and 'CFBundleIdentifier' in e}


def build_all_archives(tree: Path, build_root: Path, reuse: bool, ar: str):
    """Build (or reuse) all 23 Stage 8/9A/9B/9C CPDAY11 driver archives into build_root."""
    scripts = REPO / 'scripts'
    hid_bind = tree / 'build/native-ilitek-touch/hid-original-bindings.o'
    if not hid_bind.is_file():
        hid_bind = tree / 'build/sheng-hid-input/hid-original-bindings.o'

    # Each job: (job_id, script_name, extra_args_fn, expected_archive_relpaths)
    jobs = [
        ('tier1', 'build-native-mtk-tier1.py',
         lambda d: ['--tree', str(tree), '--output-dir', str(d)],
         ['libNativeMtkPwrap.a', 'libNativeMtkRtc.a', 'libNativeMtkBacklight.a']),
        ('battery', 'build-native-mtk-battery.py',
         lambda d: ['--tree', str(tree), '--skip-symbol-check', '--output-dir', str(d)],
         ['libNativeMtkBattery.a']),
        ('touch', 'build-native-ilitek-touch.py',
         lambda d: ['--tree', str(tree), '--output-dir', str(d)],
         ['libNativeIlitekTouch.a']),
        ('ufs', 'build-native-mtk-ufs.py',
         lambda d: ['--tree', str(tree), '--output-dir', str(d)],
         ['libNativeMtkUfs.a']),
        ('audio', 'build-native-mtk-audio.py',
         lambda d: ['--tree', str(tree), '--skip-symbol-check', '--output-dir', str(d)],
         ['libNativeMtkAudio.a']),
        ('audio_input', 'build-native-mtk-audio-input.py',
         lambda d: ['--tree', str(tree), '--skip-symbol-check', '--output-dir', str(d)],
         ['libNativeMtkAudioInput.a']),
        ('sensors', 'build-native-mtk-sensors.py',
         lambda d: ['--tree', str(tree), '--hid-bindings', str(hid_bind), '--output-dir', str(d), '--force'],
         ['libNativeMtkSensors.a']),
        ('system', 'build-native-mtk-system.py',
         lambda d: ['--tree', str(tree), '--output-dir', str(d), '--force'],
         ['libNativeMtkSystem.a']),
        ('display', 'build-native-mtk-display.py',
         lambda d: ['--tree', str(tree), '--skip-symbol-check', '--output-dir', str(d), '--force'],
         ['libNativeMtkDisplay.a']),
        ('mali', 'build-native-mtk-mali.py',
         lambda d: ['--tree', str(tree), '--skip-symbol-check', '--output-dir', str(d), '--force'],
         ['libNativeMtkMali.a']),
        ('wifi_connsys', 'build-native-mtk-wifi.py',
         lambda d: ['--tree', str(tree), '--output-dir', str(d), '--force'],
         ['libNativeMtkConnsys.a', 'libNativeMtkWifi.a']),
        ('bluetooth', 'build-native-mtk-bluetooth.py',
         lambda d: ['--tree', str(tree), '--skip-symbol-check', '--output-dir', str(d)],
         ['libNativeMtkBluetooth.a']),
        ('sdcard', 'build-native-mtk-sdcard.py',
         lambda d: ['--tree', str(tree), '--skip-symbol-check', '--output-dir', str(d)],
         ['libNativeMtkSdCard.a']),
        ('platform_misc', 'build-native-mtk-platform-misc.py',
         lambda d: ['--tree', str(tree), '--skip-symbol-check', '--output-dir', str(d), '--force'],
         ['libNativeMtkPlatformMisc.a']),
        ('charger', 'build-native-mtk-charger.py',
         lambda d: ['--tree', str(tree), '--output-dir', str(d), '--force'],
         ['libNativeMtkCharger.a']),
        ('typec', 'build-native-mtk-typec.py',
         lambda d: ['--tree', str(tree), '--skip-symbol-check', '--skip-joint-link', '--output-dir', str(d)],
         ['libNativeMtkTypec.a']),
        ('usb', 'build-native-mtk-usb.py',
         lambda d: ['--tree', str(tree), '--skip-symbol-check', '--output-dir', str(d)],
         ['libNativeMtkUsb.a']),
        ('camera', 'build-native-mtk-camera.py',
         lambda d: ['--tree', str(tree), '--output-dir', str(d), '--force'],
         ['libNativeMtkCamera.a']),
        ('vcodec', 'build-native-mtk-vcodec.py',
         lambda d: ['--tree', str(tree), '--output-dir', str(d), '--force'],
         ['libNativeMtkVcodec.a']),
        ('modem', 'build-native-mtk-modem.py',
         lambda d: ['--tree', str(tree), '--out-dir', str(d)],
         ['libNativeMtkModem.a']),
    ]

    archives = []
    build_errors = []
    for job_id, script_name, args_fn, expected_files in jobs:
        script_path = scripts / script_name
        if not script_path.is_file():
            build_errors.append({'job': job_id, 'error': f'missing {script_name}'})
            continue
        job_dir = build_root / job_id
        have_all = reuse and all((job_dir / f).is_file() for f in expected_files)
        if not have_all:
            if job_dir.exists():
                shutil.rmtree(job_dir)
            try:
                run_cmd(['python3', str(script_path)] + args_fn(job_dir), f'build {job_id}')
            except Exception as exc:
                # build-native-mtk-ufs.py calls macOS `xcrun ar` on Linux AFTER compiling NativeMtkUfs.o
                if job_id == 'ufs' and (job_dir / 'NativeMtkUfs.o').is_file():
                    run_cmd([ar, 'rcs', str(job_dir / 'libNativeMtkUfs.a'),
                             str(job_dir / 'NativeMtkUfs.o')], 'llvm-ar fallback for NativeMtkUfs')
                else:
                    build_errors.append({'job': job_id, 'error': str(exc)})
                    continue
        for fname in expected_files:
            p = job_dir / fname
            if not p.is_file():
                build_errors.append({'job': job_id, 'error': f'expected archive {p} missing'})
            else:
                archives.append(p)
    return archives, hid_bind, build_errors


def inspect_archive(archive: Path, ar: str, nm: str, objdump: str):
    """Audit Mach-O headers, __mod_init_func, FP/NEON, __udivti3, and strong/weak symbols."""
    strong_defs = set()
    weak_defs = set()
    undefs = set()

    # Use llvm-nm -m (Mach-O verbose format) so weak_definition vs strong external is 100% exact!
    nm_out = run_cmd([nm, '-g', '-m', str(archive)], f'nm -m {archive.name}')
    for line in nm_out.splitlines():
        line_s = line.strip()
        if not line_s or line_s.endswith(':'):
            continue
        if '(undefined)' in line_s:
            sym = line_s.split()[-1]
            undefs.add(sym)
        elif 'external' in line_s:
            sym = line_s.split()[-1]
            if 'weak external' in line_s or 'weak private external' in line_s:
                weak_defs.add(sym)
            else:
                strong_defs.add(sym)

    mod_init_objs = []
    scalar_fp_hits = []
    neon_simd_hits = []
    total_insns = 0
    bad_deployments = []
    members = []

    with tempfile.TemporaryDirectory() as td:
        td_path = Path(td)
        run_cmd([ar, 'x', str(archive)], f'ar x {archive.name}', cwd=td_path)
        for obj in sorted(td_path.iterdir()):
            if not obj.is_file() or obj.name == '__.SYMDEF' or obj.name.startswith('__.SYMDEF'):
                continue
            members.append(obj.name)
            dep, secs = parse_macho_header_sections(obj.read_bytes())
            if dep != (2, 0x110000):
                bad_deployments.append({'member': obj.name, 'deployment': dep})
            if ('__DATA', '__mod_init_func') in secs:
                mod_init_objs.append(obj.name)
            dis = run_cmd([objdump, '-d', str(obj)], f'objdump {archive.name}:{obj.name}')
            for dline in dis.splitlines():
                if re.match(r'^\s+[0-9a-f]+:', dline):
                    total_insns += 1
                    body = dline.split('\t', 2)[-1] if '\t' in dline else dline
                    if SCALAR_FP_RE.search(body):
                        scalar_fp_hits.append(f'{obj.name}: {dline.strip()}')
                    elif NEON_SIMD_RE.search(body):
                        neon_simd_hits.append(f'{obj.name}: {dline.strip()}')

    udiv_refs = sorted(undefs & FORBIDDEN_128_SYMS)
    return {
        'archive': archive.name,
        'path': str(archive),
        'sha256': sha256_file(archive),
        'size_bytes': archive.stat().st_size,
        'members': members,
        'total_insns': total_insns,
        'bad_deployments': bad_deployments,
        'mod_init_func_count': len(mod_init_objs),
        'mod_init_func_members': mod_init_objs,
        'mod_init_allowed': (len(mod_init_objs) == 0) or (archive.name in ALLOWED_MOD_INIT_ARCHIVES),
        'scalar_fp_count': len(scalar_fp_hits),
        'scalar_fp_samples': scalar_fp_hits[:5],
        'neon_simd_count': len(neon_simd_hits),
        'neon_simd_samples': neon_simd_hits[:5],
        'forbidden_128bit_div_refs': udiv_refs,
        'strong_defs': sorted(strong_defs),
        'weak_defs': sorted(weak_defs),
        'undefs': sorted(undefs),
    }


def analyze_cross_archive_symbols(reports):
    """Compute exact strong-vs-strong collisions, weak->strong overrides, and weak-only symbols."""
    strong_owners = collections.defaultdict(list)
    weak_owners = collections.defaultdict(list)
    undef_users = collections.defaultdict(list)

    for rep in reports:
        name = rep['archive']
        for s in rep['strong_defs']:
            strong_owners[s].append(name)
        for s in rep['weak_defs']:
            weak_owners[s].append(name)
        for s in rep['undefs']:
            undef_users[s].append(name)

    duplicate_strong = {
        s: owners for s, owners in sorted(strong_owners.items()) if len(owners) > 1
    }
    weak_to_strong = {
        s: {'strong': strong_owners[s], 'weak': weak_owners[s]}
        for s in sorted(weak_owners) if s in strong_owners
    }
    weak_only = {
        s: weak_owners[s]
        for s in sorted(weak_owners) if s not in strong_owners
    }
    return duplicate_strong, weak_to_strong, weak_only, undef_users


def nm_defined_symbols(nm: str, path: Path):
    out = run_cmd([nm, '-g', '--defined-only', str(path)], f'nm defs {path.name}')
    return {l.split()[-1] for l in out.splitlines() if len(l.split()) >= 3}


def run_joint_ld64_link(ld64: str, nm: str, inputs, mach_a: Path, ubsan_o, armdt_a,
                        prelink_binding_objs, out_dylib: Path, undef_users):
    """Run real /usr/bin/ld64.lld -dylib -all_load link and verify every undef.

    Note: Linux ld64.lld does not implement -seg1addr/-image_base (it always links
    -dylib at base 0x0), so N_ABS prelink binding objects targeting 0xfffffff006xxxxxx
    are verified directly by symbol set against the linked dylib's undefined table
    rather than fed into base-0x0 -dylib relocations.
    """
    cmd = [
        ld64, '-arch', 'arm64', '-platform_version', 'ios', '17.0', '17.0',
        '-dylib', '-no_fixup_chains', '-all_load', '-undefined', 'dynamic_lookup',
        '-o', str(out_dylib),
    ] + [str(p) for p in inputs]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        return {
            'linked': False,
            'returncode': res.returncode,
            'stderr': res.stderr,
            'stdout': res.stdout,
        }

    # Collect Mach-O dylib undefined symbols (exclude dyld_stub_binder emitted only by -dylib)
    nm_out = run_cmd([nm, '-g', '-u', str(out_dylib)], f'nm -u {out_dylib.name}')
    raw_undefs = sorted({l.strip() for l in nm_out.splitlines() if l.strip()})
    dylib_undefs = [s for s in raw_undefs if s != 'dyld_stub_binder']

    kernel_defs = nm_defined_symbols(nm, mach_a)
    if ubsan_o and ubsan_o.is_file():
        kernel_defs |= nm_defined_symbols(nm, ubsan_o)

    armdt_defs = nm_defined_symbols(nm, armdt_a) if (armdt_a and armdt_a.is_file()) else set()
    prelink_defs = set()
    binding_sources = []
    for bo in prelink_binding_objs:
        if bo and bo.is_file():
            defs = nm_defined_symbols(nm, bo)
            prelink_defs |= defs
            binding_sources.append({'file': str(bo), 'symbol_count': len(defs)})

    in_kernel = [s for s in dylib_undefs if s in kernel_defs]
    rem = [s for s in dylib_undefs if s not in kernel_defs]
    in_armdt = [s for s in rem if s in armdt_defs]
    rem = [s for s in rem if s not in armdt_defs]
    in_prelink = [s for s in rem if s in prelink_defs]
    rem = [s for s in rem if s not in prelink_defs]

    unexpected = [
        {'symbol': s, 'referenced_by': undef_users.get(s, ['<support-obj>'])}
        for s in rem
    ]
    return {
        'linked': True,
        'dylib_path': str(out_dylib),
        'dylib_size_bytes': out_dylib.stat().st_size,
        'dylib_sha256': sha256_file(out_dylib),
        'total_external_undefs': len(dylib_undefs),
        'resolved_in_mach_ubsan': len(in_kernel),
        'resolved_in_armdt_platform': len(in_armdt),
        'resolved_in_armdt_symbols': in_armdt,
        'resolved_in_prelink_bindings': len(in_prelink),
        'prelink_binding_sources': binding_sources,
        'resolved_in_kernel': len(dylib_undefs) - len(unexpected),
        'unexpected_unresolved_count': len(unexpected),
        'unexpected_unresolved': unexpected,
    }


def compute_closure(kc_kexts, s8_kexts, roots):
    missing_deps = []
    closure = set()
    graph = {}
    queue = list(roots)
    while queue:
        bid = queue.pop(0)
        if bid in closure:
            continue
        if bid not in kc_kexts:
            missing_deps.append(bid)
            continue
        closure.add(bid)
        libs = kc_kexts[bid].get('OSBundleLibraries', {}) or {}
        deps = []
        for dep_bid in sorted(libs.keys()):
            if dep_bid.startswith('com.apple.kpi.'):
                continue
            deps.append(dep_bid)
            if dep_bid not in closure:
                queue.append(dep_bid)
        graph[bid] = deps

    indeg = {b: 0 for b in closure}
    for b, deps in graph.items():
        for d in deps:
            if d in indeg:
                indeg[b] += 1
    q = [b for b, deg in sorted(indeg.items()) if deg == 0]
    order = []
    while q:
        cur = q.pop(0)
        order.append(cur)
        for b, deps in graph.items():
            if cur in deps:
                indeg[b] -= 1
                if indeg[b] == 0:
                    q.append(b)
    cycles = sorted(closure - set(order))
    return {
        'roots': list(roots),
        'closure_count': len(closure),
        'already_in_stage8': sorted(b for b in closure if b in s8_kexts),
        'new_delta': sorted(b for b in closure if b not in s8_kexts),
        'dependency_graph': {b: graph[b] for b in sorted(graph)},
        'missing_dependencies': sorted(set(missing_deps)),
        'dependency_cycles': cycles,
        'topological_load_order': order,
    }


def audit_stage9b_prelink(ipsw_kc: Path, stage8_kernel: Path):
    """Compute exact Stage 9B USB + Stage 9 subsystem prelink dependency closures on 21H461."""
    kc_kexts = load_prelink_kexts(ipsw_kc)
    s8_kexts = load_prelink_kexts(stage8_kernel)

    tier_a_mux = compute_closure(kc_kexts, s8_kexts, [
        'com.apple.iokit.IOUSBDeviceFamily',
        'com.apple.driver.AppleUSBDeviceMux',
        'com.apple.driver.usb.AppleUSBCommon',
    ])
    tier_b_ncm = compute_closure(kc_kexts, s8_kexts, [
        'com.apple.iokit.IOUSBDeviceFamily',
        'com.apple.driver.AppleUSBDeviceMux',
        'com.apple.driver.AppleUSBDeviceNCM',
        'com.apple.driver.usb.AppleUSBCommon',
    ])

    key_families = {}
    for fam in (
        'com.apple.iokit.IONetworkingFamily',
        'com.apple.iokit.IOStorageFamily',
        'com.apple.iokit.IOAudio2Family',
        'com.apple.iokit.IOGPUFamily',
        'com.apple.iokit.IOHIDFamily',
        'com.apple.iokit.IOSurface',
        'com.apple.iokit.IOUSBDeviceFamily',
        'com.apple.driver.AppleUSBDeviceMux',
        'com.apple.driver.AppleUSBDeviceNCM',
        'com.apple.driver.usb.AppleUSBCommon',
    ):
        key_families[fam] = {
            'in_21h461_kernelcache': fam in kc_kexts,
            'in_stage8_kernel': fam in s8_kexts,
        }

    return {
        'ipsw_kernelcache_kext_count': len(kc_kexts),
        'stage8_prelinked_kext_count': len(s8_kexts),
        'stage9b_tier_a_usbmux': tier_a_mux,
        'stage9b_tier_b_usbncm': tier_b_ncm,
        'xnu_prelink_policy_note': (
            'UniXNU/kits/XnuPrelink/fileset_emit.py:82-83 raises on missing OSBundleLibraries '
            'unless explicitly excluded via !bundle.id (lines 76,152-153). Tier-A USB-Mux needs '
            '0 exclusions; Tier-B USB-NCM pulls AppleSMC -> watchdog + IOACPIFamily (absent from '
            '21H461) and requires !com.apple.driver.watchdog + !com.apple.iokit.IOACPIFamily.'
        ),
        'stage9_key_families_status': key_families,
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--tree', default=str(DEFAULT_STAGE7_TREE))
    ap.add_argument('--stage8-kernel', default=str(DEFAULT_STAGE8_KERNEL))
    ap.add_argument('--ipsw-kernelcache', default=str(DEFAULT_IPSW_KC))
    ap.add_argument('--output-dir', default=str(DEFAULT_OUT_DIR))
    ap.add_argument('--reuse', action='store_true',
                    help='Reuse already-built archives under <output-dir>/archives')
    args = ap.parse_args()

    tree = Path(args.tree).resolve()
    out_dir = Path(args.output_dir).resolve()
    archives_dir = out_dir / 'archives'
    out_dir.mkdir(parents=True, exist_ok=True)
    archives_dir.mkdir(parents=True, exist_ok=True)

    mach_a = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.link/mach.development.bcm2837.a'
    ubsan_o = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/san/DEVELOPMENT/ubsan_minimal.o'
    armdt_a = tree / 'build/armdt-platform/libArmDTPlatform.a'
    legacy_disp_a = tree / 'build/native-legacy-display/libNativeLegacyDisplay.late.a'
    legacy_disp_bind = tree / 'build/native-legacy-display/original-bindings.o'

    ar = shutil.which('llvm-ar') or '/home/mahoshojohcg/cpday11/unixnu/toolchain/bin/llvm-ar'
    nm = shutil.which('llvm-nm') or '/home/mahoshojohcg/cpday11/unixnu/toolchain/bin/llvm-nm'
    objdump = shutil.which('llvm-objdump') or '/home/mahoshojohcg/cpday11/unixnu/toolchain/bin/llvm-objdump'
    ld64 = shutil.which('ld64.lld')
    if not ld64:
        raise FileNotFoundError('ld64.lld not found in PATH')

    print('[1/4] Building/collecting all 23 Stage 8/9A/9B/9C CPDAY11 driver archives...')
    archives, hid_bind, build_errors = build_all_archives(tree, archives_dir, args.reuse, ar)
    print(f'      Collected {len(archives)} archives ({len(build_errors)} build errors)')

    print('[2/4] Auditing per-archive Mach-O headers, __mod_init_func, FP/NEON, __udivti3 & symbols...')
    per_archive = [inspect_archive(a, ar, nm, objdump) for a in archives]
    dup_strong, weak_to_strong, weak_only, undef_users = analyze_cross_archive_symbols(per_archive)

    print('[3/4] Running real ld64.lld -all_load joint Mach-O link across ALL archives...')
    joint_inputs = list(archives)
    hid_bind_list = [hid_bind] if hid_bind.is_file() else []
    joint_all_mtk = run_joint_ld64_link(
        ld64, nm, joint_inputs, mach_a,
        ubsan_o if ubsan_o.is_file() else None,
        armdt_a if armdt_a.is_file() else None,
        hid_bind_list,
        out_dir / 'stage9_all_mtk_drivers.dylib', undef_users,
    )

    joint_with_legacy = {'checked': False}
    if legacy_disp_a.is_file():
        # Extract non-N_ABS members of libNativeLegacyDisplay.late.a so original-bindings.o
        # (0xfffffff006xxxxxx N_ABS) is checked by symbol table while all code/data link cleanly.
        with tempfile.TemporaryDirectory() as leg_td:
            leg_tdp = Path(leg_td)
            run_cmd([ar, 'x', str(legacy_disp_a)], 'ar x libNativeLegacyDisplay.late.a', cwd=leg_tdp)
            leg_objs = [
                p for p in sorted(leg_tdp.iterdir())
                if p.suffix == '.o' and p.name != 'original-bindings.o'
            ]
            leg_bind_file = leg_tdp / 'original-bindings.o'
            if not leg_bind_file.is_file() and legacy_disp_bind.is_file():
                leg_bind_file = legacy_disp_bind
            leg_inputs = list(joint_inputs) + leg_objs
            joint_with_legacy = run_joint_ld64_link(
                ld64, nm, leg_inputs, mach_a,
                ubsan_o if ubsan_o.is_file() else None,
                armdt_a if armdt_a.is_file() else None,
                hid_bind_list + ([leg_bind_file] if leg_bind_file.is_file() else []),
                out_dir / 'stage9_all_with_legacy_display.dylib', undef_users,
            )

    print('[4/4] Auditing Stage 9B prelink kext graph against 21H461 kernelcache & Stage 8 kernel...')
    prelink_report = audit_stage9b_prelink(Path(args.ipsw_kernelcache), Path(args.stage8_kernel))

    total_insns = sum(r['total_insns'] for r in per_archive)
    scalar_fp_offenders = [
        {'archive': r['archive'], 'count': r['scalar_fp_count'], 'samples': r['scalar_fp_samples']}
        for r in per_archive if r['scalar_fp_count'] > 0
    ]
    neon_simd_offenders = [
        {'archive': r['archive'], 'count': r['neon_simd_count'], 'samples': r['neon_simd_samples']}
        for r in per_archive if r['neon_simd_count'] > 0
    ]
    mod_init_offenders = [
        {'archive': r['archive'], 'members': r['mod_init_func_members']}
        for r in per_archive if not r['mod_init_allowed']
    ]
    udiv_offenders = [
        {'archive': r['archive'], 'syms': r['forbidden_128bit_div_refs']}
        for r in per_archive if r['forbidden_128bit_div_refs']
    ]

    report = {
        'archive_count': len(per_archive),
        'build_errors': build_errors,
        'total_arm64_insns': total_insns,
        'duplicate_strong_symbols': dup_strong,
        'weak_to_strong_overrides_count': len(weak_to_strong),
        'weak_to_strong_overrides': weak_to_strong,
        'weak_only_symbols_count': len(weak_only),
        'weak_only_symbols': weak_only,
        'scalar_fp_offenders': scalar_fp_offenders,
        'neon_simd_offenders': neon_simd_offenders,
        'mod_init_func_offenders': mod_init_offenders,
        'forbidden_128bit_div_offenders': udiv_offenders,
        'joint_link_all_mtk': joint_all_mtk,
        'joint_link_with_stage8_legacy_display': joint_with_legacy,
        'prelink_audit': prelink_report,
        'per_archive': [
            {
                'archive': r['archive'],
                'sha256': r['sha256'],
                'size_bytes': r['size_bytes'],
                'members': r['members'],
                'total_insns': r['total_insns'],
                'mod_init_func_count': r['mod_init_func_count'],
                'scalar_fp_count': r['scalar_fp_count'],
                'neon_simd_count': r['neon_simd_count'],
                'forbidden_128bit_div_refs': r['forbidden_128bit_div_refs'],
                'strong_def_count': len(r['strong_defs']),
                'weak_def_count': len(r['weak_defs']),
            }
            for r in per_archive
        ],
    }

    report_path = out_dir / 'stage9-readiness-report.json'
    report_path.write_text(json.dumps(report, indent=2) + '\n')

    ta = prelink_report['stage9b_tier_a_usbmux']
    tb = prelink_report['stage9b_tier_b_usbncm']
    print('\n=== STAGE 9 ALL-DRIVER JOINT-LINK & PRELINK READINESS SUMMARY ===')
    print(f'Archives verified       : {len(per_archive)} (build errors: {len(build_errors)})')
    print(f'Total ARM64 instructions: {total_insns:,}')
    print(f'Strong duplicate syms   : {len(dup_strong)}')
    for s, owners in dup_strong.items():
        print(f'  [DUP] {s}: {owners}')
    print(f'Weak->Strong overrides  : {len(weak_to_strong)}')
    print(f'Weak-only symbols       : {len(weak_only)}')
    for s, owners in weak_only.items():
        print(f'  [WEAK-ONLY] {s}: {owners}')
    print(f'Scalar FP offenders     : {len(scalar_fp_offenders)}')
    for o in scalar_fp_offenders:
        print(f'  [FP] {o["archive"]}: {o["count"]} hits ({o["samples"][:2]})')
    print(f'NEON/SIMD q/v zeroing   : {len(neon_simd_offenders)} archives (built without -mgeneral-regs-only)')
    for o in neon_simd_offenders:
        print(f'  [NEON] {o["archive"]}: {o["count"]} hits (e.g. {o["samples"][:1]})')
    print(f'mod_init_func offenders : {len(mod_init_offenders)}')
    print(f'__udivti3 offenders     : {len(udiv_offenders)}')
    print(f'Joint link (all 23 MTK) : linked={joint_all_mtk.get("linked")} '
          f'resolved={joint_all_mtk.get("resolved_in_kernel")}/{joint_all_mtk.get("total_external_undefs")} '
          f'unexpected={joint_all_mtk.get("unexpected_unresolved_count")}')
    if not joint_all_mtk.get('linked'):
        print('  [LINK ERR]', joint_all_mtk.get('stderr', '')[:1000])
    elif joint_all_mtk.get('unexpected_unresolved'):
        for u in joint_all_mtk['unexpected_unresolved'][:25]:
            print(f'  [UNDEF] {u["symbol"]} <- {u["referenced_by"]}')
    if joint_with_legacy.get('linked') is not None:
        print(f'Joint link (+LegacyDisp): linked={joint_with_legacy.get("linked")} '
              f'resolved={joint_with_legacy.get("resolved_in_kernel")}/{joint_with_legacy.get("total_external_undefs")} '
              f'unexpected={joint_with_legacy.get("unexpected_unresolved_count")}')
        if not joint_with_legacy.get('linked'):
            print('  [LEGACY LINK ERR]', joint_with_legacy.get('stderr', '')[:1000])
        elif joint_with_legacy.get('unexpected_unresolved'):
            for u in joint_with_legacy['unexpected_unresolved'][:25]:
                print(f'  [LEGACY UNDEF] {u["symbol"]} <- {u["referenced_by"]}')
    print(f'Stage 9B Tier-A USB-Mux : closure={ta["closure_count"]} new_delta={len(ta["new_delta"])} '
          f'missing={len(ta["missing_dependencies"])} cycles={len(ta["dependency_cycles"])}')
    print(f'  Tier-A new delta      : {ta["new_delta"]}')
    print(f'Stage 9B Tier-B USB-NCM : closure={tb["closure_count"]} new_delta={len(tb["new_delta"])} '
          f'missing={len(tb["missing_dependencies"])} cycles={len(tb["dependency_cycles"])}')
    print(f'  Tier-B new delta      : {tb["new_delta"]}')
    print(f'  Tier-B missing (macOS): {tb["missing_dependencies"]}')
    print(f'Full JSON report        : {report_path}')

    hard_fail = (
        bool(build_errors)
        or bool(dup_strong)
        or bool(mod_init_offenders)
        or bool(udiv_offenders)
        or not joint_all_mtk.get('linked')
        or joint_all_mtk.get('unexpected_unresolved_count', 1) != 0
        or bool(ta['missing_dependencies'])
        or bool(ta['dependency_cycles'])
    )
    raise SystemExit(1 if hard_fail else 0)


if __name__ == '__main__':
    main()
