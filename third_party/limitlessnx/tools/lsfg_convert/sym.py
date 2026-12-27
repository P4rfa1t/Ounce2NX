# SPDX-License-Identifier: MIT
"""Symbolic evaluator over SPIR-V instructions."""
import struct, math, json
from .spv import Module, f32_from_u32

# ---------- typed constant decoding ----------
def type_desc(m, tyid):
    return m.types.get(tyid)

def zero_const(m, tyid):
    t = m.types.get(tyid, {})
    k = t.get('kind')
    if k == 'float': return 0.0
    if k == 'int': return 0
    if k == 'bool': return False
    if k == 'vector': return [zero_const(m, t['elem']) for _ in range(t['count'])]
    if k == 'matrix': return [zero_const(m, t['coltype']) for _ in range(t['cols'])]
    if k == 'array':
        n = m.const_value(t['length_id'])
        return [zero_const(m, t['elem']) for _ in range(int(n))]
    if k == 'struct': return [zero_const(m, x) for x in t['members']]
    return None

def decode_const(m, id_):
    """Return nested python value matching SPIR-V type layout (matrix = list of columns)."""
    ins = m.by_id.get(id_)
    if ins is None:
        # maybe constant alias? just consts
        v = m.consts.get(id_)
        if isinstance(v, tuple) and v and v[0]=='null':
            return zero_const(m, m.by_id[id_].type_id if id_ in m.by_id else 0)
        return v
    ty = m.types.get(ins.type_id, {})
    k = ty.get('kind')
    if ins.opcode == 43: # OpConstant
        v = m.consts[id_]
        return v
    if ins.opcode in (41,42):
        return ins.opcode == 41
    if ins.opcode == 46: # null
        return zero_const(m, ins.type_id)
    if ins.opcode == 44: # composite
        kids = ins.operands  # ids w[3:]
        return [decode_const(m, c) for c in kids]
    # fall back
    return m.const_value(id_)

def is_const_id(m, id_):
    ins = m.by_id.get(id_)
    return ins is not None and ins.opcode in (41,42,43,44,46)

# ---------- AST ----------
class E:
    __slots__ = ('tag','a','b','c','d','ty')
    def __init__(self, tag, a=None, b=None, c=None, d=None, ty=None):
        self.tag=tag; self.a=a; self.b=b; self.c=c; self.d=d; self.ty=ty
    def __repr__(self):
        return fmt(self)

def const(v, ty=None): return E('const', v, ty=ty)
def isc(e): return isinstance(e,E) and e.tag=='const'

def fmt(e, depth=0):
    if not isinstance(e,E): return str(e)
    if e.tag=='const':
        return fmtval(e.a)
    if e.tag=='var': return e.a
    if e.tag=='cb': return 'cb.'+e.a
    if e.tag=='gid': return 'gid'
    if e.tag=='lid': return 'lid'
    if e.tag=='sample':
        # a=img, b=coord, c=lod, d=offset
        s=f"tex({e.a},{fmt(e.b)})"
        if e.d: s+=f"[{e.d}]"
        return s
    if e.tag=='fetch': return f"fetch({e.a},{fmt(e.b)})"
    if e.tag=='size': return f"texSize({e.a})"
    if e.tag=='shared': return f"shared[{','.join(fmt(x) for x in e.b)}]"
    if e.tag=='op':
        name=e.a
        args=e.b
        if name in ('fadd','add'):
            return '('+'+'.join(fmt(x) for x in args)+')'
        if name=='fsub': return '('+fmt(args[0])+'-'+fmt(args[1])+')'
        if name=='fmul':
            return '('+'*'.join(fmt(x) for x in args)+')'
        if name=='fdiv': return '('+fmt(args[0])+'/'+fmt(args[1])+')'
        if name=='dot': return f"dot({fmt(args[0])},{fmt(args[1])})"
        if name=='vtimesv': return f"{fmt(args[0])}*{fmt(args[1])}"
        if name=='vec': return 'vec('+','.join(fmt(x) for x in args)+')'
        if name=='extract': return f"{fmt(args[0])}{list(e.c)}"
        if name=='shuffle': return f"shuf({fmt(args[0])},{fmt(args[1])},{e.c})"
        if name=='insert': return f"insert({fmt(args[0])},{fmt(args[1])},{e.c})"
        if name=='mtimesv': return f"M{e.c}*({fmt(args[0])})"
        if name=='fma': return f"fma({fmt(args[0])},{fmt(args[1])},{fmt(args[2])})"
        if name=='sharedwrite': return fmt(args[0])+'='+fmt(args[1])
        if name=='sampled': return f"sampled({e.a},{e.b})"
        if name=='ite': return f"ite({fmt(args[0])},{fmt(args[1])},{fmt(args[2])})"
        if name=='not': return f"!({fmt(args[0])})"
        if name=='ieq': return f"({fmt(args[0])}=={fmt(args[1])})"
        if name=='ine': return f"({fmt(args[0])}!={fmt(args[1])})"
        if name=='clamp': return f"clamp({fmt(args[0])},{fmt(args[1])},{fmt(args[2])})"
        if name=='select': return f"select({fmt(args[0])},{fmt(args[1])},{fmt(args[2])})"
        return name+'('+','.join(fmt(x) for x in args)+')'
    return f"<{e.tag}>"

