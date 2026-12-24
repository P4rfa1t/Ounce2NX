#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Reads Direct3D shader bytecode: the DXBC container and the Shader Model
4/5 program in its SHDR/SHEX chunk, decoded token by token. Only reads; a
shader is never run.

Every instruction is decoded in full (opcode, controls, extended opcode
tokens, operands with their indices, component selection, modifiers and
immediates, declaration payloads) and must use exactly the tokens its
length says, so an unknown opcode or a damaged stream fails with DxbcError.
Positions are token (dword) indices into Program.tokens, where token 0 is
the version token.

  python3 -I dxbc.py FILE [ID]   disassemble a DXBC file, or the RCDATA
                                 resource ID of a DLL (development aid)"""
import os
import struct
import sys

__all__ = ['DxbcError', 'Program', 'Instruction', 'Operand', 'chunks', 'program',
           'disassemble', 'f32']


class DxbcError(Exception):
    pass


def f32(u):
    """The float a 32-bit pattern holds."""
    return struct.unpack('<f', struct.pack('<I', u & 0xFFFFFFFF))[0]


# --- the container -----------------------------------------------------------

def chunks(data):
    """{fourcc: chunk bytes} of a DXBC container (the first chunk of each
    kind). The header's size and every chunk must lie inside data."""
    if len(data) < 32 or data[:4] != b'DXBC':
        raise DxbcError('not a DXBC container')
    version, total, count = struct.unpack_from('<III', data, 20)
    if version != 1 or total != len(data) or 32 + 4 * count > total:
        raise DxbcError('damaged DXBC header')
    out = {}
    for i in range(count):
        o = struct.unpack_from('<I', data, 32 + 4 * i)[0]
        if o % 4 or o + 8 > total:
            raise DxbcError('damaged DXBC chunk table')
        fourcc, size = struct.unpack_from('<4sI', data, o)
        if o + 8 + size > total:
            raise DxbcError('DXBC chunk %r runs past the end' % fourcc)
        out.setdefault(fourcc.decode('latin-1'), bytes(data[o + 8:o + 8 + size]))
    return out


# --- tables (d3d11TokenizedProgramFormat.hpp) --------------------------------

PROGRAM_TYPES = {0: 'ps', 1: 'vs', 2: 'gs', 3: 'hs', 4: 'ds', 5: 'cs'}

