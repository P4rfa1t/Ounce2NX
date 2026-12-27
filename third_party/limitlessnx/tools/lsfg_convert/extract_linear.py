# SPDX-License-Identifier: MIT
"""Extracts 3x3 convolution layers."""
import sys, struct
from .spv import Module, f32_from_u32
from .sym import Evaluator, E, isc, decode_const, fmt
from .lin import Linearizer, FAIL, coord_sig, off_key
from .extract_common import match_norm_vec

def f32(x):
    return struct.unpack('<f', struct.pack('<f', float(x)))[0]

def f32_bits(x):
    return struct.unpack('<I', struct.pack('<f', float(x)))[0]

def const_list(e):
    if not isinstance(e,E) or e.tag!='const': return None
    v=e.a
    if isinstance(v,list): return list(v)
    return [v]

def const_scalar(e):
    if not isinstance(e,E) or e.tag!='const': return None
    v=e.a
    if isinstance(v,(int,float,bool)): return float(v)
    if isinstance(v,list) and len(v)==1: return float(v[0])
    return None

def sample_info(e):
    """Unwrap E to underlying sample leaf. Return dict(image,coord,offset) or None."""
    if not isinstance(e,E): return None
    if e.tag=='sample':
        return {'image':e.a, 'coord':e.b, 'offset':off_key(e.d), 'coord_sig':coord_sig(e.b)}
    if e.tag=='op' and e.a=='extract':
        base=e.b[0]; idx=list(e.c)
        info=sample_info(base)
        if info is not None and (len(idx)==1 and idx[0]==0):
            info=dict(info); info['channel_index']=0
            return info
        return None
    if e.tag=='op' and e.a=='shuffle':
        # could select channel from sample; check if one operand const? skip
        return None
    return None

def match_input_affine(e):
    """Return (info, mean, scale, bias, raw_base_kind) if e is affine wrapper around scalar sample, else None.
    Supports fadd(fmul(fsub(x, cm), cs), cb) and fadd(fmul(fadd(x,cm),cs),cb)."""
    if not isinstance(e,E) or e.tag!='op': return None
    if e.a=='fadd' and len(e.b)==2:
        for fmul_e, cb_e in ((e.b[0],e.b[1]),(e.b[1],e.b[0])):
            cb=const_scalar(cb_e)
            if cb is None: continue
            if isinstance(fmul_e,E) and fmul_e.tag=='op' and fmul_e.a=='fmul' and len(fmul_e.b)==2:
                for z, m in ((fmul_e.b[0],fmul_e.b[1]),(fmul_e.b[1],fmul_e.b[0])):
                    cs=const_scalar(z)
                    if cs is None: continue
                    if isinstance(m,E) and m.tag=='op' and m.a in ('fsub','fadd') and len(m.b)==2:
                        base, cm = m.b
                        cmv=const_scalar(cm)
                        if cmv is None:
                            base, cm = cm, base
                            cmv=const_scalar(cm)
                        if cmv is not None:
                            info=sample_info(base)
                            if info is not None:
                                mean=cmv if m.a=='fsub' else -cmv
                                return (info, mean, cs, cb)
    return None