def fmtval(v, maxlist=12):
    if isinstance(v, float):
        # exact shortest repr; also show compact
        return repr(v)
    if isinstance(v, list):
        if len(v)>maxlist:
            return '['+','.join(fmtval(x) for x in v[:maxlist])+f',...len{len(v)}]'
        return '['+', '.join(fmtval(x) for x in v)+']'
    return repr(v)

# shape helpers on E (for constant nodes only or tracked)
def const_shape_from_type(m, tyid):
    t=m.types.get(tyid,{})
    k=t.get('kind')
    if k=='float': return ()
    if k=='int': return ()
    if k=='vector': return (t['count'],)
    if k=='matrix':
        ct=m.types.get(t['coltype'],{})
        return (t['cols'], ct.get('count'))
    return None

# ---------- GLSL.std.450 ext inst names ----------
EXT_NAMES = {
 1:'Round',2:'RoundEven',3:'Trunc',4:'FAbs',5:'SAbs',6:'FSign',7:'SSign',8:'Floor',
 9:'Ceil',10:'Fract',11:'Radians',12:'Degrees',13:'Sin',14:'Cos',15:'Tan',16:'Asin',
 17:'Acos',18:'Atan',19:'Sinh',20:'Cosh',21:'Tanh',22:'Asinh',23:'Acosh',24:'Atanh',
 25:'Atan2',26:'Pow',27:'Exp',28:'Log',29:'Exp2',30:'Log2',31:'Sqrt',32:'InverseSqrt',
 33:'Determinant',34:'MatrixInverse',37:'FMin',38:'UMin',39:'SMin',40:'FMax',41:'UMax',
 42:'SMax',43:'FClamp',44:'UClamp',45:'SClamp',46:'FMix',48:'Step',49:'SmoothStep',
 50:'Fma',51:'Frexp',52:'FrexpStruct',53:'Ldexp'
}

def _broadcast_unary(v, fn):
    if isinstance(v,list): return [_broadcast_unary(x,fn) for x in v]
    return fn(v)

def _binary(a,b,fn, swap=False):
    if isinstance(a,list) and isinstance(b,list):
        return [_binary(x,y,fn) for x,y in zip(a,b)]
    if isinstance(a,list) and not isinstance(b,list):
        return [_binary(x,b,fn) for x in a]
    if not isinstance(a,list) and isinstance(b,list):
        return [_binary(a,y,fn) for y in b]
    if swap: return fn(b,a)
    return fn(a,b)

def _zero_val_for_ty(m, tyid):
    return zero_const(m, tyid)

def _const_scalar(x):
    return isinstance(x,(int,float,bool))