# Instructions whose tokens are just operands: opcode -> (name, operand count).
_OPS = {
    0: ('add', 3), 1: ('and', 3), 2: ('break', 0), 3: ('breakc', 1), 4: ('call', 1),
    5: ('callc', 2), 6: ('case', 1), 7: ('continue', 0), 8: ('continuec', 1),
    9: ('cut', 0), 10: ('default', 0), 11: ('deriv_rtx', 2), 12: ('deriv_rty', 2),
    13: ('discard', 1), 14: ('div', 3), 15: ('dp2', 3), 16: ('dp3', 3), 17: ('dp4', 3),
    18: ('else', 0), 19: ('emit', 0), 20: ('emitthencut', 0), 21: ('endif', 0),
    22: ('endloop', 0), 23: ('endswitch', 0), 24: ('eq', 3), 25: ('exp', 2),
    26: ('frc', 2), 27: ('ftoi', 2), 28: ('ftou', 2), 29: ('ge', 3), 30: ('iadd', 3),
    31: ('if', 1), 32: ('ieq', 3), 33: ('ige', 3), 34: ('ilt', 3), 35: ('imad', 4),
    36: ('imax', 3), 37: ('imin', 3), 38: ('imul', 4), 39: ('ine', 3), 40: ('ineg', 2),
    41: ('ishl', 3), 42: ('ishr', 3), 43: ('itof', 2), 44: ('label', 1), 45: ('ld', 3),
    46: ('ld_ms', 4), 47: ('log', 2), 48: ('loop', 0), 49: ('lt', 3), 50: ('mad', 4),
    51: ('min', 3), 52: ('max', 3), 54: ('mov', 2), 55: ('movc', 4), 56: ('mul', 3),
    57: ('ne', 3), 58: ('nop', 0), 59: ('not', 2), 60: ('or', 3), 61: ('resinfo', 3),
    62: ('ret', 0), 63: ('retc', 1), 64: ('round_ne', 2), 65: ('round_ni', 2),
    66: ('round_pi', 2), 67: ('round_z', 2), 68: ('rsq', 2), 69: ('sample', 4),
    70: ('sample_c', 5), 71: ('sample_c_lz', 5), 72: ('sample_l', 5), 73: ('sample_d', 6),
    74: ('sample_b', 5), 75: ('sqrt', 2), 76: ('switch', 1), 77: ('sincos', 3),
    78: ('udiv', 4), 79: ('ult', 3), 80: ('uge', 3), 81: ('umul', 4), 82: ('umad', 4),
    83: ('umax', 3), 84: ('umin', 3), 85: ('ushr', 3), 86: ('utof', 2), 87: ('xor', 3),
    108: ('lod', 4), 109: ('gather4', 4), 110: ('sample_pos', 3), 111: ('sample_info', 2),
    113: ('hs_decls', 0), 114: ('hs_control_point_phase', 0), 115: ('hs_fork_phase', 0),
    116: ('hs_join_phase', 0), 117: ('emit_stream', 1), 118: ('cut_stream', 1),
    119: ('emitthencut_stream', 1), 121: ('bufinfo', 2), 122: ('deriv_rtx_coarse', 2),
    123: ('deriv_rtx_fine', 2), 124: ('deriv_rty_coarse', 2), 125: ('deriv_rty_fine', 2),
    126: ('gather4_c', 5), 127: ('gather4_po', 5), 128: ('gather4_po_c', 6), 129: ('rcp', 2),
    130: ('f32tof16', 2), 131: ('f16tof32', 2), 132: ('uaddc', 4), 133: ('usubb', 4),
    134: ('countbits', 2), 135: ('firstbit_hi', 2), 136: ('firstbit_lo', 2),
    137: ('firstbit_shi', 2), 138: ('ubfe', 4), 139: ('ibfe', 4), 140: ('bfi', 5),
    141: ('bfrev', 2), 142: ('swapc', 5), 163: ('ld_uav_typed', 3),
    164: ('store_uav_typed', 3), 165: ('ld_raw', 3), 166: ('store_raw', 3),
    167: ('ld_structured', 4), 168: ('store_structured', 4), 169: ('atomic_and', 3),
    170: ('atomic_or', 3), 171: ('atomic_xor', 3), 172: ('atomic_cmp_store', 4),
    173: ('atomic_iadd', 3), 174: ('atomic_imax', 3), 175: ('atomic_imin', 3),
    176: ('atomic_umax', 3), 177: ('atomic_umin', 3), 178: ('imm_atomic_alloc', 2),
    179: ('imm_atomic_consume', 2), 180: ('imm_atomic_iadd', 4), 181: ('imm_atomic_and', 4),
    182: ('imm_atomic_or', 4), 183: ('imm_atomic_xor', 4), 184: ('imm_atomic_exch', 4),
    185: ('imm_atomic_cmp_exch', 5), 186: ('imm_atomic_imax', 4),
    187: ('imm_atomic_imin', 4), 188: ('imm_atomic_umax', 4), 189: ('imm_atomic_umin', 4),
    190: ('sync', 0), 191: ('dadd', 3), 192: ('dmax', 3), 193: ('dmin', 3), 194: ('dmul', 3),
    195: ('deq', 3), 196: ('dge', 3), 197: ('dlt', 3), 198: ('dne', 3), 199: ('dmov', 2),
    200: ('dmovc', 4), 201: ('dtof', 2), 202: ('ftod', 2), 203: ('eval_snapped', 3),
    204: ('eval_sample_index', 3), 205: ('eval_centroid', 2), 207: ('abort', 0),
    208: ('debug_break', 0), 210: ('ddiv', 3), 211: ('dfma', 4), 212: ('drcp', 2),
    213: ('msad', 4), 214: ('dtoi', 2), 215: ('dtou', 2), 216: ('itod', 2), 217: ('utod', 2),
}

