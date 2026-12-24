# SPDX-License-Identifier: MIT
"""Bakes one weight slice into its kernel template: every wt.* reference
becomes a constant, printed with %.9g so each f32 value is exact."""
import re


def fmt(v): return 'vec4(' + ','.join(f'{float(x):.9g}' for x in v) + ')'
def matstr(vals):
    return 'mat4(' + ','.join(fmt(tuple(vals[i*4:i*4+4])) for i in range(4)) + ')'
def vec4s(fs, start, count):
    return [tuple(fs[start+i*4:start+i*4+4]) for i in range(count)]

def bake(kernel, src, floats):
    """Returns template src (generate.generate()'s, for kernel) with its "wt"
    uniform block replaced by the slice's weights as constants."""
    m=re.search(r'layout\(std140, binding = 1\) uniform Weights \{.*?\} wt;\n', src, re.S)
    if not m: raise RuntimeError(f'no weights block in {kernel}')
    idx=0
    if kernel.startswith('conv_'):
        OM={'conv_m1_o1':1,'conv_m1_o2_2x':2,'conv_m2_o2':2,'conv_m2_o4_2x':4,'conv_m4_o4':4,'conv_m2s1_o4':4,'conv_m2s1_o2':2,'conv_s1_o2_2x':2,'conv_s1_o1_2x':1}[kernel]
        bias=vec4s(floats,0,OM); idx=OM*4
        mm=re.search(r'mat4 w4\[\d+\]\[(\d+)\]\[9\]',m.group(0)); nm4=int(mm.group(1)) if mm else 0
        mm=re.search(r'vec4 w1\[\d+\]\[(\d+)\]\[9\]',m.group(0)); nm1=int(mm.group(1)) if mm else 0
        w4={}; w1={}
        for om in range(OM):
            for im in range(nm4):
                for t in range(9):
                    w4[(om,im,t)]=matstr(floats[idx:idx+16]); idx+=16
        for om in range(OM):
            for im in range(nm1):
                for t in range(9):
                    w1[(om,im,t)]=fmt(floats[idx:idx+4]); idx+=4
        src=re.sub(r'wt\.bias\[(\d+)\]',lambda x:f'({fmt(bias[int(x.group(1))])})',src)
        src=re.sub(r'wt\.w4\[(\d+)\]\[(\d+)\]\[(\d+)\]',lambda x:f'({w4[tuple(map(int,x.groups()))]})',src)
        src=re.sub(r'wt\.w1\[(\d+)\]\[(\d+)\]\[(\d+)\]',lambda x:f'({w1[tuple(map(int,x.groups()))]})',src)
    elif kernel.startswith('corr_flow'):
        names=['n1mean','n1scale','n1bias','n2mean','n2scale','n2bias','n3m']
        vals=vec4s(floats,0,7)
        for n,v in zip(names,vals): src=src.replace(f'wt.{n}', f'({fmt(v)})')
        idx=28
    elif kernel.startswith('corr_mix_dual'):
        OM=2 if kernel.endswith('_q') else 1
        sigMean=vec4s(floats,0,12); idx=48
        sigScale=vec4s(floats,idx,12); idx+=48
        sigBias=vec4s(floats,idx,12); idx+=48
        mixBias=vec4s(floats,idx,OM); idx+=OM*4
        mixW={}
        for o in range(OM):
            for j in range(36):
                mixW[(o,j)]=fmt(floats[idx:idx+4]); idx+=4
        src=re.sub(r'wt\.sigMean\[(\d+)\]',lambda x:f'({fmt(sigMean[int(x.group(1))])})',src)
        src=re.sub(r'wt\.sigScale\[(\d+)\]',lambda x:f'({fmt(sigScale[int(x.group(1))])})',src)
        src=re.sub(r'wt\.sigBias\[(\d+)\]',lambda x:f'({fmt(sigBias[int(x.group(1))])})',src)
        src=re.sub(r'wt\.mixBias\[(\d+)\]',lambda x:f'({fmt(mixBias[int(x.group(1))])})',src)
        src=re.sub(r'wt\.mixW\[(\d+)\]\[(\d+)\]',lambda x:f'({mixW[(int(x.group(1)),int(x.group(2)))]})',src)
    elif kernel.startswith('corr_mix_mask'):
        sigMean=vec4s(floats,0,6); idx=24
        sigScale=vec4s(floats,idx,6); idx+=24
        sigBias=vec4s(floats,idx,6); idx+=24
        mixBias=vec4s(floats,idx,2); idx+=8
        mixW={}
        for o in range(2):
            for j in range(18):
                mixW[(o,j)]=fmt(floats[idx:idx+4]); idx+=4
        src=re.sub(r'wt\.sigMean\[(\d+)\]',lambda x:f'({fmt(sigMean[int(x.group(1))])})',src)
        src=re.sub(r'wt\.sigScale\[(\d+)\]',lambda x:f'({fmt(sigScale[int(x.group(1))])})',src)
        src=re.sub(r'wt\.sigBias\[(\d+)\]',lambda x:f'({fmt(sigBias[int(x.group(1))])})',src)
        src=re.sub(r'wt\.mixBias\[(\d+)\]',lambda x:f'({fmt(mixBias[int(x.group(1))])})',src)
        src=re.sub(r'wt\.mixW\[(\d+)\]\[(\d+)\]',lambda x:f'({mixW[(int(x.group(1)),int(x.group(2)))]})',src)
    elif kernel.startswith('flow_update'):
        NM=4 if kernel.endswith('m4') else 2
        bias=floats[0:4]; idx=4
        wa={}; wb={}
        for im in range(NM):
            for t in range(9): wa[(im,t)]=fmt(floats[idx:idx+4]); idx+=4
        for im in range(NM):
            for t in range(9): wb[(im,t)]=fmt(floats[idx:idx+4]); idx+=4
        src=src.replace('wt.bias',f'({fmt(bias)})')
        src=re.sub(r'wt\.wa\[(\d+)\]\[(\d+)\]',lambda x:f'({wa[(int(x.group(1)),int(x.group(2)))]})',src)
        src=re.sub(r'wt\.wb\[(\d+)\]\[(\d+)\]',lambda x:f'({wb[(int(x.group(1)),int(x.group(2)))]})',src)
    elif kernel.startswith('flow_residual'):
        NM=2 if kernel.endswith('m2') else 1
        bias=fmt(floats[0:4]); idx=4
        w={}
        for im in range(NM):
            for t in range(9):
                w[(im,t)]=matstr(floats[idx:idx+16]); idx+=16
        src=src.replace('wt.bias',f'({bias})')
        src=re.sub(r'wt\.w\[(\d+)\]\[(\d+)\]',lambda x:f'({w[(int(x.group(1)),int(x.group(2)))]})',src)
    elif kernel=='guide_mips':
        gw={}; idx=0
        for a in range(2):
            for t in range(9): gw[(a,t)]=fmt(floats[idx:idx+4]); idx+=4
        extra=fmt(floats[idx:idx+4])
        src=re.sub(r'wt\.gw\[(\d+)\]\[(\d+)\]',lambda x:f'({gw[(int(x.group(1)),int(x.group(2)))]})',src)
        src=src.replace('wt.extra',f'({extra})')
    else: raise RuntimeError(kernel)
    src=re.sub(r'layout\(std140, binding = 1\) uniform Weights \{.*?\} wt;\n','',src,flags=re.S)
    if 'wt.' in src: raise RuntimeError(f'leftover wt in {kernel}')
    return src
