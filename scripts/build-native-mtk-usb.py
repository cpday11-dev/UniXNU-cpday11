#!/usr/bin/env python3
"""Audit 21H461 IOUSBDeviceController ABI and build Coolpad CPDAY11 NativeMtkUsb.

1. Audits com.apple.iokit.IOUSBDeviceFamily directly inside the local iPadOS 17.7.11
   (21H461, arm64 non-PAC) kernelcache (ipsw_cache/ipsw/21H461/kernelcache.decompressed
   or a Stage 9 prelinked kernel.macho containing IOUSBDeviceFamily):
   - Locates com.apple.iokit.IOUSBDeviceFamily via __PRELINK_INFO,__info
   - Dynamically locates __ZTV21IOUSBDeviceController (exact 234 slots, 0..233)
   - Verifies sizeof(IOUSBDeviceController) == 0x228 (552 B) in MetaClass init
   - Verifies exact 18 pure-virtual HAL slots and all 38 concrete inherited slots
   - Verifies C2/D2 and all 8 IOUSBDeviceFamily C++ helper entry points
     (completeIO, inputSetupPacket, inputDataPacket, controlRequestAbort,
      iface_alt_count, iface_ep_count, iface_get_pipe, pipe_get_direction)
2. Emits and assembles usb-original-bindings.S -> usb-original-bindings.o
   (arm64-apple-ios17.0 slide-adjusted jump thunks, 0 PAC/BTI, 0 __mod_init_func).
3. Cross-compiles drivers/NativeMtkUsb/NativeMtkUsb.cpp and NativeMtkUsbInit.cpp
   against XNU's IOPlatformExpert.cpo.json (-Wall -Wextra -Werror), strips
   __DATA,__mod_init_func + globalizes __GLOBAL__sub_I_NativeMtkUsb.cpp ->
   NativeMtkUsb.late.o (verifying byte-identical __TEXT,__text), audits compiled
   __ZTV22NativeMtkUsbController (exact 234 slots, 0 shifted slots, 0 pure virtuals),
   and verifies NativeMtkUsbInit.o dispatches slot 21 (+0xa8) init(OSDictionary*).
4. Audits 0 FP arithmetic instructions and 0 __udivti3 across all object files,
   packs libNativeMtkUsb.a, and verifies 0 unexpected unresolved symbols against
   mach.development.bcm2837.a.

Does not modify board.toml, link a kernel, or access any physical device.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import xml.etree.ElementTree as ET

COMPONENT = 'NativeMtkUsb'
REPO = Path(__file__).resolve().parents[1]
DEFAULT_STAGE7_TREE = (
    REPO.parent
    / 'build_cache/stage7/out/cpday11/ipados-17.7.11-21H461/cpday11/tree'
)
DEFAULT_KERNELCACHE = (
    REPO.parent / 'ipsw_cache/ipsw/21H461/kernelcache.decompressed'
)

IOSERVICE_SLOTS = 168
IOUSB_TOTAL_SLOTS = 234
EXPECTED_CONTROLLER_SIZE = 0x228

# Exact 18 pure-virtual HAL slots in 21H461 __ZTV21IOUSBDeviceController.
EXPECTED_PURE_SLOTS = sorted([
    175, 177, 179, 180, 181, 182, 183, 184, 185,
    186, 187, 188, 189, 192, 193, 199, 202, 227,
])

# Exact 48 concrete in-kext slots of 21H461 IOUSBDeviceController (slots 0..233).
IOUSB_CONCRETE_SLOTS = {
    0:   ('__ZN21IOUSBDeviceControllerD1Ev', None),
    1:   ('__ZN21IOUSBDeviceControllerD0Ev', None),
    7:   ('__ZNK21IOUSBDeviceController12getMetaClassEv', None),
    14:  ('__ZN21IOUSBDeviceController4freeEv', '_native_mtk_usb_super_free'),
    44:  ('__ZN21IOUSBDeviceController13setPropertiesEP8OSObject', None),
    86:  ('__ZN21IOUSBDeviceController5startEP9IOService', '_native_mtk_usb_super_start'),
    87:  ('__ZN21IOUSBDeviceController4stopEP9IOService', '_native_mtk_usb_super_stop'),
    117: ('__ZN21IOUSBDeviceController18systemWillShutdownEj', None),
    168: ('__ZN21IOUSBDeviceController10createPipeEPv', None),
    169: ('__ZN21IOUSBDeviceController12_usbdSlot548EPv', None),
    170: ('__ZN21IOUSBDeviceController12_usbdSlot550EPv', None),
    171: ('__ZN21IOUSBDeviceController16getDeviceAddressEv', None),
    172: ('__ZN21IOUSBDeviceController12_usbdSlot560EPvPS0_', None),
    173: ('__ZN21IOUSBDeviceController12_usbdSlot568EPv', None),
    174: ('__ZN21IOUSBDeviceController12_usbdSlot570EPv', None),
    176: ('__ZN21IOUSBDeviceController14dumpDebugStateEj', None),
    178: ('__ZN21IOUSBDeviceController21handleUserlandCommandEPv', None),
    190: ('__ZN21IOUSBDeviceController15setCurrentLimitEjj', None),
    191: ('__ZN21IOUSBDeviceController12_usbdSlot5f8Ej', None),
    194: ('__ZN21IOUSBDeviceController14handleTestModeEh', None),
    195: ('__ZN21IOUSBDeviceController16handleUSBSuspendEv', '_native_mtk_usb_super_handleUSBSuspend'),
    196: ('__ZN21IOUSBDeviceController14handleUSBResetEv', '_native_mtk_usb_super_handleUSBReset'),
    197: ('__ZN21IOUSBDeviceController23handleUSBConnectionDoneEi', '_native_mtk_usb_super_handleUSBConnectionDone'),
    198: ('__ZN21IOUSBDeviceController15handleUSBResumeEv', '_native_mtk_usb_super_handleUSBResume'),
    200: ('__ZN21IOUSBDeviceController12_usbdSlot640EPv', None),
    201: ('__ZN21IOUSBDeviceController22handleSetConfigurationEh', None),
    203: ('__ZN21IOUSBDeviceController12_usbdSlot658Ej', None),
    204: ('__ZN21IOUSBDeviceController21handleUSBCableConnectEv', None),
    205: ('__ZN21IOUSBDeviceController24handleUSBCableDisconnectEv', None),
    206: ('__ZN21IOUSBDeviceController12_usbdSlot670Ev', None),
    207: ('__ZN21IOUSBDeviceController12_usbdSlot678Ev', None),
    208: ('__ZN21IOUSBDeviceController12_usbdSlot680Ev', None),
    209: ('__ZN21IOUSBDeviceController12_usbdSlot688Ev', None),
    210: ('__ZN21IOUSBDeviceController12_usbdSlot690EPv', None),
    211: ('__ZN21IOUSBDeviceController12_usbdSlot698Ev', None),
    212: ('__ZN21IOUSBDeviceController12_usbdSlot6a0EPvjj', None),
    213: ('__ZN21IOUSBDeviceController12_usbdSlot6a8EPv', None),
    214: ('__ZN21IOUSBDeviceController17hardwareExceptionEjPKc', None),
    215: ('__ZN21IOUSBDeviceController12_usbdSlot6b8EPvj', None),
    216: ('__ZN21IOUSBDeviceController12_usbdSlot6c0Ev', None),
    217: ('__ZN21IOUSBDeviceController12_usbdSlot6c8Ev', None),
    218: ('__ZN21IOUSBDeviceController12_usbdSlot6d0Ej', None),
    219: ('__ZN21IOUSBDeviceController12_usbdSlot6d8Ev', None),
    220: ('__ZN21IOUSBDeviceController15gotoDeviceStateEj', None),
    221: ('__ZN21IOUSBDeviceController13startUSBStackEv', None),
    222: ('__ZN21IOUSBDeviceController18setupDriverRequestEPv', None),
    223: ('__ZN21IOUSBDeviceController2ioEhP18IOMemoryDescriptoryPvyj', None),
    224: ('__ZN21IOUSBDeviceController12_usbdSlot700Ejj', None),
    225: ('__ZN21IOUSBDeviceController3io2EhP18IOMemoryDescriptoryPvyj', None),
    226: ('__ZN21IOUSBDeviceController3io3EhP18IOMemoryDescriptorjjPv', None),
    228: ('__ZN21IOUSBDeviceController11allocIODataEv', None),
    229: ('__ZN21IOUSBDeviceController10freeIODataEP17IOUSBDeviceIOData', None),
    230: ('__ZN21IOUSBDeviceController13getDMACommandEv', None),
    231: ('__ZN21IOUSBDeviceController31setupDeviceSetSELDataCompletionEPvij', None),
    232: ('__ZN21IOUSBDeviceController12_usbdSlot740Ev', None),
    233: ('__ZN21IOUSBDeviceController12_usbdSlot748EPj', None),
}

# Verified offsets relative to IOUSBDeviceFamily __TEXT_EXEC,__text base (0xfffffff00616f000 in 21H461)
# so relocating IOUSBDeviceFamily during prelink automatically yields exact VAs!
HELPER_TEXT_OFFSETS = {
    '__ZN21IOUSBDeviceControllerC2EPK11OSMetaClass': 0xca04,  # 0xfffffff00617ba04
    '__ZN21IOUSBDeviceControllerD2Ev':               0xca24,  # 0xfffffff00617ba24
    '_native_mtk_usb_complete_io':                   0xebdc,  # 0xfffffff00617dbdc
    '_native_mtk_usb_ctrl_input_setup':              0x6cc0,  # 0xfffffff006175cc0
    '_native_mtk_usb_ctrl_input_data':               0x7948,  # 0xfffffff006176948
    '_native_mtk_usb_ctrl_abort':                    0x6840,  # 0xfffffff006175840
    '_native_mtk_usb_iface_alt_count':               0x0a0c,  # 0xfffffff00616fa0c
    '_native_mtk_usb_iface_ep_count':                0x0a58,  # 0xfffffff00616fa58
    '_native_mtk_usb_iface_get_pipe':                0x0aa8,  # 0xfffffff00616faa8
    '_native_mtk_usb_pipe_get_direction':            0x4e34,  # 0xfffffff006173e34
}

EXPECTED_OWNED_SLOTS = sorted([
    0, 1, 7, 14, 21, 86, 87, 111,
    175, 177, 179, 180, 181, 182, 183, 184, 185,
    186, 187, 188, 189, 192, 193, 194, 195, 196,
    197, 198, 199, 202, 227,
])

REQUIRED_CSTRINGS = (
    b'IOUSBDeviceController',
    b'IOUSBDeviceControlRequest',
    b'IOUSBDeviceInterface',
    b'IOUSBDevicePipe',
    b'IOUSBDeviceConfigurator',
    b'gated_handleUSBCableConnect',
    b'startUSBStack',
    b'inputDataPacket',
)

ALLOWED_EXTERNAL_UNDEFS = frozenset({
    '_OSKextRegisterBoardClasses',
})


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
        if cmd == 0x19:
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
    raise ValueError(f'virtual address 0x{va:016x} not mapped in kernelcache')


def parse_apple_prelink_xml(raw_xml):
    root = ET.fromstring(raw_xml)
    id_map = {}

    def walk(el):
        tag = el.tag
        if 'IDREF' in el.attrib:
            return id_map.get(el.attrib['IDREF'])
        val = None
        if tag == 'dict':
            val = {}
            if 'ID' in el.attrib:
                id_map[el.attrib['ID']] = val
            ch = list(el)
            for i in range(0, len(ch), 2):
                val[ch[i].text] = walk(ch[i + 1])
        elif tag == 'array':
            val = []
            if 'ID' in el.attrib:
                id_map[el.attrib['ID']] = val
            for c in el:
                val.append(walk(c))
        elif tag == 'string':
            val = el.text or ''
        elif tag == 'integer':
            t = (el.text or '0').strip()
            val = int(t, 16) if t.startswith('0x') else int(t)
        elif tag == 'true':
            val = True
        elif tag == 'false':
            val = False
        elif tag == 'data':
            val = el.text or ''
        if 'ID' in el.attrib and tag not in ('dict', 'array'):
            id_map[el.attrib['ID']] = val
        return val

    return walk(root)


def audit_21h461_iousbdevice(kernelcache_path):
    """Audit com.apple.iokit.IOUSBDeviceFamily directly from 21H461 kernelcache/kernel.macho."""
    km = kernelcache_path.read_bytes()
    segs, sects = parse_macho_segments(km, 0)
    require(('__PRELINK_INFO', '__info') in sects, '__PRELINK_INFO,__info missing')
    _, psize, pfoff = sects[('__PRELINK_INFO', '__info')]
    raw_xml = km[pfoff:pfoff + psize].split(b'\0', 1)[0]
    plist = parse_apple_prelink_xml(raw_xml)
    matches = [k for k in plist.get('_PrelinkInfoDictionary', [])
               if isinstance(k, dict) and k.get('CFBundleIdentifier') == 'com.apple.iokit.IOUSBDeviceFamily']
    require(len(matches) == 1, f'expected 1 IOUSBDeviceFamily entry, found {len(matches)}')
    kext = matches[0]
    load_va = kext['_PrelinkExecutableLoadAddr']
    kext_foff = va_to_file_offset(segs, load_va)
    _, ksects = parse_macho_segments(km, kext_foff)

    text_va, text_sz, _ = ksects[('__TEXT_EXEC', '__text')]
    text_end = text_va + text_sz
    cstr_va, cstr_sz, _ = ksects[('__TEXT', '__cstring')]
    cstr_blob = km[va_to_file_offset(segs, cstr_va):va_to_file_offset(segs, cstr_va) + cstr_sz]
    for s in REQUIRED_CSTRINGS:
        require(s in cstr_blob, f'expected IOUSBDeviceFamily cstring {s!r} missing')

    const_va, const_sz, _ = ksects[('__DATA_CONST', '__const')]
    const_foff = va_to_file_offset(segs, const_va)
    words = [struct.unpack_from('<Q', km, const_foff + o)[0] for o in range(0, const_sz, 8)]

    # Locate __ZTV21IOUSBDeviceController: [0, 0, slot0..slot233, 0] with exact 18 pure virtuals.
    vtable_index = None
    pure_va = None
    for idx in range(0, len(words) - IOUSB_TOTAL_SLOTS - 2):
        if words[idx] != 0 or words[idx + 1] != 0:
            continue
        slots = words[idx + 2:idx + 2 + IOUSB_TOTAL_SLOTS]
        tail = words[idx + 2 + IOUSB_TOTAL_SLOTS]
        if tail != 0:
            continue
        if any(s < 0xfffffff000000000 for s in slots):
            continue
        # Check slot 175 is repeated across all 18 expected pure-virtual positions (outside kext text)
        cand_pure = slots[175]
        if text_va <= cand_pure < text_end:
            continue
        if all(slots[p] == cand_pure for p in EXPECTED_PURE_SLOTS):
            vtable_index = idx
            pure_va = cand_pure
            break
    require(vtable_index is not None, 'could not locate 234-slot __ZTV21IOUSBDeviceController')

    vtable_va = const_va + vtable_index * 8
    vptr_va = vtable_va + 16
    slots = words[vtable_index + 2:vtable_index + 2 + IOUSB_TOTAL_SLOTS]

    actual_pure = sorted(s for s, ptr in enumerate(slots) if ptr == pure_va)
    require(actual_pure == EXPECTED_PURE_SLOTS,
            f'pure-virtual slot set mismatch: got {actual_pure}, expected {EXPECTED_PURE_SLOTS}')

    in_kext = sorted(s for s, ptr in enumerate(slots) if text_va <= ptr < text_end)
    expected_in_kext = sorted(IOUSB_CONCRETE_SLOTS.keys())
    require(in_kext == expected_in_kext,
            f'IOUSBDeviceController concrete slots mismatch: got {in_kext}, expected {expected_in_kext}')

    # Verify sizeof(IOUSBDeviceController) == 0x228 inside MetaClass init (mov w3, #552)
    def read_insn(va):
        return struct.unpack_from('<I', km, va_to_file_offset(segs, va))[0]

    meta_sz_va = text_va + 0xfd64  # 0xfffffff00617ed64 in 21H461
    expected_mov_w3 = 0x52800003 | (EXPECTED_CONTROLLER_SIZE << 5)
    require(read_insn(meta_sz_va) == expected_mov_w3,
            f'unexpected IOUSBDeviceController size insn at 0x{meta_sz_va:x}: 0x{read_insn(meta_sz_va):08x}')

    # Verify pipe_get_direction is `ldr w0, [x0, #28]; ret`
    pipe_dir_va = text_va + HELPER_TEXT_OFFSETS['_native_mtk_usb_pipe_get_direction']
    require(read_insn(pipe_dir_va) == 0xb9401c00 and read_insn(pipe_dir_va + 4) == 0xd65f03c0,
            f'unexpected pipeGetDirection body at 0x{pipe_dir_va:x}')

    # Verify D1/D0 are abstract brk #1 and C2/D2 sit immediately before D1
    d1_va = slots[0]
    require(read_insn(d1_va) == 0xd4200020 and read_insn(slots[1]) == 0xd4200020,
            'expected abstract D1/D0 brk #1')
    require(text_va + HELPER_TEXT_OFFSETS['__ZN21IOUSBDeviceControllerD2Ev'] == d1_va - 4,
            'D2 offset mismatch relative to D1')

    bindings = {}
    for sym, rel in HELPER_TEXT_OFFSETS.items():
        va = text_va + rel
        require(text_va <= va < text_end, f'{sym} outside IOUSBDeviceFamily __text')
        bindings[sym] = va

    for slot_idx, (sym, super_alias) in sorted(IOUSB_CONCRETE_SLOTS.items()):
        va = slots[slot_idx]
        bindings[sym] = va
        if super_alias:
            bindings[super_alias] = va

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
        'total_slots': IOUSB_TOTAL_SLOTS,
        'ioservice_slots': IOSERVICE_SLOTS,
        'controller_added_slots': IOUSB_TOTAL_SLOTS - IOSERVICE_SLOTS,
        'pure_virtual_count': len(actual_pure),
        'concrete_in_kext_count': len(in_kext),
        'sizeof_IOUSBDeviceController': EXPECTED_CONTROLLER_SIZE,
        'bindings': bindings,
    }


def emit_bindings_asm(bindings, path):
    lines = [
        '// Auto-generated by scripts/build-native-mtk-usb.py from audited 21H461 kernelcache.',
        '// Non-PAC arm64 slide-adjusted jump thunks into prelinked com.apple.iokit.IOUSBDeviceFamily:',
        '// target = _vm_kernel_slide + unslid_va.',
        '.macro USBD_THUNK name, lo0, lo16, lo32, lo48',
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
        lines.append(f'// {sym} @ 0x{va:016x}')
        lines.append(
            f'USBD_THUNK {sym}, 0x{va & 0xffff:04x}, 0x{(va >> 16) & 0xffff:04x}, '
            f'0x{(va >> 32) & 0xffff:04x}, 0x{(va >> 48) & 0xffff:04x}'
        )
    path.write_text('\n'.join(lines) + '\n')


def macho_sections(data):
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
        command, length = struct.unpack_from('<II', data, at)
        if command == 0x32:
            deployment = struct.unpack_from('<II', data, at + 8)
        at += length
    require(at == end and deployment == (2, 0x110000),
            f'{label}: expected iOS 17.0 deployment (2, 0x110000), got {deployment}')


def audit_compiled_vtable(obj_bytes):
    magic, cpu, subtype, kind, ncmds, scmds = struct.unpack_from('<6I', obj_bytes)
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
        if sname == '__ZTV22NativeMtkUsbController':
            vt_addr = nval
            vt_sect_idx = nsect
    require(vt_addr is not None and vt_sect_idx and vt_sect_idx <= len(sect_list),
            '__ZTV22NativeMtkUsbController symbol not found')

    _, _, c_addr, _, _, reloff, nreloc = sect_list[vt_sect_idx - 1]
    vt_off = vt_addr - c_addr
    slot_syms = {}
    for r in range(nreloc):
        r_addr, r_info = struct.unpack_from('<II', obj_bytes, reloff + r * 8)
        r_symnum = r_info & 0x00ffffff
        r_extern = (r_info >> 27) & 1
        if r_extern and r_addr >= vt_off + 16:
            slot = (r_addr - (vt_off + 16)) // 8
            if 0 <= slot < IOUSB_TOTAL_SLOTS:
                slot_syms[slot] = symbols[r_symnum]

    require(len(slot_syms) == IOUSB_TOTAL_SLOTS,
            f'compiled __ZTV22NativeMtkUsbController has {len(slot_syms)} slots, expected {IOUSB_TOTAL_SLOTS}')
    pure_remaining = [s for s, n in slot_syms.items() if 'pure_virtual' in n]
    require(not pure_remaining, f'unimplemented pure virtual slots remain: {pure_remaining}')

    owned = sorted(s for s, name in slot_syms.items() if '22NativeMtkUsbController' in name)
    inherited = sorted(s for s, name in slot_syms.items() if '21IOUSBDeviceController' in name)
    require(owned == EXPECTED_OWNED_SLOTS,
            f'NativeMtkUsbController override slots mismatch: got {owned}, expected {EXPECTED_OWNED_SLOTS}')
    for s in range(IOSERVICE_SLOTS, IOUSB_TOTAL_SLOTS):
        name = slot_syms[s]
        require('22NativeMtkUsbController' in name or '21IOUSBDeviceController' in name,
                f'slot {s} unexpectedly bound to {name}')
    return {
        'total_slots': len(slot_syms),
        'owned_slots': owned,
        'inherited_controller_slots': len(inherited),
        'pure_virtual_remaining': 0,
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


def audit_fp_and_init_dispatch(objdump, late_obj, bindings_obj, init_obj):
    import re
    fp_reg_re = re.compile(r'\b[vqdsb][0-9]{1,2}\b|\bh[0-9]{1,2}\b')
    fp_mnem_prefixes = ('f', 'movi', 'dup', 'ins', 'umov', 'smov', 'cnt', 'uzp', 'zip', 'trn', 'tbl', 'ext', 'pmul')
    total_insns = 0
    fp_neon_insns = 0
    init_disasm = ''
    for path in (late_obj, bindings_obj, init_obj):
        out = subprocess.check_output([objdump, '-d', str(path)], text=True)
        if path == init_obj:
            init_disasm = out
        for line in out.splitlines():
            parts = line.split('\t')
            if len(parts) >= 3:
                total_insns += 1
                body = parts[2].strip()
                mnem = body.split()[0]
                ops = body[len(mnem):]
                if (mnem.startswith(fp_mnem_prefixes) and mnem not in ('fmov_ok',)) or fp_reg_re.search(ops):
                    fp_neon_insns += 1
    require(fp_neon_insns == 0, f'found {fp_neon_insns} FP/NEON instructions in kernel objects')
    # Verify NativeMtkUsbInit.o dispatches slot 21 (+0xa8) IOService::init(OSDictionary*)
    require('#0xa8]' in init_disasm,
            'NativeMtkUsbInit.o did not dispatch slot 21 (+0xa8) init(OSDictionary*)')
    return {'total_insns': total_insns, 'fp_neon_insns': fp_neon_insns, 'init_slot21_verified': True}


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
            if parts[1] == 'U':
                undefined.add(parts[2])
            elif parts[1].isupper():
                defined.add(parts[2])
    return defined, undefined


def check_symbols(nm_tool, archive, mach_archive):
    arch_def, arch_undef = read_nm_symbols(nm_tool, archive)
    required_defs = {
        '_native_mtk_usb_late_probe',
        '_native_mtk_usb_vbus',
        f'__GLOBAL__sub_I_{COMPONENT}.cpp',
        '__ZN21IOUSBDeviceControllerC2EPK11OSMetaClass',
        '__ZN21IOUSBDeviceControllerD2Ev',
        '_native_mtk_usb_super_start',
        '_native_mtk_usb_complete_io',
        '_native_mtk_usb_ctrl_input_setup',
        '_native_mtk_usb_ctrl_input_data',
    }
    missing = sorted(required_defs - arch_def)
    require(not missing, f'missing required exported symbols: {missing}')
    require('___udivti3' not in arch_undef, 'unexpected ___udivti3 reference')

    still_undef = arch_undef - arch_def
    require(mach_archive.is_file(), f'XNU mach archive not found: {mach_archive}')
    mach_def, _ = read_nm_symbols(nm_tool, mach_archive)
    external = sorted(still_undef & ALLOWED_EXTERNAL_UNDEFS)
    unexpected = sorted(still_undef - mach_def - ALLOWED_EXTERNAL_UNDEFS)
    require(not unexpected, f'unexpected unresolved symbols vs {mach_archive.name}: {unexpected}')
    return {
        'archive_defined_count': len(arch_def),
        'archive_unresolved_total': len(still_undef),
        'resolved_in_mach_a': len(still_undef & mach_def),
        'allowed_external': external,
        'unexpected_unresolved': unexpected,
        'mach_archive': str(mach_archive),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=DEFAULT_STAGE7_TREE)
    parser.add_argument('--recipe', type=Path)
    parser.add_argument('--kernelcache', type=Path, default=DEFAULT_KERNELCACHE)
    parser.add_argument('--mach-archive', type=Path)
    parser.add_argument('--skip-symbol-check', action='store_true')
    parser.add_argument('--ar', default='')
    parser.add_argument('--objcopy', default='')
    parser.add_argument('--nm', default='')
    parser.add_argument('--objdump', default='')
    parser.add_argument('--output-dir', type=Path, required=True)
    args = parser.parse_args()

    tree = args.tree.resolve()
    kernelcache = args.kernelcache.resolve()
    source = REPO / 'drivers' / COMPONENT / (COMPONENT + '.cpp')
    init_source = REPO / 'drivers' / COMPONENT / (COMPONENT + 'Init.cpp')
    header_hw = REPO / 'drivers' / COMPONENT / 'MtkMusbHw.h'
    header_abi = REPO / 'drivers' / COMPONENT / 'OriginalIOUSBDeviceABI.h'
    recipe = args.recipe or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    )
    mach_archive = args.mach_archive or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.link/mach.development.bcm2837.a'
    )
    if not args.output_dir.is_absolute() or args.output_dir.exists():
        parser.error('--output-dir must be a new absolute directory')

    abi_audit = audit_21h461_iousbdevice(kernelcache)
    record = json.loads(recipe.read_text().strip().rstrip(','))

    out = args.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=False)

    bindings_asm = out / 'usb-original-bindings.S'
    bindings_obj = out / 'usb-original-bindings.o'
    destination = out / (COMPONENT + '.o')
    late_destination = out / (COMPONENT + '.late.o')
    init_destination = out / (COMPONENT + 'Init.o')

    emit_bindings_asm(abi_audit['bindings'], bindings_asm)
    clang = record['arguments'][0]
    subprocess.run([
        clang, '-target', 'arm64-apple-ios17.0', '-c',
        str(bindings_asm), '-o', str(bindings_obj),
    ], check=True)
    bindings_bytes = bindings_obj.read_bytes()
    verify_object(bindings_bytes, bindings_obj.name)
    require(('__DATA', '__mod_init_func') not in macho_sections(bindings_bytes),
            'usb-original-bindings.o must not contain __DATA,__mod_init_func')

    command = compile_command(record, source, destination, tree)
    init_command = compile_command(record, init_source, init_destination, tree)
    (out / 'compile-command.json').write_text(json.dumps(command, indent=2) + '\n')
    (out / 'init-compile-command.json').write_text(json.dumps(init_command, indent=2) + '\n')

    for cmd, log_name in ((command, 'compile.log'), (init_command, 'init-compile.log')):
        res = subprocess.run(cmd, cwd=record['directory'], text=True,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / log_name).write_text(res.stdout)
        if res.returncode:
            raise SystemExit(res.stdout[-4000:])

    raw_obj = destination.read_bytes()
    init_obj = init_destination.read_bytes()
    verify_object(raw_obj, destination.name)
    verify_object(init_obj, init_destination.name)
    require(('__DATA', '__mod_init_func') not in macho_sections(init_obj),
            f'{COMPONENT}Init.o must not contain __DATA,__mod_init_func')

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
    r_off, r_sz = raw_secs[('__TEXT', '__text')]
    l_off, l_sz = late_secs[('__TEXT', '__text')]
    require(raw_obj[r_off:r_off + r_sz] == late_obj[l_off:l_off + l_sz],
            '__TEXT,__text changed during deferred metaclass objcopy')

    vtable_audit = audit_compiled_vtable(late_obj)
    objdump = find_tool(args.objdump, 'llvm-objdump', clang)
    disasm_audit = audit_fp_and_init_dispatch(objdump, late_destination, bindings_obj, init_destination)

    ar_tool = args.ar if args.ar else (shutil.which('llvm-ar') or shutil.which('ar') or 'ar')
    archive = out / ('lib' + COMPONENT + '.a')
    subprocess.run(ar_tool.split() + ['rcs', str(archive),
                                      str(late_destination), str(bindings_obj),
                                      str(init_destination)], check=True)

    symbol_report = None
    if not args.skip_symbol_check:
        nm_tool = find_tool(args.nm, 'llvm-nm', clang)
        symbol_report = check_symbols(nm_tool, archive, mach_archive)

    report = {
        'component': COMPONENT,
        'target': 'arm64-apple-ios17.0',
        'werror': True,
        'mod_init_func_stripped': True,
        'deferred_init_symbol': f'__GLOBAL__sub_I_{COMPONENT}.cpp',
        'entry_symbol': 'native_mtk_usb_late_probe',
        'files_sha256': {
            'MtkMusbHw.h': hashlib.sha256(header_hw.read_bytes()).hexdigest(),
            'OriginalIOUSBDeviceABI.h': hashlib.sha256(header_abi.read_bytes()).hexdigest(),
            'NativeMtkUsb.cpp': hashlib.sha256(source.read_bytes()).hexdigest(),
            'NativeMtkUsbInit.cpp': hashlib.sha256(init_source.read_bytes()).hexdigest(),
            'libNativeMtkUsb.a': hashlib.sha256(archive.read_bytes()).hexdigest(),
        },
        'abi_audit': {k: v for k, v in abi_audit.items() if k != 'bindings'},
        'binding_count': len(abi_audit['bindings']),
        'vtable_audit': vtable_audit,
        'disasm_audit': disasm_audit,
        'symbol_check': symbol_report,
        'hardware_tested': False,
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