# Declarations: opcode -> (name, operand count, then that many extra dwords;
# None: a counted payload, see _decl_payload).
_DCLS = {
    88: ('dcl_resource', 1, 1), 89: ('dcl_constantbuffer', 1, 0), 90: ('dcl_sampler', 1, 0),
    91: ('dcl_index_range', 1, 1), 92: ('dcl_outputtopology', 0, 0),
    93: ('dcl_inputprimitive', 0, 0), 94: ('dcl_maxout', 0, 1), 95: ('dcl_input', 1, 0),
    96: ('dcl_input_sgv', 1, 1), 97: ('dcl_input_siv', 1, 1), 98: ('dcl_input_ps', 1, 0),
    99: ('dcl_input_ps_sgv', 1, 1), 100: ('dcl_input_ps_siv', 1, 1), 101: ('dcl_output', 1, 0),
    102: ('dcl_output_sgv', 1, 1), 103: ('dcl_output_siv', 1, 1), 104: ('dcl_temps', 0, 1),
    105: ('dcl_indexabletemp', 0, 3), 106: ('dcl_globalflags', 0, 0), 143: ('dcl_stream', 1, 0),
    144: ('dcl_function_body', 0, 1), 145: ('dcl_function_table', 0, None),
    146: ('dcl_interface', 0, None), 147: ('dcl_input_control_point_count', 0, 0),
    148: ('dcl_output_control_point_count', 0, 0), 149: ('dcl_tessellator_domain', 0, 0),
    150: ('dcl_tessellator_partitioning', 0, 0),
    151: ('dcl_tessellator_output_primitive', 0, 0), 152: ('dcl_hs_max_tessfactor', 0, 1),
    153: ('dcl_hs_fork_phase_instance_count', 0, 1),
    154: ('dcl_hs_join_phase_instance_count', 0, 1), 155: ('dcl_thread_group', 0, 3),
    156: ('dcl_uav_typed', 1, 1), 157: ('dcl_uav_raw', 1, 0), 158: ('dcl_uav_structured', 1, 1),
    159: ('dcl_tgsm_raw', 1, 1), 160: ('dcl_tgsm_structured', 1, 2),
    161: ('dcl_resource_raw', 1, 0), 162: ('dcl_resource_structured', 1, 1),
    206: ('dcl_gs_instance_count', 0, 1),
}

CUSTOMDATA = 53
INTERFACE_CALL = 120
CUSTOMDATA_CLASSES = {0: 'comment', 1: 'debuginfo', 2: 'opaque', 3: 'icb',
                      4: 'shader_message', 5: 'dx9_clip_plane_mapping'}

# Opcodes whose controls hold the boolean test (bit 18): if_z / if_nz etc.
_TESTS = {3, 5, 8, 13, 31, 63}
# Opcodes with a saturate bit (bit 13): the float arithmetic results.
_NO_SAT = set(_DCLS) | {CUSTOMDATA, INTERFACE_CALL} | {
    2, 3, 4, 5, 6, 7, 8, 9, 10, 13, 18, 19, 20, 21, 22, 23, 31, 44, 48, 58, 62, 63, 76,
    113, 114, 115, 116, 117, 118, 119, 190, 207, 208} | set(range(163, 190))

