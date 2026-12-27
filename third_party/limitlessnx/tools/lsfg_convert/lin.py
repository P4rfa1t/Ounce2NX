# SPDX-License-Identifier: MIT
"""Linearizes evaluated expressions into tap and weight form."""
from .sym import E, isc, const, fmt, decode_const
from .spv import Module

FAIL = object()

def vec_len_from_type(m, tyid):
    t=m.types.get(tyid,{})
    k=t.get('kind')
    if k=='float' or k=='int' or k=='bool': return 1
    if k=='vector': return t['count']
    if k=='matrix':
        ct=m.types.get(t['coltype'],{})
        return (t['cols'], ct.get('count'))
    return None

def lin_len(m, e):
    # determine number of components of a linear value
    if e.ty is not None:
        n=vec_len_from_type(m, e.ty)
        if isinstance(n,int): return n
        if isinstance(n,tuple): return n[0]*n[1]
    if isc(e):
        if isinstance(e.a,list):
            # nested matrix/vector
            if e.a and isinstance(e.a[0],list): return len(e.a)*len(e.a[0])
            return len(e.a)
        return 1
    if e.tag=='sample': return 4
    return None

def dict_add(a,b,sign=1.0):
    r=dict(a)
    for k,v in b.items():
        r[k]=r.get(k,0.0)+sign*v
        if r[k]==0.0: del r[k]
    return r

def dict_scale(a,s):
    if s==0.0: return {}
    return {k:v*s for k,v in a.items() if v*s!=0.0}

def const_to_components(v):
    if isinstance(v,list):
        if v and isinstance(v[0],list):
            out=[]; cols=len(v); rows=len(v[0])
            # flatten columns? for matrix we won't use as vector usually
            for c in range(cols):
                for r in range(rows): out.append(v[c][r])
            return out
        return list(v)
    return [v]

def sample_key(e, chan):
    # e is sample E: a=image, b=coord, d=offset
    coord=e.b
    off=e.d
    return ('sample', str(e.a), coord_sig(coord), off_key(off), chan)

def coord_sig(e):
    """Compact structural signature for coordinate expression (for grouping leaves)."""
    if not isinstance(e,E): return str(e)
    if e.tag=='const': return 'c'
    if e.tag=='var': return e.a
    if e.tag=='cb': return 'cb.'+e.a
    if e.tag=='gid': return 'gid'
    if e.tag=='lid': return 'lid'
    if e.tag=='size': return 'size('+e.a+')'
    if e.tag=='sample': return 'S('+str(e.a)+','+coord_sig(e.b)+','+str(off_key(e.d))+')'
    if e.tag=='fetch': return 'F('+e.a+')'
    if e.tag=='op':
        name=e.a; args=e.b
        if name=='vec': return 'vec('+','.join(coord_sig(x) for x in args)+')'
        if name=='utof': return 'f('+coord_sig(args[0])+')'
        if name=='shuffle': return 'sh('+coord_sig(args[0])+','+coord_sig(args[1])+','+str(e.c)+')'
        if name=='extract': return coord_sig(args[0])+str(e.c)
        if name in ('fadd','fsub','fmul','fdiv'):
            return name+'('+','.join(coord_sig(x) for x in args)+')'
        return name+'('+','.join(coord_sig(x) for x in args)+')'
    return e.tag

def off_key(off):
    if off is None: return None
    if isinstance(off,(list,tuple)): return tuple(off)
    return str(off)

