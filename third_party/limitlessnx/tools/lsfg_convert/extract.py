# SPDX-License-Identifier: MIT
"""Extracts every module's layers and constants (the "params" model)."""
import json, sys, os, math, struct
from .spv import Module
from .sym import Evaluator, E, isc, decode_const, fmt
from .lin import Linearizer, FAIL, coord_sig, off_key
from .extract_common import match_norm_vec
from .extract_linear import extract_conv_from_core, ConvCollector, sample_info, match_input_affine, const_scalar, const_list
from .extract_signals import collect_signal_nodes, extract_mix_terms, signal_sig, split_vec, parse_corr_scalar, sample_key_from_node

def f32(x): return struct.unpack('<f', struct.pack('<f', float(x)))[0]
def f32bits(x): return struct.unpack('<I', struct.pack('<f', float(x)))[0]

TAP_ORDER=[[-1,-1],[-1,0],[-1,1],[0,-1],[0,0],[0,1],[1,-1],[1,0],[1,1]]
def norm_off(off):
    if off is None: return [0,0]
    return [int(off[0]), int(off[1])]

def off_from_node(offstr):
    if offstr is None: return [0,0]
    if isinstance(offstr,tuple): return [int(offstr[0]),int(offstr[1])]
    return [int(offstr[0]),int(offstr[1])]

FORMAT_NAMES={0:'Unknown',1:'Rgba32f',2:'Rgba16f',3:'R32f',4:'Rgba8',5:'Rgba8Snorm',6:'Rg32f',7:'Rg16f',8:'R11fG11fB10f',9:'R16f',10:'Rgba16',11:'Rgb10A2',12:'Rg16',13:'Rg8',14:'R16',15:'R8'}

# --- runtime/pass metadata ---
SHARED={352,353,354}
QUALITY=set(range(355,378))
PERF=set(range(378,401))


MAIN_LOOP_IDS={357,358,359,360,361,362,363,364,369,370,371,372,355,356,380,381,382,383,384,385,386,387,392,393,394,395,378,379}
ALPHA_SINGLE={365,366,388,389}
ALPHA_DOUBLE={367,368,390,391}
OPTIONAL_CONV={373,374,375,376,396,397,398,399}
OPTIONAL_LOGIT={377,400}
WHITE_BORDER_IDS={355,378,356,379,373,396}

KIND={
 352:'copy_offset',353:'luma_mipmaps',354:'generate_softmax_blend',
 355:'correlation_norm',378:'correlation_norm',
 356:'correlation_mix',379:'correlation_mix',
 357:'conv3x3',380:'conv3x3',361:'conv3x3',384:'conv3x3',
 358:'conv3x3',381:'conv3x3',362:'conv3x3',385:'conv3x3',
 359:'conv3x3',382:'conv3x3',363:'conv3x3',386:'conv3x3',
 365:'conv3x3_scalar_preaffine',388:'conv3x3_scalar_preaffine',
 366:'conv3x3',389:'conv3x3',
 367:'conv3x3_2x',390:'conv3x3_2x',
 368:'conv3x3',391:'conv3x3',
 360:'flow_update_mat4x2',383:'flow_update_mat4x2',
 364:'flow_update_mat4x2',387:'flow_update_mat4x2',
 369:'conv3x3',392:'conv3x3',370:'conv3x3',393:'conv3x3',371:'conv3x3',394:'conv3x3',
 372:'conv3x3_flow_add',395:'conv3x3_flow_add',
 373:'correlation_mix',396:'correlation_mix',
 374:'conv3x3',397:'conv3x3',375:'conv3x3',398:'conv3x3',376:'conv3x3',399:'conv3x3',
 377:'guide_logit_mipmaps',400:'guide_logit_mipmaps'
}
# more specific names by role/order; will be refined below
NAMES={
 352:'copy_offset',353:'luma_mipmaps',354:'generate',
 355:'corr_flow_q',378:'corr_flow_p',
 356:'corr_mix_q',379:'corr_mix_p',
 357:'conv_q_a1',358:'conv_q_a2',359:'conv_q_a3',360:'flow_q_a',
 361:'conv_q_b1',362:'conv_q_b2',363:'conv_q_b3',364:'flow_q_b',
 365:'alpha0_q',366:'alpha1_q',367:'alpha2_q',368:'alpha3_q',
 369:'conv_q_tail1',370:'conv_q_tail2',371:'conv_q_tail3',372:'flow_residual_q',
 373:'mask_corr_mix_q',374:'mask_conv1_q',375:'mask_conv2_q',376:'mask_conv3_q',377:'mask_logit_mip_q',
 380:'conv_p_a1',381:'conv_p_a2',382:'conv_p_a3',383:'flow_p_a',
 384:'conv_p_b1',385:'conv_p_b2',386:'conv_p_b3',387:'flow_p_b',
 388:'alpha0_p',389:'alpha1_p',390:'alpha2_p',391:'alpha3_p',
 392:'conv_p_tail1',393:'conv_p_tail2',394:'conv_p_tail3',395:'flow_residual_p',
 396:'mask_corr_mix_p',397:'mask_conv1_p',398:'mask_conv2_p',399:'mask_conv3_p',400:'mask_logit_mip_p'
}

def cbuffer_info(m, ev):
    cb=None
    for v in m.vars:
        if m.name_of(v.result_id)=='cb':
            pt=m.types[v.type_id]; st=m.types[pt['pointee']]
            names=ev.cb_fields
            fields=[]
            for idx,tid in enumerate(st['members']):
                td=m.types.get(tid,{})
                k=td.get('kind')
                if k=='vector': size=4*td['count']
                elif k in ('int','float'): size=4
                else: size=4
                offs=m.member_decorations.get((pt['pointee'],idx),[])
                off=None
                for dec,args in offs:
                    if dec==35: off=args[0]
                fields.append({'name':names[idx] if idx<len(names) else f'f{idx}','offset':off,'size':size,'type':k if k not in ('int','float') else td.get('kind')+str(td.get('width',32)),'signed':td.get('signed') if k=='int' else None})
            cb={'name':'cb','binding':0,'d3d_register':'b0','fields':fields}
            break
    return cb