OPERAND_TYPES = {
    0: 'r', 1: 'v', 2: 'o', 3: 'x', 4: 'l', 5: 'd', 6: 's', 7: 't', 8: 'cb', 9: 'icb',
    10: 'label', 11: 'vPrim', 12: 'oDepth', 13: 'null', 14: 'rasterizer', 15: 'oMask',
    16: 'm', 17: 'fb', 18: 'ft', 19: 'fp', 20: 'function_input', 21: 'function_output',
    22: 'vOutputControlPointID', 23: 'vForkInstanceID', 24: 'vJoinInstanceID',
    25: 'vicp', 26: 'vocp', 27: 'vpc', 28: 'vDomain', 29: 'this', 30: 'u', 31: 'g',
    32: 'vThreadID', 33: 'vThreadGroupID', 34: 'vThreadIDInGroup', 35: 'vCoverage',
    36: 'vThreadIDInGroupFlattened', 37: 'vGSInstanceID', 38: 'oDepthGE', 39: 'oDepthLE',
    40: 'vCycleCounter', 41: 'oStencilRef', 42: 'vInnerCoverage',
}
IMM32, IMM64 = 4, 5
MODIFIERS = {0: '', 1: 'neg', 2: 'abs', 3: 'absneg'}
RESOURCE_DIMS = {0: 'unknown', 1: 'buffer', 2: 'texture1d', 3: 'texture2d', 4: 'texture2dms',
                 5: 'texture3d', 6: 'texturecube', 7: 'texture1darray', 8: 'texture2darray',
                 9: 'texture2dmsarray', 10: 'texturecubearray', 11: 'raw_buffer',
                 12: 'structured_buffer'}
RETURN_TYPES = {1: 'unorm', 2: 'snorm', 3: 'sint', 4: 'uint', 5: 'float', 6: 'mixed',
                7: 'double', 8: 'continued', 9: 'unused'}
_XYZW = 'xyzw'


# --- the program -------------------------------------------------------------

class Operand:
    """One operand. type: OPERAND_TYPES key; ncomp: 0, 1, 4 or 'N';
    sel: 'mask' | 'swizzle' | 'select1' | None and comps: the mask (bits
    x=1..w=8), the swizzle (4 component numbers) or the one component;
    index: [(immediate or None, relative Operand or None)] per dimension;
    mod: MODIFIERS key; imm: the immediate's dwords, from token imm_pos."""
    __slots__ = ('pos', 'type', 'ncomp', 'sel', 'comps', 'index', 'mod', 'minprec',
                 'nonuniform', 'imm', 'imm_pos')

    def __init__(self, pos):
        self.pos = pos
        self.sel = self.comps = None
        self.index = []
        self.mod = self.minprec = 0
        self.nonuniform = False
        self.imm = ()
        self.imm_pos = None

    @property
    def neg(self):
        return bool(self.mod & 1)

    @property
    def abs(self):
        return bool(self.mod & 2)

    def components(self):
        """The source components read, in order (lane x..w of the swizzle;
        a mask's set components; the one component of select1)."""
        if self.sel == 'swizzle':
            return list(self.comps)
        if self.sel == 'mask':
            return [c for c in range(4) if self.comps >> c & 1]
        if self.sel == 'select1':
            return [self.comps]
        return []


class Instruction:
    """One instruction or declaration, tokens pos..pos+length-1. op: the
    opcode number; ctrl: the opcode token's bits 11..23 (all of 11..30 for
    customdata); ext: extended opcode tokens as (type, token); data: the
    declaration's dwords beyond its operands (customdata: its payload)."""
    __slots__ = ('pos', 'length', 'op', 'name', 'ctrl', 'ext', 'operands', 'data')

    def __init__(self, pos, op, name):
        self.pos, self.op, self.name = pos, op, name
        self.length = 0
        self.ctrl = 0
        self.ext = []
        self.operands = []
        self.data = ()

    @property
    def saturate(self):
        return self.op not in _NO_SAT and bool(self.ctrl >> 2 & 1)

    @property
    def test_nz(self):
        """For if/breakc/continuec/retc/discard/callc: True when the test is
        'nonzero', False for 'zero'; None for other opcodes."""
        return bool(self.ctrl >> 7 & 1) if self.op in _TESTS else None

    @property
    def precise(self):
        return 0 if self.op in _DCLS or self.op == CUSTOMDATA else self.ctrl >> 8 & 0xF

    def aoffimmi(self):
        """The (u, v, w) texel offset of a sample controls extended token."""
        for t, tok in self.ext:
            if t == 1:
                return tuple(((tok >> s & 0xF) ^ 8) - 8 for s in (9, 13, 17))
        return None


