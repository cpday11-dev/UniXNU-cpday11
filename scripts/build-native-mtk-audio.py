#!/usr/bin/env python3
"""Audit 21H461 IOAudio2Device ABI and build Coolpad CPDAY11 NativeMtkAudio.

1. Audits com.apple.iokit.IOAudio2Family directly inside the local iPadOS 17.7.11
   (21H461, arm64 non-PAC) prelinked kernel.macho:
   - Locates com.apple.iokit.IOAudio2Family via __PRELINK_INFO,__info
   - Verifies sizeof(IOAudio2Device) == 0xe8 and sizeof(IOAudio2EngineStatus) == 0x28
   - Verifies startIOEngineWithFlags/stopIOEngineWithFlags virtual dispatch to
     startIOEngine (vt+0x548) / stopIOEngine (vt+0x550)
   - Verifies C2/D2 and all 197 __ZTV14IOAudio2Device vtable slots (0..196)
2. Emits and assembles audio2-original-bindings.S -> audio2-original-bindings.o
   (arm64-apple-ios17.0 slide-adjusted jump thunks, zero PAC/BTI).
3. Cross-compiles drivers/NativeMtkAudio/NativeMtkAudio.cpp and NativeMtkAudioInit.cpp
   against XNU's IOPlatformExpert.cpo.json (-Wall -Wextra -Werror), strips
   __DATA,__mod_init_func + globalizes __GLOBAL__sub_I_NativeMtkAudio.cpp ->
   NativeMtkAudio.late.o (verifying __TEXT,__text is byte-identical), and audits
   the compiled __ZTV20NativeMtkAudioDevice vtable (exact 197 slots, 0 shifted slots).
4. Archives libNativeMtkAudio.a (NativeMtkAudio.late.o + audio2-original-bindings.o +
   NativeMtkAudioInit.o), verifies 0 __DATA,__mod_init_func across all outputs, and
   verifies 0 unexpected unresolved symbols against XNU mach.development.bcm2837.a.

Does not prepare XNU, link a kernel, or access any device.
"""
import argparse
import hashlib
import json
from pathlib import Path
import plistlib
import shutil
import struct
import subprocess

COMPONENT = 'NativeMtkAudio'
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

# Verified 21H461 IOAudio2Device C2/D2 addresses (non-vtable).
EXPECTED_C2_ADDR = 0xfffffff004f7c88c
EXPECTED_D2_ADDR = 0xfffffff004f7c8cc
EXPECTED_METACLASS_SIZE_INSN_VA = 0xfffffff004f7c86c  # mov w3, #232 (0x52801d03)
EXPECTED_STATUS_SIZE_INSN_VA = 0xfffffff004f7cb84     # mov w1, #40  (0x52800501)
EXPECTED_START_FLAGS_LDR_VA = 0xfffffff004f7d000      # ldr x8, [x8, #1352] (0xf942a508)
EXPECTED_STOP_FLAGS_LDR_VA = 0xfffffff004f7d044       # ldr x8, [x8, #1360] (0xf942a908)