def resource_info(m, ev, mid):
    inputs=[]; outputs=[]; samplers=[]
    # map image usage to samplers and ops
    sample_ops={}
    for r,img,smp,coord,lod,off,mask,ins in ev.samples:
        sample_ops.setdefault(img,set()).add(smp)
    # image fetch/query usage
    fetch_imgs=set(); query_imgs=set()
    for ins in m.insts:
        if ins.opcode==95:
            e=ev.node(ins.result_id); fetch_imgs.add(e.a if hasattr(e,'a') else '?')
        if ins.opcode==103:
            e=ev.node(ins.result_id); query_imgs.add(e.a if hasattr(e,'a') else '?')
    smp_binding={}
    for v in m.vars:
        nm=m.name_of(v.result_id); pt=m.types.get(v.type_id,{})
        if pt.get('kind')=='pointer':
            pointee=m.types.get(pt['pointee'],{})
            if pointee.get('kind')=='sampler':
                smp_binding[nm]=m.binding_of(v.result_id)
                samplers.append({'name':nm,'binding':m.binding_of(v.result_id),'d3d_register':'s'+str(m.binding_of(v.result_id)-16),'runtime_state':'clamp_to_edge' if m.binding_of(v.result_id)==17 else ('white_border' if False else 'black_border')})
    for v in m.vars:
        nm=m.name_of(v.result_id); b=m.binding_of(v.result_id); pt=m.types.get(v.type_id,{})
        if pt.get('kind')!='pointer': continue
        pointee=m.types.get(pt['pointee'],{})
        if pointee.get('kind')!='image': continue
        fmt=FORMAT_NAMES.get(pointee.get('format'),str(pointee.get('format')))
        sampled=pointee.get('sampled') # 1 sampled,2 storage
        if b<48:
            smps=sorted(sample_ops.get(nm,[]))
            samp_info=[]
            for sn in smps:
                sb=smp_binding.get(sn)
                state='clamp_to_edge' if sb==17 else 'black_border'
                samp_info.append({'sampler':sn,'binding':sb,'d3d_register':'s'+str(sb-16) if sb is not None else None,'runtime_state':state})
            inputs.append({'name':nm,'binding':b,'d3d_srv_slot':b-32,'d3d_register':'t'+str(b-32),'format':fmt,'sampled_type':'float','dim':'2D','usage':{'sampled':nm in sample_ops,'fetched':nm in fetch_imgs,'size_queried':nm in query_imgs},'samplers':samp_info})
        else:
            hint=format_hint(mid,nm,fmt)
            outputs.append({'name':nm,'binding':b,'d3d_uav_slot':b-48,'format':fmt,'format_hint':hint,'sampled':sampled,'storage_image':sampled==2,'role':''})
    return inputs,outputs,samplers

def format_hint(mid,name,fmt):
    if mid==352: return 'Runtime copy destination color texture: RGBA8_UNORM or RGBA16F (SPIR-V Rgba32f storage qualifier ignored by D3D11)'
    if mid==353: return 'R8_UNORM (SPIR-V R8; runtime DXGI_FORMAT_R8_UNORM)'
    if mid==354: return 'Display/final output target (likely RGBA8_UNORM; SPIR-V Unknown)'
    if mid in (360,364,383,387,372,395): return 'RGBA16F (SPIR-V Rgba16f; runtime DXGI_FORMAT_R16G16B16A16_FLOAT)'
    if mid in (377,400): return 'R8_UNORM (SPIR-V R8; runtime DXGI_FORMAT_R8_UNORM)'
    return 'RGBA8_UNORM (SPIR-V Rgba8; runtime DXGI_FORMAT_R8G8B8A8_UNORM)'

def output_role(mid,name):
    if mid==352: return 'copy_destination'
    if mid==353: return 'luma_mip_'+name[6:] if name.startswith('Output') else 'luma_output'
    if mid==354: return 'generate_output'
    if mid in (360,364,383,387): return 'flow_output'
    if mid in (372,395): return 'flow_output'
    if mid in (377,400): return 'guide_mask_mip_'+name.replace('OutputMip','')
    return 'feature_map_'+name.replace('Output','')

# dispatch strings
def dispatch_info(mid):
    L="L"
    if mid==352:
        return {'kind':'fixed_output','formula':'x=ceil(W_out/8), y=ceil(H_out/8), z=1','local_size':[8,8,1],'note':'runtime W_out=param+0x28, H_out=param+0x2c'}
    if mid==353:
        return {'kind':'fixed_mipmap','formula':'x=ceil(W_int/64), y=ceil(H_int/64), z=1','local_size':[32,32,1],'note':'runtime param+0x30/+0x34 (internal dims)'}
    if mid==354:
        return {'kind':'fixed_output','formula':'x=ceil(W_out/16), y=ceil(H_out/16), z=1','local_size':[16,16,1],'note':'runtime param+0x28/+0x2c'}
    if mid in ALPHA_SINGLE:
        return {'kind':'per_level_single_half','formula':'for pyramid level L: x=ceil(ceil((W_int/2^L)*0.5)/8), y=ceil(ceil((H_int/2^L)*0.5)/8), z=1','local_size':[8,8,1],'note':'runtime FUN_180020260 loop L=levels-1..0'}
    if mid in ALPHA_DOUBLE or mid in MAIN_LOOP_IDS:
        return {'kind':'per_level_double_half','formula':'for pyramid level L: x=ceil(ceil(ceil((W_int/2^L)*0.5)*0.5)/8), y=ceil(ceil(ceil((H_int/2^L)*0.5)*0.5)/8), z=1','local_size':[8,8,1],'note':'runtime FUN_180020260 (alpha2/3) or FUN_180021940 main per-level loop L=levels-1..0'}
    if mid in OPTIONAL_CONV:
        return {'kind':'quarter_internal','formula':'x=ceil(ceil(ceil(W_int*0.5)*0.5)/8), y=ceil(ceil(ceil(H_int*0.5)*0.5)/8), z=1','local_size':[8,8,1],'note':'runtime FUN_1800200d90, once per frame, no level loop'}
    if mid in OPTIONAL_LOGIT:
        return {'kind':'quarter_internal_local32','formula':'x=ceil(ceil(ceil(W_int*0.5)*0.5)/32), y=ceil(ceil(ceil(H_int*0.5)*0.5)/32), z=1','local_size':[32,32,1],'note':'runtime FUN_1800200d90, once per frame'}
    raise KeyError(mid)