def eval_arith(m, name, args, tyid=None, extra=None):
    # args are E nodes; constant folding if all const
    vals = [a.a if isc(a) else None for a in args]
    allc = all(isc(a) for a in args)
    if allc:
        if name in ('fadd','iadd'):
            return const(_binary(vals[0], vals[1], lambda x,y: x+y), tyid)
        if name=='fsub':
            return const(_binary(vals[0], vals[1], lambda x,y: x-y), tyid)
        if name=='fmul':
            return const(_binary(vals[0], vals[1], lambda x,y: x*y), tyid)
        if name=='fdiv':
            return const(_binary(vals[0], vals[1], lambda x,y: x/y if y!=0 else math.copysign(math.inf,x)), tyid)
        if name=='imul':
            return const(_binary(vals[0], vals[1], lambda x,y: x*y), tyid)
        if name=='udiv':
            return const(_binary(vals[0], vals[1], lambda x,y: int(x//y) if y else 0), tyid)
        if name=='umod':
            return const(_binary(vals[0], vals[1], lambda x,y: int(x%y) if y else 0), tyid)
        if name=='dot':
            return const(sum(_binary(vals[0],vals[1],lambda x,y:x*y)), tyid)
        if name=='mtimesv':
            M=vals[0]; v=vals[1]
            # M is list of columns, each list rows
            rows=len(M[0]) if M else 0
            out=[0.0]*rows
            for c,col in enumerate(M):
                for r in range(rows):
                    out[r]+=col[r]*v[c]
            return const(out, tyid)
        if name=='vtimesv':
            return const(_binary(vals[0], vals[1], lambda x,y: x*y), tyid)
        if name=='clamp':
            def cl3(x,lo,hi):
                if isinstance(x,list): return [cl3(a,b,c) for a,b,c in zip(x,lo,hi)]
                return max(lo,min(hi,x))
            try: return const(cl3(vals[0],vals[1],vals[2]), tyid)
            except Exception: pass
    # non-constant
    return E('op', name, args, extra, ty=tyid)

class Evaluator:
    def __init__(self, m):
        self.m=m
        self.env={}       # id -> E
        self.mem_image={} # var id -> E name?
        self.sampled={}   # sampledimage result id -> (image var name, sampler var name)
        self.image_vars={}
        self.sampler_vars={}
        self.cb_fields=[] # names ordered by member index
        self.stores=[]    # (image_name, coord E, value E, inst)
        self.samples=[]   # (result id, image_name, sampler_name, coord, lod, offset, mask, inst)
        self.queries=[]
        self.edge_cond={}
        self.block_label=None
        self.blocks=None
        self._init_resources()
        self._eval()

    def _init_resources(self):
        m=self.m
        for v in m.vars:
            nm=m.name_of(v.result_id)
            pt=m.types.get(v.type_id,{})
            if pt.get('kind')=='pointer':
                pointee=m.types.get(pt['pointee'],{})
                kind=pointee.get('kind')
                if kind=='image':
                    self.image_vars[v.result_id]=(nm, pt['pointee'])
                elif kind=='sampler':
                    self.sampler_vars[v.result_id]=nm
        # builtin names from decorations (OpDecorate var BuiltIn value)
        self.builtins={}
        for v in m.vars:
            for dec,args in m.decorations.get(v.result_id,[]):
                if dec==11 and args:
                    self.builtins[v.result_id]=args[0]
        # cb struct fields
        for v in m.vars:
            nm=m.name_of(v.result_id)
            if nm=='cb':
                pt=m.types[v.type_id]; st=m.types[pt['pointee']]
                self.cb_fields=[m.member_names.get((pt['pointee'],i), f'f{i}') for i in range(len(st['members']))]

    def node(self, id_):
        if id_ in self.env: return self.env[id_]
        ins=self.m.by_id.get(id_)
        if ins is None:
            return E('unknown', f'id{id_}')
        if is_const_id(self.m,id_):
            return const(decode_const(self.m,id_), ins.type_id)
        return E('unknown', f'{self.m.name_of(id_)}')

    def _eval(self):
        m=self.m
        # find main function instructions
        main_id=[i for i,n in m.names.items() if n=='main'][0]
        # collect ops in main
        inmain=False
        ops=[]
        for ins in m.insts:
            if ins.opcode==54:
                inmain=(ins.result_id==main_id)
            elif ins.opcode==56:
                if inmain: break
                inmain=False
            elif inmain:
                ops.append(ins)
        # split blocks
        self.blocks=[]; self.label_to_block={}
        for ins in ops:
            if ins.opcode==248:
                self.blocks.append({'label':ins.result_id,'ins':[]})
                self.label_to_block[ins.result_id]=len(self.blocks)-1
            elif self.blocks:
                self.blocks[-1]['ins'].append(ins)
        self.block_cond={}
        if self.blocks:
            self.block_cond[self.blocks[0]['label']] = const(True)
        for bi,blk in enumerate(self.blocks):
            self.block_label=blk['label']
            if self.block_label not in self.block_cond:
                self.block_cond[self.block_label]=const(True)
            for ins in blk['ins']:
                self._exec(ins)

    def _resolve_var(self, id_):
        m=self.m
        seen=set()
        while id_ not in seen:
            seen.add(id_)
            ins=m.by_id.get(id_)
            if ins is None: return id_
            if ins.opcode==59: return id_
            if ins.opcode==61:
                id_=ins.operands[0]
            elif ins.opcode==65:
                id_=ins.operands[0]
            else:
                return id_
        return id_

    def _access_chain(self, ins):
        # operands: base, indices...
        base=ins.operands[0]; idx=ins.operands[1:]
        base_root=self._resolve_var(base)
        nm=self.m.name_of(base_root)
        if nm=='cb' and len(idx)>=1:
            # index is constant int id
            which=self.m.const_value(idx[0])
            if which is not None and 0<=which<len(self.cb_fields):
                return E('cb', self.cb_fields[which], ty=ins.type_id)
            return E('cb', f'?{which}', ty=ins.type_id)
        if nm=='gs':
            # shared array index
            vals=[self.m.const_value(x) if is_const_id(self.m,x) else None for x in idx]
            idxnodes=[const(v) if v is not None else self.node(x) for x,v in zip(idx,vals)]
            return E('shared', 'gs', idxnodes, ty=ins.type_id)
        return E('ptr', nm, [self.node(x) for x in idx], ty=ins.type_id)

    def _exec(self, ins):
        m=self.m; op=ins.opcode; name=ins.name
        def n(id_): return self.node(id_)
        if op==59: # OpVariable
            pass
        elif op==61: # OpLoad
            ptr_id=ins.operands[0]
            root=self._resolve_var(ptr_id)
            root_ins=m.by_id.get(root)
            root_nm=m.name_of(root)
            # cb access chain?
            pi=m.by_id.get(ptr_id)
            if pi is not None and pi.opcode==65:
                e=self._access_chain(pi)
                self.env[ins.result_id]=e
            elif root_ins is not None and root_ins.opcode==59:
                pt=m.types.get(root_ins.type_id,{})
                st=pt.get('storage')
                if st==0: # uniform constant
                    pt2=m.types.get(pt['pointee'],{})
                    k=pt2.get('kind')
                    if k=='image':
                        self.env[ins.result_id]=E('var', root_nm, root, ty=ins.type_id)
                    elif k=='sampler':
                        self.env[ins.result_id]=E('var', root_nm, root, ty=ins.type_id)
                    else:
                        self.env[ins.result_id]=E('var', root_nm, root, ty=ins.type_id)
                elif st==1: # input builtin
                    bi=self.builtins.get(root)
                    if bi==28 or 'Global' in root_nm:
                        self.env[ins.result_id]=E('gid', ty=ins.type_id)
                    elif bi==27 or 'Local' in root_nm:
                        self.env[ins.result_id]=E('lid', ty=ins.type_id)
                    elif bi==26:
                        self.env[ins.result_id]=E('wgid', ty=ins.type_id)
                    else:
                        self.env[ins.result_id]=E('input', root_nm, ty=ins.type_id)
                elif st==3: # Output
                    self.env[ins.result_id]=E('output', root_nm, ty=ins.type_id)
                elif st==4: # Workgroup
                    self.env[ins.result_id]=E('sharedptr', root_nm, ty=ins.type_id)
                else:
                    self.env[ins.result_id]=E('var', root_nm, ty=ins.type_id)
            else:
                self.env[ins.result_id]=E('load', n(ptr_id), ty=ins.type_id)
        elif op==62: # OpStore
            ptr_id=ins.operands[0]; obj_id=ins.operands[1]
            root=self._resolve_var(ptr_id)
            root_nm=m.name_of(root)
            if root_nm=='gs':
                # shared store: record as sharedwrite
                pi=m.by_id.get(ptr_id)
                if pi and pi.opcode==65:
                    e=self._access_chain(pi)
                    self.env[ins.result_id]=E('op','sharedwrite',[e, n(obj_id)], ty=None)
            else:
                # image store? ptr is OpLoad image result then OpImageWrite normally; store only for variables/shared
                pass
        elif op==65:
            self.env[ins.result_id]=self._access_chain(ins)
        elif op==71: pass
        elif op==86: # OpSampledImage
            img=n(ins.operands[0]); smp=n(ins.operands[1])
            self.env[ins.result_id]=E('sampled', img.a if isinstance(img,E) else str(img), smp.a if isinstance(smp,E) else str(smp), ty=ins.type_id)
        elif op==88: # OpImageSampleExplicitLod
            si=ins.operands[0]; coord=n(ins.operands[1])
            mask=ins.operands[2] if len(ins.operands)>2 else 0
            extras=ins.operands[3:]
            # decode extras by bit order
            ei=0; lod=None; off=None; bias=None; grad=None
            for bit,key in [(0,'Bias'),(1,'Lod'),(2,'Grad'),(3,'ConstOffset'),(4,'Offset')]:
                if mask & (1<<bit):
                    if key=='Grad':
                        grad=(extras[ei],extras[ei+1]); ei+=2
                    elif key=='Bias': bias=n(extras[ei]); ei+=1
                    elif key=='Lod': lod=n(extras[ei]); ei+=1
                    elif key in ('ConstOffset','Offset'):
                        oid=extras[ei]; ei+=1
                        ov=decode_const(m,oid) if is_const_id(m,oid) else n(oid)
                        if isinstance(ov,E): ov=ov
                        off=ov
            samp=n(si)
            if isinstance(samp,E) and samp.tag=='sampled':
                img_nm=samp.a; smp_nm=samp.b
            else:
                img_nm=str(samp); smp_nm='?'
            e=E('sample', img_nm, coord, lod, off, ty=ins.type_id)
            self.env[ins.result_id]=e
            self.samples.append((ins.result_id,img_nm,smp_nm,coord,lod,off,mask,ins))
        elif op==95: # OpImageFetch
            img=n(ins.operands[0]); coord=n(ins.operands[1])
            mask=ins.operands[2] if len(ins.operands)>2 else 0
            img_nm=img.a if isinstance(img,E) and img.tag=='var' else str(img)
            self.env[ins.result_id]=E('fetch', img_nm, coord, ty=ins.type_id)
        elif op==99: # OpImageWrite
            img=n(ins.operands[0]); coord=n(ins.operands[1]); val=n(ins.operands[2])
            img_nm=img.a if isinstance(img,E) and img.tag=='var' else str(img)
            self.stores.append((img_nm, coord, val, ins))
        elif op==103: # ImageQuerySizeLod
            img=n(ins.operands[0]); img_nm=img.a if isinstance(img,E) and img.tag=='var' else str(img)
            e=E('size', img_nm, ty=ins.type_id)
            self.env[ins.result_id]=e
        elif op in (112,113): # ConvertUToF/UConvert
            a=n(ins.operands[0])
            if isc(a):
                v=a.a
                if isinstance(v,list): v=[float(x) for x in v]
                else: v=float(v)
                self.env[ins.result_id]=const(v, ins.type_id)
            else:
                self.env[ins.result_id]=E('op','utof',[a], ty=ins.type_id)
        elif op==124: # Bitcast
            self.env[ins.result_id]=n(ins.operands[0])
        elif op==79: # VectorShuffle
            v1=n(ins.operands[0]); v2=n(ins.operands[1]); lits=ins.operands[2:]
            # fold if constants
            if isc(v1) and isc(v2):
                a=v1.a; b=v2.a
                out=[]
                for idx in lits:
                    if idx==0xffffffff: out.append(0.0)
                    elif idx<len(a): out.append(a[idx])
                    else: out.append(b[idx-len(a)])
                self.env[ins.result_id]=const(out, ins.type_id)
            else:
                self.env[ins.result_id]=E('op','shuffle',[v1,v2], list(lits), ty=ins.type_id)
        elif op==80: # CompositeConstruct
            args=[n(x) for x in ins.operands]
            if all(isc(x) for x in args):
                vals=[]
                for x in args:
                    if isinstance(x.a,list): vals.extend(x.a)
                    else: vals.append(x.a)
                self.env[ins.result_id]=const(vals, ins.type_id)
            else:
                self.env[ins.result_id]=E('op','vec',args, ty=ins.type_id)
        elif op==81: # CompositeExtract
            comp=n(ins.operands[0]); idx=list(ins.operands[1:])
            if isc(comp):
                v=comp.a
                for k in idx: v=v[k]
                self.env[ins.result_id]=const(v, ins.type_id)
            else:
                self.env[ins.result_id]=E('op','extract',[comp], idx, ty=ins.type_id)
        elif op==82: # CompositeInsert
            obj=n(ins.operands[0]); comp=n(ins.operands[1]); idx=list(ins.operands[2:])
            if isc(obj) and isc(comp):
                # deep copy
                import copy
                v=copy.deepcopy(comp.a); cur=v; cobj=obj.a
                for k in idx[:-1]:
                    cur=cur[k]
                cur[idx[-1]]=cobj
                self.env[ins.result_id]=const(v, ins.type_id)
            else:
                self.env[ins.result_id]=E('op','insert',[obj,comp], idx, ty=ins.type_id)
        elif op==12: # ExtInst
            setid=ins.operands[0]; instnum=ins.operands[1]; args=[n(x) for x in ins.operands[2:]]
            ename=EXT_NAMES.get(instnum, f'ext{instnum}')
            lname={'Fma':'fma','Exp':'exp','FClamp':'clamp','Step':'step','FAbs':'abs','FMix':'mix','Sqrt':'sqrt','Cos':'cos','Sin':'sin'}.get(ename, ename.lower())
            if ename=='Fma':
                if all(isc(x) for x in args):
                    res=_binary(_binary(args[0].a,args[1].a,lambda x,y:x*y),args[2].a,lambda x,y:x+y)
                    self.env[ins.result_id]=const(res, ins.type_id)
                else:
                    self.env[ins.result_id]=E('op','fma',args, ty=ins.type_id)
            elif ename=='Step':
                if all(isc(x) for x in args):
                    def stp(edge,x): return 1.0 if x>=edge else 0.0
                    self.env[ins.result_id]=const(_binary(args[1].a,args[0].a,lambda x,e: stp(e,x)), ins.type_id)
                else:
                    self.env[ins.result_id]=E('op','step',args, ty=ins.type_id)
            elif ename=='FClamp':
                self.env[ins.result_id]=E('op','clamp',args, ty=ins.type_id)
            else:
                if all(isc(x) for x in args):
                    try:
                        if ename=='Exp': val=_broadcast_unary(args[0].a, math.exp)
                        elif ename=='FAbs': val=_broadcast_unary(args[0].a, abs)
                        elif ename=='Pow': val=_binary(args[0].a,args[1].a, lambda x,y: abs(x)**y)
                        elif ename=='Sqrt': val=_broadcast_unary(args[0].a, math.sqrt)
                        else: raise ValueError
                        self.env[ins.result_id]=const(val, ins.type_id)
                    except Exception:
                        self.env[ins.result_id]=E('op',lname,args, ty=ins.type_id)
                else:
                    self.env[ins.result_id]=E('op',lname,args, ty=ins.type_id)
        elif op in (128,129,131,132,133,134,136,137):
            nm={128:'iadd',129:'fadd',131:'fsub',132:'imul',133:'fmul',134:'udiv',136:'fdiv',137:'umod'}[op]
            args=[n(ins.operands[0]), n(ins.operands[1])]
            if nm in ('iadd','imul','udiv','umod'):
                if all(isc(x) for x in args):
                    a,b=args[0].a,args[1].a
                    v={'iadd':a+b,'imul':a*b,'udiv':int(a//b) if b else 0,'umod':int(a%b) if b else 0}[nm]
                    self.env[ins.result_id]=const(v, ins.type_id)
                else:
                    self.env[ins.result_id]=E('op',nm,args, ty=ins.type_id)
            else:
                self.env[ins.result_id]=eval_arith(m, nm, args, ins.type_id)
        elif op==142: # VectorTimesScalar
            args=[n(ins.operands[0]), n(ins.operands[1])]
            self.env[ins.result_id]=eval_arith(m,'vtimesv',args,ins.type_id)
        elif op==145: # MatrixTimesVector
            mat=n(ins.operands[0]); vec=n(ins.operands[1])
            if isc(mat) and isc(vec):
                M=mat.a; v=vec.a
                rows=len(M[0]) if M else 0
                out=[0.0]*rows
                for c,col in enumerate(M):
                    for r in range(rows): out[r]+=col[r]*v[c]
                self.env[ins.result_id]=const(out, ins.type_id)
            else:
                # find matrix shape from operand's SPIR-V type
                mat_ins=m.by_id.get(ins.operands[0])
                shape=None
                if mat_ins:
                    mt=m.types.get(mat_ins.type_id,{})
                    if mt.get('kind')=='matrix':
                        ct=m.types.get(mt['coltype'],{})
                        shape=(mt['cols'], ct.get('count'))
                self.env[ins.result_id]=E('op','mtimesv',[vec], shape, mat, ty=ins.type_id)
        elif op==148: # Dot
            args=[n(ins.operands[0]), n(ins.operands[1])]
            self.env[ins.result_id]=eval_arith(m,'dot',args,ins.type_id)
        elif op in (170,171): # IEqual, INotEqual
            args=[n(ins.operands[0]), n(ins.operands[1])]
            nm='ieq' if op==170 else 'ine'
            if all(isc(x) for x in args):
                v=(args[0].a==args[1].a) if op==170 else (args[0].a!=args[1].a)
                self.env[ins.result_id]=const(v, ins.type_id)
            else:
                self.env[ins.result_id]=E('op',nm,args, ty=ins.type_id)
        elif op==168: # LogicalNot
            a=n(ins.operands[0])
            if isc(a): self.env[ins.result_id]=const(not a.a, ins.type_id)
            else: self.env[ins.result_id]=E('op','not',[a], ty=ins.type_id)
        elif op==247: pass
        elif op==248:
            pass
        elif op==249: # Branch
            tgt=ins.operands[0]
            bc=self.block_cond.get(self.block_label, const(True))
            self.edge_cond[(self.block_label,tgt)]=('expr',bc)
            if tgt not in self.block_cond: self.block_cond[tgt]=bc
        elif op==250: # BranchConditional
            cond=n(ins.operands[0]); t=ins.operands[1]; f=ins.operands[2]
            bc=self.block_cond.get(self.block_label, const(True))
            def mk_and(a,b):
                if isc(a) and a.a is True: return b
                if isc(b) and b.a is True: return a
                if isc(a) and a.a is False: return a
                if isc(b) and b.a is False: return b
                return E('op','and',[a,b])
            def mk_not(a):
                if isc(a): return const(not a.a)
                if isinstance(a,E) and a.tag=='op' and a.a=='not' and len(a.b)==1: return a.b[0]
                return E('op','not',[a])
            self.edge_cond[(self.block_label,t)]=('expr',mk_and(bc,cond))
            self.edge_cond[(self.block_label,f)]=('expr',mk_and(bc,mk_not(cond)))
            if t not in self.block_cond: self.block_cond[t]=mk_and(bc,cond)
            if f not in self.block_cond: self.block_cond[f]=mk_and(bc,mk_not(cond))
        elif op==245: # Phi
            pairs=[]
            ops=ins.operands
            for j in range(0,len(ops),2):
                val_id=ops[j]; pred_label=ops[j+1]
                pairs.append((val_id,pred_label))
            if len(pairs)==1:
                self.env[ins.result_id]=n(pairs[0][0])
            else:
                # pair each incoming value with its path condition
                items=[]
                for val_id,pred_label in pairs:
                    ec=self.edge_cond.get((pred_label,self.block_label))
                    items.append((n(val_id), ec))
                # Try to find a condition C such that one path is C and the other is !C
                resolved=None
                # normalize condition expressions to (polarity, repr)
                def strip_not(e):
                    pol=True
                    while isinstance(e,E) and e.tag=='op' and e.a=='not' and len(e.b)==1:
                        pol=not pol; e=e.b[0]
                    return pol,e
                for i in range(len(items)):
                    for j in range(len(items)):
                        if i==j: continue
                        ci=items[i][1]; cj=items[j][1]
                        if not ci or not cj or ci[0]!='expr' or cj[0]!='expr': continue
                        pi,ei=strip_not(ci[1]); pj,ej=strip_not(cj[1])
                        if repr(ei)==repr(ej) and pi!=pj:
                            # if ei true -> whichever has pol True
                            if pi:
                                resolved=E('op','ite',[ei, items[i][0], items[j][0]], ty=ins.type_id)
                            else:
                                resolved=E('op','ite',[ei, items[j][0], items[i][0]], ty=ins.type_id)
                            break
                    if resolved: break
                if resolved is None:
                    resolved=E('op','phi',[n(v) for v,_ in pairs], [l for _,l in pairs], ty=ins.type_id)
                self.env[ins.result_id]=resolved
        elif op in (224,253,254,56):
            pass
        else:
            # unhandled: store unknown
            if ins.result_id is not None:
                self.env[ins.result_id]=E('unknown', f'{name}:{ins.words}')