class ConvCollector:
    def __init__(self, rows_hint=None):
        self.terms={} # out_idx -> dict (image, offset, in_channel) -> weight
        self.input_affines={} # (image,offset) -> (mean,scale,bias)
        self.consts={} # out_idx -> constant
        self.rows=rows_hint
    def add_weight(self,out_idx,image,offset,chan,w):
        d=self.terms.setdefault(out_idx,{})
        key=(image,offset,chan)
        d[key]=d.get(key,0.0)+w
    def add_const(self,out_idx,c):
        self.consts[out_idx]=self.consts.get(out_idx,0.0)+c
    def collect(self,e,sign=1.0,scale=None):
        # scale: optional scalar/vector constant multiplier applied to whole subtree
        if not isinstance(e,E): return
        if e.tag=='const':
            # pure constant term
            vals=const_list(e)
            if vals is not None and len(vals)==1:
                self.add_const(0, sign*vals[0]*(scale[0] if isinstance(scale,list) else (scale or 1.0)))
            return
        if e.tag=='op':
            name=e.a; args=e.b
            if name in ('fadd','fsub'):
                self.collect(args[0], sign, scale)
                self.collect(args[1], -sign if name=='fsub' else sign, scale)
                return
            if name=='fmul':
                a,b=args
                ca=const_list(a); cb=const_list(b)
                if ca is not None and cb is None:
                    # multiply subtree b by constant ca
                    if scale is None: ns=ca
                    else:
                        # elementwise if both lists
                        ns=[x*y for x,y in zip(scale,ca)] if isinstance(scale,list) and isinstance(ca,list) else (scale*ca if not isinstance(scale,list) and not isinstance(ca,list) else None)
                    self.collect(b, sign, ns); return
                if cb is not None and ca is None:
                    if scale is None: ns=cb
                    else:
                        ns=[x*y for x,y in zip(scale,cb)] if isinstance(scale,list) and isinstance(cb,list) else (scale*cb if not isinstance(scale,list) and not isinstance(cb,list) else None)
                    self.collect(a, sign, ns); return
                if ca is not None and cb is not None:
                    # both const -> add const vector
                    vals=[x*y for x,y in zip(ca,cb)] if len(ca)==len(cb) else [ca[0]*cb[0]]
                    if scale is not None:
                        if isinstance(scale,list): vals=[v*s for v,s in zip(vals,scale)]
                        else: vals=[v*scale for v in vals]
                    for r,v in enumerate(vals):
                        if len(vals)==1: self.add_const(0, sign*v)
                        else: self.add_const(r, sign*v)
                    return
                raise RuntimeError('nonlinear fmul in conv collector: '+fmt(e)[:100])
            if name=='fdiv':
                a,b=args; cb=const_list(b)
                if cb is not None:
                    inv=[1.0/x for x in cb]
                    self.collect(a, sign, inv); return
                raise RuntimeError('nonlinear fdiv')
            if name=='mtimesv':
                mat=e.d; vec=args[0]
                M=mat.a if isinstance(mat,E) and mat.tag=='const' else None
                if M is None: raise RuntimeError('nonconst matrix')
                cols=len(M); rows=len(M[0]) if cols else 0
                if self.rows is None: self.rows=rows
                info=sample_info(vec)
                if info is None:
                    # maybe operand is affine vector? not expected
                    raise RuntimeError('mtimesv non-sample operand: '+fmt(vec)[:100])
                img=info['image']; off=info['offset']
                for c in range(cols):
                    for r in range(rows):
                        w=M[c][r]
                        if scale is not None:
                            if isinstance(scale,list): w*=scale[r]
                            else: w*=scale
                        self.add_weight(r,img,off,c,sign*w)
                return
            if name=='vtimesv':
                # args: vector, scalar. vector may be const
                a,b=args
                ca=const_list(a)
                if ca is not None:
                    V=ca; sexpr=b
                else:
                    cb=const_list(b)
                    if cb is not None:
                        # vector times scalar constant -> recurse? not expected
                        raise RuntimeError('vtimesv scalar const')
                    raise RuntimeError('vtimesv nonconst vec')
                aff=match_input_affine(sexpr)
                if aff is not None:
                    info,mean,cs,cb=aff
                    img=info['image']; off=info['offset']
                    self.input_affines[(img,off)]=(mean,cs,cb)
                    # raw weight is V; record; constant contribution V*cb
                    rows=len(V)
                    if self.rows is None: self.rows=rows
                    for r,w in enumerate(V):
                        ww=w
                        if scale is not None:
                            if isinstance(scale,list): ww*=scale[r]
                            else: ww*=scale
                        self.add_weight(r,img,off,0,sign*ww)
                        self.add_const(r, sign*ww*cb)
                    return
                info=sample_info(sexpr)
                if info is None:
                    raise RuntimeError('vtimesv scalar non-sample: '+fmt(sexpr)[:100])
                img=info['image']; off=info['offset']
                rows=len(V)
                if self.rows is None: self.rows=rows
                for r,w in enumerate(V):
                    ww=w
                    if scale is not None:
                        if isinstance(scale,list): ww*=scale[r]
                        else: ww*=scale
                    self.add_weight(r,img,off,0,sign*ww)
                return
            if name=='vec':
                # vector of separately built components; not expected in linear conv core? treat each comp separately
                raise RuntimeError('vec op in conv collector')
            raise RuntimeError('unsupported core op '+name+' in '+fmt(e)[:100])
        # sample direct (not used)
        raise RuntimeError('unexpected node '+str(e.tag))

def extract_conv_from_core(core):
    c=ConvCollector()
    c.collect(core)
    return c