# --- extraction helpers ---
def extract_conv_layer(m, ev, mid, stores_override=None):
    """Extract pure linear conv layer(s). Returns dict layer info and per-output raw norm per output channel."""
    stores = stores_override if stores_override is not None else ev.stores
    layer_stores=[]
    # collect all output channels raw weights + norm
    all_keys=set()
    out_norm=[] # per output channel
    per_store=[]
    for img,coord,val,ins in stores:
        v=val
        flow_add=None
        flow_sample=None
        if isinstance(v,E) and v.tag=='op' and v.a=='ite':
            # 372/395: branches: identify branch with flow sample (contains a top-level sample outside conv)
            b1,b2=v.b[1],v.b[2]
            def imgs(e,s=None):
                s=set() if s is None else s
                if isinstance(e,E):
                    if e.tag=='sample': s.add(e.a)
                    if e.tag=='op':
                        for x in e.b: imgs(x,s)
                return s
            # base branch is one without flow sample; flow branch has fadd(...,sample)
            # detect branch where expression contains fadd(fadd_chain, sample)
            def has_trailing_flow_sample(e):
                if isinstance(e,E) and e.tag=='op' and e.a=='fadd':
                    for arg in e.b:
                        if isinstance(arg,E) and arg.tag=='sample': return arg
                return None
            fs1=has_trailing_flow_sample(b1); fs2=has_trailing_flow_sample(b2)
            if fs1 is not None:
                flow_sample=fs1; base=b2; flow_cond=v.b[0]; flow_branch=b1
            elif fs2 is not None:
                flow_sample=fs2; base=b1; flow_cond=v.b[0]; flow_branch=b2
            else:
                # fallback choose branch with fewer images
                base=b1 if len(imgs(b1))<=len(imgs(b2)) else b2
                flow_sample=None
            v=base
        r=match_norm_vec(v)
        if r is None: raise RuntimeError(f'{mid}: cannot match norm on {img}')
        core,mean,scale,bias=r
        cc=extract_conv_from_core(core)
        rows=cc.rows
        # verify all output components have same key sets
        keys_by_r=[]
        for oc in range(rows):
            keys_by_r.append(set(cc.terms.get(oc,{}).keys()))
        keys=keys_by_r[0]
        for ks in keys_by_r:
            if ks!=keys: raise RuntimeError(f'{mid}: key mismatch across output channels')
        all_keys |= keys
        per_store.append((img,rows,mean,scale,bias,cc,flow_sample,v))
        # append norm per channel
        for oc in range(rows):
            def gv(x, idx):
                if isinstance(x,list): return x[idx]
                return float(x)
            out_norm.append({'channel':len(out_norm),'output_image':img,'local_channel':oc,
                             'mean':gv(mean,oc),'scale':gv(scale,oc),'bias':gv(bias,oc)})
    # organize inputs in ascending InputN order and tap order
    def img_idx(k): return int(k[0][5:])
    # keys are (image, offset, chan); offset str like 'None' or '(-1, -1)' from off_key
    def parse_key(k):
        img,off,chan=k
        offv=tuple(norm_off(off))
        return img,offv,chan
    parsed_all={parse_key(k) for k in all_keys}
    input_names=sorted({k[0] for k in parsed_all}, key=lambda s:int(s[5:]))
    # input channel counts and tap sets
    inputs=[]
    for iname in input_names:
        ks=[(offv,chan) for (im,offv,chan) in parsed_all if im==iname]
        maxch=max(c for _,c in ks)+1
        offs=sorted({tuple(o) for o,_ in ks})
        # channel count = number of distinct channels (max+1)
        # verify all taps present
        taps=[list(o) for o in offs]
        inputs.append({'image':iname,'channels':maxch,'offsets':taps,'coord':'uv_2x' if mid in (365,367,388,390) and False else None})
    # Actually coord classification: 365/388 scalar input sampled at 2x, 367/390 sampled at 2x; others 1x
    for inp in inputs:
        inp['coord']='uv_2x' if mid in (365,367,388,390) else 'uv'
    # Build per-output channel raw weights [out_ch][in_map][tap_idx][in_ch]
    out_channels=len(out_norm)
    # Map (iname, offset, chan) to indices
    in_index={name:i for i,name in enumerate(input_names)}
    raw_weights=[]
    folded_weights=[]
    folded_bias=[]
    raw_mean=[]; raw_scale=[]; raw_bias=[]
    for ch in range(out_channels):
        st=ch//4; oc=ch%4
        img,rows,mean,scale,bias,cc,fs,v=per_store[st]
        def gv(x, idx):
            if isinstance(x,list): return x[idx]
            return float(x)
        m_o=gv(mean,oc); s_o=gv(scale,oc); b_o=gv(bias,oc)
        raw_mean.append(m_o); raw_scale.append(s_o); raw_bias.append(b_o)
        # allocate tensor [in_map][9][in_ch] initialized 0
        Wraw=[[[[0.0123456789]*inputs[in_index[iname]]['channels'] for _ in range(9)] for iname in input_names]][0]
        # zero-init properly
        Wraw=[[[[0.0]*inputs[in_index[iname]]['channels'] for _ in range(9)] for iname in input_names]][0]
        for (iname,offv,ich),w in cc.terms.get(oc,{}).items():
            if iname not in in_index: continue
            offv=tuple(norm_off(offv))
            if list(offv) not in TAP_ORDER: raise RuntimeError(f'{mid}: unexpected tap {offv}')
            ti=TAP_ORDER.index(list(offv))
            Wraw[in_index[iname]][ti][ich]+=w
        raw_weights.append(Wraw)
        # compute folded
        # effective input transform: for each key input affine (same per tap for 365/388)
        inp_aff={}
        for (iname,offstr),aff in cc.input_affines.items():
            mean_i,scale_i,bias_i=aff
            inp_aff[iname]=(mean_i,scale_i,bias_i)
        Wfold=[]
        conv_const=0.0
        for ii,iname in enumerate(input_names):
            maxch=inputs[ii]['channels']
            if iname in inp_aff:
                mi,si,bi=inp_aff[iname]
                b_eff=bi-mi*si
            else:
                si=1.0; b_eff=0.0
            Wf_map=[]
            for ti in range(9):
                Wf_ch=[]
                for ch_i in range(maxch):
                    w=Wraw[ii][ti][ch_i]
                    Wf_ch.append(f32(f32(w*si)*s_o))
                    conv_const+=w*b_eff
                Wf_map.append(Wf_ch)
            Wfold.append(Wf_map)
        folded_weights.append(Wfold)
        B=f32((conv_const - m_o)*s_o + b_o)
        folded_bias.append(B)
    layer={
      'kind':'conv3x3_affine',
      'normalization_present': False if mid in (372,395) else True,
      'output_images':[x[0] for x in per_store],
      'out_channels':out_channels,
      'output_channels_layout':'Output images in ascending binding, each 4 channels (x,y,z,w)',
      'input_maps':[{'image':inp['image'],'channels':inp['channels'],'coord':inp['coord'],'pre_affine':None} for inp in inputs],
      'tap_order':TAP_ORDER,
      'weights_layout':'[out_channel][input_map][tap_index][in_channel]',
      'weights':folded_weights,
      'bias':folded_bias,
      'raw':{
         'weights':raw_weights,
         'mean':raw_mean,'scale':raw_scale,'bias':raw_bias,
         'weights_note':'Exact f32 kernel weights from SPIR-V matrices/vectors (before output affine folding; for scalar pre-affine inputs, weights multiply the pre-transformed scalar).',
      }
    }
    # input pre-affine metadata
    pre={}
    for _,_,_,_,_,cc,_,_ in per_store:
        for (iname,offstr),(mi,si,bi) in cc.input_affines.items():
            pre.setdefault(iname,{'mean':mi,'scale':si,'bias':bi,'formula':'(x - mean) * scale + bias'})
    layer['raw']['normalization_present']=layer['normalization_present']
    if pre:
        layer['raw']['input_pre_affine']=pre
        for inp in layer['input_maps']:
            if inp['image'] in pre:
                inp['pre_affine']=pre[inp['image']]
    # flow add for 372/395
    if per_store[0][6] is not None:
        fs=per_store[0][6]
        layer['flow_add']={
          'kind':'conditional_flow_add',
          'condition':'FirstIterS == 0 (GLSL: !(FirstIterS != 0))',
          'sample':{'image':fs.a,'coord':'uv','offset':[0,0]},
          'formula':'out = conv3x3_affine_output + (FirstIterS == 0 ? sample(flow_image, uv) : 0)',
          'flow_binding':'Sampler1 (clamp_to_edge)'
        }
    return layer

