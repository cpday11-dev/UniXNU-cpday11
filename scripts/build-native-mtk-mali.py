#!/usr/bin/env python3
"""Audit 21H461 IOAcceleratorES ABI and compile Coolpad CPDAY11 NativeMtkMali.

1. Audits com.apple.iokit.IOGPUFamily's IOAcceleratorES directly inside the local
   iPadOS 17.7.11 (21H461, arm64 non-PAC) prelinked kernel.macho:
   - Locates com.apple.iokit.IOGPUFamily via __PRELINK_INFO,__info
   - Verifies sizeof(IOAcceleratorES) == 136 (0x88) in both MetaClass ctor & D0
   - Verifies unique 168-slot __ZTV15IOAcceleratorES with diff == [0, 1, 7]
     (0 operational overrides beyond IOService)
   - Verifies C2/C1 chain to IOService::C2 and D2/D1 chain to IOService::D2
2. Emits and assembles mali-accel-bindings.S -> mali-accel-bindings.o
   (arm64-apple-ios17.0 non-PAC _vm_kernel_slide jump thunks, 0 __mod_init_func).
3. Cross-compiles drivers/NativeMtkMali/{NativeMtkMali,NativeMtkMaliAccel,
   NativeMtkMaliInit}.cpp against XNU's IOPlatformExpert.cpo.json
   (-Wall -Wextra -Werror), strips __DATA,__mod_init_func + globalizes
   __GLOBAL__sub_I_NativeMtkMali{,Accel}.cpp -> .late.o (verifying byte-identical
   __TEXT,__text).
4. Audits all 3 compiled vtables:
   - __ZTV20NativeMtkMaliService     (168 slots, exact owned overrides)
   - __ZTV24NativeMtkMaliAccelerator (168 slots, exact owned overrides)
   - __ZTV23NativeMtkMaliUserClient  (186 slots, exact owned overrides)
5. Audits 0 ARM64 FP arithmetic instructions across ALL 4 objects via llvm-objdump.
6. Archives self-contained libNativeMtkMali.a, verifies 0 __DATA,__mod_init_func,
   and verifies 0 unexpected unresolved symbols against mach.development.bcm2837.a.

Does not prepare XNU, link a kernel, or access any physical device.
"""
import argparse
import hashlib
import json
from pathlib import Path
import plistlib
import re
import shutil
import struct
import subprocess

COMPONENT = 'NativeMtkMali'
REPO = Path(__file__).resolve().parents[1]
DEFAULT_STAGE7_TREE = (
    REPO.parent
    / 'build_cache/stage7/out/cpday11/ipados-17.7.11-21H461/cpday11/tree'
)
DEFAULT_KERNELCACHE = REPO.parent / 'stage7_esp/EFI/UniXNU/Payloads/kernel.macho'

IOSERVICE_SLOTS = 168
IOUSERCLIENT_SLOTS = 186
EXPECTED_IOACCEL_ES_SIZE = 0x88  # 136 bytes

# Audited 21H461 com.apple.iokit.IOGPUFamily IOAcceleratorES addresses.
EXPECTED_IOACCEL_VPTR = 0xfffffff005d439a0
EXPECTED_IOACCEL_METACLASS = 0xfffffff006aeb688
EXPECTED_IOACCEL_C2 = 0xfffffff004bd3b20
EXPECTED_IOACCEL_C1_ALIAS = 0xfffffff004bd3b40
EXPECTED_IOACCEL_D2 = 0xfffffff004bd3b60
EXPECTED_IOACCEL_D1 = 0xfffffff004bd3b64
EXPECTED_IOACCEL_D0 = 0xfffffff004bd3b68
EXPECTED_IOACCEL_GET_METACLASS = 0xfffffff004bd3bac
EXPECTED_METACLASS_SIZE_INSN_VA = 0xfffffff004bd3b00  # mov w3, #0x88 (0x52801103)
EXPECTED_D0_SIZE_INSN_VA = 0xfffffff004bd3b88         # mov w2, #0x88 (0x52801102)

# Expected owned vtable override slots for all 3 classes (0 shifted slots!).
EXPECTED_SERVICE_OWNED_SLOTS = [0, 1, 7, 14, 21, 86, 87]
EXPECTED_ACCEL_OWNED_SLOTS = [0, 1, 7, 14, 21, 86, 87, 140]
EXPECTED_CLIENT_OWNED_SLOTS = [0, 1, 7, 14, 86, 87, 168, 170, 172, 173, 178]