class Program:
    """kind: 'cs', 'ps', ...; major, minor: the shader model; tokens: all
    dwords of the program; insts: its instructions."""

    def __init__(self, kind, major, minor, tokens, insts):
        self.kind, self.major, self.minor = kind, major, minor
        self.tokens, self.insts = tokens, insts

    def immediates(self):
        """[(token position, Operand)] for every 32-bit immediate component
        of every instruction operand (including relative index operands)."""
        out = []

        def walk(o):
            if o.type == IMM32:
                for k in range(len(o.imm)):
                    out.append((o.imm_pos + k, o))
            for _, rel in o.index:
                if rel is not None:
                    walk(rel)
        for ins in self.insts:
            for o in ins.operands:
                walk(o)
        return out

    def icb(self):
        """(first token position, dwords) of the immediate constant buffer, or None."""
        for ins in self.insts:
            if ins.op == CUSTOMDATA and ins.ctrl == 3:
                return ins.pos + 2, ins.data
        return None


class _Reader:
    def __init__(self, tokens, end):
        self.t, self.p, self.end = tokens, 0, end

    def take(self):
        if self.p >= self.end:
            raise DxbcError('instruction runs past its length at token %d' % self.p)
        v = self.t[self.p]
        self.p += 1
        return v

    def operand(self):
        o = Operand(self.p)
        tok = self.take()
        nc = tok & 3
        o.ncomp = (0, 1, 4, 'N')[nc]
        if nc == 2:
            mode = tok >> 2 & 3
            if mode == 0:
                o.sel, o.comps = 'mask', tok >> 4 & 0xF
            elif mode == 1:
                o.sel, o.comps = 'swizzle', tuple(tok >> (4 + 2 * i) & 3 for i in range(4))
            elif mode == 2:
                o.sel, o.comps = 'select1', tok >> 4 & 3
            else:
                raise DxbcError('bad component selection at token %d' % o.pos)
        elif nc == 3:
            raise DxbcError('N-component operand at token %d' % o.pos)
        o.type = tok >> 12 & 0xFF
        if o.type not in OPERAND_TYPES:
            raise DxbcError('unknown operand type %d at token %d' % (o.type, o.pos))
        dims = tok >> 20 & 3
        reps = [tok >> (22 + 3 * i) & 7 for i in range(dims)]
        ext = tok >> 31
        while ext:
            et = self.take()
            ext = et >> 31
            kind = et & 0x3F
            if kind == 1:
                o.mod = et >> 6 & 0xFF
                if o.mod not in MODIFIERS:
                    raise DxbcError('unknown operand modifier at token %d' % o.pos)
                o.minprec = et >> 14 & 7
                o.nonuniform = bool(et >> 17 & 1)
            elif kind != 0:
                raise DxbcError('unknown extended operand type %d at token %d' % (kind, o.pos))
        if o.type in (IMM32, IMM64):
            if dims or nc not in (1, 2):
                raise DxbcError('bad immediate at token %d' % o.pos)
            n = 1 if nc == 1 else 4
            if o.type == IMM64 and nc == 1:
                n = 2
            o.imm_pos = self.p
            o.imm = tuple(self.take() for _ in range(n))
            return o
        for r in reps:
            imm = rel = None
            if r in (0, 3):
                imm = self.take()
            elif r in (1, 4):
                lo, hi = self.take(), self.take()
                imm = lo | hi << 32
            elif r != 2:
                raise DxbcError('unknown index representation %d at token %d' % (r, o.pos))
            if r in (2, 3, 4):
                rel = self.operand()
            o.index.append((imm, rel))
        return o


def _decl_payload(r, ins):
    # dcl_function_table: table id, count, bodies; dcl_interface: id, count,
    # table count and packed array length, tables.
    if ins.op == 145:
        tid, n = r.take(), r.take()
        return (tid, n) + tuple(r.take() for _ in range(n))
    iid, tables = r.take(), r.take()
    packed = r.take()
    return (iid, tables, packed) + tuple(r.take() for _ in range(packed & 0xFFFF))


