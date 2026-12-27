# SPDX-License-Identifier: MIT
"""Extracts correlation signals and mix layers."""
import sys
from .spv import Module
from .sym import Evaluator, E, isc, fmt
from .lin import coord_sig, off_key
from .extract_common import match_norm_vec

def cnode(v):
    if isinstance(v,list):
        return E('const', list(v))
    return E('const', v)

def scalarize_const(x):
    if isinstance(x,E) and x.tag=='const':
        v=x.a
        return v
    return None

def split_vec(e, n=None):
    """Split vector-ish E into list of scalar component E nodes."""
    if isinstance(e,E):
        if e.tag=='const':
            v=e.a
            if isinstance(v,list):
                if n is None: n=len(v)
                return [E('const', v[i]) for i in range(min(n,len(v)))] + [E('const',0.0)]*(n-len(v))
            if n is None: n=1
            return [E('const',v) for _ in range(n)]
        if e.tag=='op':
            a=e.a
            if a=='dot': return [e]
            if a=='vec':
                comps=[]
                for arg in e.b:
                    if isinstance(arg,E) and arg.tag=='const' and isinstance(arg.a,list):
                        comps.extend(split_vec(arg))
                    else:
                        comps.append(arg)
                if n is not None and len(comps)!=n:
                    if len(comps)==1: comps=comps*n
                return comps
            if a=='insert':
                obj, comp = e.b
                idx=list(e.c)
                if len(idx)==1:
                    base=split_vec(comp)
                    cv=split_vec(obj,1)
                    if idx[0] < len(base): base[idx[0]]=cv[0]
                    else: base.extend([E('const',0.0)]*(idx[0]+1-len(base))); base[idx[0]]=cv[0]
                    return base
            if a=='shuffle':
                v1,v2=e.b; lits=list(e.c)
                src=split_vec(v1)+split_vec(v2)
                out=[]
                for i in lits:
                    if i==0xffffffff: out.append(E('const',0.0))
                    else: out.append(src[i])
                return out
            if a=='extract':
                base=e.b[0]; idx=list(e.c)
                if len(idx)>=1:
                    comps=split_vec(base)
                    cur=comps[idx[0]]
                    # remaining indices unsupported
                    return [cur]
            if a in ('fadd','fsub','fmul'):
                x=split_vec(e.b[0]); y=split_vec(e.b[1])
                if len(x)==1 and len(y)>1: x=x*len(y)
                if len(y)==1 and len(x)>1: y=y*len(x)
                out=[]
                for xi,yi in zip(x,y):
                    out.append(E('op',a,[xi,yi],ty=e.ty))
                return out
        if e.tag=='sample':
            # each channel as extract
            if n is None: n=4
            return [E('op','extract',[e],[i]) for i in range(n)]
    raise RuntimeError('cannot split '+str(e)[:100])

def flatten_sum(e):
    """Flatten fadd/fsub tree into list of (sign, node)."""
    out=[]
    def rec(x,s):
        if isinstance(x,E) and x.tag=='op' and x.a in ('fadd','fsub'):
            rec(x.b[0],s)
            rec(x.b[1], -s if x.a=='fsub' else s)
        else:
            out.append((s,x))
    rec(e,1.0)
    return out

def sample_key_from_node(e):
    if not isinstance(e,E): return None
    if e.tag=='sample':
        return {'image':e.a,'coord':coord_sig(e.b),'offset':off_key(e.d)}
    if e.tag=='op' and e.a=='extract':
        base=e.b[0]; idx=list(e.c)
        if len(idx)==1 and idx[0]==0:
            r=sample_key_from_node(base)
            if r is not None:
                r=dict(r); r['channel']=0; return r
    return None

def parse_corr_scalar(e):
    """Return list of dot pair records for scalar correlation expression."""
    pairs=[]
    for sign,t in flatten_sum(e):
        if sign!=1.0:
            # allow negative? correlation sums all +
            pass
        if isinstance(t,E) and t.tag=='op' and t.a=='dot':
            a,b=t.b
            ka=sample_key_from_node(a); kb=sample_key_from_node(b)
            if ka is None or kb is None:
                raise RuntimeError('dot non-sample: '+fmt(t)[:120])
            pairs.append({'sign':sign,'a':ka,'b':kb})
        elif isinstance(t,E) and t.tag=='op' and t.a=='fsub':
            raise RuntimeError('nested fsub')
        elif isinstance(t,E) and t.tag=='const':
            v=t.a
            if v==0.0: continue
            raise RuntimeError('const in corr: '+fmt(t))
        else:
            raise RuntimeError('unexpected in corr: '+fmt(t)[:120])
    return pairs

