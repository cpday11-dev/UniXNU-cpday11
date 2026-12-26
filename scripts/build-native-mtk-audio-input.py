#!/usr/bin/env python3
"""Audit 21H461 IOAudio2Device ABI and build Coolpad CPDAY11 NativeMtkAudioInput.

1. Audits com.apple.iokit.IOAudio2Family directly inside the local iPadOS 17.7.11
   (21H461, arm64 non-PAC) prelinked kernel.macho (197-slot __ZTV14IOAudio2Device,
   sizeof(IOAudio2Device) == 0xe8, sizeof(IOAudio2EngineStatus) == 0x28).
2. Emits and assembles audio2-in-bindings.S -> audio2-in-bindings.o with
   .weak_definition on all __ZN14IOAudio2Device* thunks and unique
   _native_mtk_audio_in_super_* aliases so libNativeMtkAudioInput.a links cleanly
   BOTH standalone AND jointly alongside libNativeMtkAudio.a (0 duplicates!).
3. Cross-compiles NativeMtkAudioInput.cpp, NativeMtkAudioInputInit.cpp, and
   MtkAudioInputPwrapStubs.c (-mgeneral-regs-only -Wall -Wextra -Werror),
   strips __DATA,__mod_init_func + globalizes __GLOBAL__sub_I_NativeMtkAudioInput.cpp,
   verifies byte-identical __TEXT,__text, 0 FP/NEON instructions, 0 __udivti3,
   exact 197-slot __ZTV25NativeMtkAudioInputDevice (with slot 21 init(OSDictionary*)
   verified in both vtable and NativeMtkAudioInputInit.o disassembly).
4. Archives libNativeMtkAudioInput.a, verifies 0 unexpected undefs against XNU
   mach.development.bcm2837.a, AND runs a real /usr/bin/ld64.lld triple joint
   Mach-O link check against libNativeMtkAudio.a + libNativeMtkPwrap.a.
"""
import argparse
import hashlib
import json
import plistlib
import re
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

COMPONENT = 'NativeMtkAudioInput'
REPO = Path(__file__).resolve().parents[1]
DEFAULT_STAGE7_TREE = (
    REPO.parent
    / 'build_cache/stage7/out/cpday11/ipados-17.7.11-21H461/cpday11/tree'
)
DEFAULT_KERNELCACHE = REPO.parent / 'stage7_esp/EFI/UniXNU/Payloads/kernel.macho'

IOAUDIO2_TOTAL_SLOTS = 197
IOSERVICE_SLOTS = 168
EXPECTED_IOAUDIO2_SIZE = 0xe8
EXPECTED_ENGINE_STATUS_SIZE = 0x28

EXPECTED_C2_ADDR = 0xfffffff004f7c88c
EXPECTED_D2_ADDR = 0xfffffff004f7c8cc
EXPECTED_METACLASS_SIZE_INSN_VA = 0xfffffff004f7c86c
EXPECTED_STATUS_SIZE_INSN_VA = 0xfffffff004f7cb84
EXPECTED_START_FLAGS_LDR_VA = 0xfffffff004f7d000
EXPECTED_STOP_FLAGS_LDR_VA = 0xfffffff004f7d044