def program(data):
    """The Program of a DXBC container (or of bare SHDR/SHEX chunk bytes)."""
    if data[:4] == b'DXBC':
        ch = chunks(data)
        body = ch.get('SHEX', ch.get('SHDR'))
        if body is None:
            raise DxbcError('DXBC container without a shader program')
    else:
        body = data
    if len(body) < 8 or len(body) % 4:
        raise DxbcError('damaged shader program')
    tokens = struct.unpack('<%dI' % (len(body) // 4), body)
    ver, n = tokens[0], tokens[1]
    kind = PROGRAM_TYPES.get(ver >> 16)
    if kind is None or n < 2 or n > len(tokens):
        raise DxbcError('damaged shader program header')
    major, minor = ver >> 4 & 0xF, ver & 0xF
    if major not in (4, 5):
        raise DxbcError('shader model %d.%d is not SM4/SM5' % (major, minor))
    tokens = tokens[:n]
    insts = []
    p = 2
    while p < n:
        tok = tokens[p]
        op = tok & 0x7FF
        if op == CUSTOMDATA:
            if p + 2 > n:
                raise DxbcError('customdata runs past the end at token %d' % p)
            length = tokens[p + 1]
            if length < 2 or p + length > n:
                raise DxbcError('bad customdata length at token %d' % p)
            ins = Instruction(p, op, 'customdata')
            ins.length, ins.ctrl = length, tok >> 11
            ins.data = tokens[p + 2:p + length]
            if ins.ctrl == 3 and len(ins.data) % 4:
                raise DxbcError('immediate constant buffer of %d dwords' % len(ins.data))
            insts.append(ins)
            p += length
            continue
        if op in _OPS:
            name, nops, extra = _OPS[op][0], _OPS[op][1], 0
        elif op in _DCLS or op == INTERFACE_CALL:
            name, nops, extra = _DCLS[op] if op in _DCLS else ('fcall', 1, 0)
        else:
            raise DxbcError('unknown opcode %d at token %d' % (op, p))
        length = tok >> 24 & 0x7F
        hdr = 1
        if length == 0 and op in (145, 146):
            length, hdr = (tokens[p + 1] if p + 1 < n else 0), 2
        if length < 1 or p + length > n:
            raise DxbcError('bad length %d of %s at token %d' % (length, name, p))
        ins = Instruction(p, op, name)
        ins.length, ins.ctrl = length, tok >> 11 & 0x1FFF
        r = _Reader(tokens, p + length)
        r.p = p + hdr
        ext = tok >> 31
        while ext:
            et = r.take()
            ext = et >> 31
            if not 1 <= (et & 0x3F) <= 3:
                raise DxbcError('unknown extended opcode at token %d' % (r.p - 1))
            ins.ext.append((et & 0x3F, et))
        if op == INTERFACE_CALL:
            ins.data = (r.take(),)
        for _ in range(nops):
            ins.operands.append(r.operand())
        if extra is None:
            ins.data = _decl_payload(r, ins)
        elif extra:
            ins.data = tuple(r.take() for _ in range(extra))
        if r.p != p + length:
            raise DxbcError('%s at token %d: %d of its %d tokens left over' % (
                name, p, p + length - r.p, length))
        insts.append(ins)
        p += length
    return Program(kind, major, minor, tokens, insts)


# --- text (development aid) --------------------------------------------------

def _num(u):
    """An immediate dword as fxc would likely show it: small integers as
    integers, other patterns as floats."""
    if u < 0x10000 or u >= 0xFFFF0000:
        return str(u if u < 0x80000000 else u - (1 << 32))
    return repr(f32(u))


def _operand_text(o):
    if o.type in (IMM32, IMM64):
        if o.type == IMM64:
            return 'd(%s)' % ', '.join('0x%08x' % v for v in o.imm)
        s = 'l(%s)' % ', '.join(_num(v) for v in o.imm)
    else:
        name = OPERAND_TYPES[o.type]
        idx = []
        for imm, rel in o.index:
            if rel is None:
                idx.append(str(imm))
            else:
                t = _operand_text(rel)
                idx.append('%s + %d' % (t, imm) if imm else t)
        if not idx:
            s = name
        elif o.type == 9 or not idx[0].isdigit():
            s = name + ''.join('[%s]' % i for i in idx)
        else:
            s = name + idx[0] + ''.join('[%s]' % i for i in idx[1:])
        if o.sel == 'mask' and o.comps != 0xF:
            s += '.' + ''.join(_XYZW[c] for c in o.components())
        elif o.sel in ('swizzle', 'select1'):
            s += '.' + ''.join(_XYZW[c] for c in o.components())
    if o.mod & 2:
        s = '|%s|' % s
    if o.mod & 1:
        s = '-' + s
    return s


def instruction_text(ins):
    if ins.op == CUSTOMDATA:
        cls = CUSTOMDATA_CLASSES.get(ins.ctrl, str(ins.ctrl))
        if ins.ctrl == 3:
            rows = ['{ %s }' % ', '.join(_num(v) for v in ins.data[i:i + 4])
                    for i in range(0, len(ins.data), 4)]
            return 'dcl_immediateconstantbuffer { %s }' % ', '.join(rows)
        return 'customdata %s (%d dwords)' % (cls, len(ins.data))
    name = ins.name
    if ins.test_nz is not None:
        name += '_nz' if ins.test_nz else '_z'
    if ins.saturate:
        name += '_sat'
    if ins.precise:
        name += '_precise(%x)' % ins.precise
    off = ins.aoffimmi()
    if off is not None:
        name += '_aoffimmi(%d,%d,%d)' % off
    for t, tok in ins.ext:
        if t == 2:
            name += '_' + RESOURCE_DIMS.get(tok >> 6 & 0x1F, '?')
        elif t == 3:
            name += '(%s)' % ','.join(RETURN_TYPES.get(tok >> (6 + 4 * i) & 0xF, '?')
                                      for i in range(4))
    args = [_operand_text(o) for o in ins.operands]
    if ins.op in (88, 156):
        name += '_' + RESOURCE_DIMS.get(ins.ctrl & 0x1F, '?')
        args.append('(%s)' % ','.join(RETURN_TYPES.get(ins.data[0] >> (4 * i) & 0xF, '?')
                                      for i in range(4)))
    elif ins.op == 90:
        name += ('_default', '_comparison', '_mono', '_?')[ins.ctrl & 3]
    elif ins.op == 89:
        name += '_dynamicindexed' if ins.ctrl & 1 else '_immediateindexed'
    elif ins.op == 106:
        args.append('0x%x' % ins.ctrl)
    elif ins.op == 190:
        name += ''.join(n for b, n in ((3, '_uglobal'), (2, '_ugroup'), (1, '_g'), (0, '_t'))
                        if ins.ctrl >> b & 1)
    elif ins.op == 61:
        name += ('', '_rcpfloat', '_uint', '_?')[ins.ctrl & 3]
    elif ins.data and ins.op != INTERFACE_CALL:
        args += [str(v) for v in ins.data]
    elif ins.op == INTERFACE_CALL:
        args.insert(0, str(ins.data[0]))
    return name + (' ' + ', '.join(args) if args else '')


def disassemble(prog):
    lines = ['%s_%d_%d' % (prog.kind, prog.major, prog.minor)]
    for ins in prog.insts:
        lines.append('%5d: %s' % (ins.pos, instruction_text(ins)))
    return '\n'.join(lines)


def main(argv):
    if len(argv) not in (2, 3):
        print(__doc__.split('\n\n')[-1].strip(), file=sys.stderr)
        return 2
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import pe
    try:
        with open(argv[1], 'rb') as f:
            data = f.read()
        if len(argv) == 3:
            rid = int(argv[2])
            data = pe.rcdata(data, [rid]).get(rid)
            if data is None:
                print('no resource %d' % rid, file=sys.stderr)
                return 1
        print(disassemble(program(data)))
    except (OSError, ValueError, DxbcError, pe.PeError) as e:
        print('dxbc: %s' % e, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