def parse_corr_vec(corr, n):
    comps=split_vec(corr,n)
    return [parse_corr_scalar(c) for c in comps]

def clamp_signal_info(clamp_node):
    if not (isinstance(clamp_node,E) and clamp_node.tag=='op' and clamp_node.a=='clamp'):
        return None
    inner=clamp_node.b[0]
    rr=match_norm_vec(inner)
    if rr is None: return None
    corr,mean,scale,bias=rr
    # determine shape: try vec4 split if corr is vec built via insert/vec; scalar if mean scalar
    if isinstance(mean,list):
        n=len(mean)
    else:
        n=1
    if n==1 and isinstance(corr,E) and corr.tag=='op' and corr.a=='fadd':
        # scalar corr sum
        corr_vec=[corr]
    else:
        corr_vec=split_vec(corr,4)
    corrs=[parse_corr_scalar(c) for c in corr_vec]
    # clamp bounds
    lo=clamp_node.b[1].a if isinstance(clamp_node.b[1],E) and clamp_node.b[1].tag=='const' else None
    hi=clamp_node.b[2].a if isinstance(clamp_node.b[2],E) and clamp_node.b[2].tag=='const' else None
    if isinstance(lo,list):
        lo=float(lo[0]) if all(float(x)==float(lo[0]) for x in lo) else lo
    if isinstance(hi,list):
        hi=float(hi[0]) if all(float(x)==float(hi[0]) for x in hi) else hi
    return {
        'channels': len(corrs),
        'mean': mean, 'scale': scale, 'bias': bias,
        'clamp_min': lo, 'clamp_max': hi,
        'correlations': corrs
    }

def signal_sig(info):
    # hashable canonical signature
    def pair_rec(p):
        a=p['a']; b=p['b']
        return (p['sign'], a['image'], a['coord'], a['offset'], a.get('channel'), b['image'], b['coord'], b['offset'], b.get('channel'))
    return (info['channels'], repr(info['mean']), repr(info['scale']), repr(info['bias']),
            tuple(tuple(pair_rec(p) for p in comp) for comp in info['correlations']))

def collect_signal_nodes(stores):
    """Traverse AST of stores, return ordered unique clamp nodes and map id->info."""
    nodes={}
    order=[]
    def walk(e):
        if not isinstance(e,E): return
        if e.tag=='op':
            if e.a=='clamp':
                info=clamp_signal_info(e)
                if info is not None:
                    sig=signal_sig(info)
                    if sig not in nodes:
                        nodes[sig]=(len(order),e,info)
                        order.append(sig)
                    # still traverse inner? no
                    return
            for x in e.b: walk(x)
    for img,coord,val,ins in stores:
        walk(val)
    return order,nodes

def extract_mix_terms(store_val, sig_to_idx):
    """Extract outer norm and mix terms of store_val.
    Return (norm tuple, terms list) where each term dict has out matrix dims / signal idx / input offset."""
    rr=match_norm_vec(store_val)
    if rr is None: return None
    core,mean,scale,bias=rr
    terms=[]
    for sign,t in flatten_sum(core):
        if isinstance(t,E) and t.tag=='op' and t.a=='mtimesv':
            mat=t.d.a; arg=t.b[0]
            info=clamp_signal_info(arg)
            if info is None:
                raise RuntimeError('mtimesv mix non-clamp: '+fmt(arg)[:120])
            sig=signal_sig(info)
            terms.append({'kind':'mat','sign':sign,'signal':sig_to_idx[sig],
                          'matrix':mat,'out_dim':len(mat[0]) if mat else 0,'in_dim':len(mat)})
        elif isinstance(t,E) and t.tag=='op' and t.a=='vtimesv':
            vec=t.b[0].a; arg=t.b[1]
            info=clamp_signal_info(arg)
            if info is None:
                # maybe arg is extract/clamp? print
                raise RuntimeError('vtimesv mix non-clamp: '+fmt(arg)[:120]+' vec '+str(vec)[:40])
            sig=signal_sig(info)
            terms.append({'kind':'vec','sign':sign,'signal':sig_to_idx[sig],
                          'vector':vec,'out_dim':len(vec),'in_dim':1})
        else:
            # constant? e.g. none
            if isinstance(t,E) and t.tag=='const': continue
            raise RuntimeError('unexpected mix term: '+fmt(t)[:120])
    return (core,mean,scale,bias,terms)

