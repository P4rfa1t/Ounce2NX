# SPDX-License-Identifier: MIT
"""Minimal SPIR-V binary parser for the frame generation shader modules."""
import struct

from .spirv_ops import OPCODE_NAMES

# Make sure key ones exist
_need = {
    3:'OpSource',5:'OpName',6:'OpMemberName',11:'OpExtInstImport',12:'OpExtInst',
    14:'OpMemoryModel',15:'OpEntryPoint',16:'OpExecutionMode',17:'OpCapability',
    19:'OpTypeVoid',20:'OpTypeBool',21:'OpTypeInt',22:'OpTypeFloat',23:'OpTypeVector',
    24:'OpTypeMatrix',25:'OpTypeImage',26:'OpTypeSampler',27:'OpTypeSampledImage',
    28:'OpTypeArray',30:'OpTypeStruct',32:'OpTypePointer',33:'OpTypeFunction',
    41:'OpConstantTrue',42:'OpConstantFalse',43:'OpConstant',44:'OpConstantComposite',
    46:'OpConstantNull',54:'OpFunction',55:'OpFunctionParameter',56:'OpFunctionEnd',
    59:'OpVariable',61:'OpLoad',62:'OpStore',65:'OpAccessChain',71:'OpDecorate',
    72:'OpMemberDecorate',79:'OpVectorShuffle',80:'OpCompositeConstruct',
    81:'OpCompositeExtract',82:'OpCompositeInsert',86:'OpSampledImage',
    88:'OpImageSampleExplicitLod',95:'OpImageFetch',99:'OpImageWrite',
    103:'OpImageQuerySizeLod',112:'OpConvertUToF',124:'OpBitcast',128:'OpIAdd',
    129:'OpFAdd',131:'OpFSub',132:'OpIMul',133:'OpFMul',134:'OpUDiv',136:'OpFDiv',
    137:'OpUMod',142:'OpVectorTimesScalar',145:'OpMatrixTimesVector',148:'OpDot',
    168:'OpLogicalNot',170:'OpIEqual',171:'OpINotEqual',224:'OpControlBarrier',
    245:'OpPhi',247:'OpSelectionMerge',248:'OpLabel',249:'OpBranch',
    250:'OpBranchConditional',253:'OpReturn',254:'OpReturnValue',
}
for k, v in _need.items():
    OPCODE_NAMES.setdefault(k, v)

def lit_str(words):
    bs = b''.join(struct.pack('<I', w) for w in words)
    return bs.split(b'\0', 1)[0].decode('utf-8', 'replace')

def f32_from_u32(u):
    return struct.unpack('<f', struct.pack('<I', u & 0xffffffff))[0]

def f32_bits(x):
    return struct.unpack('<I', struct.pack('<f', x))[0]

def u32_words_to_type(words, ty):
    # ty is type descriptor ('float','int','uint', vector/matrix info)
    return None

class Inst:
    __slots__ = ('opcode','name','wc','words','type_id','result_id','operands','line')
    def __init__(self, opcode, name, wc, words, line):
        self.opcode=opcode; self.name=name; self.wc=wc; self.words=words; self.line=line
        self.type_id=None; self.result_id=None; self.operands=[]
    def __repr__(self):
        return f'{self.name} {self.words}'