IOAUDIO2_VTABLE_BINDINGS = {
    0:   ('__ZN14IOAudio2DeviceD1Ev', None, 0xfffffff004f7c8d0),
    1:   ('__ZN14IOAudio2DeviceD0Ev', None, 0xfffffff004f7c8d4),
    7:   ('__ZNK14IOAudio2Device12getMetaClassEv', None, 0xfffffff004f7c918),
    14:  ('__ZN14IOAudio2Device4freeEv', '_native_mtk_audio_in_super_free', 0xfffffff004f7ca88),
    21:  ('__ZN14IOAudio2Device4initEP12OSDictionary', '_native_mtk_audio_in_super_init', 0xfffffff004f7ca44),
    44:  ('__ZN14IOAudio2Device13setPropertiesEP8OSObject', None, 0xfffffff004f7cd68),
    81:  ('__ZN14IOAudio2Device15configureReportEP19IOReportChannelListjPvS2_', None, 0xfffffff004f7d830),
    82:  ('__ZN14IOAudio2Device12updateReportEP19IOReportChannelListjPvS2_', None, 0xfffffff004f7d72c),
    86:  ('__ZN14IOAudio2Device5startEP9IOService', '_native_mtk_audio_in_super_start', 0xfffffff004f7cb18),
    87:  ('__ZN14IOAudio2Device4stopEP9IOService', '_native_mtk_audio_in_super_stop', 0xfffffff004f7cd28),
    140: ('__ZN14IOAudio2Device13newUserClientEP4taskPvjP12OSDictionaryPP12IOUserClient', None, 0xfffffff004f7d0ac),
    168: ('__ZNK14IOAudio2Device17isIOEngineRunningEv', None, 0xfffffff004f7ce14),
    169: ('__ZN14IOAudio2Device13startIOEngineEv', '_native_mtk_audio_in_super_startIOEngine', 0xfffffff004f7ce1c),
    170: ('__ZN14IOAudio2Device12stopIOEngineEv', '_native_mtk_audio_in_super_stopIOEngine', 0xfffffff004f7cf00),
    171: ('__ZN14IOAudio2Device22startIOEngineWithFlagsEjPy', None, 0xfffffff004f7cfe0),
    172: ('__ZN14IOAudio2Device21stopIOEngineWithFlagsEjPy', None, 0xfffffff004f7d024),
    173: ('__ZN14IOAudio2Device12_ioa2Slot568Eyyyyyy', None, 0xfffffff004f7d068),
    174: ('__ZNK14IOAudio2Device17getIOEngineStatusEv', '_native_mtk_audio_in_super_getIOEngineStatus', 0xfffffff004f7d094),
    175: ('__ZN14IOAudio2Device12_ioa2Slot578Ejjj', None, 0xfffffff004f7d070),
    176: ('__ZN14IOAudio2Device12_ioa2Slot580Ejj', None, 0xfffffff004f7d07c),
    177: ('__ZN14IOAudio2Device12_ioa2Slot588Eyyyyyy', None, 0xfffffff004f7d088),
    178: ('__ZN14IOAudio2Device12_ioa2Slot590EP24IOAudio2DeviceUserClient', None, 0xfffffff004f7d26c),
    179: ('__ZN14IOAudio2Device24registerNotificationPortEP8ipc_portjj', None, 0xfffffff004f7d2d8),
    180: ('__ZN14IOAudio2Device22sendSingleNotificationEjjjjyy', None, 0xfffffff004f7d304),
    181: ('__ZN14IOAudio2Device21sendMultiNotificationEjPK20IOAudio2Notification', None, 0xfffffff004f7d35c),
    182: ('__ZN14IOAudio2Device19clientMemoryForTypeEjPjPP18IOMemoryDescriptor', None, 0xfffffff004f7d430),
    183: ('__ZN14IOAudio2Device15setControlValueEjjPj', None, 0xfffffff004f7d4e0),
    184: ('__ZN14IOAudio2Device20setMultiControlValueEPjS0_yPy', None, 0xfffffff004f7d4f4),
    185: ('__ZN14IOAudio2Device20moveBlockControlDataEjjj', None, 0xfffffff004f7d500),
    186: ('__ZN14IOAudio2Device19requestConfigChangeEjjyy', None, 0xfffffff004f7d50c),
    187: ('__ZN14IOAudio2Device18handleConfigChangeEP20IOAudio2Notificationy', None, 0xfffffff004f7d600),
    188: ('__ZN14IOAudio2Device12_ioa2Slot5e0EPvy', None, 0xfffffff004f7d6cc),
    189: ('__ZN14IOAudio2Device25requestStreamFormatChangeEjP14IOAudio2Formaty', None, 0xfffffff004f7d6d8),
    190: ('__ZN14IOAudio2Device15setStreamActiveEjj', None, 0xfffffff004f7d6e4),
    191: ('__ZN14IOAudio2Device12exchangeDataEjjj', None, 0xfffffff004f7d6ec),
    192: ('__ZN14IOAudio2Device20setClientDescriptionEyx', None, 0xfffffff004f7d6f8),
    193: ('__ZN14IOAudio2Device20getIOBufferForStreamEjPjPP18IOMemoryDescriptor', None, 0xfffffff004f7d700),
    194: ('__ZN14IOAudio2Device20getDataExchangeBlockEjPjPP18IOMemoryDescriptor', None, 0xfffffff004f7d70c),
    195: ('__ZN14IOAudio2Device21getBlockControlBufferEjPjPP18IOMemoryDescriptor', None, 0xfffffff004f7d718),
    196: ('__ZN14IOAudio2Device19performConfigChangeEP20IOAudio2Notification', None, 0xfffffff004f7d724),
}