class Linearizer:
    def __init__(self, m):
        self.m=m
    def is_const_vec(self,e):
        return isc(e)
    def const_components(self,e):
        m=self.m
        if not isc(e): return None
        v=e.a
        n=lin_len(m,e)
        comps=const_to_components(v)
        if n is not None and len(comps)!=n:
            # scalar broadcast handled by caller; but if e.ty says vector and value scalar? shouldn't happen
            pass
        return comps
    def lin(self, e):
        """Return list of scalar linear forms (dict leaf_key->coef, key None=const), or FAIL."""
        m=self.m
        if not isinstance(e,E): return FAIL
        if e.tag=='const':
            v=e.a
            n=lin_len(m,e)
            if isinstance(v,list):
                if v and isinstance(v[0],list):
                    vals=[]
                    for col in v: vals.extend(col)
                else: vals=list(v)
            else:
                vals=[v]* (n if isinstance(n,int) else 1)
            return [{None: float(x)} for x in vals]
        if e.tag=='sample':
            return [{sample_key(e,c): 1.0} for c in range(4)]
        if e.tag=='fetch':
            img=e.a
            key=('fetch', img, coord_sig(e.b), None, None)
            return [{('fetch', img, coord_sig(e.b), None, c): 1.0} for c in range(4)]
        if e.tag=='op':
            name=e.a; args=e.b
            if name=='fadd':
                a=self.lin(args[0]); b=self.lin(args[1])
                if a is FAIL or b is FAIL: return FAIL
                return self._binop(a,b,lambda x,y: dict_add(x,y,1.0))
            if name=='fsub':
                a=self.lin(args[0]); b=self.lin(args[1])
                if a is FAIL or b is FAIL: return FAIL
                return self._binop(a,b,lambda x,y: dict_add(x,y,-1.0))
            if name=='fmul':
                a=self.lin(args[0]); b=self.lin(args[1])
                if a is FAIL or b is FAIL: return FAIL
                # one side constant (all keys None)
                def is_const_form(forms): return all(set(f.keys())<= {None} for f in forms)
                if is_const_form(b) and not is_const_form(a):
                    bv=[f.get(None,0.0) for f in b]
                    return self._scale_forms(a,bv)
                if is_const_form(a) and not is_const_form(b):
                    av=[f.get(None,0.0) for f in a]
                    return self._scale_forms(b,av)
                # both const
                if is_const_form(a) and is_const_form(b):
                    av=[f.get(None,0.0) for f in a]; bv=[f.get(None,0.0) for f in b]
                    return self._scale_forms(a,bv)
                # both nonconst -> bilinear fail
                return FAIL
            if name=='fdiv':
                a=self.lin(args[0]); b=self.lin(args[1])
                if a is FAIL or b is FAIL: return FAIL
                if not all(set(f.keys())<={None} for f in b): return FAIL
                bv=[f.get(None,0.0) for f in b]
                return self._scale_forms(a,[1.0/x if x!=0 else float('nan') for x in bv])
            if name=='vtimesv':
                a=self.lin(args[0]); b=self.lin(args[1])
                if a is FAIL or b is FAIL: return FAIL
                def is_const_form(forms): return all(set(f.keys())<= {None} for f in forms)
                if is_const_form(b):
                    return self._scale_forms(a,[f.get(None,0.0) for f in b])
                if is_const_form(a):
                    return self._scale_forms(b,[f.get(None,0.0) for f in a])
                return FAIL
            if name=='mtimesv':
                vec=args[0]; mat=e.d
                lv=self.lin(vec)
                if lv is FAIL or not isc(mat): return FAIL
                M=mat.a  # list of columns, each list rows
                cols=len(M); rows=len(M[0]) if cols else 0
                if len(lv)!=cols: return FAIL
                out=[{} for _ in range(rows)]
                for c in range(cols):
                    col=M[c]
                    for r in range(rows):
                        coef=col[r]
                        out[r]=dict_add(out[r], dict_scale(lv[c], coef), 1.0)
                return out
            if name=='dot':
                a=self.lin(args[0]); b=self.lin(args[1])
                if a is FAIL or b is FAIL: return FAIL
                def is_const_form(forms): return all(set(f.keys())<= {None} for f in forms)
                if is_const_form(b):
                    bv=[f.get(None,0.0) for f in b]
                    acc={}
                    for x,y in zip(a,bv): acc=dict_add(acc, dict_scale(x,y),1.0)
                    return [acc]
                if is_const_form(a):
                    av=[f.get(None,0.0) for f in a]
                    acc={}
                    for x,y in zip(b,av): acc=dict_add(acc, dict_scale(x,y),1.0)
                    return [acc]
                return FAIL
            if name=='vec': # CompositeConstruct
                out=[]
                for arg in args:
                    l=self.lin(arg)
                    if l is FAIL: return FAIL
                    out.extend(l)
                # result type may have fewer/more? vector construct flattens
                n=lin_len(m,e)
                if isinstance(n,int) and len(out)!=n:
                    # maybe scalar broadcast? keep
                    pass
                return out
            if name=='extract':
                base=self.lin(args[0])
                if base is FAIL: return FAIL
                idx=e.c
                cur=base
                for k in idx:
                    cur=[cur[k]]
                return cur
            if name=='shuffle':
                a=self.lin(args[0]); b=self.lin(args[1])
                if a is FAIL or b is FAIL: return FAIL
                src=a+b
                out=[]
                for idx in e.c:
                    if idx==0xffffffff: out.append({None:0.0})
                    else: out.append(src[idx])
                return out
            if name=='insert':
                obj=self.lin(args[0]); comp=self.lin(args[1])
                if obj is FAIL or comp is FAIL: return FAIL
                idx=e.c
                # only support single index into vector
                if len(idx)==1:
                    obj=list(obj); obj[idx[0]]=comp[0]; return obj
                return FAIL
            if name=='utof':
                a=self.lin(args[0])
                if a is FAIL: return FAIL
                return a
            if name in ('ite','select'):
                # not handled by linearizer (conditional)
                return FAIL
            if name in ('clamp','step','exp','fma','abs','pow','sqrt','mix','cos','sin'):
                return FAIL
            return FAIL
        if e.tag=='cb' or e.tag=='shared':
            return FAIL
        return FAIL
    def _binop(self,a,b,fn):
        # broadcast scalar to vector if needed
        if len(a)==1 and len(b)>1: a=a*len(b)
        if len(b)==1 and len(a)>1: b=b*len(a)
        if len(a)!=len(b): return FAIL
        return [fn(x,y) for x,y in zip(a,b)]
    def _scale_forms(self,forms,scalars):
        if len(scalars)==1 and len(forms)>1: scalars=scalars*len(forms)
        if len(forms)==1 and len(scalars)>1: forms=forms*len(scalars)
        if len(scalars)!=len(forms): return FAIL
        return [dict_scale(f,s) for f,s in zip(forms,scalars)]

def linearize_store(m, val):
    lz=Linearizer(m)
    res=lz.lin(val)
    return res