class Module:
    def __init__(self, data):
        self.path=None
        self.raw=data
        words=list(struct.unpack('<%dI'%(len(data)//4), data[:len(data)//4*4]))
        self.magic, self.version, self.generator, self.bound, self.schema = words[:5]
        assert self.magic==0x07230203, hex(self.magic)
        self.idx=5
        self.insts=[]
        self.by_id={}      # id -> defining Inst
        self.types={}      # id -> type descriptor dict
        self.consts={}     # id -> python value
        self.float_bits={} # id -> list of u32 bits (scalar or composite)
        self.names={}      # id -> string (OpName)
        self.member_names={} # (typeid, member) -> name
        self.decorations={} # id -> list of (dec, literals)
        self.member_decorations={}
        self.vars=[]
        self.functions=[]
        self.extinst_imports={}
        self._parse()
    def _u(self, w): return w & 0xffffffff
    def _parse(self):
        words=self.raw and list(struct.unpack('<%dI'%(len(self.raw)//4), self.raw[:len(self.raw)//4*4]))
        i=5; n=len(words)
        while i<n:
            w0=words[i]; wc=w0>>16; op=w0&0xffff
            if wc==0: break
            ws=words[i:i+wc]
            name=OPCODE_NAMES.get(op, f'Op{op}')
            ins=Inst(op, name, wc, ws, i)
            self._decode_operands(ins)
            self.insts.append(ins)
            if ins.result_id is not None:
                self.by_id[ins.result_id]=ins
            i+=wc
    def _decode_operands(self, ins):
        op=ins.opcode; w=ins.words
        def lit_str_at(start):
            return lit_str(w[start:])
        if op in (5,): # OpName
            ins.operands=[w[1], lit_str_at(2)]
            self.names[w[1]]=ins.operands[1]
        elif op==6: # OpMemberName
            ins.operands=[w[1], w[2], lit_str_at(3)]
            self.member_names[(w[1],w[2])]=ins.operands[2]
        elif op==3: # OpSource
            # language, version, optional file, optional source text
            ins.operands=w[1:]
        elif op==11: # ExtInstImport
            ins.result_id=w[1]; ins.operands=[lit_str_at(2)]
            self.extinst_imports[w[1]]=ins.operands[0]
        elif op==12: # ExtInst
            ins.type_id=w[1]; ins.result_id=w[2]; ins.operands=w[3:]
        elif op==14:
            ins.operands=w[1:]
        elif op==15:
            # exec model, entry, name, interfaces...
            ins.operands=[w[1], w[2], lit_str_at(3)]
            # find interface ids after string
            # not needed
        elif op==16:
            ins.operands=w[1:]
        elif op==17:
            ins.operands=[w[1]]
        elif op in (19,20,26): # OpTypeVoid etc
            ins.result_id=w[1]
            self.types[w[1]]={'kind':ins.name[6:].lower()}
        elif op==21:
            ins.result_id=w[1]; ins.operands=[w[2],w[3]]
            self.types[w[1]]={'kind':'int','width':w[2],'signed':bool(w[3])}
        elif op==22:
            ins.result_id=w[1]; ins.operands=[w[2]]
            self.types[w[1]]={'kind':'float','width':w[2]}
        elif op==23:
            ins.result_id=w[1]; ins.operands=[w[2],w[3]]
            self.types[w[1]]={'kind':'vector','elem':w[2],'count':w[3]}
        elif op==24:
            ins.result_id=w[1]; ins.operands=[w[2],w[3]]
            self.types[w[1]]={'kind':'matrix','coltype':w[2],'cols':w[3]}
        elif op==25:
            ins.result_id=w[1]
            # sampled type, dim, depth, arrayed, ms, sampled, format, [access]
            self.types[w[1]]={'kind':'image','sampled_type':w[2],'dim':w[3],'depth':w[4],
                               'arrayed':w[5],'ms':w[6],'sampled':w[7],'format':w[8],
                               'access':w[9] if len(w)>9 else None}
        elif op==27:
            ins.result_id=w[1]; ins.operands=[w[2]]
            self.types[w[1]]={'kind':'sampledimage','image':w[2]}
        elif op==28:
            ins.result_id=w[1]; ins.operands=[w[2],w[3]]
            self.types[w[1]]={'kind':'array','elem':w[2],'length_id':w[3]}
        elif op==30:
            ins.result_id=w[1]; ins.operands=w[2:]
            self.types[w[1]]={'kind':'struct','members':w[2:]}
        elif op==32:
            ins.result_id=w[1]; ins.operands=[w[2],w[3]]
            self.types[w[1]]={'kind':'pointer','storage':w[2],'pointee':w[3]}
        elif op==33:
            ins.result_id=w[1]; ins.operands=w[2:]
            self.types[w[1]]={'kind':'function','ret':w[2],'params':w[3:]}
        elif op in (41,42):
            ins.type_id=w[1]; ins.result_id=w[2]
            self.consts[w[2]]=(op==41)
        elif op==43:
            ins.type_id=w[1]; ins.result_id=w[2]
            ty=self.types.get(w[1],{})
            if ty.get('kind')=='float':
                bits=w[3]; self.float_bits[w[2]]=bits
                self.consts[w[2]]=f32_from_u32(bits)
            elif ty.get('kind')=='int':
                v=w[3]
                if ty.get('signed') and v>=2**31: v-=2**32
                self.consts[w[2]]=v
            else:
                self.consts[w[2]]=w[3:]
        elif op==44:
            ins.type_id=w[1]; ins.result_id=w[2]; ins.operands=w[3:]
            self.consts[w[2]]=('composite',w[3:])
        elif op==46:
            ins.type_id=w[1]; ins.result_id=w[2]
            self.consts[w[2]]=('null',w[1])
        elif op==54:
            ins.type_id=w[1]; ins.result_id=w[2]; ins.operands=[w[3],w[4]]
            self.functions.append(w[2])
        elif op==55:
            # OpFunctionParameter
            ins.type_id=w[1]; ins.result_id=w[2]
        elif op==56:
            pass
        elif op==59:
            ins.type_id=w[1]; ins.result_id=w[2]; ins.operands=[w[3]]+(w[4:] if len(w)>4 else [])
            self.vars.append(ins)
        elif op==61:
            ins.type_id=w[1]; ins.result_id=w[2]; ins.operands=w[3:]
        elif op==62:
            ins.operands=w[1:]
        elif op==65:
            ins.type_id=w[1]; ins.result_id=w[2]; ins.operands=w[3:]
        elif op==71:
            ins.operands=[w[1],w[2]]+w[3:]
            self.decorations.setdefault(w[1],[]).append((w[2],w[3:]))
        elif op==72:
            ins.operands=[w[1],w[2],w[3]]+w[4:]
            self.member_decorations.setdefault((w[1],w[2]),[]).append((w[3],w[4:]))
        elif op==79:
            ins.type_id=w[1]; ins.result_id=w[2]; ins.operands=w[3:]
        elif op==80:
            ins.type_id=w[1]; ins.result_id=w[2]; ins.operands=w[3:]
        elif op in (81,82):
            ins.type_id=w[1]; ins.result_id=w[2]; ins.operands=w[3:]
        elif op==86:
            ins.type_id=w[1]; ins.result_id=w[2]; ins.operands=w[3:]
        elif op==88:
            ins.type_id=w[1]; ins.result_id=w[2]; ins.operands=w[3:]
        elif op==95:
            ins.type_id=w[1]; ins.result_id=w[2]; ins.operands=w[3:]
        elif op==99:
            ins.operands=w[1:]
        elif op==103:
            ins.type_id=w[1]; ins.result_id=w[2]; ins.operands=w[3:]
        elif op in (112,113,124):
            ins.type_id=w[1]; ins.result_id=w[2]; ins.operands=w[3:]
        elif op in (128,129,131,132,133,134,136,137,142,145,148,168,170,171):
            ins.type_id=w[1]; ins.result_id=w[2]; ins.operands=w[3:]
        elif op==224:
            ins.operands=w[1:]
        elif op==245:
            ins.type_id=w[1]; ins.result_id=w[2]; ins.operands=w[3:]
        elif op==247:
            ins.operands=w[1:]
        elif op==248:
            ins.result_id=w[1]
        elif op==249:
            ins.operands=[w[1]]
        elif op==250:
            ins.operands=w[1:]
        elif op==253:
            pass
        elif op==254:
            ins.operands=w[1:]
        else:
            ins.operands=w[1:]

    # --- convenience ---
    def val(self, id_):
        id_ &= 0xffffffff
        if id_ in self.consts:
            v=self.consts[id_]
            if isinstance(v, tuple) and v and v[0]=='null':
                return None
            return v
        return None

    def const_value(self, id_):
        """Recursively evaluate constants incl composites."""
        id_ &= 0xffffffff
        v=self.consts.get(id_)
        if isinstance(v, tuple):
            if v[0]=='null': return None
            if v[0]=='composite':
                return [self.const_value(x) for x in v[1]]
        return v

    def type_of(self, id_):
        ins=self.by_id.get(id_)
        if ins:
            return self.types.get(ins.type_id)
        return None

    def name_of(self, id_):
        return self.names.get(id_, str(id_))

    def variables_by_storage(self):
        out={}
        for v in self.vars:
            t=self.types.get(v.type_id,{})
            st=t.get('storage')
            storage_names={0:'UniformConstant',1:'Input',2:'Uniform',3:'Output',4:'Workgroup',6:'Private',7:'Function',8:'PushConstant'}
            out.setdefault(storage_names.get(st,'?'),[]).append(v)
        return out

    def binding_of(self, var_id):
        for dec,args in self.decorations.get(var_id,[]):
            if dec==33: # Binding
                return args[0]
        return None

    def image_desc(self, var_id):
        v=self.by_id.get(var_id)
        if not v: return None
        pt=self.types.get(v.type_id,{})
        if pt.get('kind')!='pointer': return None
        pointee=self.types.get(pt['pointee'],{})
        if pointee.get('kind')=='image': return pointee
        return None

    def sampler_of_image_use(self, sampled_image_id):
        # return sampler var id if OpSampledImage
        ins=self.by_id.get(sampled_image_id)
        if ins and ins.opcode==86:
            img=ins.operands[0]; smp=ins.operands[1]
            # follow loads to variables
            return self._root_var(smp), self._root_var(img)
        return None,None

    def _root_var(self, id_):
        seen=set()
        while id_ not in seen:
            seen.add(id_)
            ins=self.by_id.get(id_)
            if not ins: return id_
            if ins.opcode==59: return id_
            if ins.opcode==61: # OpLoad pointer
                id_=ins.operands[0]
            elif ins.opcode==65: # OpAccessChain base
                id_=ins.operands[0]
            else:
                return id_
        return id_