def conv3x3_to_dict(m, ev, mid):
    layer=extract_conv_layer(m, ev, mid)
    # fix coord labels for 367/390 (2x) etc
    for inp in layer['input_maps']:
        if mid in (365,367,388,390):
            inp['coord']='uv_2x'
        elif mid in (355,378,356,379,373,396):
            inp['coord']='see correlation definitions'
        else:
            inp['coord']='uv'
    # remove pre_affine key if None
    return layer

# --- non-pure modules extraction ---
def coord_anchor_map(ev, mid):
    """Return dict coord_sig -> anchor id and anchors descriptions, plus per-sample resolver."""
    coords={}
    def walk(e,seen):
        if not hasattr(e,'tag') or id(e) in seen: return
        seen.add(id(e))
        if e.tag=='sample':
            cs=coord_sig(e.b)
            if cs not in coords:
                coords[cs]={'sig':cs,'images':set(),'maxoff':None}
            coords[cs]['images'].add(e.a)
        if e.tag=='op':
            for x in e.b: walk(x,seen)
    seen=set()
    for img,c,v,ins in ev.stores: walk(v,seen)
    # classify anchors
    # identify simple base uv: any coord whose sig starts fdiv(fadd(f(sh(gid,gid,[0, 1])),c),vec( ...)) and short length (<100)
    anchors={}
    for cs,info in coords.items():
        if mid in (373,396,352):
            name='uv'
        elif mid in (355,378):
            # group by first image set: Input1..4 / Input1,2 -> uv_a; Input5..8 / Input3,4 -> uv_b
            imgs=[int(x[5:]) for x in info['images']]
            if mid==355:
                name='uv_a' if any(i<=4 for i in imgs) else 'uv_b'
            else:
                name='uv_a' if any(i<=2 for i in imgs) else 'uv_b'
        elif mid in (356,379):
            if len(cs)<100:
                name='uv'
            else:
                imgs=[int(x[5:]) for x in info['images']]
                has_first='cb.FirstIterS' in cs
                if mid==356:
                    grpA=any(i<=4 for i in imgs)
                else:
                    grpA=any(i<=2 for i in imgs)
                if has_first:
                    name='uv_c' if grpA else 'uv_d'
                else:
                    name='uv_a' if grpA else 'uv_b'
        else:
            name='uv'
        if name in anchors and anchors[name]['sig']!=cs:
            # collision shouldn't happen
            name=name+'_'+str(len(anchors))
        anchors[name]={'sig':cs,'images':sorted(info['images'])}
        info['anchor']=name
    return coords,anchors

def extract_corr_norm_module(m, ev, mid):
    # 355/378
    coords,anchors=coord_anchor_map(ev,mid)
    corr_maps=[]
    for img,coord,val,ins in ev.stores:
        comps=split_vec(val,4)
        if img!='Output3':
            rr=match_norm_vec(val)
            if rr is None: raise RuntimeError(f'{mid}: norm fail {img}')
            core,mean,scale,bias=rr
            cc=split_vec(core,4)
            corr_per_comp=[parse_corr_scalar(c) for c in cc]
            channels=4
        else:
            rr=match_norm_vec(comps[0])
            core,mean,scale,bias=rr
            corr_per_comp=[parse_corr_scalar(core)]
            channels=1
        # convert pairs to compact format with anchor offsets
        corrs=[]
        for comp in corr_per_comp:
            plist=[]
            for p in comp:
                a=p['a']; b=p['b'];
                plist.append({
                  'sign':p['sign'],
                  'a_img':a['image'],'a_anchor':coords[a['coord']]['anchor'],'a_offset':norm_off(a['offset']),
                  'b_img':b['image'],'b_anchor':coords[b['coord']]['anchor'],'b_offset':norm_off(b['offset'])
                })
            corrs.append(plist)
        corr_maps.append({
          'output_image':img,'channels':channels,
          'mean':mean,'scale':scale,'bias':bias,
          'clamp':None,
          'formula':'for each output channel c: out[c] = (sum_{pair in correlations[c]} dot(sample(a_img,a_coord,a_off), sample(b_img,b_coord,b_off)) - mean[c])*scale[c] + bias[c]',
          'correlations':corrs
        })
    return {'coordinate_anchors':{k:v['sig'] for k,v in anchors.items()},'maps':corr_maps}