ALLOWED_EXTERNAL_UNDEFS = frozenset({
    '_mtk_pwrap_available',
    '_mtk_pwrap_read16',
    '_mtk_pwrap_write16',
    '_OSKextRegisterBoardClasses',
})

# ARM64 floating-point & NEON/SIMD instructions forbidden in XNU EL1 kernel drivers.
FP_ARITH_RE = re.compile(
    r'^\s*[0-9a-f]+:\s+[0-9a-f]{8}\s+'
    r'(?:(fadd|fsub|fmul|fnmul|fdiv|fmadd|fmsub|fnmadd|fnmsub|fmax|fmin|fmaxnm|fminnm|'
    r'fsqrt|fabs|fneg|fcmp|fcmpe|fccmp|fccmpe|fcsel|fcvt\w*|frint\w*|scvtf|ucvtf|fmov|'
    r'fmla|fmls|frecp\w*|frsq\w*)\b|'
    r'\S+\s+[^\n;]*\b[qvds]\d+(?:\.\d+[bhsd])?\b)',
    re.IGNORECASE,
)


def require(cond, msg):
    if not cond:
        raise ValueError(msg)


def parse_macho_image(data, base_offset=0):
    magic, cpu, subtype, kind, ncmds, scmds = struct.unpack_from('<6I', data, base_offset)
    require((magic, cpu) == (0xfeedfacf, 0x100000c),
            f'expected ARM64 Mach-O at 0x{base_offset:x}, got magic=0x{magic:x} cpu=0x{cpu:x}')
    segs = []
    sects = {}
    symtab = None
    at = base_offset + 32
    for _ in range(ncmds):
        cmd, csz = struct.unpack_from('<II', data, at)
        if cmd == 0x19:  # LC_SEGMENT_64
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
        elif cmd == 0x2:  # LC_SYMTAB
            symtab = struct.unpack_from('<4I', data, at + 8)
        at += csz
    return segs, sects, symtab


def va_to_file_offset(segs, va):
    for _, vmaddr, _, foff, fsize in segs:
        if vmaddr <= va < vmaddr + fsize:
            return foff + (va - vmaddr)
    raise ValueError(f'virtual address 0x{va:016x} not mapped in kernel.macho')


def decode_adrp(pc, word):
    imm = ((word >> 5) & 0x7ffff) * 4 + ((word >> 29) & 3)
    if imm & (1 << 20):
        imm -= 1 << 21
    return (pc & ~4095) + (imm << 12)


