# SPDX-License-Identifier: MIT
"""Helpers shared by the layer extractors."""
import sys, math
from .spv import Module, f32_from_u32
from .sym import Evaluator, E, isc, decode_const, fmt
from .lin import Linearizer, FAIL, coord_sig, off_key

def const_val(m,e):
    if isinstance(e,E) and e.tag=='const':
        return e.a
    return None

def is_vec_const(e):
    return isinstance(e,E) and e.tag=='const'

def vec_const_val(e):
    v=e.a
    if isinstance(v,list): return list(v)
    return v

def match_norm_vec(e):
    """Match ((core - mean) * scale) + bias with constant vec4s.
    Return (core, mean, scale, bias) or (e, 0,1,0) if no norm."""
    if not isinstance(e,E) or e.tag!='op': return None
    if e.a=='fadd' and len(e.b)==2:
        a,b=e.b
        if is_vec_const(b):
            bias=vec_const_val(b)
            r=match_norm_vec(a)
            if r is not None:
                core,mean,scale,bias0=r
                if bias0==0:
                    return (core, mean, scale, bias)
            # try a as core*scale with no mean
            if isinstance(a,E) and a.tag=='op' and a.a=='fmul':
                x,y=a.b
                if is_vec_const(y):
                    return (x, [0.0]*len(vec_const_val(y)) if isinstance(vec_const_val(y),list) else 0.0, vec_const_val(y), bias)
                if is_vec_const(x):
                    return (y, [0.0]*len(vec_const_val(x)) if isinstance(vec_const_val(x),list) else 0.0, vec_const_val(x), bias)
            # only bias
            return (a, 0, 1, bias)
        if is_vec_const(a):
            bias=vec_const_val(a)
            r=match_norm_vec(b)
            if r is not None:
                core,mean,scale,bias0=r
                if bias0==0:
                    return (core, mean, scale, bias)
            return (b, 0,1,bias)
    if e.a=='fmul':
        x,y=e.b
        if is_vec_const(y) and not is_vec_const(x):
            scale=vec_const_val(y)
            r=match_norm_vec(x)
            if r is not None:
                core,mean,scale0,bias0=r
                # if r had bias nonzero maybe don't
                if all(v==0 for v in (bias0 if isinstance(bias0,list) else [bias0])):
                    return (core, mean, scale, 0)
            if isinstance(x,E) and x.tag=='op' and x.a=='fsub' and is_vec_const(x.b[1]):
                return (x.b[0], vec_const_val(x.b[1]), scale, 0)
            if isinstance(x,E) and x.tag=='op' and x.a=='fadd' and is_vec_const(x.b[1]):
                mc=vec_const_val(x.b[1])
                mean=[-v for v in mc] if isinstance(mc,list) else -mc
                return (x.b[0], mean, scale, 0)
            return (x, 0,1,scale)
        if is_vec_const(x) and not is_vec_const(y):
            return match_norm_vec(E('op','fmul',[y,x],ty=e.ty))
    if e.a=='fsub':
        x,y=e.b
        if is_vec_const(y):
            mean=vec_const_val(y)
            # core might itself be fmul? uncommon order
            return (x, mean, 1, 0)
    return None