def extract_corr_mix_module(m, ev, mid):
    # 356/379/373/396
    coords,anchors=coord_anchor_map(ev,mid)
    order,nodes=collect_signal_nodes(ev.stores)
    sig_to_idx={s:i for i,s in enumerate(order)}
    signals=[]
    for i,s in enumerate(order):
        _,e,info=nodes[s]
        corrs=[]
        for comp in info['correlations']:
            plist=[]
            for p in comp:
                a=p['a']; b=p['b']
                plist.append({
                  'sign':p['sign'],
                  'a_img':a['image'],'a_anchor':coords[a['coord']]['anchor'],'a_offset':norm_off(a['offset']),
                  'b_img':b['image'],'b_anchor':coords[b['coord']]['anchor'],'b_offset':norm_off(b['offset'])
                })
            corrs.append(plist)
        signals.append({
          'id':i,'channels':info['channels'],
          'mean':info['mean'],'scale':info['scale'],'bias':info['bias'],
          'clamp_min':info['clamp_min'],'clamp_max':info['clamp_max'],
          'correlations':corrs
        })
    # mix layers per store
    stores_data=[]
    all_mean=[]; all_scale=[]; all_bias=[]
    out_channels=0
    for img,coord,val,ins in ev.stores:
        rr=extract_mix_terms(val,sig_to_idx)
        if rr is None: raise RuntimeError(f'{mid}: mix norm fail')
        core,mean,scale,bias,terms=rr
        stores_data.append((img,mean,scale,bias,terms))
        out_channels += 4
    # input channel offsets
    sig_offsets=[]; cur=0
    for s in signals:
        sig_offsets.append(cur); cur+=s['channels']
    in_channels=cur
    raw_weights=[[0.0]*in_channels for _ in range(out_channels)]
    for si,(img,mean,scale,bias,terms) in enumerate(stores_data):
        for t in terms:
            sign=t['sign']; s=t['signal']; base=sig_offsets[s]
            if t['kind']=='mat':
                M=t['matrix']; cols=len(M); rows=len(M[0])
                # weight for output comp r from signal comp c = M[c][r]*sign
                for r in range(rows):
                    for c in range(cols):
                        raw_weights[si*4+r][base+c]+=sign*M[c][r]
            else:
                V=t['vector']; rows=len(V)
                for r in range(rows):
                    raw_weights[si*4+r][base]+=sign*V[r]
    # norms per out channel
    raw_mean=[]; raw_scale=[]; raw_bias=[]
    for img,mean,scale,bias,terms in stores_data:
        for c in range(4):
            raw_mean.append(mean[c]); raw_scale.append(scale[c]); raw_bias.append(bias[c])
    folded_weights=[]; folded_bias=[]
    for o in range(out_channels):
        so=raw_scale[o]; mo=raw_mean[o]; bo=raw_bias[o]
        folded_weights.append([f32(w*so) for w in raw_weights[o]])
        folded_bias.append(f32(bo - mo*so))
    layer={
      'kind':'linear_mix_after_correlation',
      'signals':signals,
      'input_channels':in_channels,
      'input_layout':'flattened signals in order 0..N-1, each contributing its channels x,y,z,w (or scalar)',
      'output_images':[s[0] for s in stores_data],
      'out_channels':out_channels,
      'weights':folded_weights,
      'bias':folded_bias,
      'raw':{
        'weights':raw_weights,'mean':raw_mean,'scale':raw_scale,'bias':raw_bias,
        'weights_note':'Exact f32 weight constants from SPIR-V (mat4 columns / vec4 rows before output affine folding).'
      }
    }
    return {'coordinate_anchors':{k:v['sig'] for k,v in anchors.items()},'signals':signals,'mix_layer':layer}

def extract_flow_update_module(m, ev, mid):
    # collect mat4x2 constant matrices in AST; shape (4,2)
    seen=set(); mats=[]
    def walk(e):
        if not isinstance(e,E) or id(e) in seen: return
        seen.add(id(e))
        if e.tag=='op':
            if e.a=='mtimesv' and e.c==(4,2) and isinstance(e.d,E) and e.d.tag=='const':
                mats.append(e)
            for x in e.b: walk(x)
            if e.a=='mtimesv' and isinstance(e.d,E): walk(e.d)
    for img,c,v,ins in ev.stores: walk(v)
    # group weights per output comp r=0,1
    terms={0:{},1:{}}
    keys=set()
    for e in mats:
        M=e.d.a
        info=sample_info(e.b[0])
        if info is None: raise RuntimeError(f'{mid}: mat4x2 non-sample')
        img=info['image']; off=norm_off(info['offset']); img_i=int(img[5:])
        for c in range(4):
            for r in range(2):
                k=(img,tuple(off),c)
                terms[r][k]=terms[r].get(k,0.0)+M[c][r]
                keys.add((img,tuple(off),c))
    input_names=sorted({k[0] for k in keys}, key=lambda s:int(s[5:]))
    # build weights [2][input_map][tap][in_ch]
    input_maps=[]
    for iname in input_names:
        maxch=max(k[2] for k in keys if k[0]==iname)+1
        input_maps.append({'image':iname,'channels':maxch})
    in_idx={inp['image']:i for i,inp in enumerate(input_maps)}
    W=[[[[0.0]*inp['channels'] for _ in range(9)] for inp in input_maps] for _ in range(2)]
    for r in range(2):
        for (img,offv,ch),w in terms[r].items():
            offv=tuple(norm_off(offv))
            if list(offv) not in TAP_ORDER: raise RuntimeError(f'{mid}: bad tap {offv}')
            ti=TAP_ORDER.index(list(offv))
            W[r][in_idx[img]][ti][ch]+=w
    # bias vec2: find fadd(const vec2, expr containing mtimesv)
    bias=None
    seen2=set()
    def has_m(e,seenm=None):
        if not isinstance(e,E): return False
        if e.tag=='op' and e.a=='mtimesv': return True
        if e.tag=='op': return any(has_m(x) for x in e.b)
        return False
    def find_bias(e):
        nonlocal bias
        if bias is not None or not isinstance(e,E) or id(e) in seen2: return
        seen2.add(id(e))
        if e.tag=='op':
            if e.a in ('fadd','fsub'):
                for i in [0,1]:
                    other=e.b[1-i]
                    if isinstance(other,E) and other.tag=='const' and isinstance(other.a,list) and len(other.a)==2:
                        if has_m(e.b[i]): bias=list(other.a); return
            for x in e.b: find_bias(x)
    for img,c,v,ins in ev.stores: find_bias(v)
    if bias is None: raise RuntimeError(f'{mid}: no bias vec2')
    # flow sampler / guide sampler binding info
    flow_img = 'Input3' if mid in (383,387) else 'Input5'
    guide_img = 'Input4' if mid in (383,387) else 'Input6'
    layer={
      'kind':'conv3x3_mat4x2_delta_flow',
      'input_maps':[{'image':inp['image'],'channels':inp['channels'],'coord':'uv'} for inp in input_maps],
      'tap_order':TAP_ORDER,
      'weights_layout':'[output_component(0..1)][input_map][tap_index][in_channel]',
      'weights':W,
      'bias':bias,
      'note':'conv result is a 2-vector delta; see formula.flow_update for antisymmetric combination with incoming flow and guide attenuation.'
    }
    return layer