def audit_21h461_ioaccelerator_es(kernelcache_path):
    """Audit com.apple.iokit.IOGPUFamily IOAcceleratorES directly from 21H461 kernel.macho."""
    km = kernelcache_path.read_bytes()
    segs, sects, ksymtab = parse_macho_image(km, 0)
    require(ksymtab is not None, 'LC_SYMTAB missing from kernel.macho')
    require(('__PRELINK_INFO', '__info') in sects, '__PRELINK_INFO,__info missing from kernel.macho')

    def read_va(va, n):
        fo = va_to_file_offset(segs, va)
        return km[fo:fo + n]

    def decode_branch(pc):
        w = struct.unpack('<I', read_va(pc, 4))[0]
        require((w & 0x7c000000) == 0x14000000, f'not a direct branch at 0x{pc:x}: 0x{w:08x}')
        imm = w & 0x3ffffff
        if imm & (1 << 25):
            imm -= 1 << 26
        return pc + 4 * imm

    def decode_import_stub(stub):
        a, b, c = struct.unpack('<3I', read_va(stub, 12))
        require((a & 0x9f00001f) == 0x90000010 and (b & 0xffc003ff) == 0xf9400210 and c == 0xd61f0200,
                f'unexpected ARM64 import stub at 0x{stub:x}')
        ptr_va = decode_adrp(stub, a) + ((b >> 10) & 4095) * 8
        return struct.unpack('<Q', read_va(ptr_va, 8))[0]

    # Resolve IOService baseline exports from kernel symtab.
    symoff, nsyms, stroff, _ = ksymtab
    kexports = {}
    wanted = {'__ZTV9IOService', '__ZN9IOServiceC2EPK11OSMetaClass', '__ZN9IOServiceD2Ev'}
    for i in range(nsyms):
        strx, ntype, _, _, nval = struct.unpack_from('<IBBHQ', km, symoff + i * 16)
        if nval and (ntype & 0x0e) == 0x0e:
            end = km.find(b'\0', stroff + strx)
            sname = km[stroff + strx:end].decode('ascii', 'replace')
            if sname in wanted:
                kexports[sname] = nval
    require(wanted <= set(kexports.keys()), f'missing IOService exports in kernel.macho: {wanted - set(kexports)}')

    # Locate com.apple.iokit.IOGPUFamily in __PRELINK_INFO,__info.
    _, psize, pfoff = sects[('__PRELINK_INFO', '__info')]
    raw_xml = km[pfoff:pfoff + psize].split(b'\0', 1)[0]
    if not raw_xml.lstrip().startswith(b'<?xml'):
        raw_xml = b'<?xml version="1.0" encoding="UTF-8"?><plist version="1.0">' + raw_xml + b'</plist>'
    plist = plistlib.loads(raw_xml)
    matches = [k for k in plist.get('_PrelinkInfoDictionary', [])
               if k.get('CFBundleIdentifier') == 'com.apple.iokit.IOGPUFamily']
    require(len(matches) == 1, f'expected 1 com.apple.iokit.IOGPUFamily entry, found {len(matches)}')
    kext = matches[0]
    load_va = kext['_PrelinkExecutableLoadAddr']
    _, ksects, _ = parse_macho_image(km, va_to_file_offset(segs, load_va))

    text_va, text_sz, _ = ksects[('__TEXT_EXEC', '__text')]
    text_end = text_va + text_sz
    cstr_va, cstr_sz, _ = ksects[('__TEXT', '__cstring')]
    cstr_blob = read_va(cstr_va, cstr_sz)
    require(b'IOAcceleratorES\0' in cstr_blob, 'IOAcceleratorES cstring missing from IOGPUFamily')

    const_va, const_sz, _ = ksects[('__DATA_CONST', '__const')]
    const_blob = read_va(const_va, const_sz)
    base_vt = struct.unpack('<168Q', read_va(kexports['__ZTV9IOService'] + 16, IOSERVICE_SLOTS * 8))

    # Locate unique 168-slot IOService-derived vtable with diff == [0, 1, 7] (0 operational overrides).
    found_vtables = []
    for off in range(0, const_sz - IOSERVICE_SLOTS * 8 - 16, 8):
        v = struct.unpack_from('<168Q', const_blob, off)
        if v[2:7] != base_vt[2:7]:
            continue
        diff = [j for j, (a, b) in enumerate(zip(base_vt, v)) if a != b]
        if diff == [0, 1, 7]:
            found_vtables.append((const_va + off, v))
    require(len(found_vtables) == 1,
            f'expected unique 168-slot IOAcceleratorES vtable, found {len(found_vtables)}')

    vptr_va, vslots = found_vtables[0]
    d1_va, d0_va, get_mc_va = vslots[0], vslots[1], vslots[7]
    require(vptr_va == EXPECTED_IOACCEL_VPTR, f'vptr mismatch: {hex(vptr_va)}')
    require(d1_va == EXPECTED_IOACCEL_D1, f'D1 mismatch: {hex(d1_va)}')
    require(d0_va == EXPECTED_IOACCEL_D0, f'D0 mismatch: {hex(d0_va)}')
    require(get_mc_va == EXPECTED_IOACCEL_GET_METACLASS, f'getMetaClass mismatch: {hex(get_mc_va)}')

    # Verify getMetaClass returns EXPECTED_IOACCEL_METACLASS.
    gm_a, gm_b, gm_c = struct.unpack('<3I', read_va(get_mc_va, 12))
    require((gm_a & 0x9f00001f) == 0x90000000 and (gm_b & 0xffc003ff) == 0x91000000 and gm_c == 0xd65f03c0,
            'unexpected IOAcceleratorES::getMetaClass body')
    mc_va = decode_adrp(get_mc_va, gm_a) + ((gm_b >> 10) & 4095)
    require(mc_va == EXPECTED_IOACCEL_METACLASS, f'gMetaClass mismatch: {hex(mc_va)}')

    # Verify both C2/C1 constructors call IOService::C2 and install vptr_va.
    code = read_va(text_va, text_sz)
    ctors = []
    for i in range(0, text_sz - 12, 4):
        pc = text_va + i
        w0, w1, w2 = struct.unpack_from('<3I', code, i)
        if (w0 & 0x9f00001f) == 0x90000008 and (w1 & 0xffc003ff) == 0x91000108 and w2 == 0xf9000008:
            if decode_adrp(pc, w0) + ((w1 >> 10) & 4095) == vptr_va:
                start = pc - 12
                cw = struct.unpack('<8I', read_va(start, 32))
                require(cw[0] == 0xa9bf7bfd and cw[1] == 0x910003fd and
                        cw[6] == 0xa8c17bfd and cw[7] == 0xd65f03c0,
                        f'unexpected constructor prolog/epilog at 0x{start:x}')
                require(decode_import_stub(decode_branch(start + 8)) == kexports['__ZN9IOServiceC2EPK11OSMetaClass'],
                        f'constructor at 0x{start:x} does not call IOService::C2')
                ctors.append(start)
    require(ctors == [EXPECTED_IOACCEL_C2, EXPECTED_IOACCEL_C1_ALIAS],
            f'unexpected IOAcceleratorES constructors: {[hex(x) for x in ctors]}')

    # Verify D2 (0xfffffff004bd3b60) and D1 (0xfffffff004bd3b64) both chain directly to IOService::D2.
    require(decode_import_stub(decode_branch(EXPECTED_IOACCEL_D2)) == kexports['__ZN9IOServiceD2Ev'],
            'IOAcceleratorES::D2 does not chain to IOService::D2')
    require(decode_import_stub(decode_branch(EXPECTED_IOACCEL_D1)) == kexports['__ZN9IOServiceD2Ev'],
            'IOAcceleratorES::D1 does not chain to IOService::D2')

    # Verify sizeof(IOAcceleratorES) == 0x88 (136 B) in both MetaClass ctor and D0 delete.
    insn_mc_sz = struct.unpack('<I', read_va(EXPECTED_METACLASS_SIZE_INSN_VA, 4))[0]
    require(insn_mc_sz == (0x52800003 | (EXPECTED_IOACCEL_ES_SIZE << 5)),
            f'unexpected MetaClass size insn: 0x{insn_mc_sz:08x}')
    insn_d0_sz = struct.unpack('<I', read_va(EXPECTED_D0_SIZE_INSN_VA, 4))[0]
    require(insn_d0_sz == (0x52800002 | (EXPECTED_IOACCEL_ES_SIZE << 5)),
            f'unexpected D0 delete size insn: 0x{insn_d0_sz:08x}')

    bindings = {
        '__ZN15IOAcceleratorESC2EPK11OSMetaClass': EXPECTED_IOACCEL_C2,
        '__ZN15IOAcceleratorESD2Ev': EXPECTED_IOACCEL_D2,
        '__ZN15IOAcceleratorESD1Ev': EXPECTED_IOACCEL_D1,
        '__ZN15IOAcceleratorESD0Ev': EXPECTED_IOACCEL_D0,
        '__ZNK15IOAcceleratorES12getMetaClassEv': EXPECTED_IOACCEL_GET_METACLASS,
    }
    for sym, va in bindings.items():
        require(text_va <= va < text_end, f'{sym} @ 0x{va:x} outside IOGPUFamily __text')

    return {
        'kernelcache': str(kernelcache_path),
        'kernelcache_sha256': hashlib.sha256(km).hexdigest(),
        'kext_bundle': kext['CFBundleIdentifier'],
        'kext_version': kext.get('CFBundleVersion', ''),
        'kext_load_va': hex(load_va),
        'kext_text_va': hex(text_va),
        'kext_text_size': hex(text_sz),
        'vptr_va': hex(vptr_va),
        'metaclass_va': hex(mc_va),
        'sizeof_IOAcceleratorES': EXPECTED_IOACCEL_ES_SIZE,
        'total_slots': IOSERVICE_SLOTS,
        'operational_overrides': [],
        'metadata_overrides': [0, 1, 7],
        'bindings': bindings,
    }