# Exact slot -> (mangled symbol, optional super alias, expected 21H461 VA) for all
# IOAudio2Device-implemented methods in __ZTV14IOAudio2Device (slots 0..196).
IOAUDIO2_VTABLE_BINDINGS = {
    0:   ('__ZN14IOAudio2DeviceD1Ev', None, 0xfffffff004f7c8d0),
    1:   ('__ZN14IOAudio2DeviceD0Ev', None, 0xfffffff004f7c8d4),
    7:   ('__ZNK14IOAudio2Device12getMetaClassEv', None, 0xfffffff004f7c918),
    14:  ('__ZN14IOAudio2Device4freeEv', '_native_mtk_audio_super_free', 0xfffffff004f7ca88),
    21:  ('__ZN14IOAudio2Device4initEP12OSDictionary', None, 0xfffffff004f7ca44),
    44:  ('__ZN14IOAudio2Device13setPropertiesEP8OSObject', None, 0xfffffff004f7cd68),
    81:  ('__ZN14IOAudio2Device15configureReportEP19IOReportChannelListjPvS2_', None, 0xfffffff004f7d830),
    82:  ('__ZN14IOAudio2Device12updateReportEP19IOReportChannelListjPvS2_', None, 0xfffffff004f7d72c),
    86:  ('__ZN14IOAudio2Device5startEP9IOService', '_native_mtk_audio_super_start', 0xfffffff004f7cb18),
    87:  ('__ZN14IOAudio2Device4stopEP9IOService', '_native_mtk_audio_super_stop', 0xfffffff004f7cd28),
    140: ('__ZN14IOAudio2Device13newUserClientEP4taskPvjP12OSDictionaryPP12IOUserClient', None, 0xfffffff004f7d0ac),
    168: ('__ZNK14IOAudio2Device17isIOEngineRunningEv', None, 0xfffffff004f7ce14),
    169: ('__ZN14IOAudio2Device13startIOEngineEv', '_native_mtk_audio_super_startIOEngine', 0xfffffff004f7ce1c),
    170: ('__ZN14IOAudio2Device12stopIOEngineEv', '_native_mtk_audio_super_stopIOEngine', 0xfffffff004f7cf00),
    171: ('__ZN14IOAudio2Device22startIOEngineWithFlagsEjPy', None, 0xfffffff004f7cfe0),
    172: ('__ZN14IOAudio2Device21stopIOEngineWithFlagsEjPy', None, 0xfffffff004f7d024),
    173: ('__ZN14IOAudio2Device12_ioa2Slot568Eyyyyyy', None, 0xfffffff004f7d068),
    174: ('__ZNK14IOAudio2Device17getIOEngineStatusEv', '_native_mtk_audio_super_getIOEngineStatus', 0xfffffff004f7d094),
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

# Exact slots overridden by NativeMtkAudioDevice in its 197-slot vtable.
EXPECTED_OWNED_SLOTS = sorted([0, 1, 7, 14, 86, 87, 169, 170, 183, 190, 192, 193, 196])

REQUIRED_CSTRINGS = (
    b'IOAudio2Device',
    b'IOAudio2DeviceUserClient',
    b'device UID',
    b'stream ID',
    b'current format',
    b'available formats',
    b'buffer mapping options',
    b'range map',
    b'start int value',
    b'start db value',
    b'integer steps',
    b'db per step',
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
    raise ValueError(f'virtual address 0x{va:016x} not mapped in kernel.macho')


def audit_21h461_ioaudio2(kernelcache_path):
    """Audit com.apple.iokit.IOAudio2Family directly from 21H461 kernel.macho."""
    km = kernelcache_path.read_bytes()
    segs, sects = parse_macho_segments(km, 0)
    require(('__PRELINK_INFO', '__info') in sects, '__PRELINK_INFO,__info missing from kernel.macho')
    _, psize, pfoff = sects[('__PRELINK_INFO', '__info')]
    raw_xml = km[pfoff:pfoff + psize].split(b'\0', 1)[0]
    if not raw_xml.lstrip().startswith(b'<?xml'):
        raw_xml = b'<?xml version="1.0" encoding="UTF-8"?><plist version="1.0">' + raw_xml + b'</plist>'
    plist = plistlib.loads(raw_xml)
    matches = [k for k in plist.get('_PrelinkInfoDictionary', [])
               if k.get('CFBundleIdentifier') == 'com.apple.iokit.IOAudio2Family']
    require(len(matches) == 1, f'expected 1 com.apple.iokit.IOAudio2Family entry, found {len(matches)}')
    kext = matches[0]
    load_va = kext['_PrelinkExecutableLoadAddr']
    kext_foff = va_to_file_offset(segs, load_va)
    _, ksects = parse_macho_segments(km, kext_foff)

    text_va, text_sz, _ = ksects[('__TEXT_EXEC', '__text')]
    text_end = text_va + text_sz
    cstr_va, cstr_sz, _ = ksects[('__TEXT', '__cstring')]
    cstr_foff = va_to_file_offset(segs, cstr_va)
    cstr_blob = km[cstr_foff:cstr_foff + cstr_sz]
    for s in REQUIRED_CSTRINGS:
        require(s in cstr_blob, f'expected IOAudio2Family cstring {s!r} missing')

    const_va, const_sz, _ = ksects[('__DATA_CONST', '__const')]
    const_foff = va_to_file_offset(segs, const_va)
    words = [struct.unpack_from('<Q', km, const_foff + o)[0] for o in range(0, const_sz, 8)]

    # Find __ZTV14IOAudio2Device: [0, 0, slot0..slot196, 0] with slots 168..196 in __TEXT_EXEC.
    vtable_index = None
    for idx in range(0, len(words) - IOAUDIO2_TOTAL_SLOTS - 2):
        if words[idx] != 0 or words[idx + 1] != 0:
            continue
        slots = words[idx + 2:idx + 2 + IOAUDIO2_TOTAL_SLOTS]
        tail = words[idx + 2 + IOAUDIO2_TOTAL_SLOTS]
        if tail != 0:
            continue
        if all(text_va <= slots[s] < text_end for s in range(IOSERVICE_SLOTS, IOAUDIO2_TOTAL_SLOTS)):
            vtable_index = idx
            break
    require(vtable_index is not None, 'could not locate 197-slot __ZTV14IOAudio2Device in __DATA_CONST,__const')

    vtable_va = const_va + vtable_index * 8
    vptr_va = vtable_va + 16
    slots = words[vtable_index + 2:vtable_index + 2 + IOAUDIO2_TOTAL_SLOTS]

    # Verify every IOAudio2Device-owned slot in __ZTV14IOAudio2Device.
    in_kext_slots = [i for i, ptr in enumerate(slots) if text_va <= ptr < text_end]
    expected_in_kext = sorted(IOAUDIO2_VTABLE_BINDINGS.keys())
    require(in_kext_slots == expected_in_kext,
            f'IOAudio2Device vtable override set mismatch: got {in_kext_slots}, expected {expected_in_kext}')

    bindings = {
        '__ZN14IOAudio2DeviceC2EPK11OSMetaClass': EXPECTED_C2_ADDR,
        '__ZN14IOAudio2DeviceD2Ev': EXPECTED_D2_ADDR,
    }
    for slot_idx, (sym, super_alias, expected_va) in sorted(IOAUDIO2_VTABLE_BINDINGS.items()):
        actual_va = slots[slot_idx]
        require(actual_va == expected_va,
                f'slot {slot_idx} ({sym}): got 0x{actual_va:016x}, expected 0x{expected_va:016x}')
        bindings[sym] = actual_va
        if super_alias:
            bindings[super_alias] = actual_va

    # Verify C2 & D2 reside inside IOAudio2Family __TEXT_EXEC,__text.
    require(text_va <= EXPECTED_C2_ADDR < text_end, 'C2 outside IOAudio2Family __text')
    require(text_va <= EXPECTED_D2_ADDR < text_end, 'D2 outside IOAudio2Family __text')

    # Verify key ARM64 instructions encoding ABI invariants directly in kernel.macho.
    def read_insn(va):
        fo = va_to_file_offset(segs, va)
        return struct.unpack_from('<I', km, fo)[0]

    insn_meta_sz = read_insn(EXPECTED_METACLASS_SIZE_INSN_VA)
    require(insn_meta_sz == (0x52800003 | (EXPECTED_IOAUDIO2_SIZE << 5)),
            f'unexpected IOAudio2Device size insn at 0x{EXPECTED_METACLASS_SIZE_INSN_VA:x}: 0x{insn_meta_sz:08x}')
    insn_status_sz = read_insn(EXPECTED_STATUS_SIZE_INSN_VA)
    require(insn_status_sz == (0x52800001 | (EXPECTED_ENGINE_STATUS_SIZE << 5)),
            f'unexpected IOAudio2EngineStatus size insn at 0x{EXPECTED_STATUS_SIZE_INSN_VA:x}: 0x{insn_status_sz:08x}')
    insn_start_flags = read_insn(EXPECTED_START_FLAGS_LDR_VA)
    require(insn_start_flags == (0xf9400108 | ((0x548 // 8) << 10)),
            f'startIOEngineWithFlags does not virtually call slot 0x548: 0x{insn_start_flags:08x}')
    insn_stop_flags = read_insn(EXPECTED_STOP_FLAGS_LDR_VA)
    require(insn_stop_flags == (0xf9400108 | ((0x550 // 8) << 10)),
            f'stopIOEngineWithFlags does not virtually call slot 0x550: 0x{insn_stop_flags:08x}')

    return {
        'kernelcache': str(kernelcache_path),
        'kernelcache_sha256': hashlib.sha256(km).hexdigest(),
        'kext_bundle': kext['CFBundleIdentifier'],
        'kext_version': kext.get('CFBundleVersion', ''),
        'kext_load_va': hex(load_va),
        'kext_text_va': hex(text_va),
        'kext_text_size': hex(text_sz),
        'vtable_va': hex(vtable_va),
        'vptr_va': hex(vptr_va),
        'total_slots': IOAUDIO2_TOTAL_SLOTS,
        'ioservice_slots': IOSERVICE_SLOTS,
        'ioaudio2_added_slots': IOAUDIO2_TOTAL_SLOTS - IOSERVICE_SLOTS,
        'sizeof_IOAudio2Device': EXPECTED_IOAUDIO2_SIZE,
        'sizeof_IOAudio2EngineStatus': EXPECTED_ENGINE_STATUS_SIZE,
        'with_flags_dispatches_to_virtual_engine_ops': True,
        'bindings': bindings,
    }


def emit_bindings_asm(bindings, path):
    """Emit pure arm64 (non-PAC) slide-adjusted jump thunks for 21H461 IOAudio2Device."""
    lines = [
        '// Auto-generated by scripts/build-native-mtk-audio.py from audited 21H461 kernel.macho.',
        '// Non-PAC arm64 jump thunks into prelinked com.apple.iokit.IOAudio2Family:',
        '// target = _vm_kernel_slide + unslid_va.',
        '.macro IOA2_THUNK name, lo0, lo16, lo32, lo48',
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
    for sym, va in sorted(bindings.items()):
        lo0 = va & 0xffff
        lo16 = (va >> 16) & 0xffff
        lo32 = (va >> 32) & 0xffff
        lo48 = (va >> 48) & 0xffff
        lines.append(f'// {sym} @ 0x{va:016x}')
        lines.append(f'IOA2_THUNK {sym}, 0x{lo0:04x}, 0x{lo16:04x}, 0x{lo32:04x}, 0x{lo48:04x}')
    path.write_text('\n'.join(lines) + '\n')


def macho_sections(data):
    """Return {(segname, sectname): (fileoff, size)} from a 64-bit Mach-O object."""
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
        require(at + 8 <= end, f'{label}: truncated load command')
        command, length = struct.unpack_from('<II', data, at)
        require(length >= 8 and at + length <= end, f'{label}: invalid load command size')
        if command == 0x32:  # LC_BUILD_VERSION
            require(length >= 24, f'{label}: truncated build version')
            deployment = struct.unpack_from('<II', data, at + 8)
        at += length
    require(at == end and deployment == (2, 0x110000),
            f'{label}: expected iOS 17.0 deployment (2, 0x110000), got {deployment}')


def audit_compiled_vtable(obj_bytes):
    """Audit __ZTV20NativeMtkAudioDevice relocations in the compiled .o."""
    magic, cpu, subtype, kind, ncmds, scmds = struct.unpack_from('<6I', obj_bytes)
    require((magic, cpu, subtype, kind) == (0xfeedfacf, 0x100000c, 0, 1), 'bad Mach-O')
    at = 32
    symtab = None
    sect_list = []
    for _ in range(ncmds):
        cmd, csz = struct.unpack_from('<II', obj_bytes, at)
        if cmd == 0x2:  # LC_SYMTAB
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
    require(symtab is not None, 'missing LC_SYMTAB')
    symoff, nsyms, stroff, _ = symtab
    symbols = []
    vt_addr = None
    vt_sect_idx = None
    for i in range(nsyms):
        strx, ntype, nsect, ndesc, nval = struct.unpack_from('<IBBHQ', obj_bytes, symoff + i * 16)
        end = obj_bytes.find(b'\0', stroff + strx)
        sname = obj_bytes[stroff + strx:end].decode()
        symbols.append(sname)
        if sname == '__ZTV20NativeMtkAudioDevice':
            vt_addr = nval
            vt_sect_idx = nsect
    require(vt_addr is not None and vt_sect_idx and vt_sect_idx <= len(sect_list),
            '__ZTV20NativeMtkAudioDevice symbol not found')

    _, _, c_addr, c_size, _, reloff, nreloc = sect_list[vt_sect_idx - 1]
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
            f'compiled __ZTV20NativeMtkAudioDevice has {len(slot_syms)} slots, expected {IOAUDIO2_TOTAL_SLOTS}')
    owned = sorted(s for s, name in slot_syms.items() if '20NativeMtkAudioDevice' in name)
    inherited_ioa2 = sorted(s for s, name in slot_syms.items() if '14IOAudio2Device' in name)
    require(owned == EXPECTED_OWNED_SLOTS,
            f'NativeMtkAudioDevice override slots mismatch: got {owned}, expected {EXPECTED_OWNED_SLOTS}')
    # Verify slots 168..196 are ALL either NativeMtkAudioDevice or IOAudio2Device (0 shifted slots!).
    for s in range(IOSERVICE_SLOTS, IOAUDIO2_TOTAL_SLOTS):
        name = slot_syms[s]
        require('20NativeMtkAudioDevice' in name or '14IOAudio2Device' in name,
                f'slot {s} unexpectedly bound to {name}')
    return {
        'total_slots': len(slot_syms),
        'owned_slots': owned,
        'inherited_ioaudio2_slots': inherited_ioa2,
    }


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
    require(replaced, 'recipe file is not present in compiler arguments')
    command += [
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


def check_symbols(nm_tool, archive, mach_archive):
    arch_def, arch_undef = read_nm_symbols(nm_tool, archive)
    required_defs = {
        '_native_mtk_audio_late_probe',
        f'__GLOBAL__sub_I_{COMPONENT}.cpp',
        '__ZN14IOAudio2DeviceC2EPK11OSMetaClass',
        '__ZN14IOAudio2DeviceD2Ev',
        '_native_mtk_audio_super_start',
        '_native_mtk_audio_super_startIOEngine',
        '_native_mtk_audio_super_stopIOEngine',
        '_native_mtk_audio_super_getIOEngineStatus',
    }
    missing = sorted(required_defs - arch_def)
    require(not missing, f'missing required exported symbols in {archive.name}: {missing}')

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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=DEFAULT_STAGE7_TREE,
                        help='prepared XNU tree containing .cache/xnu-work/osfmk')
    parser.add_argument('--recipe', type=Path,
                        help='IOPlatformExpert.cpo.json from the matching XNU build')
    parser.add_argument('--kernelcache', type=Path, default=DEFAULT_KERNELCACHE,
                        help='21H461 prelinked kernel.macho to audit IOAudio2Family ABI')
    parser.add_argument('--mach-archive', type=Path,
                        help='mach.development.bcm2837.a for unresolved symbol verification')
    parser.add_argument('--skip-symbol-check', action='store_true',
                        help='skip unresolved symbol check against mach.a')
    parser.add_argument('--ar', default='', help='archiver executable')
    parser.add_argument('--objcopy', default='', help='llvm-objcopy executable')
    parser.add_argument('--nm', default='', help='llvm-nm executable')
    parser.add_argument('--output-dir', type=Path, required=True,
                        help='new absolute directory; existing outputs are never overwritten')
    args = parser.parse_args()

    tree = args.tree.resolve()
    kernelcache = args.kernelcache.resolve()
    source = REPO / 'drivers' / COMPONENT / (COMPONENT + '.cpp')
    init_source = REPO / 'drivers' / COMPONENT / (COMPONENT + 'Init.cpp')
    header_hw = REPO / 'drivers' / COMPONENT / 'MtkAfeAudio.h'
    header_abi = REPO / 'drivers' / COMPONENT / 'OriginalIOAudio2ABI.h'
    recipe = args.recipe or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    )
    mach_archive = args.mach_archive or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.link/mach.development.bcm2837.a'
    )

    if not args.output_dir.is_absolute() or args.output_dir.exists():
        parser.error('--output-dir must be a new absolute directory')

    # 1. Audit 21H461 com.apple.iokit.IOAudio2Family directly from kernel.macho.
    abi_audit = audit_21h461_ioaudio2(kernelcache)
    record = json.loads(recipe.read_text().strip().rstrip(','))

    out = args.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=False)

    bindings_asm = out / 'audio2-original-bindings.S'
    bindings_obj = out / 'audio2-original-bindings.o'
    destination = out / (COMPONENT + '.o')
    late_destination = out / (COMPONENT + '.late.o')
    init_destination = out / (COMPONENT + 'Init.o')

    # 2. Emit and assemble audio2-original-bindings.o (arm64-apple-ios17.0).
    emit_bindings_asm(abi_audit['bindings'], bindings_asm)
    clang = record['arguments'][0]
    subprocess.run([
        clang, '-target', 'arm64-apple-ios17.0', '-c',
        str(bindings_asm), '-o', str(bindings_obj),
    ], check=True)
    bindings_bytes = bindings_obj.read_bytes()
    verify_object(bindings_bytes, bindings_obj.name)
    require(('__DATA', '__mod_init_func') not in macho_sections(bindings_bytes),
            'audio2-original-bindings.o must not contain __DATA,__mod_init_func')

    # 3. Compile NativeMtkAudio.cpp and NativeMtkAudioInit.cpp (-Wall -Wextra -Werror).
    command = compile_command(record, source, destination, tree)
    init_command = compile_command(record, init_source, init_destination, tree)
    (out / 'compile-command.json').write_text(json.dumps(command, indent=2) + '\n')
    (out / 'init-compile-command.json').write_text(json.dumps(init_command, indent=2) + '\n')

    res = subprocess.run(command, cwd=record['directory'], text=True,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out / 'compile.log').write_text(res.stdout)
    if res.returncode:
        raise SystemExit(res.stdout[-4000:])

    init_res = subprocess.run(init_command, cwd=record['directory'], text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out / 'init-compile.log').write_text(init_res.stdout)
    if init_res.returncode:
        raise SystemExit(init_res.stdout[-4000:])

    raw_obj = destination.read_bytes()
    init_obj = init_destination.read_bytes()
    verify_object(raw_obj, destination.name)
    verify_object(init_obj, init_destination.name)
    require(('__DATA', '__mod_init_func') not in macho_sections(init_obj),
            f'{COMPONENT}Init.o must not contain __DATA,__mod_init_func')

    # 4. Strip __DATA,__mod_init_func and globalize __GLOBAL__sub_I_NativeMtkAudio.cpp.
    objcopy = find_tool(args.objcopy, 'llvm-objcopy', clang)
    subprocess.run([
        objcopy,
        '--remove-section=__DATA,__mod_init_func',
        f'--globalize-symbol=__GLOBAL__sub_I_{COMPONENT}.cpp',
        str(destination),
        str(late_destination),
    ], check=True)

    late_obj = late_destination.read_bytes()
    verify_object(late_obj, late_destination.name)
    raw_secs = macho_sections(raw_obj)
    late_secs = macho_sections(late_obj)
    require(('__DATA', '__mod_init_func') not in late_secs,
            '__DATA,__mod_init_func was not stripped from .late.o')
    raw_text_off, raw_text_sz = raw_secs[('__TEXT', '__text')]
    late_text_off, late_text_sz = late_secs[('__TEXT', '__text')]
    require(raw_obj[raw_text_off:raw_text_off + raw_text_sz] ==
            late_obj[late_text_off:late_text_off + late_text_sz],
            '__TEXT,__text changed during deferred metaclass objcopy')

    # 5. Audit compiled __ZTV20NativeMtkAudioDevice vtable slots.
    vtable_audit = audit_compiled_vtable(late_obj)

    # 6. Archive self-contained libNativeMtkAudio.a (keeping standalone audio2-original-bindings.o too).
    ar_tool = args.ar if args.ar else (shutil.which('llvm-ar') or shutil.which('ar') or 'ar')
    archive = out / ('lib' + COMPONENT + '.a')
    subprocess.run(
        ar_tool.split() + ['rcs', str(archive), str(late_destination), str(bindings_obj), str(init_destination)],
        check=True,
    )

    # 7. Verify 0 unexpected unresolved symbols against XNU mach.a.
    symbol_report = None
    if not args.skip_symbol_check:
        nm_tool = find_tool(args.nm, 'llvm-nm', clang)
        symbol_report = check_symbols(nm_tool, archive, mach_archive)

    abi_summary = dict(abi_audit)
    abi_summary['binding_count'] = len(abi_audit['bindings'])
    abi_summary['bindings'] = {k: hex(v) for k, v in sorted(abi_audit['bindings'].items())}

    report = {
        'component': COMPONENT,
        'sources': {
            'driver': str(source),
            'init': str(init_source),
            'hw_header': str(header_hw),
            'abi_header': str(header_abi),
        },
        'source_sha256': {
            source.name: hashlib.sha256(source.read_bytes()).hexdigest(),
            init_source.name: hashlib.sha256(init_source.read_bytes()).hexdigest(),
            header_hw.name: hashlib.sha256(header_hw.read_bytes()).hexdigest(),
            header_abi.name: hashlib.sha256(header_abi.read_bytes()).hexdigest(),
        },
        'outputs': {
            'archive': str(archive),
            'bindings_object': str(bindings_obj),
            'late_object': str(late_destination),
            'init_object': str(init_destination),
        },
        'output_sha256': {
            archive.name: hashlib.sha256(archive.read_bytes()).hexdigest(),
            bindings_obj.name: hashlib.sha256(bindings_bytes).hexdigest(),
            late_destination.name: hashlib.sha256(late_obj).hexdigest(),
            init_destination.name: hashlib.sha256(init_obj).hexdigest(),
        },
        'abi_audit': abi_summary,
        'vtable_audit': vtable_audit,
        'mod_init_func_count': 0,
        'deferred_init_symbol': f'__GLOBAL__sub_I_{COMPONENT}.cpp',
        'entry_symbol': 'native_mtk_audio_late_probe',
        'target': 'arm64-apple-ios17.0',
        'werror': True,
        'symbol_check': symbol_report,
        'hardware_tested': False,
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