def extract_guide_logit_module(m, ev, mid):
    # find store OutputMip0 value: step(cb.UiThreshold, prob)*prob ; prob=1/(1+exp(exp_bias - sum))
    store0=ev.stores[0]
    img,coord,val,ins=store0
    # traverse to find exp node
    exp_node=None; seen=set()
    def walk(e):
        nonlocal exp_node
        if exp_node is not None or not isinstance(e,E) or id(e) in seen: return
        seen.add(id(e))
        if e.tag=='op':
            if e.a=='exp' and len(e.b)>=1:
                exp_node=e; return
            for x in e.b: walk(x)
    walk(val)
    if exp_node is None: raise RuntimeError(f'{mid}: no exp')
    arg=exp_node.b[0]
    # arg = fsub(const, sum)
    exp_bias=None; sum_expr=None
    if isinstance(arg,E) and arg.tag=='op' and arg.a=='fsub' and const_scalar(arg.b[0]) is not None:
        exp_bias=const_scalar(arg.b[0]); sum_expr=arg.b[1]
    elif isinstance(arg,E) and arg.tag=='op' and arg.a=='fadd':
        # const + (-sum) not expected
        raise RuntimeError('unexpected exp arg')
    else: raise RuntimeError('unexpected exp arg shape '+fmt(arg)[:100])
    # flatten sum and collect dot(sample,constvec)
    terms=[]
    def flat(e,sign=1.0):
        if isinstance(e,E) and e.tag=='op' and e.a in ('fadd','fsub'):
            flat(e.b[0],sign); flat(e.b[1], -sign if e.a=='fsub' else sign)
        else: terms.append((sign,e))
    flat(sum_expr)
    weights={} # (img,off,chan)->w
    for sign,t in terms:
        if isinstance(t,E) and t.tag=='op' and t.a=='dot':
            a,b=t.b
            ca=const_list(a); cb=const_list(b)
            if ca is not None and cb is None:
                V=ca; s=b
            elif cb is not None and ca is None:
                V=cb; s=a
            else: raise RuntimeError('dot both const/nonconst')
            info=sample_info(s)
            if info is None: raise RuntimeError('dot non-sample')
            offv=norm_off(info['offset'])
            for ch,w in enumerate(V):
                k=(info['image'],tuple(offv),ch)
                weights[k]=weights.get(k,0.0)+sign*w
        elif isinstance(t,E) and t.tag=='const':
            # constant term inside sum? ignore zero
            v=t.a
            if isinstance(v,list) or v!=0.0:
                raise RuntimeError(f'{mid}: non-dot term in logit sum {fmt(t)}')
        else:
            raise RuntimeError(f'{mid}: unexpected logit term {fmt(t)[:100]}')
    input_names=sorted({k[0] for k in weights}, key=lambda s:int(s[5:]))
    input_maps=[]
    for iname in input_names:
        input_maps.append({'image':iname,'channels':4,'coord':'uv'})
    in_idx={inp['image']:i for i,inp in enumerate(input_maps)}
    W=[[[0.0]*4 for _ in range(9)] for _ in input_maps]
    for (img,offv,ch),w in weights.items():
        ti=TAP_ORDER.index(list(offv)); W[in_idx[img]][ti][ch]+=w
    layer={
      'kind':'conv3x3_scalar_logit',
      'input_maps':input_maps,
      'tap_order':TAP_ORDER,
      'weights_layout':'[input_map][tap_index][in_channel]',
      'weights':W,
      'exp_bias':exp_bias,
      'logit_bias':-exp_bias,
      'output':'scalar logit z = sum(...) - exp_bias',
      'formula':'prob = 1/(1+exp(exp_bias - sum)) = sigmoid(sum - exp_bias); gated = step(UiThreshold, prob) * prob'
    }
    return layer

# --- non-standard formulas/constants ---
def extract_constants_in_formula(m):
    # unique scalar float constants from SPIR-V OpConstant (f32) and composites? return scalar unique
    vals=[]
    for ins in m.insts:
        if ins.opcode==43:
            td=m.types.get(ins.type_id,{})
            if td.get('kind')=='float':
                vals.append(m.consts[ins.result_id])
    return sorted(set(vals))