def emit_bindings_asm(bindings, path):
    """Emit pure arm64 (non-PAC) slide-adjusted jump thunks for 21H461 IOAcceleratorES."""
    lines = [
        '// Auto-generated by scripts/build-native-mtk-mali.py from audited 21H461 kernel.macho.',
        '// Non-PAC arm64 jump thunks into prelinked com.apple.iokit.IOGPUFamily:',
        '// target = _vm_kernel_slide + unslid_va.',
        '.macro MALI_ACCEL_THUNK name, lo0, lo16, lo32, lo48',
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
        lines.append(
            f'MALI_ACCEL_THUNK {sym}, 0x{lo0:04x}, 0x{lo16:04x}, 0x{lo32:04x}, 0x{lo48:04x}'
        )
    path.write_text('\n'.join(lines) + '\n')


def macho_sections(data):
    """Return {(segname, sectname): (fileoff, size)} from a 64-bit ARM64 Mach-O object."""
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
        if command == 0x32:
            require(length >= 24, f'{label}: truncated LC_BUILD_VERSION')
            deployment = struct.unpack_from('<II', data, at + 8)
        at += length
    require(at == end and deployment == (2, 0x110000),
            f'{label}: expected iOS 17.0 deployment (2, 0x110000), got {deployment}')


def audit_compiled_vtable(obj_bytes, vtable_sym, class_token, expected_total_slots, expected_owned):
    """Audit vtable slot count and exact override indices in a compiled Mach-O .o."""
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
    require(symtab is not None, 'missing LC_SYMTAB')
    symoff, nsyms, stroff, _ = symtab
    symbols = []
    vt_addr = None
    vt_sect_idx = None
    vt_next_addr = None
    sect_syms = []
    for i in range(nsyms):
        strx, ntype, nsect, ndesc, nval = struct.unpack_from('<IBBHQ', obj_bytes, symoff + i * 16)
        end = obj_bytes.find(b'\0', stroff + strx)
        sname = obj_bytes[stroff + strx:end].decode()
        symbols.append(sname)
        if sname == vtable_sym:
            vt_addr = nval
            vt_sect_idx = nsect
        if nsect:
            sect_syms.append((nsect, nval, sname))
    require(vt_addr is not None and vt_sect_idx and vt_sect_idx <= len(sect_list),
            f'{vtable_sym} symbol not found')

    _, _, c_addr, c_size, _, reloff, nreloc = sect_list[vt_sect_idx - 1]
    higher = sorted(v for ns, v, _ in sect_syms if ns == vt_sect_idx and v > vt_addr)
    vt_end_addr = higher[0] if higher else (c_addr + c_size)
    vt_total_bytes = vt_end_addr - vt_addr
    vt_off = vt_addr - c_addr
    vt_rel_end = vt_end_addr - c_addr

    slot_syms = {}
    for r in range(nreloc):
        r_addr, r_info = struct.unpack_from('<II', obj_bytes, reloff + r * 8)
        r_symnum = r_info & 0x00ffffff
        r_extern = (r_info >> 27) & 1
        if r_extern and (vt_off + 16) <= r_addr < vt_rel_end:
            slot = (r_addr - (vt_off + 16)) // 8
            slot_syms[slot] = symbols[r_symnum]

    require(len(slot_syms) == expected_total_slots,
            f'{vtable_sym}: compiled {len(slot_syms)} slots (size={vt_total_bytes}B), expected {expected_total_slots}')
    require(max(slot_syms.keys()) == expected_total_slots - 1,
            f'{vtable_sym}: max slot {max(slot_syms.keys())} != {expected_total_slots - 1}')
    owned = sorted(s for s, name in slot_syms.items() if class_token in name)
    require(owned == expected_owned,
            f'{vtable_sym} override slots mismatch: got {owned}, expected {expected_owned}')
    return {
        'vtable': vtable_sym,
        'total_slots': len(slot_syms),
        'owned_slots': owned,
        'owned_methods': {str(s): slot_syms[s] for s in owned},
    }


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
    raise FileNotFoundError(f'required tool not found among {candidates}')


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


def audit_zero_fp_arith(objdump_tool, obj_path):
    """Disassemble __TEXT,__text and verify 0 ARM64 FP arithmetic instructions."""
    out = subprocess.check_output(
        [objdump_tool, '-d', '--section=__text', str(obj_path)],
        text=True, stderr=subprocess.STDOUT,
    )
    hits = [line.strip() for line in out.splitlines() if FP_ARITH_RE.match(line)]
    require(not hits, f'{obj_path.name}: found {len(hits)} FP arithmetic insns: {hits[:5]}')
    insn_count = sum(1 for line in out.splitlines() if re.match(r'^\s*[0-9a-f]+:\s+[0-9a-f]{8}\s+', line))
    require(insn_count > 0, f'{obj_path.name}: disassembly matched 0 instructions in __TEXT,__text')
    return {'object': obj_path.name, 'text_insns': insn_count, 'fp_arith_insns': 0}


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
        '_native_mtk_mali_late_probe',
        '_native_mtk_mali_allocate',
        '_native_mtk_mali_accel_allocate',
        '_native_mtk_mali_accel_set_super_metaclass',
        '_native_mtk_mali_stage',
        '_native_mtk_mali_stats',
        '_native_mtk_mali_accel_stats',
        f'__GLOBAL__sub_I_{COMPONENT}.cpp',
        f'__GLOBAL__sub_I_{COMPONENT}Accel.cpp',
        '__ZN15IOAcceleratorESC2EPK11OSMetaClass',
        '__ZN15IOAcceleratorESD2Ev',
        '__ZN15IOAcceleratorESD1Ev',
        '__ZN15IOAcceleratorESD0Ev',
        '__ZNK15IOAcceleratorES12getMetaClassEv',
    }
    missing_defs = sorted(required_defs - arch_def)
    require(not missing_defs, f'missing required exported symbols in {archive.name}: {missing_defs}')
    still_undef = arch_undef - arch_def
    require(mach_archive.is_file(), f'XNU mach archive not found: {mach_archive}')
    mach_def, _ = read_nm_symbols(nm_tool, mach_archive)
    external_undef = sorted(still_undef - mach_def)
    unexpected = sorted(set(external_undef) - ALLOWED_EXTERNAL_UNDEFS)
    require(not unexpected, f'unexpected unresolved symbols vs {mach_archive.name}: {unexpected}')
    return {
        'archive_defined_count': len(arch_def),
        'archive_unresolved_total': len(still_undef),
        'resolved_in_mach_a': len(still_undef & mach_def),
        'external_unresolved': external_undef,
        'unexpected_unresolved': unexpected,
        'mach_archive': str(mach_archive),
    }