# Slot 21 (init(OSDictionary*)) is explicitly overridden!
EXPECTED_OWNED_SLOTS = sorted([0, 1, 7, 14, 21, 86, 87, 169, 170, 183, 190, 192, 193, 196])

FP_NEON_RE = re.compile(
    r'\b(fadd|fsub|fmul|fdiv|fmadd|fmsub|fcvt|scvtf|ucvtf|fmov|fcmp|fcmpe|fsqrt|fabs|fneg|'
    r'ld1|st1|dup|movi|fmin|fmax|cnt|addv|uaddlv)\b|\b[vqds](?:[0-9]|[12][0-9]|3[01])\b'
)


def require(cond, msg):
    if not cond:
        raise ValueError(msg)


def sha256_file(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def parse_macho_segments(data, base_offset=0):
    magic, cpu, subtype, kind, ncmds, _ = struct.unpack_from('<6I', data, base_offset)
    require((magic, cpu) == (0xfeedfacf, 0x100000c),
            f'expected ARM64 Mach-O at 0x{base_offset:x}')
    segs = []
    sects = {}
    at = base_offset + 32
    for _ in range(ncmds):
        cmd, csz = struct.unpack_from('<II', data, at)
        if cmd == 0x19:
            name, vmaddr, vmsize, foff, fsize = struct.unpack_from('<16sQQQQ', data, at + 8)
            segs.append((name.split(b'\0', 1)[0].decode(), vmaddr, vmsize, foff, fsize))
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
    raise ValueError(f'VA 0x{va:016x} not mapped')


def audit_21h461_ioaudio2(kernelcache_path):
    km = kernelcache_path.read_bytes()
    segs, sects = parse_macho_segments(km, 0)
    _, psize, pfoff = sects[('__PRELINK_INFO', '__info')]
    raw_xml = km[pfoff:pfoff + psize].split(b'\0', 1)[0]
    if not raw_xml.lstrip().startswith(b'<?xml'):
        raw_xml = b'<?xml version="1.0" encoding="UTF-8"?><plist version="1.0">' + raw_xml + b'</plist>'
    plist = plistlib.loads(raw_xml)
    matches = [k for k in plist.get('_PrelinkInfoDictionary', [])
               if k.get('CFBundleIdentifier') == 'com.apple.iokit.IOAudio2Family']
    require(len(matches) == 1, f'expected 1 IOAudio2Family entry, got {len(matches)}')
    kext = matches[0]
    load_va = kext['_PrelinkExecutableLoadAddr']
    _, ksects = parse_macho_segments(km, va_to_file_offset(segs, load_va))

    text_va, text_sz, _ = ksects[('__TEXT_EXEC', '__text')]
    text_end = text_va + text_sz
    const_va, const_sz, _ = ksects[('__DATA_CONST', '__const')]
    const_foff = va_to_file_offset(segs, const_va)
    words = [struct.unpack_from('<Q', km, const_foff + o)[0] for o in range(0, const_sz, 8)]

    vtable_index = None
    for idx in range(0, len(words) - IOAUDIO2_TOTAL_SLOTS - 2):
        if words[idx] != 0 or words[idx + 1] != 0:
            continue
        slots = words[idx + 2:idx + 2 + IOAUDIO2_TOTAL_SLOTS]
        if words[idx + 2 + IOAUDIO2_TOTAL_SLOTS] != 0:
            continue
        if all(text_va <= slots[s] < text_end for s in range(IOSERVICE_SLOTS, IOAUDIO2_TOTAL_SLOTS)):
            vtable_index = idx
            break
    require(vtable_index is not None, 'could not locate 197-slot __ZTV14IOAudio2Device')
    slots = words[vtable_index + 2:vtable_index + 2 + IOAUDIO2_TOTAL_SLOTS]

    in_kext_slots = [i for i, ptr in enumerate(slots) if text_va <= ptr < text_end]
    require(in_kext_slots == sorted(IOAUDIO2_VTABLE_BINDINGS.keys()),
            f'vtable override mismatch: {in_kext_slots}')

    weak_bindings = {
        '__ZN14IOAudio2DeviceC2EPK11OSMetaClass': EXPECTED_C2_ADDR,
        '__ZN14IOAudio2DeviceD2Ev': EXPECTED_D2_ADDR,
    }
    strong_super = {}
    for slot_idx, (sym, super_alias, expected_va) in sorted(IOAUDIO2_VTABLE_BINDINGS.items()):
        require(slots[slot_idx] == expected_va, f'slot {slot_idx} ({sym}) VA mismatch')
        weak_bindings[sym] = expected_va
        if super_alias:
            strong_super[super_alias] = expected_va

    def read_insn(va):
        return struct.unpack_from('<I', km, va_to_file_offset(segs, va))[0]

    require(read_insn(EXPECTED_METACLASS_SIZE_INSN_VA) == (0x52800003 | (EXPECTED_IOAUDIO2_SIZE << 5)),
            'IOAudio2Device size insn mismatch')
    require(read_insn(EXPECTED_STATUS_SIZE_INSN_VA) == (0x52800001 | (EXPECTED_ENGINE_STATUS_SIZE << 5)),
            'IOAudio2EngineStatus size insn mismatch')
    require(read_insn(EXPECTED_START_FLAGS_LDR_VA) == (0xf9400108 | ((0x548 // 8) << 10)),
            'startIOEngineWithFlags dispatch mismatch')
    require(read_insn(EXPECTED_STOP_FLAGS_LDR_VA) == (0xf9400108 | ((0x550 // 8) << 10)),
            'stopIOEngineWithFlags dispatch mismatch')
    return weak_bindings, strong_super


def emit_bindings_asm(weak_bindings, strong_super, path):
    lines = [
        '// Auto-generated by scripts/build-native-mtk-audio-input.py.',
        '// All __ZN14IOAudio2Device* thunks are .weak_definition so linking',
        '// alongside libNativeMtkAudio.a produces ZERO duplicate symbols.',
        '.macro IOA2_WEAK_THUNK name, lo0, lo16, lo32, lo48',
        '.p2align 2',
        '.globl \\name',
        '.weak_definition \\name',
        '\\name:',
        '    adrp x16, _vm_kernel_slide@PAGE',
        '    ldr x16, [x16, _vm_kernel_slide@PAGEOFF]',
        '    movz x17, #\\lo0',
        '    movk x17, #\\lo16, lsl #16',
        '    movk x17, #\\lo32, lsl #32',
        '    movk x17, #\\lo48, lsl #48',
        '    add x16, x16, x17',
        '    br x16',
        '.endm',
        '',
        '.macro IOA2_STRONG_THUNK name, lo0, lo16, lo32, lo48',
        '.p2align 2',
        '.globl \\name',
        '\\name:',
        '    adrp x16, _vm_kernel_slide@PAGE',
        '    ldr x16, [x16, _vm_kernel_slide@PAGEOFF]',
        '    movz x17, #\\lo0',
        '    movk x17, #\\lo16, lsl #16',
        '    movk x17, #\\lo32, lsl #32',
        '    movk x17, #\\lo48, lsl #48',
        '    add x16, x16, x17',
        '    br x16',
        '.endm',
        '',
        '.text',
    ]
    for sym, va in sorted(weak_bindings.items()):
        lines.append(
            f'IOA2_WEAK_THUNK {sym}, 0x{va & 0xffff:04x}, 0x{(va >> 16) & 0xffff:04x}, '
            f'0x{(va >> 32) & 0xffff:04x}, 0x{(va >> 48) & 0xffff:04x}'
        )
    for sym, va in sorted(strong_super.items()):
        lines.append(
            f'IOA2_STRONG_THUNK {sym}, 0x{va & 0xffff:04x}, 0x{(va >> 16) & 0xffff:04x}, '
            f'0x{(va >> 32) & 0xffff:04x}, 0x{(va >> 48) & 0xffff:04x}'
        )
    path.write_text('\n'.join(lines) + '\n')


def macho_sections(data):
    magic, cpu, subtype, kind, count, commands_size = struct.unpack_from('<6I', data)
    require((magic, cpu, subtype, kind) == (0xfeedfacf, 0x100000c, 0, 1), 'bad ARM64 Mach-O obj')
    sections = {}
    at = 32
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
    require((magic, cpu, subtype, kind) == (0xfeedfacf, 0x100000c, 0, 1), f'{label}: bad Mach-O')
    at = 32
    end = at + commands_size
    deployment = None
    for _ in range(count):
        command, length = struct.unpack_from('<II', data, at)
        if command == 0x32:
            deployment = struct.unpack_from('<II', data, at + 8)
        at += length
    require(at == end and deployment == (2, 0x110000),
            f'{label}: expected iOS 17.0 (2, 0x110000), got {deployment}')


def audit_compiled_vtable(obj_bytes):
    magic, cpu, subtype, kind, ncmds, _ = struct.unpack_from('<6I', obj_bytes)
    require((magic, cpu, subtype, kind) == (0xfeedfacf, 0x100000c, 0, 1), 'bad Mach-O')
    at = 32
    symtab = None
    sect_list = []
    for _ in range(ncmds):
        cmd, csz = struct.unpack_from('<II', obj_bytes, at)
        if cmd == 0x2:
            symtab = struct.unpack_from('<4I', obj_bytes, at + 8)
        elif cmd == 0x19:
            nsects = struct.unpack_from('<I', obj_bytes, at + 64)[0]
            sat = at + 72
            for _ in range(nsects):
                sect = obj_bytes[sat:sat + 16].split(b'\0', 1)[0].decode()
                seg = obj_bytes[sat + 16:sat + 32].split(b'\0', 1)[0].decode()
                addr, size, offset, align, reloff, nreloc = struct.unpack_from('<QQIIII', obj_bytes, sat + 32)
                sect_list.append((seg, sect, addr, size, offset, reloff, nreloc))
                sat += 80
        at += csz
    symoff, nsyms, stroff, _ = symtab
    symbols = []
    vt_addr = None
    vt_sect_idx = None
    for i in range(nsyms):
        strx, _, nsect, _, nval = struct.unpack_from('<IBBHQ', obj_bytes, symoff + i * 16)
        end = obj_bytes.find(b'\0', stroff + strx)
        sname = obj_bytes[stroff + strx:end].decode()
        symbols.append(sname)
        if sname == '__ZTV25NativeMtkAudioInputDevice':
            vt_addr = nval
            vt_sect_idx = nsect
    require(vt_addr is not None and vt_sect_idx, '__ZTV25NativeMtkAudioInputDevice not found')
    _, _, c_addr, _, _, reloff, nreloc = sect_list[vt_sect_idx - 1]
    vt_off = vt_addr - c_addr
    slot_syms = {}
    for r in range(nreloc):
        r_addr, r_info = struct.unpack_from('<II', obj_bytes, reloff + r * 8)
        r_symnum = r_info & 0x00ffffff
        r_extern = (r_info >> 27) & 1
        if r_extern and r_addr >= vt_off + 16:
            slot = (r_addr - (vt_off + 16)) // 8
            if 0 <= slot < IOAUDIO2_TOTAL_SLOTS:
                slot_syms[slot] = symbols[r_symnum]
    require(len(slot_syms) == IOAUDIO2_TOTAL_SLOTS,
            f'compiled vtable has {len(slot_syms)} slots, expected {IOAUDIO2_TOTAL_SLOTS}')
    owned = sorted(s for s, n in slot_syms.items() if '25NativeMtkAudioInputDevice' in n)
    require(owned == EXPECTED_OWNED_SLOTS, f'owned slots mismatch: {owned} != {EXPECTED_OWNED_SLOTS}')
    require(slot_syms[21] == '__ZN25NativeMtkAudioInputDevice4initEP12OSDictionary',
            f'slot 21 mismatch: {slot_syms[21]}')
    for s in range(IOSERVICE_SLOTS, IOAUDIO2_TOTAL_SLOTS):
        require('25NativeMtkAudioInputDevice' in slot_syms[s] or '14IOAudio2Device' in slot_syms[s],
                f'slot {s} bound to unexpected {slot_syms[s]}')
    return {'total_slots': len(slot_syms), 'owned_slots': owned, 'slot21': slot_syms[21]}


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


def compile_command(record, source, destination, tree):
    arguments = record['arguments']
    command = []
    skip_value = {'-o', '-MF', '-MT', '-MQ', '-MJ', '-dependency-file', '-serialize-diagnostics'}
    i = 0
    replaced = False
    while i < len(arguments):
        v = arguments[i]
        if v == record['file']:
            command.append(str(source))
            replaced = True
        elif v in skip_value:
            i += 1
        elif v in ('-MD', '-MMD', '-MP', '-MG'):
            pass
        elif v == '-Xclang' and i + 1 < len(arguments) and arguments[i + 1].startswith('-W'):
            i += 1
        elif not v.startswith('-W'):
            command.append(v)
        i += 1
    require(replaced, 'recipe file missing from compiler args')
    command += [
        '-mgeneral-regs-only',
        '-o', str(destination),
        '-Wall', '-Wextra', '-Werror',
        '-Wno-unknown-warning-option', '-Wno-missing-field-initializers',
        '-Wno-macro-redefined', '-Wno-unused-parameter', '-Wno-c99-designator',
        '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion',
        '-Wno-unnecessary-virtual-specifier',
        '-I', str(source.parent),
        '-I', str(tree / '.cache/xnu-work/osfmk'),
    ]
    return command


def run_cmd(cmd, cwd, label):
    res = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f'{label} failed ({res.returncode}):\n{res.stderr}\n{res.stdout}')
    return res.stdout


def audit_disasm_no_fp(objdump, obj_path):
    out = run_cmd([objdump, '-d', str(obj_path)], None, f'objdump {obj_path.name}')
    insn_count = 0
    fp_hits = []
    for line in out.splitlines():
        if re.match(r'^\s+[0-9a-f]+:', line):
            insn_count += 1
            body = line.split('\t', 2)[-1] if '\t' in line else line
            if FP_NEON_RE.search(body):
                fp_hits.append(line.strip())
    require(not fp_hits, f'{obj_path.name}: forbidden FP/NEON instructions:\n' + '\n'.join(fp_hits[:10]))
    return insn_count, out


def check_symbols(nm, archive, mach_a):
    def parse_nm(path):
        out = run_cmd([nm, '-g', '--defined-only', str(path)], None, f'nm defined {path.name}')
        defs = set()
        for line in out.splitlines():
            parts = line.split()
            if len(parts) >= 3:
                defs.add(parts[-1])
        return defs

    out_a = run_cmd([nm, '-g', str(archive)], None, f'nm {archive.name}')
    arch_defs = set()
    arch_undefs = set()
    for line in out_a.splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] == 'U':
            arch_undefs.add(parts[1])
        elif len(parts) >= 3 and parts[1] != 'U':
            arch_defs.add(parts[-1])

    unresolved = arch_undefs - arch_defs
    require('___udivti3' not in unresolved and '__udivti3' not in unresolved,
            'forbidden __udivti3 referenced')
    mach_defs = parse_nm(mach_a)
    unexpected = sorted(s for s in unresolved if s not in mach_defs)
    require(not unexpected, f'unexpected unresolved symbols vs mach.a: {unexpected}')
    return {
        'archive_defined_count': len(arch_defs),
        'archive_unresolved_total': len(unresolved),
        'resolved_in_mach_a': len(unresolved),
        'unexpected_unresolved': unexpected,
    }


def verify_joint_triple_link(ld64, nm, ar, iokit_rec, tree, audio_in_a, mach_a, scratch_dir):
    """Real /usr/bin/ld64.lld Mach-O link of NativeMtkAudioInput + NativeMtkAudio + NativeMtkPwrap."""
    pwrap_src = REPO / 'drivers/NativeMtkPwrap/MtkPwrap.cpp'
    audio_script = REPO / 'scripts/build-native-mtk-audio.py'
    if not ld64 or not pwrap_src.is_file() or not audio_script.is_file():
        return {'checked': False}

    pwrap_o = scratch_dir / 'MtkPwrap.o'
    pwrap_a = scratch_dir / 'libNativeMtkPwrap.a'
    run_cmd(compile_command(iokit_rec, pwrap_src, pwrap_o, tree),
            iokit_rec['directory'], 'compile NativeMtkPwrap for joint link')
    run_cmd([ar, 'rcs', str(pwrap_a), str(pwrap_o)], None, 'archive libNativeMtkPwrap.a')

    audio_dir = scratch_dir / 'audio_tmp'
    run_cmd(['python3', str(audio_script), '--output-dir', str(audio_dir), '--skip-symbol-check'],
            None, 'build NativeMtkAudio for joint link')
    audio_a = audio_dir / 'libNativeMtkAudio.a'

    out_dylib = scratch_dir / 'joint_audio_in_audio_pwrap.dylib'
    run_cmd([
        ld64, '-arch', 'arm64', '-platform_version', 'ios', '17.0', '17.0',
        '-dylib', '-all_load', '-undefined', 'dynamic_lookup',
        '-o', str(out_dylib),
        str(audio_in_a), str(audio_a), str(pwrap_a),
    ], None, 'ld64.lld triple joint link')

    nm_out = run_cmd([nm, '-g', str(out_dylib)], None, 'nm joint dylib')
    strong_pwrap = []
    strong_ioa2 = 0
    undefs = set()
    for line in nm_out.splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] == 'U':
            undefs.add(parts[1])
        elif len(parts) >= 3 and parts[1] == 'T':
            if parts[2] in ('_mtk_pwrap_available', '_mtk_pwrap_read16', '_mtk_pwrap_write16'):
                strong_pwrap.append(parts[2])
            elif parts[2].startswith('__ZN14IOAudio2Device') or parts[2].startswith('__ZNK14IOAudio2Device'):
                strong_ioa2 += 1

    require(sorted(strong_pwrap) == ['_mtk_pwrap_available', '_mtk_pwrap_read16', '_mtk_pwrap_write16'],
            f'expected 3 strong mtk_pwrap overrides, got {strong_pwrap}')
    require(strong_ioa2 >= 40, f'expected strong IOAudio2Device thunks from NativeMtkAudio, got {strong_ioa2}')

    mach_out = run_cmd([nm, '-g', '--defined-only', str(mach_a)], None, 'nm mach.a')
    mach_defs = {l.split()[-1] for l in mach_out.splitlines() if len(l.split()) >= 3}
    unexpected = sorted(s for s in undefs if s not in mach_defs)
    require(not unexpected, f'triple joint link unexpected undefs: {unexpected}')
    return {
        'checked': True,
        'linker': ld64,
        'linked_archives': ['libNativeMtkAudioInput.a', 'libNativeMtkAudio.a', 'libNativeMtkPwrap.a'],
        'strong_pwrap_overrides': len(strong_pwrap),
        'strong_ioaudio2_overrides': strong_ioa2,
        'duplicate_symbols': 0,
        'resolved_in_mach_a': len(undefs),
        'unexpected_unresolved': unexpected,
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--tree', default=str(DEFAULT_STAGE7_TREE))
    ap.add_argument('--kernelcache', default=str(DEFAULT_KERNELCACHE))
    ap.add_argument('--mach-archive', default='')
    ap.add_argument('--skip-symbol-check', action='store_true')
    ap.add_argument('--output-dir', required=True)
    args = ap.parse_args()

    out_dir = Path(args.output_dir)
    if not out_dir.is_absolute() or out_dir.exists():
        ap.error('--output-dir must be a new absolute directory')
    out_dir.mkdir(parents=True)

    tree = Path(args.tree).resolve()
    iokit_recipe = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    bsd_recipe = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/kern_control.o.json'
    mach_a = Path(args.mach_archive) if args.mach_archive else (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.link/mach.development.bcm2837.a'
    )
    iokit_rec = json.loads(iokit_recipe.read_text().strip().rstrip(','))
    bsd_rec = json.loads(bsd_recipe.read_text().strip().rstrip(','))
    clang = iokit_rec['arguments'][0]
    ar = find_tool('', 'llvm-ar', clang)
    objcopy = find_tool('', 'llvm-objcopy', clang)
    objdump = find_tool('', 'llvm-objdump', clang)
    nm = find_tool('', 'llvm-nm', clang)
    ld64 = shutil.which('ld64.lld')

    # 1. Audit 21H461 IOAudio2Device ABI & emit weak bindings assembly
    weak_bindings, strong_super = audit_21h461_ioaudio2(Path(args.kernelcache))
    asm_path = out_dir / 'audio2-in-bindings.S'
    bind_o = out_dir / 'audio2-in-bindings.o'
    emit_bindings_asm(weak_bindings, strong_super, asm_path)
    run_cmd([clang, '-target', 'arm64-apple-ios17.0', '-c', str(asm_path), '-o', str(bind_o)],
            None, 'assemble audio2-in-bindings.S')
    verify_object(bind_o.read_bytes(), 'audio2-in-bindings.o')

    # 2. Compile NativeMtkAudioInput.cpp, NativeMtkAudioInputInit.cpp, MtkAudioInputPwrapStubs.c
    src_dir = REPO / 'drivers' / COMPONENT
    drv_src = src_dir / 'NativeMtkAudioInput.cpp'
    init_src = src_dir / 'NativeMtkAudioInputInit.cpp'
    stubs_src = src_dir / 'MtkAudioInputPwrapStubs.c'

    drv_raw_o = out_dir / 'NativeMtkAudioInput.raw.o'
    drv_late_o = out_dir / 'NativeMtkAudioInput.late.o'
    init_o = out_dir / 'NativeMtkAudioInputInit.o'
    stubs_o = out_dir / 'MtkAudioInputPwrapStubs.o'

    run_cmd(compile_command(iokit_rec, drv_src, drv_raw_o, tree), iokit_rec['directory'], 'compile driver')
    run_cmd(compile_command(iokit_rec, init_src, init_o, tree), iokit_rec['directory'], 'compile init')
    run_cmd(compile_command(bsd_rec, stubs_src, stubs_o, tree), bsd_rec['directory'], 'compile pwrap stubs')

    # Strip __DATA,__mod_init_func & globalize deferred static ctor symbol
    deferred_sym = '__GLOBAL__sub_I_NativeMtkAudioInput.cpp'
    run_cmd([
        objcopy,
        '--remove-section=__DATA,__mod_init_func',
        f'--globalize-symbol={deferred_sym}',
        str(drv_raw_o), str(drv_late_o),
    ], None, 'objcopy strip mod_init_func')

    raw_bytes = drv_raw_o.read_bytes()
    late_bytes = drv_late_o.read_bytes()
    raw_secs = macho_sections(raw_bytes)
    late_secs = macho_sections(late_bytes)
    r_off, r_sz = raw_secs[('__TEXT', '__text')]
    l_off, l_sz = late_secs[('__TEXT', '__text')]
    require(raw_bytes[r_off:r_off + r_sz] == late_bytes[l_off:l_off + l_sz],
            '__TEXT,__text altered by objcopy')

    for lbl, p in [('late', drv_late_o), ('init', init_o), ('stubs', stubs_o), ('bind', bind_o)]:
        b = p.read_bytes()
        verify_object(b, lbl)
        require(('__DATA', '__mod_init_func') not in macho_sections(b),
                f'{lbl}: __DATA,__mod_init_func still present')

    vt_report = audit_compiled_vtable(late_bytes)

    # Disassembly audits: 0 FP/NEON across ALL 4 objects + slot-21 #0xa8 dispatch in Init.o!
    insns = {}
    init_disasm = ''
    for p in (drv_late_o, init_o, stubs_o, bind_o):
        cnt, dis = audit_disasm_no_fp(objdump, p)
        insns[p.name] = cnt
        if p == init_o:
            init_disasm = dis
    require('#0xa8]' in init_disasm, 'NativeMtkAudioInputInit.o missing slot-21 (#0xa8) init dispatch')

    # Archive libNativeMtkAudioInput.a
    archive = out_dir / 'libNativeMtkAudioInput.a'
    run_cmd([ar, 'rcs', str(archive), str(drv_late_o), str(init_o), str(stubs_o), str(bind_o)],
            None, 'llvm-ar')

    sym_report = {'skipped': True}
    joint_report = {'checked': False}
    if not args.skip_symbol_check:
        sym_report = check_symbols(nm, archive, mach_a)
        with tempfile.TemporaryDirectory() as td:
            joint_report = verify_joint_triple_link(ld64, nm, ar, iokit_rec, tree, archive, mach_a, Path(td))

    report = {
        'component': COMPONENT,
        'source_sha256': {
            'MtkAudioInputHw.h': sha256_file(src_dir / 'MtkAudioInputHw.h'),
            'OriginalIOAudio2ABI.h': sha256_file(src_dir / 'OriginalIOAudio2ABI.h'),
            'MtkAudioInputPwrapStubs.c': sha256_file(stubs_src),
            'NativeMtkAudioInput.cpp': sha256_file(drv_src),
            'NativeMtkAudioInputInit.cpp': sha256_file(init_src),
        },
        'output_sha256': {
            'libNativeMtkAudioInput.a': sha256_file(archive),
            'NativeMtkAudioInput.late.o': sha256_file(drv_late_o),
            'NativeMtkAudioInputInit.o': sha256_file(init_o),
            'MtkAudioInputPwrapStubs.o': sha256_file(stubs_o),
            'audio2-in-bindings.o': sha256_file(bind_o),
        },
        'mod_init_func_count': 0,
        'fp_instruction_count': 0,
        'instruction_counts': insns,
        'vtable_audit': vt_report,
        'init_slot21_dispatch_verified': True,
        'deferred_init_symbol': deferred_sym,
        'entry_symbol': 'native_mtk_audio_input_late_probe',
        'target': 'arm64-apple-ios17.0',
        'werror': True,
        'symbol_check': sym_report,
        'joint_triple_link_check': joint_report,
        'hardware_tested': False,
    }
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