def build_module(mid):
    m=Module(_MODULES[mid])
    ev=Evaluator(m)
    # execution mode local size
    local=[1,1,1]
    for ins in m.insts:
        if ins.name=='OpExecutionMode' and ins.operands[1]==17: # LocalSize
            local=list(ins.operands[2:5])
    cb=cbuffer_info(m,ev)
    inputs,outputs,samplers=resource_info(m,ev,mid)
    # fill roles and sampler states accurately
    for inp in inputs:
        for s in inp['samplers']:
            if s['binding']==17: s['runtime_state']='clamp_to_edge'
            else: s['runtime_state']='white_border' if mid in WHITE_BORDER_IDS else 'black_border'
    for s in samplers:
        if s['binding']==17: s['runtime_state']='clamp_to_edge'
        else: s['runtime_state']='white_border' if mid in WHITE_BORDER_IDS else 'black_border'
    for out in outputs:
        out['role']=output_role(mid,out['name'])
    caps=[]
    for ins in m.insts:
        if ins.name=='OpCapability':
            # map capability enum rough
            caps.append(ins.operands[0])
    # cbuffer fields used: scan OpAccessChain into %cb
    cb_used=set()
    cb_var_ids={v.result_id for v in m.vars if m.name_of(v.result_id)=='cb'}
    for ins in m.insts:
        if ins.opcode==65 and ins.operands and ins.operands[0] in cb_var_ids and len(ins.operands)>1:
            idx_id=ins.operands[1]
            idx=m.const_value(idx_id)
            if idx is not None and 0<=idx<len(ev.cb_fields):
                cb_used.add(ev.cb_fields[idx])
    mod={
      'id':mid,
      'mode':'shared' if mid in SHARED else ('quality' if mid in QUALITY else 'performance'),
      'kind':KIND[mid],
      'name':NAMES[mid],
      'local_size':local,
      'capabilities':caps,
      'cbuffer':cb,
      'bindings':{'inputs':inputs,'outputs':outputs,'samplers':samplers},
      'cbuffer_fields_used':sorted(cb_used),
      'dispatch':dispatch_info(mid),
    }
    # kind-specific extraction
    if mid==352:
        mod['formula']={
          'summary':'Output1[gid] = texelFetch(Input1, gid + cb.InputOffset, 0)',
          'coordinate_math':'Output pixel = gl_GlobalInvocationID.xy; source texel = gl_GlobalInvocationID.xy + cb.InputOffset (uvec2, integer texels). No normalized UVs or filtering.',
          'constants':{},
          'edge_cases':'InputOffset added as unsigned integer; Output1 SPIR-V format Rgba32f (storage format ignored by D3D11).'
        }
    elif mid==353:
        mod['formula']={
          'summary':'Luma conversion of Input1 at internal resolution, 4 luma values per invocation written to Output0 (2x2), then shared-memory 2x2 average downsampling chain Output1..Output6.',
          'coordinate_math':'size = textureSize(Input1,0); p2 = 2*gl_GlobalInvocationID.xy; each of 4 taps q=p2+(dx,dy) samples Input1 with UV = ((q+0.5)*cb.ResolutionInvScale)/size. Output0[2*gid+(dx,dy)] = luma. Output1[gid] = 0.25*sum(luma4). Output2..6 average 2x2 in shared gs[32][32] (Output_k at gid/(2^(k-1)) for k=1..6, i.e. Output6 at gid/32).',
          'color_math':'rgb = texture(Input1).xyz; if AdvancedColorKind==1: rgb=pow(abs(rgb),gamma); else if HdrSupport!=0: rgb=pow(abs(rgb*hdrScale),gamma); luma=dot(lumaWeights,rgb).',
          'constants':{
             'gamma_exponent':0.4545454680919647216796875,
             'hdr_input_scale':0.13333334028720855712890625,
             'luma_weights_rgb':[0.2989999949932098388671875,0.58700001239776611328125,0.114000000059604644775390625],
             'average_factor':0.25,
             'shared_block':[32,32]
          },
          'edge_cases':'Local size 32x32; barriers after each shared-memory reduction stage. Only threads with both local coordinates divisible by 2^(k-1) write Output_k and update shared memory; shared gs is float[32][32]. No InputOffset/FirstIter/FirstIterS/Timestamp use.'
        }
    elif mid==354:
        mod['formula']={
          'summary':'Final frame generation: four warp positions from two flow fields, 4-channel logits softmax, time-weighted blend of Input1 (previous frame) and Input2 (next frame).',
          'coordinate_math':'S=vec2(textureSize(Input1,0)); p=vec2(gid)+0.5; uv=p/S. f3=texture(Input3,uv)*ResolutionInvScale; f4=texture(Input4,uv)*ResolutionInvScale. ts=Timestamp; w0=2*ts; w1=2*(1-ts). q1=(p+f3.xy*w0)/S; q2=(p+f3.zw*w1)/S; q3=(p+f4.xy*w0)/S; q4=(p+f4.zw*w1)/S. Logits L=(texture(Input5,q1).x, texture(Input5,q2).y, texture(Input5,q3).z, texture(Input5,q4).w). softmax pi=exp(Li)/sum(exp(Lj)). Input1 sampled at q1,q3; Input2 sampled at q2,q4. Output1[gid] = [ (Input1(q1)*(1-ts)*p1 + Input2(q2)*ts*p2 + Input1(q3)*(1-ts)*p3 + Input2(q4)*ts*p4) ] / [ (1-ts)*p1 + ts*p2 + (1-ts)*p3 + ts*p4 + 1e-8 ].',
          'constants':{'two':2.0,'one_minus':1.0,'half':0.5,'denominator_epsilon':9.99999993922529e-09},
          'edge_cases':'Input1/2/5 use Sampler (s0); Input3/4 use Sampler1 (s1, clamp-to-edge). Output1 has no SPIR-V image format (Unknown; intended display/swapchain target RGBA8). FirstIter/FirstIterS ignored.'
        }
    elif mid in (355,378):
        mod['correlation']=extract_corr_norm_module(m,ev,mid)
        flow_img='Input9' if mid==355 else 'Input5'
        if mid==355:
            pairs=[('Input1','Input5'),('Input2','Input6'),('Input3','Input7'),('Input4','Input8')]
        else:
            pairs=[('Input1','Input3'),('Input2','Input4')]
        mod['formula']={
          'summary':'Warped-correlation maps: two-stage? single flow texture produces two warped coordinates uv_a/uv_b; computes 4x4 correlation channel groups at 9 spatial taps with affine normalization (no clamp).',
          'coordinate_math':'S=vec2(textureSize(Input1,0)); p=vec2(gid)+0.5; uv=p/S. flow=texture(%s, uv) (Sampler1); if FirstIter!=0: f=0 else f=(flow.xy*Timestamp, flow.zw*(1-Timestamp)). uv_a=(p+f.xy)/S; uv_b=(p+f.zw)/S. First group samples A maps at uv_a with NO offset; second group samples B maps at uv_b with 3x3 Texel offsets. '%flow_img,
          'pairing':pairs,
          'tap_groups':{'channel_group_1':[[-1,-1],[0,-1],[1,-1],[-1,0]],'channel_group_2':[[0,0],[1,0],[-1,1],[0,1]],'scalar_tap':[1,1]},
          'outputs':{'Output1':'4 channels = channel_group_1 correlations normalized with map0 norm','Output2':'4 channels = channel_group_2 correlations normalized with map1 norm','Output3':'single channel .x = scalar_tap correlation normalized with map2 norm; yzw=0'},
          'constants':'see correlation.maps[*].mean/scale/bias',
          'edge_cases':'No clamp in shader; values converted/clamped only on store to rgba8. FirstIter!=0 zeros the flow warp. Sampler0 uses white border state at runtime; Sampler1 is clamp.'
        }
    elif mid in (356,379):
        mod.update(extract_corr_mix_module(m,ev,mid))
        flow_imgs=('Input9','Input10') if mid==356 else ('Input5','Input6')
        mod['formula']={
          'summary':'Dual-flow correlation + clamped normalized correlation signals + 1x1 linear mix (8 output channels for quality 356, 4 for perf 379).',
          'coordinate_math':'S=vec2(textureSize(Input1,0)); p=vec2(gid)+0.5; uv=p/S; ts=Timestamp; t1=1-ts. Flow F1=texture(%s,uv); uv_a=(p+texture(%s,(p+F1.xy*t1)/S).xy)/S; uv_b=(p+texture(%s,(p+F1.zw*ts)/S).zw)/S. Flow F2 and uv_c/uv_d: if FirstIterS!=0 both offsets 0 (uv_c=uv_d=uv), else F2=texture(%s,uv); uv_c=(p+texture(%s,(p+F2.xy*t1)/S).xy)/S; uv_d=(p+texture(%s,(p+F2.zw*ts)/S).zw)/S. Input1..4 (quality)/Input1..2 (perf) sample at warped coords (uv_a/uv_b/uv_c/uv_d) with NO offsets, paired via dot products against the complementary group sampled at uv with 3x3 offsets. Each correlation vector is affine-normalized per channel then clamped to [0,1]; mix layer is 1x1 linear over all signal channels followed by output affine normalization.'%(flow_imgs[0],flow_imgs[0],flow_imgs[0],flow_imgs[1],flow_imgs[1],flow_imgs[1]),
          'edge_cases':'FirstIterS only affects Input9/Input10 (quality) or Input5/Input6 (perf) second warp; FirstIter not used. Sampler0 white border; sampler1 clamp for flow textures.'
        }
    elif mid in (373,396):
        mod.update(extract_corr_mix_module(m,ev,mid))
        mod['formula']={
          'summary':'Local correlation+mix (mask branch): correlations between two feature groups and a 3x3 neighborhood map group, affine normalize+clamp per correlation channel, then 1x1 linear mix to 2 rgba8 outputs.',
          'coordinate_math':'S=vec2(textureSize(Input1,0)); uv=(vec2(gid)+0.5)/S. All inputs sampled at uv; neighborhood maps sampled with 3x3 Texel offsets. Correlation channels pack 9 taps as 4+4+1 (same grouping as 355/373).',
          'edge_cases':'No cbuffer in module (no FirstIter/Timestamp). Sampler0 white border runtime. Output linear mix has output affine normalization folded in mix_layer.'
        }
    elif mid in (357,358,359,361,362,363,365,366,367,368,369,370,371,374,375,376,380,381,382,384,385,386,388,389,390,391,392,393,394,397,398,399):
        layer=conv3x3_to_dict(m,ev,mid)
        mod['layers']=[layer]
        mod['formula']={
          'summary':'Pure 3x3 convolution over sampled feature maps followed by per-output-channel affine normalization ((sum-mean)*scale+bias).',
          'coordinate_math':('S=vec2(textureSize(Input1,0)); uv=((vec2(gid)*2.0)+0.5)/S (2x output grid for this module).' if mid in (365,367,388,390) else 'S=vec2(textureSize(Input1,0)); uv=(vec2(gid)+0.5)/S.'),
          'edge_cases':('Scalar input map uses .x and per-tap scalar pre-affine normalization before convolution (see layers[0].raw.input_pre_affine).' if mid in (365,388) else 'No cbuffer; all arithmetic is 3x3 taps and affine normalization.'),
          'samples':'All inputs use Sampler (s0, black border at runtime) with const texel offsets; center tap uses no offset.'
        }
    elif mid in (360,364,383,387):
        layer=extract_flow_update_module(m,ev,mid)
        mod['layers']=[layer]
        flow_img='Input3' if mid in (383,387) else 'Input5'
        guide_img='Input4' if mid in (383,387) else 'Input6'
        mod['formula']={
          'summary':'Flow residual update: 3x3 mat4x2 convolution producing a 2D delta, added antisymmetrically to two incoming flow vectors (scaled by 2), then attenuated by 3 guide taps.',
          'coordinate_math':'S=vec2(textureSize(Input1,0)); p=vec2(gid)+0.5; uv=p/S. conv_delta(2D)=sum over input maps/taps mat4x2(weights)*sample(input,uv+offset). if FirstIter!=0: incoming=vec4(0) else incoming=texture(%s,uv)*2.0. F=(conv_delta + bias) where bias is vec2. v1=(incoming.xy + F); v2=(incoming.zw - F). Guide g(t)=texture(%s,t).x (Sampler1 clamp). v1 *= (1 - g((p + v1*(2*Timestamp)*0.25)/S)); v2 *= (1 - g((p + v2*(2*(1-Timestamp))*0.25)/S)). Output1[gid] = vec4(v1.x,v1.y,v2.x,v2.y) * (1 - g(uv)).'%(flow_img,guide_img),
          'constants':{'incoming_scale':2.0,'guide_coord_scale':0.25,'one':1.0,'bias':layer['bias']},
          'edge_cases':'FirstIter!=0 zeros incoming flow (still conv delta+offset); FirstIterS unused. Output rgba16f. Note guide sampling coordinate uses 2*Timestamp*0.25 = 0.5*Timestamp and 2*(1-Timestamp)*0.25=0.5*(1-Timestamp).'
        }
    elif mid in (372,395):
        layer=extract_conv_layer(m,ev,mid)
        # fix layer: output_images etc; for ite, extract_conv_layer currently returns flow_add metadata; ensure layer raw norm mean=0 scale=1 bias
        mod['layers']=[layer]
        flow_img='Input3' if mid==372 else 'Input2'
        mod['formula']={
          'summary':'3x3 convolution + bias, then conditionally add sampled coarser flow texture (full vec4) when FirstIterS==0.',
          'coordinate_math':'S=vec2(textureSize(Input1,0)); uv=(vec2(gid)+0.5)/S. out = conv3x3 + bias; if FirstIterS==0: out += texture(%s, uv) (Sampler1 clamp).'%flow_img,
          'edge_cases':'Output rgba16f. FirstIterS is branch condition (add when 0); FirstIter unused, Timestamp/ResolutionInvScale unused.'
        }
    elif mid in (377,400):
        layer=extract_guide_logit_module(m,ev,mid)
        mod['layers']=[layer]
        mod['formula']={
          'summary':'Guide/UI logit sigmoid + threshold + shared-memory mipmap chain: 3x3x(2 maps) dot-product logit converted to sigmoid probability, gated by step(UiThreshold,prob), written to OutputMip0 r8 and downsampled via shared float gs[32][32] into OutputMip1..5.',
          'coordinate_math':'S=vec2(textureSize(Input1,0)); uv=(vec2(gid)+0.5)/S. logit = sum_{Input1,Input2 taps 3x3} dot(sample(Input_i,uv+offset), weight[i][tap]) ; prob=1/(1+exp(exp_bias - logit)); gated=step(cb.UiThreshold, prob)*prob. OutputMip0[gid]=gated. OutputMip_k[gid/2^k]=0.25*sum 2x2 shared average for k=1..5 (shared gs[32][32], OutputMip5 at gid/32).',
          'constants':{'exp_bias':layer['exp_bias'],'logit_bias':layer['logit_bias'],'average_factor':0.25,'shared_block':[32,32],'clamp_bounds':[0.0,1.0]},
          'edge_cases':'Local size 32x32; cbuffer includes extra float UiThreshold at offset 32 (cb size 36 bytes). All 2 input textures use Sampler (s0, black border at runtime). Output r8 6 mip images at bindings 48..53.'
        }
    mod['spirv_float_constants']=extract_constants_in_formula(m)
    return mod

_MODULES = {}


def extract(modules):
    """modules: {resource id: SPIR-V bytes} for ids 352..400. Returns
    {str(id): module description}, the "modules" part of the old params.json."""
    _MODULES.clear()
    _MODULES.update(modules)
    try:
        return {str(mid): build_module(mid) for mid in range(352, 401)}
    finally:
        _MODULES.clear()