def strip_mod_init(objcopy, src_obj, dst_obj, sub_i_sym):
    subprocess.run([
        objcopy,
        '--remove-section=__DATA,__mod_init_func',
        f'--globalize-symbol={sub_i_sym}',
        str(src_obj),
        str(dst_obj),
    ], check=True)
    raw = src_obj.read_bytes()
    late = dst_obj.read_bytes()
    verify_object(late, dst_obj.name)
    rsecs = macho_sections(raw)
    lsecs = macho_sections(late)
    require(('__DATA', '__mod_init_func') not in lsecs,
            f'__DATA,__mod_init_func was not stripped from {dst_obj.name}')
    rt_off, rt_sz = rsecs[('__TEXT', '__text')]
    lt_off, lt_sz = lsecs[('__TEXT', '__text')]
    require(raw[rt_off:rt_off + rt_sz] == late[lt_off:lt_off + lt_sz],
            f'__TEXT,__text changed during deferred metaclass objcopy for {dst_obj.name}')
    return late


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=DEFAULT_STAGE7_TREE,
                        help='prepared XNU tree containing .cache/xnu-work/osfmk')
    parser.add_argument('--recipe', type=Path,
                        help='IOPlatformExpert.cpo.json from the matching XNU build')
    parser.add_argument('--kernelcache', type=Path, default=DEFAULT_KERNELCACHE,
                        help='21H461 prelinked kernel.macho to audit IOAcceleratorES ABI')
    parser.add_argument('--mach-archive', type=Path,
                        help='mach.development.bcm2837.a for unresolved symbol verification')
    parser.add_argument('--skip-symbol-check', action='store_true',
                        help='skip unresolved symbol check against mach.a')
    parser.add_argument('--ar', default='', help='archiver executable')
    parser.add_argument('--objcopy', default='', help='llvm-objcopy executable')
    parser.add_argument('--objdump', default='', help='llvm-objdump executable')
    parser.add_argument('--nm', default='', help='nm executable')
    parser.add_argument('--output-dir', type=Path, required=True,
                        help='absolute output directory')
    parser.add_argument('--force', action='store_true',
                        help='allow overwriting an existing output directory')
    args = parser.parse_args()

    tree = args.tree.resolve()
    kernelcache = args.kernelcache.resolve()
    drv_dir = REPO / 'drivers' / COMPONENT
    source = drv_dir / (COMPONENT + '.cpp')
    accel_source = drv_dir / (COMPONENT + 'Accel.cpp')
    init_source = drv_dir / (COMPONENT + 'Init.cpp')
    hw_header = drv_dir / 'MtkMaliHw.h'
    abi_header = drv_dir / 'MtkMaliAbi.h'
    es_header = drv_dir / 'OriginalIOAcceleratorESABI.h'

    recipe = (args.recipe or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
    )).resolve()
    mach_archive = (args.mach_archive or (
        tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.link/mach.development.bcm2837.a'
    )).resolve()

    # 1. Audit 21H461 com.apple.iokit.IOGPUFamily IOAcceleratorES directly from kernel.macho.
    abi_audit = audit_21h461_ioaccelerator_es(kernelcache)
    record = json.loads(recipe.read_text().strip().rstrip(','))

    if not args.output_dir.is_absolute():
        parser.error('--output-dir must be an absolute path')
    if args.output_dir.exists() and not args.force:
        parser.error('--output-dir already exists; pass --force or choose a new directory')
    out = args.output_dir.resolve()
    out.mkdir(parents=True, exist_ok=args.force)

    bindings_asm = out / 'mali-accel-bindings.S'
    bindings_obj = out / 'mali-accel-bindings.o'
    svc_obj = out / (COMPONENT + '.o')
    svc_late_obj = out / (COMPONENT + '.late.o')
    accel_obj = out / (COMPONENT + 'Accel.o')
    accel_late_obj = out / (COMPONENT + 'Accel.late.o')
    init_obj_path = out / (COMPONENT + 'Init.o')

    # 2. Emit & assemble mali-accel-bindings.o (arm64-apple-ios17.0, non-PAC slide thunks).
    emit_bindings_asm(abi_audit['bindings'], bindings_asm)
    clang = record['arguments'][0]
    subprocess.run([
        clang, '-target', 'arm64-apple-ios17.0', '-c',
        str(bindings_asm), '-o', str(bindings_obj),
    ], check=True)
    bindings_bytes = bindings_obj.read_bytes()
    verify_object(bindings_bytes, bindings_obj.name)
    require(('__DATA', '__mod_init_func') not in macho_sections(bindings_bytes),
            'mali-accel-bindings.o must not contain __DATA,__mod_init_func')

    # 3. Compile NativeMtkMali.cpp, NativeMtkMaliAccel.cpp, and NativeMtkMaliInit.cpp.
    svc_cmd = compile_command(record, source, svc_obj, tree)
    accel_cmd = compile_command(record, accel_source, accel_obj, tree)
    init_cmd = compile_command(record, init_source, init_obj_path, tree)
    (out / 'compile-command.json').write_text(json.dumps(svc_cmd, indent=2) + '\n')
    (out / 'accel-compile-command.json').write_text(json.dumps(accel_cmd, indent=2) + '\n')
    (out / 'init-compile-command.json').write_text(json.dumps(init_cmd, indent=2) + '\n')

    for label, cmd, log_name in (
        (COMPONENT, svc_cmd, 'compile.log'),
        (COMPONENT + 'Accel', accel_cmd, 'accel-compile.log'),
        (COMPONENT + 'Init', init_cmd, 'init-compile.log'),
    ):
        res = subprocess.run(cmd, cwd=record['directory'], text=True,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / log_name).write_text(res.stdout)
        if res.returncode:
            raise SystemExit(f'{label} compile failed:\n' + res.stdout[-4000:])

    verify_object(svc_obj.read_bytes(), svc_obj.name)
    verify_object(accel_obj.read_bytes(), accel_obj.name)
    init_bytes = init_obj_path.read_bytes()
    verify_object(init_bytes, init_obj_path.name)
    require(('__DATA', '__mod_init_func') not in macho_sections(init_bytes),
            f'{init_obj_path.name} must not contain __DATA,__mod_init_func')

    clang_dir = Path(clang).resolve().parent
    toolchain_root = REPO.parent / 'toolchain'
    objcopy = find_tool(args.objcopy, [clang_dir / 'llvm-objcopy', 'llvm-objcopy'])
    objdump = find_tool(args.objdump, [clang_dir / 'llvm-objdump', 'llvm-objdump'])
    ar = find_tool(args.ar, [toolchain_root / 'CommandLineTools/usr/bin/ar', clang_dir / 'llvm-ar', 'ar'])
    nm = find_tool(args.nm, [toolchain_root / 'CommandLineTools/usr/bin/nm', clang_dir / 'llvm-nm', 'nm'])

    # 4. Strip __DATA,__mod_init_func and globalize deferred __GLOBAL__sub_I_* constructors.
    svc_late_bytes = strip_mod_init(objcopy, svc_obj, svc_late_obj, f'__GLOBAL__sub_I_{COMPONENT}.cpp')
    accel_late_bytes = strip_mod_init(objcopy, accel_obj, accel_late_obj, f'__GLOBAL__sub_I_{COMPONENT}Accel.cpp')

    # 5. Audit all 3 compiled vtables (exact slot counts and 0 shifted slots!).
    vtable_audits = [
        audit_compiled_vtable(svc_late_bytes, '__ZTV20NativeMtkMaliService',
                              '20NativeMtkMaliService', IOSERVICE_SLOTS,
                              EXPECTED_SERVICE_OWNED_SLOTS),
        audit_compiled_vtable(accel_late_bytes, '__ZTV24NativeMtkMaliAccelerator',
                              '24NativeMtkMaliAccelerator', IOSERVICE_SLOTS,
                              EXPECTED_ACCEL_OWNED_SLOTS),
        audit_compiled_vtable(accel_late_bytes, '__ZTV23NativeMtkMaliUserClient',
                              '23NativeMtkMaliUserClient', IOUSERCLIENT_SLOTS,
                              EXPECTED_CLIENT_OWNED_SLOTS),
    ]

    # 6. Audit 0 ARM64 FP arithmetic instructions across ALL 4 object files.
    fp_audit = [
        audit_zero_fp_arith(objdump, svc_late_obj),
        audit_zero_fp_arith(objdump, accel_late_obj),
        audit_zero_fp_arith(objdump, bindings_obj),
        audit_zero_fp_arith(objdump, init_obj_path),
    ]

    # 7. Archive self-contained libNativeMtkMali.a and verify 0 unexpected undefs.
    archive = out / ('lib' + COMPONENT + '.a')
    archive.unlink(missing_ok=True)
    subprocess.run([
        ar, 'rcs', str(archive),
        str(svc_late_obj), str(accel_late_obj), str(bindings_obj), str(init_obj_path),
    ], check=True)

    sym_audit = None if args.skip_symbol_check else check_symbols(nm, archive, mach_archive)

    abi_summary = dict(abi_audit)
    abi_summary['bindings'] = {k: hex(v) for k, v in sorted(abi_audit['bindings'].items())}

    report = {
        'component': COMPONENT,
        'sources': {
            'service': str(source),
            'accelerator': str(accel_source),
            'init': str(init_source),
            'hw_header': str(hw_header),
            'abi_header': str(abi_header),
            'es_abi_header': str(es_header),
        },
        'source_sha256': {
            source.name: hashlib.sha256(source.read_bytes()).hexdigest(),
            accel_source.name: hashlib.sha256(accel_source.read_bytes()).hexdigest(),
            init_source.name: hashlib.sha256(init_source.read_bytes()).hexdigest(),
            hw_header.name: hashlib.sha256(hw_header.read_bytes()).hexdigest(),
            abi_header.name: hashlib.sha256(abi_header.read_bytes()).hexdigest(),
            es_header.name: hashlib.sha256(es_header.read_bytes()).hexdigest(),
        },
        'outputs': {
            'archive': str(archive),
            'service_late_object': str(svc_late_obj),
            'accel_late_object': str(accel_late_obj),
            'bindings_object': str(bindings_obj),
            'init_object': str(init_obj_path),
        },
        'output_sha256': {
            archive.name: hashlib.sha256(archive.read_bytes()).hexdigest(),
            svc_late_obj.name: hashlib.sha256(svc_late_bytes).hexdigest(),
            accel_late_obj.name: hashlib.sha256(accel_late_bytes).hexdigest(),
            bindings_obj.name: hashlib.sha256(bindings_bytes).hexdigest(),
            init_obj_path.name: hashlib.sha256(init_bytes).hexdigest(),
        },
        'ioaccelerator_es_abi_audit': abi_summary,
        'vtable_audits': vtable_audits,
        'mod_init_func_count': 0,
        'deferred_init_symbols': [
            f'__GLOBAL__sub_I_{COMPONENT}.cpp',
            f'__GLOBAL__sub_I_{COMPONENT}Accel.cpp',
        ],
        'entry_symbol': 'native_mtk_mali_late_probe',
        'fp_audit': fp_audit,
        'symbol_audit': sym_audit,
        'target': 'arm64-apple-ios17.0',
        'werror': True,
        'hardware_tested': False,
    }
    (out / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
