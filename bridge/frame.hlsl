cbuffer Constants : register(b0) {
    uint4 sizes;      // network width/height, render width/height
    uint4 bases;      // color xy, motion xy
    uint4 depthCfg;   // depth xy, network pitch, has depth
    uint4 colorAxis;  // vertical offset/taps, horizontal offset/taps
    uint4 motionAxis;
    uint4 catAxis;    // horizontal offset/taps, vertical offset/taps
    uint4 fovea;      // x meta offset, y meta offset, colourLimit (0=off, 1=on), postFlags
    uint4 reuseCfg;   // asuint(mv_scale_px.x), asuint(mv_scale_px.y), reuseMode (1=anchor, 2=carry), depthInv
    uint4 fastCfg;    // asuint(k), asuint(fine_w), flags (bit0=halo_limit), (lowW | (lowH<<16))
    uint4 lookCfg;    // asuint(lookTone), asuint(lookDetail), asuint(skinSoften), asuint(haloBright)
    uint4 lookCfg2;   // asuint(detailStability), flags (bit0=histValid, bit1=canFb, bit2=hybridMode), asuint(fbWeight), asuint(passesN)
    uint4 lookZone;   // asuint(lookStrength), asuint(lookShadows), asuint(lookMidtones), asuint(lookHighlights)
    uint4 lookCol;    // asuint(lookBrighten), asuint(lookDarken), asuint(lookColour), asuint(lookHue)
    uint4 lookClamp;  // asuint(maxBrighten), asuint(maxDarken), asuint(maxColour), detailRadius (0/2/4/6)
    uint4 styleGrade; // bit0=active | (unorm16(intensity)<<16), asuint(exposure), asuint(contrast), asuint(saturation)
};
Texture2D<float4> colorImage : register(t0);
Texture2D<float2> motionImage : register(t1);
Texture2D<float> depthImage : register(t2);
Buffer<uint> weights : register(t3);
Texture2D<float4> prevEditTex : register(t4);
Texture2D<float> prevDepthTex : register(t5);
Texture2D<float4> fastD0Srv : register(t6);
Texture2D<float4> fastT0Srv : register(t7);
Texture2D<float2> fastFineSrv : register(t8);
Texture2D<float4> fastG0Srv : register(t9);
Texture2D<float2> fastHistSrv : register(t10);
Texture2D<float4> fastD1Srv : register(t11);
Texture2D<float4> fastT1Srv : register(t12);
Texture2D<float4> fastG1Srv : register(t13);
Texture2D<float4> fastFbCaSrv : register(t14);
Texture2D<float4> fastFbCbSrv : register(t15);
RWByteAddressBuffer netColor : register(u0);
RWByteAddressBuffer netMotion : register(u1);
RWByteAddressBuffer netDepth : register(u2);
RWByteAddressBuffer scratch : register(u3);
RWByteAddressBuffer netOutput : register(u4);
RWTexture2D<float4> outputImage : register(u5);
RWTexture2D<float4> currEditTex : register(u6);
RWTexture2D<float> currDepthTex : register(u7);
RWTexture2D<float2> fastFineUav : register(u8);
RWTexture2D<float4> fastD0Uav : register(u9);
RWTexture2D<float4> fastT0Uav : register(u10);
RWTexture2D<float4> fastG0Uav : register(u11);
RWTexture2D<float2> fastHistUav : register(u12);
RWTexture2D<float4> fastD1Uav : register(u13);
RWTexture2D<float4> fastT1Uav : register(u14);
RWTexture2D<float4> fastG1Uav : register(u15);

int3 xy(uint x, uint y, uint2 base) {return int3(uint2(x,y)+base,0);}
float3 half_round(float3 x) {return f16tof32(f32tof16(x));}
uint rowIndex(uint2 p) {return p.y*depthCfg.z+p.x;}

uint2 pack_half4(float4 v) {
    return uint2(f32tof16(v.x)|(f32tof16(v.y)<<16), f32tof16(v.z)|(f32tof16(v.w)<<16));
}
float4 unpack_half4(uint2 p) {
    return float4(f16tof32(p.x&0xffffu), f16tof32(p.x>>16), f16tof32(p.y&0xffffu), f16tof32(p.y>>16));
}
void store_net_color(uint index, float4 c) {
    if((fovea.w&1u)!=0u) netColor.Store2(index*8u, pack_half4(c));
    else netColor.Store4(index*16u, asuint(c));
}
float3 load_net_color3(uint index) {
    if((fovea.w&1u)!=0u) return unpack_half4(netColor.Load2(index*8u)).rgb;
    return asfloat(netColor.Load3(index*16u));
}
float4 load_net_output4(uint index) {
    if((fovea.w&1u)!=0u) return unpack_half4(netOutput.Load2(index*8u));
    return asfloat(netOutput.Load4(index*16u));
}
float3 load_net_output3(uint index) {
    if((fovea.w&1u)!=0u) return unpack_half4(netOutput.Load2(index*8u)).rgb;
    return asfloat(netOutput.Load3(index*16u));
}

float hybrid_curve(float m) {
    if(m<=0.75f) return m;
    float e=(m-0.75f)*4.0f;
    return 0.75f+0.25f*(e*rsqrt(e*e+1.0f));
}
float3 hybrid_encode(float3 v) {
    v=max(v,0.0f);
    float m=max(v.r,max(v.g,v.b));
    if(m<=1e-6f) return v;
    return v*(hybrid_curve(m)/m);
}
float hybrid_inv(float y) {
    if(y<=0.75f) return y;
    float u=min((y-0.75f)*4.0f,0.999999f);
    float e=u*rsqrt(max(1.0f-u*u,1e-8f));
    return 0.75f+0.25f*e;
}
float3 hybrid_decode(float3 y) {
    y=max(y,0.0f);
    float m=max(y.r,max(y.g,y.b));
    if(m<=1e-6f) return y;
    return y*(hybrid_inv(m)/m);
}

// v4.1.0: Exact piecewise sRGB decode (exact inverse of fp_srgb_enc to <1e-7, eliminates shadow tint bias!)
float3 fp_srgb_dec(float3 c) {
    c=saturate(c);
    return (c<=0.04045f) ? (c*(1.0f/12.92f)) : pow((c+0.055f)*(1.0f/1.055f),2.4f);
}
float3 fp_srgb_enc(float3 l) {
    l=saturate(l);
    return (l>0.0031308f) ? (1.055f*exp2(log2(max(l,1e-10f))*(1.0f/2.4f))-0.055f) : (l*12.92f);
}
float3 fp_cbrt3(float3 x) {
    float3 ax=max(abs(x),1e-20f);
    uint3 i=asuint(ax);
    i=i/3u+0x2a517d47u;
    float3 y=asfloat(i);
    y=(2.0f*y+ax/(y*y))*(1.0f/3.0f);
    y=(2.0f*y+ax/(y*y))*(1.0f/3.0f);
    return (abs(x)>1e-12f) ? (sign(x)*y) : float3(0.0f,0.0f,0.0f);
}
float fp_lab_l(float3 s) {
    float3 l=fp_srgb_dec(s);
    float3 lms=float3(
        dot(l,float3(0.4122214708f,0.5363325363f,0.0514459929f)),
        dot(l,float3(0.2119034982f,0.6806995451f,0.1073969566f)),
        dot(l,float3(0.0883024619f,0.2817188376f,0.6299787005f)));
    float3 q=fp_cbrt3(lms);
    return dot(q,float3(0.2104542553f,0.7936177850f,-0.0040720468f));
}
float3 fp_lab(float3 s) {
    float3 l=fp_srgb_dec(s);
    float3 lms=float3(
        dot(l,float3(0.4122214708f,0.5363325363f,0.0514459929f)),
        dot(l,float3(0.2119034982f,0.6806995451f,0.1073969566f)),
        dot(l,float3(0.0883024619f,0.2817188376f,0.6299787005f)));
    float3 q=fp_cbrt3(lms);
    return float3(
        dot(q,float3(0.2104542553f,0.7936177850f,-0.0040720468f)),
        dot(q,float3(1.9779984951f,-2.4285922050f,0.4505937099f)),
        dot(q,float3(0.0259040371f,0.7827717662f,-0.8086757660f)));
}
float3 fp_lin(float3 lab) {
    float3 q=float3(
        lab.x+0.3963377774f*lab.y+0.2158037573f*lab.z,
        lab.x-0.1055613458f*lab.y-0.0638541728f*lab.z,
        lab.x-0.0894841775f*lab.y-1.2914855480f*lab.z);
    float3 lms=q*q*q;
    return float3(
        dot(lms,float3(4.0767416621f,-3.3077115913f,0.2309699292f)),
        dot(lms,float3(-1.2684380046f,2.6097574011f,-0.3413193965f)),
        dot(lms,float3(-0.0041960863f,-0.7034186147f,1.7076147010f)));
}
bool fp_in_gamut(float3 l) {
    return all(l>=-1e-6f) && all(l<=1.0f+1e-6f);
}
float3 fp_gfq_pair(Texture2D<float4> ca, Texture2D<float4> cb, float2 pos, float I, int2 low, out float mI, out float vI) {
    float2 q=clamp(pos*0.25f-0.5f,float2(0.0f,0.0f),float2(low)-1.0f);
    int2 a0=int2(floor(q));
    int2 b0=min(a0+1,low-1);
    float2 f=q-float2(a0);
    float4 A=lerp(lerp(ca.Load(int3(a0,0)),ca.Load(int3(b0.x,a0.y,0)),f.x),
                  lerp(ca.Load(int3(a0.x,b0.y,0)),ca.Load(int3(b0,0)),f.x),f.y);
    float4 B=lerp(lerp(cb.Load(int3(a0,0)),cb.Load(int3(b0.x,a0.y,0)),f.x),
                  lerp(cb.Load(int3(a0.x,b0.y,0)),cb.Load(int3(b0,0)),f.x),f.y);
    mI=A.w;
    vI=B.w;
    return A.rgb*I+B.rgb;
}
float3 fp_fb_gamut_lin(float3 lab) {
    float3 lin=fp_lin(lab);
    if(fp_in_gamut(lin)) return lin;
    float lo=0.0f, hi=1.0f;
    [unroll] for(int it=0;it<6;++it) {
        float m=0.5f*(lo+hi);
        if(fp_in_gamut(fp_lin(float3(lab.x,lab.yz*m)))) lo=m;
        else hi=m;
    }
    return saturate(fp_lin(float3(lab.x,lab.yz*lo)));
}
float3 fp_fb_inject(float3 pRgb, float2 renderPos, float2 mvPx, out float outConf) {
    outConf=0.0f;
    float2 prev=renderPos+mvPx;
    if(any(prev<0.0f) || any(prev>float2(sizes.zw))) return pRgb;
    int2 low=int2(int(fastCfg.w&0xffffu),int(fastCfg.w>>16));
    float3 X=fp_lab(pRgb);
    float mI, vI;
    float3 qRgb=clamp(fp_gfq_pair(fastFbCaSrv,fastFbCbSrv,prev,X.x,low,mI,vI),-0.35f,0.35f);
    float z=(X.x-mI)*(X.x-mI)/(vI+0.0004f);
    float conf=exp(-0.125f*z);
    outConf=conf;
    float wFb=min(asfloat(lookCfg2.z),0.58f);
    // v4.1.0: Luminance-dominant OKLab feedback! 100% lighting/depth (dL) + contractive 0.18x chroma cap (<=0.025)
    // Eliminates multi-frame Hybrid color cast & neon saturation runaway completely!
    float3 Y=fp_lab(saturate(pRgb+wFb*conf*qRgb));
    float dL=clamp(Y.x-X.x,-0.28f,0.28f);
    float2 dab=(Y.yz-X.yz)*(0.18f*smoothstep(0.05f,0.45f,X.x));
    float cm=length(dab);
    if(cm>0.025f) dab*=(0.025f/cm);
    return fp_srgb_enc(fp_fb_gamut_lin(float3(clamp(X.x+dL,0.0f,1.0f),X.yz+dab)));
}

[numthreads(16,8,1)]
void NativePrepare(uint3 p : SV_DispatchThreadID) {
    if(p.x>=depthCfg.z || p.y>=((sizes.y+3)&~3u))return;
    uint2 q=min(p.xy,sizes.xy-1);
    bool roiActive=((lookClamp.w&(1u<<28u))!=0u);
    uint2 roiOrg=roiActive ? uint2((lookCfg2.y>>8u)&4095u,(lookCfg2.y>>20u)&4095u) : uint2(0u,0u);
    uint2 srcP=roiActive ? min(q+roiOrg,sizes.zw-1u) : q;
    uint index=rowIndex(p.xy);
    bool ilActive=((lookCfg2.y&8u)!=0u);
    float4 c=ilActive ? fastG1Srv.Load(int3(srcP.x,srcP.y,0)) : colorImage.Load(xy(srcP.x,srcP.y,bases.xy));
    float2 mvRaw=motionImage.Load(xy(srcP.x,srcP.y,bases.zw));
    if(!ilActive && (fovea.w&4u)!=0u) c.rgb=hybrid_encode(c.rgb);
    if(!ilActive && (lookCfg2.y&2u)!=0u) {
        float confFb;
        c.rgb=fp_fb_inject(saturate(c.rgb),float2(srcP)+0.5f,mvRaw*asfloat(reuseCfg.xy),confFb);
    }
    store_net_color(index,c);
    netMotion.Store2(index*8,asuint(mvRaw));
    netDepth.Store(index*4,asuint(depthCfg.w!=0 ? depthImage.Load(xy(srcP.x,srcP.y,depthCfg.xy)) : 0.f));
}

groupshared uint s_py_idx[4][32];
groupshared float s_py_w[4][32];

[numthreads(32,4,1)]
void PrepareY(uint3 p : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID) {
    bool rowOk=p.y<sizes.y;
    bool active=rowOk && p.x<sizes.z;
    precise float4 c=0;
    [loop] for(uint baseC=0;baseC<colorAxis.y;baseC+=32) {
        uint k=baseC+gtid.x;
        if(rowOk && k<colorAxis.y) {
            uint a=colorAxis.x+(p.y*colorAxis.y+k)*2;
            s_py_idx[gtid.y][gtid.x]=weights[a];
            s_py_w[gtid.y][gtid.x]=asfloat(weights[a+1]);
        }
        GroupMemoryBarrierWithGroupSync();
        if(active) {
            uint cnt=min(32u,colorAxis.y-baseC);
            if((lookCfg2.y&8u)!=0u) {
                [loop] for(uint iC=0;iC<cnt;++iC) {
                    c=c+fastG1Srv.Load(int3(p.x,s_py_idx[gtid.y][iC],0))*s_py_w[gtid.y][iC];
                }
            } else {
                [loop] for(uint iC=0;iC<cnt;++iC) {
                    c=c+colorImage.Load(xy(p.x,s_py_idx[gtid.y][iC],bases.xy))*s_py_w[gtid.y][iC];
                }
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
    precise float2 m=0;
    [loop] for(uint baseM=0;baseM<motionAxis.y;baseM+=32) {
        uint j=baseM+gtid.x;
        if(rowOk && j<motionAxis.y) {
            uint a=motionAxis.x+(p.y*motionAxis.y+j)*2;
            s_py_idx[gtid.y][gtid.x]=weights[a];
            s_py_w[gtid.y][gtid.x]=asfloat(weights[a+1]);
        }
        GroupMemoryBarrierWithGroupSync();
        if(active) {
            uint cnt=min(32u,motionAxis.y-baseM);
            [loop] for(uint iM=0;iM<cnt;++iM) {
                m=m+motionImage.Load(xy(p.x,s_py_idx[gtid.y][iM],bases.zw))*s_py_w[gtid.y][iM];
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if(active) {
        uint px=p.y*sizes.z+p.x;
        uint motionBase=sizes.z*sizes.y*16;
        scratch.Store4(px*16,asuint(c));
        scratch.Store2(motionBase+px*8,asuint(m));
    }
}

groupshared float4 s_px_col[4][128];
groupshared float2 s_px_mot[4][128];

[numthreads(16,4,1)]
void PrepareX(uint3 p : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID) {
    bool active=(p.x<depthCfg.z) && (p.y<((sizes.y+3)&~3u));
    uint2 q=min(p.xy,sizes.xy-1);
    uint qy=min(p.y,sizes.y-1);
    uint x0=min(gid.x*16,sizes.x-1);
    uint x1=min(gid.x*16+15,sizes.x-1);
    uint sx_min=min(weights[colorAxis.z+x0*colorAxis.w*2],
                    weights[motionAxis.z+x0*motionAxis.w*2]);
    uint sx_max=max(weights[colorAxis.z+(x1*colorAxis.w+colorAxis.w-1)*2],
                    weights[motionAxis.z+(x1*motionAxis.w+motionAxis.w-1)*2]);
    uint span=sx_max-sx_min+1;
    uint motionBase=sizes.z*sizes.y*16;
    uint rowOffset=qy*sizes.z;
    precise float4 c=0;
    precise float2 m=0;
    if(span<=128) {
        [loop] for(uint i=gtid.x;i<span;i+=16) {
            uint colIdx=rowOffset+sx_min+i;
            s_px_col[gtid.y][i]=asfloat(scratch.Load4(colIdx*16));
            s_px_mot[gtid.y][i]=asfloat(scratch.Load2(motionBase+colIdx*8));
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if(active) {
        if(span<=128) {
            [loop] for(uint k=0;k<colorAxis.w;++k) {
                uint a=colorAxis.z+(q.x*colorAxis.w+k)*2;
                c=c+s_px_col[gtid.y][weights[a]-sx_min]*asfloat(weights[a+1]);
            }
            [loop] for(uint j=0;j<motionAxis.w;++j) {
                uint a=motionAxis.z+(q.x*motionAxis.w+j)*2;
                m=m+s_px_mot[gtid.y][weights[a]-sx_min]*asfloat(weights[a+1]);
            }
        } else {
            [loop] for(uint k2=0;k2<colorAxis.w;++k2) {
                uint a=colorAxis.z+(q.x*colorAxis.w+k2)*2;
                c=c+asfloat(scratch.Load4((rowOffset+weights[a])*16))*asfloat(weights[a+1]);
            }
            [loop] for(uint j2=0;j2<motionAxis.w;++j2) {
                uint a=motionAxis.z+(q.x*motionAxis.w+j2)*2;
                m=m+asfloat(scratch.Load2(motionBase+(rowOffset+weights[a])*8))*asfloat(weights[a+1]);
            }
        }
        uint2 d;
        if(fovea.x!=0) {
            uint ax=fovea.x+q.x*2;
            uint ay=fovea.y+q.y*2;
            m=m*float2(asfloat(weights[ax+1]),asfloat(weights[ay+1]));
            d=min(uint2(weights[ax],weights[ay]),sizes.zw-1);
        } else {
            m=m*(float2(sizes.xy)/float2(sizes.zw));
            d=min(uint2(floor((float2(q)+0.5f)*float2(sizes.zw)/float2(sizes.xy))),sizes.zw-1);
        }
        float depth=depthCfg.w!=0 ? depthImage.Load(xy(d.x,d.y,depthCfg.xy)) : 0.f;
        uint index=rowIndex(p.xy);
        bool ilActive=((lookCfg2.y&8u)!=0u);
        float4 colOut=(!ilActive && (fovea.w&4u)!=0u) ? float4(hybrid_encode(c.rgb),saturate(c.a)) : saturate(c);
        if(!ilActive && (lookCfg2.y&2u)!=0u) {
            float2 mvRender=motionImage.Load(xy(d.x,d.y,bases.zw)).xy*asfloat(reuseCfg.xy);
            float confFb;
            colOut.rgb=fp_fb_inject(colOut.rgb,float2(d)+0.5f,mvRender,confFb);
        }
        store_net_color(index,colOut);
        netMotion.Store2(index*8,asuint(m));
        netDepth.Store(index*4,asuint(depth));
    }
}

float3 apply_hdr_resolve(float3 origPos, float3 proxyIn, float3 proxyOut) {
    float3 resolved=max(hybrid_decode(proxyOut),0.0f);
    float origY=dot(origPos,float3(0.212639f,0.715169f,0.072192f));
    float resY=dot(resolved,float3(0.212639f,0.715169f,0.072192f));
    if(origY>1e-4f) {
        float ratio=resY/origY;
        float clampedRatio=clamp(ratio,0.25f,4.0f);
        if(clampedRatio!=ratio && resY>1e-6f) resolved*=clampedRatio/ratio;
    }
    if(max(origPos.r,max(origPos.g,origPos.b))<=1.0f) {
        float3 inputEdit=abs(proxyOut-proxyIn);
        float limit=2.0f*max(inputEdit.r,max(inputEdit.g,inputEdit.b));
        float3 resid=resolved-origPos;
        float3 mag=abs(resid);
        float peak=max(mag.r,max(mag.g,mag.b));
        if(peak>limit && peak>1e-6f) resolved=origPos+resid*(limit/peak);
    }
    return resolved;
}

float3 apply_hud_fix(uint2 px, float3 orig, float3 candidate) {
    uint2 maxP=sizes.zw-1u;
    float3 cL=colorImage.Load(xy(px.x>0u?px.x-1u:0u,px.y,bases.xy)).rgb;
    float3 cR=colorImage.Load(xy(min(px.x+1u,maxP.x),px.y,bases.xy)).rgb;
    float3 cU=colorImage.Load(xy(px.x,px.y>0u?px.y-1u:0u,bases.xy)).rgb;
    float3 cD=colorImage.Load(xy(px.x,min(px.y+1u,maxP.y),bases.xy)).rgb;
    float3 nMin=min(min(cL,cR),min(cU,cD));
    float3 nMax=max(max(cL,cR),max(cU,cD));
    float3 sp=nMax-nMin;
    float edge=max(sp.r,max(sp.g,sp.b));
    float3 os=max(orig-nMax,nMin-orig);
    float peak=max(os.r,max(os.g,os.b));

    float mvSelf=length(motionImage.Load(xy(px.x,px.y,bases.zw)).xy);
    float3 outRgb=candidate;
    if(mvSelf<1e-4f) {
        float mvL=length(motionImage.Load(xy(px.x>1u?px.x-2u:0u,px.y,bases.zw)).xy);
        float mvR=length(motionImage.Load(xy(min(px.x+2u,maxP.x),px.y,bases.zw)).xy);
        float mvU=length(motionImage.Load(xy(px.x,px.y>1u?px.y-2u:0u,bases.zw)).xy);
        float mvD=length(motionImage.Load(xy(px.x,min(px.y+2u,maxP.y),bases.zw)).xy);
        float mvNb=max(max(mvL,mvR),max(mvU,mvD));
        float staticBoundary=saturate((mvNb-1e-3f)/3e-3f);
        float strokeProtect=smoothstep(0.08f,0.28f,peak)*saturate(mvNb*250.0f);
        float w=max(staticBoundary,strokeProtect);
        if(w>0.0f) outRgb=lerp(outRgb,orig,w);
        if(edge>0.25f) outRgb=clamp(outRgb,min(orig,nMin),max(orig,nMax));
    }
    return outRgb;
}

float3 apply_colour_limit(float3 P, float3 M, bool clip_sdr) {
    const float3 Pf = max(P, 1.0f / 1024.0f);
    const float3 lr = log2(max(M, 1.0f / 1024.0f)) - log2(Pf);
    const float l = dot(lr, float3(0.212639f, 0.715169f, 0.072192f));
    const float3 c = lr - l;
    if (any(abs(c) > 1.0f)) {
        M = Pf * exp2(l + clamp(c, -1.0f, 1.0f));
    }
    return clip_sdr ? saturate(M) : max(M, 0.0f);
}

// Deep-shadow black-pedestal restore (eliminates dark-scene gray haze without crushing real highlights)
float3 apply_black_restore(float3 origRaw, float3 outRgb) {
    uint brByte = (lookClamp.w >> 8) & 255u;
    if (brByte == 0u) return outRgb;
    float br = float(brByte) * (1.0f / 255.0f);
    float3 origLin = fp_srgb_dec(saturate(origRaw));
    float3 outLin = fp_srgb_dec(saturate(outRgb));
    static const float3 kLw = float3(0.212639f, 0.715169f, 0.072192f);
    float origY = dot(origLin, kLw);
    float outY = dot(outLin, kLw);
    if (outY <= origY + 1e-4f || origY >= 0.08f) return outRgb;
    float wDark = 1.0f - smoothstep(0.004f, 0.075f, origY);
    float targetY = lerp(outY, origY + (outY - origY) * 0.20f, br * wDark);
    float scale = targetY / max(outY, 1e-6f);
    float peak = max(outRgb.r, max(outRgb.g, outRgb.b));
    if (peak > 1.0f) return outRgb;
    return fp_srgb_enc(outLin * scale);
}

// v4.0.2: Official NVIDIA Style 1/2 grade (matches nr_style_grade.glsl: lerp(orig, grade(rgb), intensity))
float3 apply_style_grade(float3 orig, float3 rgb) {
    if ((styleGrade.x & 7u) == 0u) return rgb;
    float intensity = float(styleGrade.x >> 16) * (1.0f / 65535.0f);
    float expo = asfloat(styleGrade.y);
    float con = asfloat(styleGrade.z);
    float sat = asfloat(styleGrade.w);
    float peak = max(max(rgb.r, max(rgb.g, rgb.b)), max(orig.r, max(orig.g, orig.b)));
    bool hdr = (peak > 1.0f);
    float invPeak = hdr ? rcp(peak) : 1.0f;
    float3 origBase = saturate(orig * invPeak);
    float3 c = saturate(rgb * invPeak);
    if (abs(expo) > 1e-5f) c = saturate(c * exp2(expo));
    if (abs(con) > 1e-5f) {
        float3 s = c * c * (3.0f - 2.0f * c);
        c = saturate(c + con * (s - c));
    }
    if (abs(sat) > 1e-5f) {
        float mx = max(c.r, max(c.g, c.b));
        float mn = min(c.r, min(c.g, c.b));
        float d = mx - mn;
        float l = 0.5f * (mx + mn);
        if (d > 1e-5f) {
            float denom = max(1.0f - abs(2.0f * l - 1.0f), 1e-5f);
            float sVal = saturate((d / denom) * (1.0f + sat));
            float scale = (sVal * denom) / d;
            c = saturate(l + (c - l) * scale);
        }
    }
    float3 outC = saturate(lerp(origBase, c, intensity));
    return hdr ? (outC * peak) : outC;
}

[numthreads(16,8,1)]
void NativeRecover(uint3 p : SV_DispatchThreadID) {
    if(any(p.xy>=sizes.zw))return;
    bool roiActive=((lookClamp.w&(1u<<28u))!=0u);
    uint2 lp=p.xy;
    float wRoi=1.0f;
    if(roiActive) {
        uint2 roiOrg=uint2((lookCfg2.y>>8u)&4095u,(lookCfg2.y>>20u)&4095u);
        if(p.x<roiOrg.x || p.y<roiOrg.y || p.x>=roiOrg.x+sizes.x || p.y>=roiOrg.y+sizes.y) {
            outputImage[p.xy]=colorImage.Load(xy(p.x,p.y,bases.xy));
            return;
        }
        lp=p.xy-roiOrg;
        uint dEdge=min(min(lp.x,sizes.x-1u-lp.x),min(lp.y,sizes.y-1u-lp.y));
        wRoi=smoothstep(0.0f,32.0f,float(dEdge));
    }
    float4 outPx=load_net_output4(rowIndex(lp));
    if((lookCfg2.y&8u)!=0u) {
        outputImage[p.xy]=float4(saturate(outPx.rgb),outPx.a);
        return;
    }
    if((fovea.z&1u)!=0u || (fovea.w&6u)!=0u) {
        float3 orig=colorImage.Load(xy(p.x,p.y,bases.xy)).rgb;
        if((fovea.w&4u)!=0u) {
            float3 origPos=max(orig,0.0f);
            float3 proxyIn=hybrid_encode(origPos);
            float3 proxyOut=clamp(outPx.rgb,0.0f,0.999999f);
            outPx.rgb=apply_hdr_resolve(origPos,proxyIn,proxyOut);
        }
        if((fovea.w&2u)!=0u) {
            outPx.rgb=apply_hud_fix(p.xy,orig,outPx.rgb);
        }
        if((fovea.z&1u)!=0u) {
            outPx.rgb=apply_colour_limit(orig,outPx.rgb,(fovea.w&4u)==0u);
        }
    }
    if(((lookClamp.w>>8)&255u)!=0u && (lookCfg2.y&40u)==0u) {
        float3 origBr=colorImage.Load(xy(p.x,p.y,bases.xy)).rgb;
        outPx.rgb=apply_black_restore(origBr,outPx.rgb);
    }
    if((styleGrade.x&1u)!=0u) {
        float3 origSg=colorImage.Load(xy(p.x,p.y,bases.xy)).rgb;
        outPx.rgb=apply_style_grade(origSg,outPx.rgb);
    }
    if(roiActive && wRoi<0.999f) {
        float3 origF=colorImage.Load(xy(p.x,p.y,bases.xy)).rgb;
        outPx.rgb=lerp(origF,outPx.rgb,wRoi);
    }
    outputImage[p.xy]=outPx;
}

groupshared uint s_cx_idx[16][4];
groupshared float s_cx_w[16][4];
groupshared uint s_cy_idx[16][4];
groupshared float s_cy_w[16][4];
groupshared uint2 s_delta[20][20];
groupshared uint2 s_horiz[20][16];
groupshared float s_tile_depth[20][20];

uint2 pack_half3(float3 v) {
    return uint2(f32tof16(v.x)|(f32tof16(v.y)<<16), f32tof16(v.z));
}
float3 unpack_half3(uint2 p) {
    return float3(f16tof32(p.x&0xffffu), f16tof32(p.x>>16), f16tof32(p.y));
}

float3 fast_srgb_to_lin(float3 x) {
    x=max(x,0.0f);
    return x*(x*(x*0.305306011f+0.682171111f)+0.012522878f);
}

float guide_log_luma(float3 rgb) {
    float y=dot(fast_srgb_to_lin(rgb),float3(0.212639f,0.715169f,0.072192f));
    return log2(max(y,1.0f/256.0f));
}

[numthreads(16,16,1)]
void RecoverFused(uint3 p : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID) {
    uint flat=gtid.y*16+gtid.x;
    uint x0=gid.x*16;
    uint y0=gid.y*16;
    if(flat<64) {
        uint lx=flat>>2;
        uint k=flat&3;
        uint gx=min(x0+lx,sizes.z-1);
        if(k<catAxis.y) {
            uint a=catAxis.x+(gx*catAxis.y+k)*2;
            s_cx_idx[lx][k]=weights[a];
            s_cx_w[lx][k]=asfloat(weights[a+1]);
        } else {
            s_cx_idx[lx][k]=weights[catAxis.x+gx*catAxis.y*2];
            s_cx_w[lx][k]=0.f;
        }
    } else if(flat<128) {
        uint f2=flat-64;
        uint ly=f2>>2;
        uint k=f2&3;
        uint gy=min(y0+ly,sizes.w-1);
        if(k<catAxis.w) {
            uint a=catAxis.z+(gy*catAxis.w+k)*2;
            s_cy_idx[ly][k]=weights[a];
            s_cy_w[ly][k]=asfloat(weights[a+1]);
        } else {
            s_cy_idx[ly][k]=weights[catAxis.z+gy*catAxis.w*2];
            s_cy_w[ly][k]=0.f;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    uint validX=min(16u,sizes.z-x0);
    uint validY=min(16u,sizes.w-y0);
    uint sx_min=s_cx_idx[0][0];
    uint sx_max=s_cx_idx[validX-1][catAxis.y-1];
    uint sy_min=s_cy_idx[0][0];
    uint sy_max=s_cy_idx[validY-1][catAxis.w-1];
    uint dx=sx_max-sx_min+1;
    uint dy=sy_max-sy_min+1;
    bool useSlm=(dx<=20u && dy<=20u);

    if((fovea.w&8u)!=0u) {
        // v0.9.6: IntelBilateralRecover=1 (Shifted-Log Residual + Depth/Luma Joint Bilateral)
        static const float kLogEps=0.09375f;
        static const float kInv2S2Log2=-2.88539008f;  // -0.5 / (0.5^2) * log2(e)
        static const float kInv2R2Log2=-2.88539008f;  // -0.5 / (0.5^2) * log2(e)
        static const float kInv2D2Log2=-11.5415603f;  // -0.5 / (0.25^2) * log2(e)
        bool hasDepth=(depthCfg.w!=0u);

        if(useSlm) {
            uint totalIn=dx*dy;
            [loop] for(uint t=flat;t<totalIn;t+=256) {
                uint ly=t/dx;
                uint lx=t-ly*dx;
                uint src=rowIndex(uint2(sx_min+lx,sy_min+ly));
                float3 colLr=max(load_net_color3(src),0.0f);
                float3 outLr=max(load_net_output3(src),0.0f);
                float3 edit=clamp(log2(outLr+kLogEps)-log2(colLr+kLogEps),-4.0f,4.0f);
                float gLr=guide_log_luma(colLr);
                s_delta[ly][lx]=pack_half4(float4(edit,gLr));
                if(hasDepth) s_tile_depth[ly][lx]=asfloat(netDepth.Load(src*4u));
            }
        }
        GroupMemoryBarrierWithGroupSync();

        if(p.x<sizes.z && p.y<sizes.w) {
            bool ilActive=((lookCfg2.y&8u)!=0u);
            float3 original=ilActive ? fastG1Srv.Load(int3(p.xy,0)).rgb : colorImage.Load(xy(p.x,p.y,bases.xy)).rgb;
            float3 origPos=max(original,0.0f);
            float3 baseRgb=(!ilActive && (fovea.w&4u)!=0u) ? hybrid_encode(origPos) : origPos;
            float gHr=guide_log_luma(baseRgb);
            float dHr=hasDepth ? depthImage.Load(xy(p.x,p.y,depthCfg.xy)) : 0.0f;

            float wx[4], wy[4];
            uint ix[4], iy[4];
            if(fovea.x==0u) {
                float2 pos=(float2(p.xy)+0.5f)*float2(sizes.xy)/float2(sizes.zw)-0.5f;
                int2 b=int2(floor(pos));
                float2 fr=pos-float2(b);
                [unroll] for(int k=0;k<4;++k) {
                    float ddx=float(k-1)-fr.x;
                    float ddy=float(k-1)-fr.y;
                    wx[k]=exp2(ddx*ddx*kInv2S2Log2);
                    wy[k]=exp2(ddy*ddy*kInv2S2Log2);
                    int tx=clamp(b.x+k-1,int(sx_min),int(sx_max));
                    int ty=clamp(b.y+k-1,int(sy_min),int(sy_max));
                    ix[k]=useSlm ? uint(tx-int(sx_min)) : uint(clamp(b.x+k-1,0,int(sizes.x)-1));
                    iy[k]=useSlm ? uint(ty-int(sy_min)) : uint(clamp(b.y+k-1,0,int(sizes.y)-1));
                }
            } else {
                float txF=saturate(s_cx_w[gtid.x][2]/max(s_cx_w[gtid.x][1]+s_cx_w[gtid.x][2],1e-5f));
                float tyF=saturate(s_cy_w[gtid.y][2]/max(s_cy_w[gtid.y][1]+s_cy_w[gtid.y][2],1e-5f));
                [unroll] for(int k=0;k<4;++k) {
                    float ddx=float(k-1)-txF;
                    float ddy=float(k-1)-tyF;
                    wx[k]=exp2(ddx*ddx*kInv2S2Log2);
                    wy[k]=exp2(ddy*ddy*kInv2S2Log2);
                    ix[k]=useSlm ? (s_cx_idx[gtid.x][k]-sx_min) : s_cx_idx[gtid.x][k];
                    iy[k]=useSlm ? (s_cy_idx[gtid.y][k]-sy_min) : s_cy_idx[gtid.y][k];
                }
            }

            float3 joint=0.0f;
            float jw=0.0f;
            float3 spat=0.0f;
            float sw=0.0f;

            [unroll] for(uint ky=0;ky<4;++ky) {
                uint ty=iy[ky];
                float wY=wy[ky];
                [unroll] for(uint kx=0;kx<4;++kx) {
                    uint tx=ix[kx];
                    float ws=wY*wx[kx];
                    float4 eg;
                    float dLo=0.0f;
                    if(useSlm) {
                        eg=unpack_half4(s_delta[ty][tx]);
                        if(hasDepth) dLo=s_tile_depth[ty][tx];
                    } else {
                        uint src=rowIndex(uint2(tx,ty));
                        float3 colLr=max(load_net_color3(src),0.0f);
                        float3 outLr=max(load_net_output3(src),0.0f);
                        eg=float4(clamp(log2(outLr+kLogEps)-log2(colLr+kLogEps),-4.0f,4.0f),guide_log_luma(colLr));
                        if(hasDepth) dLo=asfloat(netDepth.Load(src*4u));
                    }
                    float dl=gHr-eg.w;
                    float ex=(dl*dl)*kInv2R2Log2;
                    if(hasDepth) {
                        float zRef=max(min(min(dHr,dLo),min(abs(1.0f-dHr),abs(1.0f-dLo))),1e-4f);
                        float dz=min(abs(dHr-dLo)/zRef,4.0f);
                        ex+=(dz*dz)*kInv2D2Log2;
                    }
                    float wr=exp2(max(ex,-30.0f));
                    float w=ws*wr;
                    joint+=w*eg.rgb;
                    jw+=w;
                    spat+=ws*eg.rgb;
                    sw+=ws;
                }
            }

            float3 editUp=(jw>1e-6f) ? (joint/jw) : (spat/max(sw,1e-6f));
            float3 gain=exp2(clamp(editUp,-4.0f,4.0f));
            float3 baseWork=baseRgb;
            if(!ilActive && (lookCfg2.y&2u)!=0u) {
                float2 mvRender=motionImage.Load(xy(p.x,p.y,bases.zw)).xy*asfloat(reuseCfg.xy);
                float confFb;
                baseWork=fp_fb_inject(saturate(baseRgb),float2(p.xy)+0.5f,mvRender,confFb);
            }
            float3 recovered=(baseWork+kLogEps)*gain-kLogEps;
            if(ilActive) {
                outputImage[p.xy]=float4(saturate(recovered),1.f);
            } else {
                float3 outRgb;
                if((fovea.w&4u)!=0u) {
                    outRgb=apply_hdr_resolve(origPos,baseRgb,clamp(recovered,0.0f,0.999999f));
                } else {
                    outRgb=saturate(recovered);
                }
                if((fovea.w&2u)!=0u) outRgb=apply_hud_fix(p.xy,original,outRgb);
                if((fovea.z&1u)!=0u) outRgb=apply_colour_limit(original,outRgb,(fovea.w&4u)==0u);
                if(((lookClamp.w>>8)&255u)!=0u && (lookCfg2.y&32u)==0u) outRgb=apply_black_restore(original,outRgb);
                if((styleGrade.x&1u)!=0u) outRgb=apply_style_grade(original,outRgb);
                outputImage[p.xy]=float4(outRgb,1.f);
            }
        }
        return;
    }

    if(useSlm) {
        uint totalIn=dx*dy;
        [loop] for(uint t=flat;t<totalIn;t+=256) {
            uint ly=t/dx;
            uint lx=t-ly*dx;
            uint src=rowIndex(uint2(sx_min+lx,sy_min+ly));
            precise float3 d=load_net_output3(src)-load_net_color3(src);
            s_delta[ly][lx]=pack_half3(d);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if(useSlm) {
        uint totalH=dy*validX;
        [loop] for(uint t2=flat;t2<totalH;t2+=256) {
            uint ly=t2/validX;
            uint lx=t2-ly*validX;
            precise float3 acc=0;
            [loop] for(uint k=0;k<catAxis.y;++k) {
                float3 d=unpack_half3(s_delta[ly][s_cx_idx[lx][k]-sx_min]);
                acc=acc+d*s_cx_w[lx][k];
            }
            s_horiz[ly][lx]=pack_half3(acc);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if(p.x<sizes.z && p.y<sizes.w) {
        precise float3 acc=0;
        if(useSlm) {
            [loop] for(uint k=0;k<catAxis.w;++k) {
                float3 h=unpack_half3(s_horiz[s_cy_idx[gtid.y][k]-sy_min][gtid.x]);
                acc=acc+h*s_cy_w[gtid.y][k];
            }
        } else {
            [loop] for(uint ky=0;ky<catAxis.w;++ky) {
                uint ay=catAxis.z+(p.y*catAxis.w+ky)*2;
                uint sy=weights[ay];
                precise float3 hAcc=0;
                [loop] for(uint kx=0;kx<catAxis.y;++kx) {
                    uint ax=catAxis.x+(p.x*catAxis.y+kx)*2;
                    uint src=rowIndex(uint2(weights[ax],sy));
                    precise float3 d=load_net_output3(src)-load_net_color3(src);
                    hAcc=hAcc+half_round(d)*asfloat(weights[ax+1]);
                }
                acc=acc+half_round(hAcc)*asfloat(weights[ay+1]);
            }
        }
        bool ilActive=((lookCfg2.y&8u)!=0u);
        if(ilActive) {
            precise float3 slotIn=fastG1Srv.Load(int3(p.xy,0)).rgb;
            outputImage[p.xy]=float4(saturate(slotIn+acc),1.f);
        } else {
            precise float3 original=colorImage.Load(xy(p.x,p.y,bases.xy)).rgb;
            float3 outRgb;
            if((fovea.w&4u)!=0u) {
                float3 origPos=max(original,0.0f);
                float3 proxyIn=hybrid_encode(origPos);
                float3 proxyBase=proxyIn;
                if((lookCfg2.y&2u)!=0u) {
                    float2 mvRender=motionImage.Load(xy(p.x,p.y,bases.zw)).xy*asfloat(reuseCfg.xy);
                    float confFb;
                    proxyBase=fp_fb_inject(proxyIn,float2(p.xy)+0.5f,mvRender,confFb);
                }
                float3 proxyOut=clamp(proxyBase+acc,0.0f,0.999999f);
                outRgb=apply_hdr_resolve(origPos,proxyIn,proxyOut);
            } else if((lookCfg2.y&2u)!=0u) {
                float2 mvRender=motionImage.Load(xy(p.x,p.y,bases.zw)).xy*asfloat(reuseCfg.xy);
                float confFb;
                float3 baseFb=fp_fb_inject(saturate(original),float2(p.xy)+0.5f,mvRender,confFb);
                outRgb=saturate(baseFb+acc);
            } else {
                outRgb=saturate(original+acc);
            }
            if((fovea.w&2u)!=0u) outRgb=apply_hud_fix(p.xy,original,outRgb);
            if((fovea.z&1u)!=0u) outRgb=apply_colour_limit(original,outRgb,(fovea.w&4u)==0u);
            if(((lookClamp.w>>8)&255u)!=0u && (lookCfg2.y&32u)==0u) outRgb=apply_black_restore(original,outRgb);
            if((styleGrade.x&1u)!=0u) outRgb=apply_style_grade(original,outRgb);
            outputImage[p.xy]=float4(outRgb,1.f);
        }
    }
}

// v0.9.7: Split-Frame Reuse — Seed render-res Shifted-Log edit from completed Full frame
[numthreads(16,8,1)]
void ReuseSeed(uint3 p : SV_DispatchThreadID) {
    if(any(p.xy>=sizes.zw)) return;
    static const float kLogEps=0.09375f;
    float3 orig=max(colorImage.Load(xy(p.x,p.y,bases.xy)).rgb,0.0f);
    float3 outC=max(outputImage[p.xy].rgb,0.0f);
    float3 baseRgb=((fovea.w&4u)!=0u) ? hybrid_encode(orig) : orig;
    float3 outProxy=((fovea.w&4u)!=0u) ? hybrid_encode(outC) : outC;
    float3 edit=clamp(log2(outProxy+kLogEps)-log2(baseRgb+kLogEps),-4.0f,4.0f);
    float gHr=guide_log_luma(baseRgb);
    float dHr=(depthCfg.w!=0u) ? depthImage.Load(xy(p.x,p.y,depthCfg.xy)) : 0.0f;
    currEditTex[p.xy]=float4(edit,gHr);
    currDepthTex[p.xy]=dHr;
}

float reuse_edge_weight(float gHr, float gLo, float dHr, float dLo, bool hasDepth, bool relaxDepth) {
    // Tightened edge stopping:
    //   sigma_r = 0.42 stops -> -0.5 / (0.42^2) * log2(e) = -4.09107
    //   sigma_d = 0.12 rel   -> -0.5 / (0.12^2) * log2(e) = -50.09375 (strict)
    //   sigma_d = 0.65 rel   -> -0.5 / (0.65^2) * log2(e) = -1.70733  (relaxed ring-2)
    float dl=gHr-gLo;
    float ex=(dl*dl)*(-4.09107f);
    if(hasDepth) {
        float zRef=max(min(min(dHr,dLo),min(abs(1.0f-dHr),abs(1.0f-dLo))),1e-4f);
        float dz=min(abs(dHr-dLo)/zRef,4.0f);
        ex+=(dz*dz)*(relaxDepth ? -1.70733f : -50.09375f);
    }
    return exp2(max(ex,-30.0f));
}

void sample_anchor_net(int2 coord, bool hasDepth, out float4 eg, out float dLo) {
    static const float kLogEps=0.09375f;
    uint2 q=uint2(clamp(coord,int2(0,0),int2(sizes.xy)-1));
    uint src=rowIndex(q);
    float3 colLr=max(load_net_color3(src),0.0f);
    float3 outLr=max(load_net_output3(src),0.0f);
    float3 edit=clamp(log2(outLr+kLogEps)-log2(colLr+kLogEps),-4.0f,4.0f);
    eg=float4(edit,guide_log_luma(colLr));
    dLo=hasDepth ? asfloat(netDepth.Load(src*4u)) : 0.0f;
}

void eval_reuse_2x2(float2 prevRender, bool fromAnchor, bool hasDepth, float gHr, float dHr,
                    out float3 joint, out float jw, out float3 spat, out float sw,
                    out float3 minE, out float3 maxE) {
    joint=0.0f; jw=0.0f; spat=0.0f; sw=0.0f;
    minE=float3(4.0f,4.0f,4.0f); maxE=float3(-4.0f,-4.0f,-4.0f);
    bool inScreen=(prevRender.x>=-0.5f && prevRender.y>=-0.5f &&
                   prevRender.x<=float(sizes.z)-0.5f && prevRender.y<=float(sizes.w)-0.5f);
    if(!inScreen) return;
    if(fromAnchor) {
        float2 netPos=(prevRender+0.5f)*float2(sizes.xy)/float2(sizes.zw)-0.5f;
        int2 b=int2(floor(netPos));
        float2 fr=saturate(netPos-float2(b));
        float wx[2]={1.0f-fr.x, fr.x};
        float wy[2]={1.0f-fr.y, fr.y};
        [unroll] for(int dy=0;dy<2;++dy) {
            [unroll] for(int dx=0;dx<2;++dx) {
                float ws=wx[dx]*wy[dy];
                float4 eg; float dLo;
                sample_anchor_net(b+int2(dx,dy),hasDepth,eg,dLo);
                float wr=reuse_edge_weight(gHr,eg.w,dHr,dLo,hasDepth,false);
                float w=ws*wr;
                joint+=w*eg.rgb; jw+=w;
                spat+=ws*eg.rgb; sw+=ws;
                minE=min(minE,eg.rgb); maxE=max(maxE,eg.rgb);
            }
        }
    } else {
        int2 maxR=int2(sizes.zw)-1;
        int2 b=int2(floor(prevRender));
        float2 fr=saturate(prevRender-float2(b));
        float wx[2]={1.0f-fr.x, fr.x};
        float wy[2]={1.0f-fr.y, fr.y};
        [unroll] for(int dy=0;dy<2;++dy) {
            [unroll] for(int dx=0;dx<2;++dx) {
                float ws=wx[dx]*wy[dy];
                int2 q=clamp(b+int2(dx,dy),int2(0,0),maxR);
                float4 eg=prevEditTex.Load(int3(q,0));
                float dLo=hasDepth ? prevDepthTex.Load(int3(q,0)) : 0.0f;
                float wr=reuse_edge_weight(gHr,eg.w,dHr,dLo,hasDepth,false);
                float w=ws*wr;
                joint+=w*eg.rgb; jw+=w;
                spat+=ws*eg.rgb; sw+=ws;
                minE=min(minE,eg.rgb); maxE=max(maxE,eg.rgb);
            }
        }
    }
}

// v0.9.9: Split-Frame Reuse — Dual-Hypothesis Edge MV + Tight Joint-Bilateral + 2-Ring Luma-Guided Disocclusion Heal
// reuseCfg.z == 1u: Anchor-Warp from freshly completed Part-B network buffers (netColor/netOutput/netDepth)
// reuseCfg.z == 2u: Carry-Warp from previous frame's render-res edit/depth (prevEditTex/prevDepthTex)
// reuseCfg.w != 0u: depth_inverted (Reverse-Z)
[numthreads(16,8,1)]
void ReuseWarp(uint3 p : SV_DispatchThreadID) {
    if(any(p.xy>=sizes.zw)) return;
    static const float kLogEps=0.09375f;
    static const float3 kLumaW=float3(0.212639f,0.715169f,0.072192f);
    bool hasDepth=(depthCfg.w!=0u);
    bool fromAnchor=(reuseCfg.z==1u);
    bool depthInv=(reuseCfg.w!=0u);
    int2 maxR=int2(sizes.zw)-1;

    float3 original=colorImage.Load(xy(p.x,p.y,bases.xy)).rgb;
    float3 origPos=max(original,0.0f);
    float3 baseRgb=((fovea.w&4u)!=0u) ? hybrid_encode(origPos) : origPos;
    float gHr=guide_log_luma(baseRgb);
    float dHr=hasDepth ? depthImage.Load(xy(p.x,p.y,depthCfg.xy)) : 0.0f;

    float2 mvSelf=motionImage.Load(xy(p.x,p.y,bases.zw)).xy;
    float2 mvScale=asfloat(reuseCfg.xy);
    float2 prevSelf=float2(p.xy)+mvSelf*mvScale;

    float3 joint,spat,minE,maxE;
    float jw,sw;
    eval_reuse_2x2(prevSelf,fromAnchor,hasDepth,gHr,dHr,joint,jw,spat,sw,minE,maxE);

    // Dual-hypothesis foreground closest-depth MV check on silhouette edges (eliminates moving character outline ghosting)
    if(hasDepth && jw<0.45f) {
        int2 bestOff=int2(0,0);
        float bestD=dHr;
        float farD=dHr;
        static const int2 diag[4]={int2(-1,-1),int2(1,-1),int2(-1,1),int2(1,1)};
        [unroll] for(int k=0;k<4;++k) {
            int2 q=clamp(int2(p.xy)+diag[k],int2(0,0),maxR);
            float dn=depthImage.Load(xy(uint(q.x),uint(q.y),depthCfg.xy));
            bool closer=depthInv ? (dn>bestD) : (dn<bestD);
            bool farther=depthInv ? (dn<farD) : (dn>farD);
            if(closer) { bestD=dn; bestOff=diag[k]; }
            if(farther) { farD=dn; }
        }
        float zEdgeRef=max(min(min(bestD,farD),min(abs(1.0f-bestD),abs(1.0f-farD))),1e-4f);
        if((bestOff.x!=0 || bestOff.y!=0) && abs(bestD-farD)/zEdgeRef>0.08f) {
            int2 qm=clamp(int2(p.xy)+bestOff,int2(0,0),maxR);
            float2 mvClose=motionImage.Load(xy(uint(qm.x),uint(qm.y),bases.zw)).xy;
            float2 prevClose=float2(p.xy)+mvClose*mvScale;
            float3 j2,s2,mn2,mx2; float jw2,sw2;
            eval_reuse_2x2(prevClose,fromAnchor,hasDepth,gHr,dHr,j2,jw2,s2,sw2,mn2,mx2);
            if(jw2>jw*1.15f) {
                joint=j2; jw=jw2; spat=s2; sw=sw2; minE=mn2; maxE=mx2;
            }
        }
    }

    // 2-Ring Multi-Scale Same-Surface / Luma-Guided Disocclusion Donor Fill (never drops to 0.0 raw original!)
    float3 donorJ=0.0f; float donorW=0.0f;
    float3 broadJ=0.0f; float broadW=0.0f;
    if(jw<0.18f) {
        if(fromAnchor) {
            int2 cNet=int2(clamp(floor((float2(p.xy)+0.5f)*float2(sizes.xy)/float2(sizes.zw)),float2(0,0),float2(sizes.xy)-1.0f));
            static const int2 r1[8]={int2(-3,0),int2(3,0),int2(0,-3),int2(0,3),int2(-2,-2),int2(2,-2),int2(-2,2),int2(2,2)};
            [unroll] for(int i=0;i<8;++i) {
                float4 eg; float dLo;
                sample_anchor_net(cNet+r1[i],hasDepth,eg,dLo);
                float wr=reuse_edge_weight(gHr,eg.w,dHr,dLo,hasDepth,false);
                float wb=reuse_edge_weight(gHr,eg.w,dHr,dLo,hasDepth,true);
                donorJ+=wr*eg.rgb; donorW+=wr;
                broadJ+=wb*eg.rgb; broadW+=wb;
            }
            if(donorW<0.15f) {
                static const int2 r2[8]={int2(-8,0),int2(8,0),int2(0,-8),int2(0,8),int2(-6,-6),int2(6,-6),int2(-6,6),int2(6,6)};
                [unroll] for(int j=0;j<8;++j) {
                    float4 eg; float dLo;
                    sample_anchor_net(cNet+r2[j],hasDepth,eg,dLo);
                    float wb=reuse_edge_weight(gHr,eg.w,dHr,dLo,hasDepth,true);
                    broadJ+=wb*eg.rgb; broadW+=wb;
                }
            }
        } else {
            int2 cPx=int2(p.xy);
            static const int2 r1[8]={int2(-6,0),int2(6,0),int2(0,-6),int2(0,6),int2(-4,-4),int2(4,-4),int2(-4,4),int2(4,4)};
            [unroll] for(int i=0;i<8;++i) {
                int2 q=clamp(cPx+r1[i],int2(0,0),maxR);
                float4 eg=prevEditTex.Load(int3(q,0));
                float dLo=hasDepth ? prevDepthTex.Load(int3(q,0)) : 0.0f;
                float wr=reuse_edge_weight(gHr,eg.w,dHr,dLo,hasDepth,false);
                float wb=reuse_edge_weight(gHr,eg.w,dHr,dLo,hasDepth,true);
                donorJ+=wr*eg.rgb; donorW+=wr;
                broadJ+=wb*eg.rgb; broadW+=wb;
            }
            if(donorW<0.15f) {
                static const int2 r2[8]={int2(-16,0),int2(16,0),int2(0,-16),int2(0,16),int2(-12,-12),int2(12,-12),int2(-12,12),int2(12,12)};
                [unroll] for(int j=0;j<8;++j) {
                    int2 q=clamp(cPx+r2[j],int2(0,0),maxR);
                    float4 eg=prevEditTex.Load(int3(q,0));
                    float dLo=hasDepth ? prevDepthTex.Load(int3(q,0)) : 0.0f;
                    float wb=reuse_edge_weight(gHr,eg.w,dHr,dLo,hasDepth,true);
                    broadJ+=wb*eg.rgb; broadW+=wb;
                }
            }
        }
    }

    float3 editUp;
    if(jw>=0.18f) {
        editUp=joint/jw;
    } else {
        float3 fallbackE=0.0f;
        if(donorW>1e-4f) {
            fallbackE=donorJ/donorW;
        } else if(broadW>1e-4f) {
            float3 be=broadJ/broadW;
            // Keep 100% DLSS5 luminance shift (eliminates original<->DLSS5 flicker), damp chroma shift on low confidence
            float bLuma=dot(be,kLumaW);
            float cTrust=saturate(broadW*0.35f);
            fallbackE=lerp(float3(bLuma,bLuma,bLuma),be,cTrust);
        } else if(sw>1e-5f) {
            float sLuma=dot(spat/sw,kLumaW);
            fallbackE=float3(sLuma,sLuma,sLuma);
        }
        if(jw>1e-5f) {
            float t=saturate(jw/0.18f);
            editUp=lerp(fallbackE,joint/jw,t);
        } else {
            editUp=fallbackE;
        }
    }
    // Carry-Warp anti-overshoot guard
    if(!fromAnchor && sw>1e-5f && jw>=0.18f) {
        editUp=clamp(editUp,minE-0.08f,maxE+0.08f);
    }
    editUp=clamp(editUp,-4.0f,4.0f);

    currEditTex[p.xy]=float4(editUp,gHr);
    currDepthTex[p.xy]=dHr;

    float3 gain=exp2(editUp);
    float3 recovered=(baseRgb+kLogEps)*gain-kLogEps;
    float3 outRgb;
    if((fovea.w&4u)!=0u) {
        outRgb=apply_hdr_resolve(origPos,baseRgb,clamp(recovered,0.0f,0.999999f));
    } else {
        outRgb=saturate(recovered);
    }
    if((fovea.w&2u)!=0u) outRgb=apply_hud_fix(p.xy,original,outRgb);
    if((fovea.z&1u)!=0u) outRgb=apply_colour_limit(original,outRgb,(fovea.w&4u)==0u);
    if(((lookClamp.w>>8)&255u)!=0u && (lookCfg2.y&32u)==0u) outRgb=apply_black_restore(original,outRgb);
    if((styleGrade.x&1u)!=0u) outRgb=apply_style_grade(original,outRgb);
    outputImage[p.xy]=float4(outRgb,1.f);
}

// PostFinish: OKLab perceptual tone/detail look & residual extrapolation
float fp_tanh(float x) {
    float c=clamp(x,-10.0f,10.0f);
    float e2=exp(2.0f*c);
    return (e2-1.0f)/(e2+1.0f);
}
float fp_soft(float anchor, float extra) {
    float a=clamp(anchor,1e-4f,1.0f-1e-4f);
    return extra<0.0f ? a*exp(extra/a) : (1.0f-(1.0f-a)*exp(-extra/(1.0f-a)));
}
float3 fp_gamut_lin(float3 lab) {
    float3 lin=fp_lin(lab);
    if(fp_in_gamut(lin)) return lin;
    float lo=0.0f, hi=1.0f;
    [unroll] for(int it=0;it<6;++it) {
        float m=0.5f*(lo+hi);
        if(fp_in_gamut(fp_lin(float3(lab.x,lab.yz*m)))) lo=m;
        else hi=m;
    }
    return saturate(fp_lin(float3(lab.x,lab.yz*lo)));
}
float3 fp_at(float3 O, float co, float2 uo, float amp, float2 dab, float f, float t) {
    float L=fp_soft(O.x,(t-1.0f)*amp);
    float g=min(sqrt(max(L/max(O.x,1e-4f),0.0f)),1.0f);
    // v4.1.0: Hue-preserving OKLab extrapolation (zero hue rotation, gentle radial saturation scaling)
    float e=(t-1.0f)/0.55f;
    float tc=1.0f+0.55f*(t-1.0f)*rsqrt(sqrt(1.0f+e*e*e*e));
    float2 ab=(O.yz+(tc-1.0f)*f*dab)*g;
    if(co>0.005f) {
        float2 delta=ab-O.yz;
        float rad=dot(delta,uo);
        float2 vTan=delta-rad*uo;
        float tanLim=0.10f*(co+0.015f);
        float tm=length(vTan);
        if(tm>tanLim) ab=O.yz+rad*uo+vTan*(tanLim/tm);
    }
    return float3(L,ab);
}

groupshared float s_fp_dl[20][20];
groupshared float s_fp_ln[20][20];
groupshared float s_fp_lp[20][20];
groupshared float3 s_fp_v[16][16];

[numthreads(16,16,1)]
void FastPrep(uint3 p : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID) {
    int2 org=int2(gid.xy)*16;
    int2 maxP=int2(sizes.zw)-1;
    uint flat=gtid.y*16u+gtid.x;
    bool hdr=((fovea.w&4u)!=0u);
    bool hybrid=((lookCfg2.y&4u)!=0u);
    [loop] for(uint i=flat;i<400u;i+=256u) {
        uint ly=i/20u;
        uint lx=i-ly*20u;
        uint2 t=uint2(clamp(org-2+int2(int(lx),int(ly)),int2(0,0),maxP));
        float3 pRgb=max(colorImage.Load(xy(t.x,t.y,bases.xy)).rgb,0.0f);
        float3 nRgb=max(outputImage[t].rgb,0.0f);
        if(hdr) { pRgb=hybrid_encode(pRgb); nRgb=hybrid_encode(nRgb); }
        else { pRgb=saturate(pRgb); nRgb=saturate(nRgb); }
        float lp=fp_lab_l(pRgb);
        float ln=fp_lab_l(nRgb);
        s_fp_dl[ly][lx]=ln-lp;
        s_fp_ln[ly][lx]=ln;
        s_fp_lp[ly][lx]=lp;
        if(hybrid && lx>=2u && lx<18u && ly>=2u && ly<18u) {
            s_fp_v[ly-2u][lx-2u]=nRgb-pRgb;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if(p.x<sizes.z && p.y<sizes.w) {
        static const float bw[5]={1.0f,4.0f,6.0f,4.0f,1.0f};
        float s=0.0f;
        [unroll] for(int dy=-2;dy<=2;++dy) {
            float wy=bw[dy+2];
            [unroll] for(int dx=-2;dx<=2;++dx) {
                s+=wy*bw[dx+2]*s_fp_dl[gtid.y+2+dy][gtid.x+2+dx];
            }
        }
        float dl=s_fp_dl[gtid.y+2][gtid.x+2];
        float ln=s_fp_ln[gtid.y+2][gtid.x+2];
        fastFineUav[p.xy]=float2(dl-s*(1.0f/256.0f),ln);
    }

    if(gtid.x<4u && gtid.y<4u) {
        uint2 low=uint2(fastCfg.w&0xffffu,fastCfg.w>>16);
        uint2 q=gid.xy*4u+gtid.xy;
        if(q.x<low.x && q.y<low.y) {
            if(hybrid) {
                float4 accA=0.0f;
                float4 accB=0.0f;
                float cnt=0.0f;
                [unroll] for(uint cy=0u;cy<4u;++cy) {
                    [unroll] for(uint cx=0u;cx<4u;++cx) {
                        uint2 px=q*4u+uint2(cx,cy);
                        if(px.x<sizes.z && px.y<sizes.w) {
                            uint2 l=px-uint2(org);
                            float I=s_fp_lp[l.y+2u][l.x+2u];
                            float3 v=s_fp_v[l.y][l.x];
                            accA+=float4(I,I*I,v.r,v.g);
                            accB+=float4(v.b,I*v.r,I*v.g,I*v.b);
                            cnt+=1.0f;
                        }
                    }
                }
                float inv=1.0f/max(cnt,1.0f);
                fastD0Uav[q]=accA*inv;
                fastD1Uav[q]=accB*inv;
            } else {
                float4 acc=0.0f;
                float cnt=0.0f;
                [unroll] for(uint cy=0u;cy<4u;++cy) {
                    [unroll] for(uint cx=0u;cx<4u;++cx) {
                        uint2 px=q*4u+uint2(cx,cy);
                        if(px.x<sizes.z && px.y<sizes.w) {
                            uint2 l=px-uint2(org);
                            float I=s_fp_lp[l.y+2u][l.x+2u];
                            float v=s_fp_dl[l.y+2u][l.x+2u];
                            acc+=float4(I,I*I,v,I*v);
                            cnt+=1.0f;
                        }
                    }
                }
                fastD0Uav[q]=acc/max(cnt,1.0f);
            }
        }
    }
}

groupshared float4 s_fp_box_a[28][16];
groupshared float4 s_fp_box_b[28][16];

void fast_box_common(uint3 gid, uint3 gtid, bool isCoef) {
    bool hybrid=((lookCfg2.y&4u)!=0u);
    int2 low=int2(int(fastCfg.w&0xffffu),int(fastCfg.w>>16));
    int2 org=int2(gid.xy)*16;
    int col=org.x+int(gtid.x);
    if(hybrid) {
        int r=((lookClamp.w&15u)==4u) ? 4 : (((lookClamp.w&15u)==6u) ? 6 : 2);
        int rows=16+2*r;
        [loop] for(int k=int(gtid.y);k<rows;k+=16) {
            int row=org.y-r+k;
            if(row>=0 && row<low.y && col<low.x) {
                float4 A=0.0f, B=0.0f;
                float c=0.0f;
                [loop] for(int i=-r;i<=r;++i) {
                    int tx=col+i;
                    if(tx>=0 && tx<low.x) {
                        A+=isCoef ? fastD0Srv.Load(int3(tx,row,0)) : fastT0Srv.Load(int3(tx,row,0));
                        B+=isCoef ? fastD1Srv.Load(int3(tx,row,0)) : fastT1Srv.Load(int3(tx,row,0));
                        c+=1.0f;
                    }
                }
                float invC=1.0f/c;
                s_fp_box_a[k][gtid.x]=A*invC;
                s_fp_box_b[k][gtid.x]=B*invC;
            }
        }
        GroupMemoryBarrierWithGroupSync();
        int2 q=org+int2(gtid.xy);
        if(q.x>=low.x || q.y>=low.y) return;
        float4 sa=0.0f, sb=0.0f;
        float c=0.0f;
        [loop] for(int j=-r;j<=r;++j) {
            int row=q.y+j;
            if(row>=0 && row<low.y) {
                sa+=s_fp_box_a[int(gtid.y)+r+j][gtid.x];
                sb+=s_fp_box_b[int(gtid.y)+r+j][gtid.x];
                c+=1.0f;
            }
        }
        float invC=1.0f/c;
        precise float4 mA=sa*invC;
        precise float4 mB=sb*invC;
        if(isCoef) {
            float mI=mA.x;
            float vI=max(mA.y-mI*mI,0.0f);
            float3 mp=float3(mA.z,mA.w,mB.x);
            float3 mIp=mB.yzw;
            // v3.0.0: True Mochi edge-preserving guided filter (st_box.comp: a = cov(I,v)/(var(I)+eps), b = mp - a*mI) — eliminates silhouette halos!
            float3 a=(mIp-mI*mp)/(vI+1e-3f);
            fastT0Uav[uint2(q)]=float4(a,mI);
            fastT1Uav[uint2(q)]=float4(mp-a*mI,vI);
        } else {
            fastG0Uav[uint2(q)]=mA;
            fastG1Uav[uint2(q)]=mB;
        }
    } else {
        int r=((lookClamp.w&15u)==2u) ? 2 : (((lookClamp.w&15u)==6u) ? 6 : 4);
        int rows=16+2*r;
        [loop] for(int k=int(gtid.y);k<rows;k+=16) {
            int row=org.y-r+k;
            if(row>=0 && row<low.y && col<low.x) {
                float4 A=0.0f;
                float c=0.0f;
                [loop] for(int i=-r;i<=r;++i) {
                    int tx=col+i;
                    if(tx>=0 && tx<low.x) {
                        A+=isCoef ? fastD0Srv.Load(int3(tx,row,0)) : fastT0Srv.Load(int3(tx,row,0));
                        c+=1.0f;
                    }
                }
                s_fp_box_a[k][gtid.x]=A/c;
            }
        }
        GroupMemoryBarrierWithGroupSync();
        int2 q=org+int2(gtid.xy);
        if(q.x>=low.x || q.y>=low.y) return;
        float4 sa=0.0f;
        float c=0.0f;
        [loop] for(int j=-r;j<=r;++j) {
            int row=q.y+j;
            if(row>=0 && row<low.y) {
                sa+=s_fp_box_a[int(gtid.y)+r+j][gtid.x];
                c+=1.0f;
            }
        }
        precise float4 m=sa/c;
        if(isCoef) {
            float mI=m.x;
            float vI=max(m.y-mI*mI,0.0f);
            float mp=m.z;
            float mIp=m.w;
            float a=(mIp-mI*mp)/(vI+1e-3f);
            float b=mp-a*mI;
            fastT0Uav[uint2(q)]=float4(a,b,mI,vI);
        } else {
            fastG0Uav[uint2(q)]=m;
        }
    }
}

[numthreads(16,16,1)]
void FastBoxCoef(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
    fast_box_common(gid,gtid,true);
}

[numthreads(16,16,1)]
void FastBoxMean(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
    fast_box_common(gid,gtid,false);
}

groupshared float2 s_fp_ring[18][18];

float fp_skin_w(float3 s) {
    float y=dot(s,float3(0.2126f,0.7152f,0.0722f));
    float cb=(s.b-y)*0.539f;
    float cr=(s.r-y)*0.635f;
    return saturate(smoothstep(0.012f,0.055f,cr)*(1.0f-smoothstep(0.19f,0.30f,cr))*
                    (1.0f-smoothstep(0.025f,0.145f,cb))*smoothstep(0.05f,0.17f,y)*(1.0f-smoothstep(0.86f,1.0f,y)));
}

float2 fp_sample_hist(float2 prevPx) {
    int2 maxP=int2(sizes.zw)-1;
    int2 h0=clamp(int2(floor(prevPx)),int2(0,0),maxP);
    int2 h1=min(h0+1,maxP);
    float2 f=saturate(prevPx-float2(h0));
    float2 a=fastHistSrv.Load(int3(h0,0));
    float2 b=fastHistSrv.Load(int3(h1.x,h0.y,0));
    float2 c=fastHistSrv.Load(int3(h0.x,h1.y,0));
    float2 d=fastHistSrv.Load(int3(h1,0));
    return lerp(lerp(a,b,f.x),lerp(c,d,f.x),f.y);
}

[numthreads(16,16,1)]
void FastApply(uint3 p : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID) {
    int2 maxP=int2(sizes.zw)-1;
    int2 org=int2(gid.xy)*16;
    uint flat=gtid.y*16u+gtid.x;
    [loop] for(uint i=flat;i<324u;i+=256u) {
        uint ly=i/18u;
        uint lx=i-ly*18u;
        int2 sp=clamp(org-1+int2(int(lx),int(ly)),int2(0,0),maxP);
        s_fp_ring[ly][lx]=fastFineSrv.Load(int3(sp,0));
    }
    GroupMemoryBarrierWithGroupSync();

    if(any(p.xy>=sizes.zw)) return;
    bool hdr=((fovea.w&4u)!=0u);
    bool histValid=((lookCfg2.y&1u)!=0u);
    bool canFb=((lookCfg2.y&2u)!=0u);
    bool hybrid=((lookCfg2.y&4u)!=0u);

    float3 origRaw=colorImage.Load(xy(p.x,p.y,bases.xy)).rgb;
    float4 outPx=outputImage[p.xy];
    float3 origPos=max(origRaw,0.0f);
    float3 pRgb=hdr ? hybrid_encode(origPos) : saturate(origPos);
    float3 nRgb=hdr ? hybrid_encode(max(outPx.rgb,0.0f)) : saturate(outPx.rgb);

    float3 X=fp_lab(pRgb);
    float3 O=fp_lab(nRgb);

    int2 low=int2(int(fastCfg.w&0xffffu),int(fastCfg.w>>16));
    float2 q=clamp((float2(p.xy)+0.5f)*0.25f-0.5f,float2(0.0f,0.0f),float2(low)-1.0f);
    int2 a0=int2(floor(q));
    int2 b0=min(a0+1,low-1);
    float2 fr=q-float2(a0);
    float B;
    if(hybrid) {
        // v3.0.0: Edge-preserving guided filter reconstruction (A*I + B)
        float mI_cur, vI_cur;
        float3 qCur=fp_gfq_pair(fastG0Srv,fastG1Srv,float2(p.xy)+0.5f,X.x,low,mI_cur,vI_cur);
        B=fp_lab_l(saturate(pRgb+qCur))-X.x;
    } else {
        float4 g00=fastG0Srv.Load(int3(a0.x,a0.y,0));
        float4 g10=fastG0Srv.Load(int3(b0.x,a0.y,0));
        float4 g01=fastG0Srv.Load(int3(a0.x,b0.y,0));
        float4 g11=fastG0Srv.Load(int3(b0.x,b0.y,0));
        float4 G=lerp(lerp(g00,g10,fr.x),lerp(g01,g11,fr.x),fr.y);
        B=G.x*X.x+G.y;
    }

    float F=s_fp_ring[gtid.y+1u][gtid.x+1u].x;
    float dL=O.x-X.x;
    float k=asfloat(fastCfg.x);
    float fineW=asfloat(fastCfg.y);
    float haloW=((fastCfg.z&1u)!=0u) ? 0.0f : 1.0f;

    float lookTone=asfloat(lookCfg.x);
    float lookDetail=asfloat(lookCfg.y);
    float skinSoften=asfloat(lookCfg.z);
    float haloBright=asfloat(lookCfg.w);
    float detailStab=asfloat(lookCfg2.x);
    float lookStrength=asfloat(lookZone.x);
    float lookShadows=asfloat(lookZone.y);
    float lookMidtones=asfloat(lookZone.z);
    float lookHighlights=asfloat(lookZone.w);
    float lookBrighten=asfloat(lookCol.x);
    float lookDarken=asfloat(lookCol.y);
    float lookColour=asfloat(lookCol.z);
    float lookHue=asfloat(lookCol.w);
    float maxBrighten=asfloat(lookClamp.x);
    float maxDarken=asfloat(lookClamp.y);
    float maxColour=asfloat(lookClamp.z);
    bool lookNeutral=(lookTone==1.0f && lookDetail==1.0f && skinSoften<=0.0f && haloBright<=0.0f && detailStab<=0.0f &&
                      lookStrength==1.0f && lookShadows==1.0f && lookMidtones==1.0f && lookHighlights==1.0f &&
                      lookBrighten==1.0f && lookDarken==1.0f && lookColour==1.0f && lookHue==1.0f &&
                      maxBrighten<=0.0f && maxDarken<=0.0f && maxColour<=0.0f);

    float r0=1e9f;
    float r1=-1e9f;
    float rAvg=0.0f;
    float rM2=0.0f;
    float bilatSum=0.0f;
    float bilatW=0.0f;
    bool wantSkinBilat=(skinSoften>0.0f);
    [unroll] for(int ry=-1;ry<=1;++ry) {
        [unroll] for(int rx=-1;rx<=1;++rx) {
            float2 fl=s_fp_ring[int(gtid.y)+1+ry][int(gtid.x)+1+rx];
            r0=min(r0,fl.y);
            r1=max(r1,fl.y);
            rAvg+=fl.y;
            rM2+=fl.y*fl.y;
            if(wantSkinBilat) {
                // Edge-preserving bilateral weight in OKLab L (sigma ~ 0.028): preserves eyes/brows/lips/armor, smooths skin texture
                float dE=fl.y-O.x;
                float wE=exp2(-dE*dE*920.0f);
                bilatSum+=wE*fl.x;
                bilatW+=wE;
            }
        }
    }
    rAvg*=(1.0f/9.0f);
    float rStd=sqrt(max(rM2*(1.0f/9.0f)-rAvg*rAvg,0.0f));

    float2 mvPx=0.0f;
    if((detailStab>0.0f && histValid) || canFb) {
        mvPx=motionImage.Load(xy(p.x,p.y,bases.zw)).xy*asfloat(reuseCfg.xy);
    }

    float F_eff=F;
    float rem=dL-B-F;
    float3 O_base=O;
    float amp=lookTone*B+fineW*F_eff+haloW*rem;
    if(!lookNeutral) {
        if(detailStab>0.0f && histValid) {
            float2 prev=float2(p.xy)+mvPx;
            if(all(prev>=-0.5f) && all(prev<=float2(sizes.zw)-0.5f)) {
                float2 ph=fp_sample_hist(prev);
                float confH=1.0f-smoothstep(0.03f,0.12f,abs(X.x-ph.y));
                // v4.0.0: 3x3 Variance-Clipped neighborhood clamp prevents ghosting on moving edges
                float vLo=max(r0-0.01f,rAvg-1.25f*rStd);
                float vHi=min(r1+0.01f,rAvg+1.25f*rStd);
                float prevClip=clamp(ph.x,clamp(vLo-X.x,-0.35f,0.35f),clamp(vHi-X.x,-0.35f,0.35f));
                prevClip=clamp(prevClip,dL-0.12f,dL+0.12f);
                float dL_stab=lerp(dL,prevClip,clamp(detailStab,0.0f,0.95f)*confH);
                float ratioScale=(abs(dL)>1e-5f) ? clamp(dL_stab/dL,0.0f,2.0f) : 1.0f;
                B*=ratioScale;
                F_eff*=ratioScale;
                rem*=ratioScale;
            }
        }
        float skin=skinSoften>0.0f ? fp_skin_w(pRgb) : 0.0f;
        if(skin>0.01f && bilatW>1e-5f) {
            // Edge-preserving Joint Bilateral skin pitting smoother (preserves natural pores/texture, only removes spiky pimple outliers)
            float fSmooth=bilatSum/bilatW;
            float sMix=skinSoften*skin;
            F_eff=lerp(F_eff,fSmooth,sMix)*lookDetail;
        } else {
            F_eff*=lookDetail;
        }
        if(haloBright>0.0f) {
            float wmax=smoothstep(0.04f,0.14f,r1-O.x);
            float wmin=smoothstep(0.04f,0.14f,O.x-r0);
            F_eff-=min(haloBright*max(wmax,wmin),1.0f)*min(F_eff,0.0f);
            rem-=min(haloBright*wmin,1.0f)*min(rem,0.0f);
        }
        // Tonal zones (Shadows / Midtones / Highlights) + master Strength
        float w_sh=1.0f-smoothstep(0.18f,0.42f,X.x);
        float w_hi=smoothstep(0.65f,0.88f,X.x);
        float zoneG=w_sh*lookShadows+(1.0f-w_sh-w_hi)*lookMidtones+w_hi*lookHighlights;
        float gZone=lookStrength*zoneG;

        // Monotonic Brighten / Darken split + Mochi tanh soft-knee clamps (look_common.hlsli#L212-217)
        float dL_raw=lookTone*B+F_eff+haloW*rem;
        float dL_shaped=(lookBrighten*max(dL_raw,0.0f)+lookDarken*min(dL_raw,0.0f))*gZone;
        if(dL_shaped>0.0f && maxBrighten>0.0f) dL_shaped=maxBrighten*fp_tanh(dL_shaped/maxBrighten);
        if(dL_shaped<0.0f && maxDarken>0.0f) dL_shaped=maxDarken*fp_tanh(dL_shaped/maxDarken);
        float L_base=clamp(X.x+dL_shaped,0.0f,1.0f);
        float gL=min(sqrt(max(L_base/max(O.x,1e-4f),0.0f)),1.0f);

        // Radial (Colour) / Tangential (Hue) split + MaxColour soft-knee in OKLab chroma plane
        float2 dab0=O.yz-X.yz;
        float c0=length(X.yz);
        float2 u0=c0>1e-4f ? (X.yz/c0) : float2(0.0f,0.0f);
        float2 d_rad=dot(dab0,u0)*u0;
        float2 d_tan=dab0-d_rad;
        float cs=smoothstep(0.015f,0.06f,c0);
        float2 dab_shaped=(cs*(lookColour*d_rad+lookHue*d_tan)+(1.0f-cs)*lookColour*dab0)*gZone;
        if(maxColour>0.0f) {
            float cn=length(dab_shaped);
            if(cn>1e-6f) dab_shaped*=(maxColour*fp_tanh(cn/maxColour))/cn;
        }
        O_base=float3(L_base,(X.yz+dab_shaped)*gL);

        float amp_raw=lookTone*B+fineW*F_eff+haloW*rem;
        amp=(lookBrighten*max(amp_raw,0.0f)+lookDarken*min(amp_raw,0.0f))*gZone;
        if(amp>0.0f && maxBrighten>0.0f) amp=maxBrighten*fp_tanh(amp/maxBrighten);
        if(amp<0.0f && maxDarken>0.0f) amp=maxDarken*fp_tanh(amp/maxDarken);
    }

    // Compute Hybrid Feedback confidence FIRST so converged pixels (85%+) skip the heavy extrapolation + 8-iter gamut search!
    float confFb=0.0f;
    if(canFb) {
        float2 prevFb=float2(p.xy)+0.5f+mvPx;
        if(all(prevFb>=0.0f) && all(prevFb<=float2(sizes.zw))) {
            float mI_fb, vI_fb;
            fp_gfq_pair(fastFbCaSrv,fastFbCbSrv,prevFb,X.x,low,mI_fb,vI_fb);
            float z=(X.x-mI_fb)*(X.x-mI_fb)/(vI_fb+0.0004f);
            confFb=exp(-0.125f*z);
        }
    }

    float fineM=fineW;
    float3 outProxy=nRgb;
    float finalL=O_base.x;
    float skinDampGlobal=1.0f;
    if((fastCfg.z&(1u<<28))!=0u) {
        float p2s=clamp(float((fastCfg.z>>20)&255u)*(1.0f/160.0f),0.0f,1.0f);
        skinDampGlobal=lerp(1.0f,p2s,fp_skin_w(pRgb));
    }

    // Extrapolation / Disocclusion overlay branch (skipped completely when Hybrid is fully converged!)
    if(!canFb || confFb<0.995f) {
        float kEff=1.0f+(k-1.0f)*skinDampGlobal;
        float co=length(O_base.yz);
        float2 uo=co>0.0f ? (O_base.yz/co) : float2(0.0f,0.0f);
        float2 dab=O_base.yz-X.yz;
        float rel=length(dab)/(length(X.yz)+0.01f)*(1.0f/0.3f);
        float fl=0.6f*smoothstep(0.4f,0.65f,O_base.x);
        float f=fl+(1.0f-fl)/(1.0f+rel*rel);

        float tt=kEff;
        float3 lab=fp_at(O_base,co,uo,amp,dab,f,kEff);
        float3 lin=fp_lin(lab);
        if(!fp_in_gamut(lin)) {
            if(kEff>1.0001f) {
                float lo=1.0f, hi=kEff;
                [unroll] for(int it=0;it<8;++it) {
                    float m=0.5f*(lo+hi);
                    if(fp_in_gamut(fp_lin(fp_at(O_base,co,uo,amp,dab,f,m)))) lo=m;
                    else hi=m;
                }
                tt=lo;
                lab=fp_at(O_base,co,uo,amp,dab,f,lo);
                lin=fp_lin(lab);
            }
            if(!fp_in_gamut(lin)) lin=fp_gamut_lin(lab);
        }

        // Ring clamp + halo-safe micro-detail boost (fineM <= 1.0 NEVER blurs original skin pores!)
        {
            float hiN=O_base.x-rAvg;
            float detailDelta=skinDampGlobal*max(fineM-1.0f,0.0f)*0.20f*clamp(hiN,-0.05f,0.05f);
            if(detailDelta>1e-5f) {
                lab.x=clamp(lab.x+detailDelta,max(0.0f,r0-0.02f),min(1.0f,r1+0.02f));
            }
            if(abs(fineW-1.0f)>1e-4f) {
                float lnf=fp_soft(O_base.x,(tt-1.0f)*(amp-(fineW-1.0f)*F_eff));
                lab.x=max(lab.x,min(lnf,r0));
            }
            float3 lin2=fp_lin(lab);
            if(fp_in_gamut(lin2)) lin=lin2;
        }
        outProxy=fp_in_gamut(lin) ? fp_srgb_enc(lin) : nRgb;
        finalL=lab.x;
    }

    // Hybrid Feedback converged branch (boosted scene detail + face-decoupled skin protection + strict hue lock)
    if(canFb && confFb>1e-4f) {
        float passesN=asfloat(lookCfg2.w);
        float hiN=O_base.x-rAvg;
        float fbDetail=skinDampGlobal*(clamp(passesN-1.0f,0.0f,3.0f)*0.45f*clamp(fineM,0.0f,1.5f)*F_eff+max(fineM-1.0f,0.0f)*0.25f*clamp(hiN,-0.05f,0.05f));
        float lFb=fp_soft(O_base.x,fbDetail);
        lFb=max(lFb,min(O_base.x,r0));
        // v4.1.0: Radial/tangential OKLab hue-lock prevents Hybrid color cast while preserving vivid lighting
        float2 abFb=O_base.yz;
        {
            float2 dabO=abFb-X.yz;
            float c0=length(X.yz);
            float2 u0=c0>1e-4f ? (X.yz/c0) : float2(0.0f,0.0f);
            float rad=dot(dabO,u0);
            float2 vRad=clamp(rad,-0.35f*(c0+0.02f),0.28f*(c0+0.02f))*u0;
            float2 vTan=dabO-rad*u0;
            float tanLim=0.12f*(c0+0.015f);
            float tm=length(vTan);
            if(tm>tanLim) vTan*=(tanLim/tm);
            abFb=X.yz+vRad+vTan;
        }
        float3 labFb=float3(lFb,abFb);
        float3 linFb=fp_gamut_lin(labFb);
        float3 outProxyFb=fp_srgb_enc(linFb);
        if(confFb>=0.995f) {
            outProxy=outProxyFb;
            finalL=lFb;
        } else {
            outProxy=lerp(outProxy,outProxyFb,confFb);
            finalL=lerp(finalL,lFb,confFb);
        }
    }

    if(detailStab>0.0f) {
        fastHistUav[p.xy]=float2(finalL-X.x,X.x);
    }

    float3 outRgb=hdr ? apply_hdr_resolve(origPos,pRgb,clamp(outProxy,0.0f,0.999999f)) : saturate(outProxy);
    if((fovea.w&2u)!=0u) outRgb=apply_hud_fix(p.xy,origRaw,outRgb);
    if((fovea.z&1u)!=0u) outRgb=apply_colour_limit(origRaw,outRgb,!hdr);
    if(((lookClamp.w>>8)&255u)!=0u) outRgb=apply_black_restore(origRaw,outRgb);
    if((styleGrade.x&2u)!=0u) outRgb=apply_style_grade(origRaw,outRgb);
    outputImage[p.xy]=float4(outRgb,outPx.a);
}

// v2.0.0: Mochi-Synced Interleaved True Multi-Pass (N = 2..4 real passes at 1-pass GPU cost per frame)
// v3.0.1: Continuous Edge-Preserving Recursive Multi-Pass (Recx2 / Recx3 / Recx4)
// Zero slot rotation, zero period-N strobing, exact 1-frame MV (1.0x), single history bank!
// Register reuse (mutually exclusive with FastPasses & FrameReuse):
//   SRV: t5=ilPrevDepth, t6=ilPrevBase, t7=ilPrevEdit, t13=ilCurrInput
//   UAV: u7=ilCurrDepth, u9=ilCurrBase, u10=ilCurrEdit, u15=ilCurrInput
float3 il_sample_bilinear3(Texture2D<float4> tex, float2 pos, int2 maxP) {
    int2 b=int2(floor(pos));
    float2 f=saturate(pos-float2(b));
    int2 p00=clamp(b,int2(0,0),maxP);
    int2 p10=clamp(b+int2(1,0),int2(0,0),maxP);
    int2 p01=clamp(b+int2(0,1),int2(0,0),maxP);
    int2 p11=clamp(b+int2(1,1),int2(0,0),maxP);
    float3 c00=tex.Load(int3(p00,0)).rgb;
    float3 c10=tex.Load(int3(p10,0)).rgb;
    float3 c01=tex.Load(int3(p01,0)).rgb;
    float3 c11=tex.Load(int3(p11,0)).rgb;
    return lerp(lerp(c00,c10,f.x),lerp(c01,c11,f.x),f.y);
}

float il_sample_bilinear1(Texture2D<float> tex, float2 pos, int2 maxP) {
    int2 b=int2(floor(pos));
    float2 f=saturate(pos-float2(b));
    int2 p00=clamp(b,int2(0,0),maxP);
    int2 p10=clamp(b+int2(1,0),int2(0,0),maxP);
    int2 p01=clamp(b+int2(0,1),int2(0,0),maxP);
    int2 p11=clamp(b+int2(1,1),int2(0,0),maxP);
    float c00=tex.Load(int3(p00,0));
    float c10=tex.Load(int3(p10,0));
    float c01=tex.Load(int3(p01,0));
    float c11=tex.Load(int3(p11,0));
    return lerp(lerp(c00,c10,f.x),lerp(c01,c11,f.x),f.y);
}

[numthreads(16,8,1)]
void IlPrep(uint3 p : SV_DispatchThreadID) {
    if(any(p.xy>=sizes.zw)) return;
    bool hdr=((fovea.w&4u)!=0u);
    bool hasDepth=(depthCfg.w!=0u);
    bool depthInv=(reuseCfg.w!=0u);
    bool ilValid=((lookCfg2.y&16u)!=0u);
    uint ilPasses=(fastCfg.z>>8)&7u;
    int2 maxP=int2(sizes.zw)-1;
    static const float3 kLw=float3(0.2126f,0.7152f,0.0722f);

    float3 origRaw=colorImage.Load(xy(p.x,p.y,bases.xy)).rgb;
    float3 origPos=max(origRaw,0.0f);
    float3 pRgb=hdr ? hybrid_encode(origPos) : saturate(origPos);
    float dCur=hasDepth ? depthImage.Load(xy(p.x,p.y,depthCfg.xy)) : 0.0f;

    float trust=0.0f;
    float stay=0.0f;
    bool inside=false;
    float2 prevPos=float2(p.xy);
    float3 prevBaseCenter=pRgb;
    if(ilValid) {
        float2 mvPx=motionImage.Load(xy(p.x,p.y,bases.zw)).xy*asfloat(reuseCfg.xy);
        prevPos=float2(p.xy)+mvPx;
        inside=all(prevPos>=-0.5f) && all(prevPos<=float2(sizes.zw)-0.5f);
        // 3x3 neighborhood box + 3x3 mean luma + static HUD stay + depth disocclusion
        float lCur=0.0f, lMov=0.0f, lSta=0.0f;
        float3 lo=float3(1e9f,1e9f,1e9f), hi=float3(-1e9f,-1e9f,-1e9f);
        float3 prevAtMv=0.0f;
        [unroll] for(int ny=-1;ny<=1;++ny) {
            [unroll] for(int nx=-1;nx<=1;++nx) {
                int2 qn=clamp(int2(p.xy)+int2(nx,ny),int2(0,0),maxP);
                float3 cbRaw=max(colorImage.Load(xy(uint(qn.x),uint(qn.y),bases.xy)).rgb,0.0f);
                float3 cb=hdr ? hybrid_encode(cbRaw) : saturate(cbRaw);
                float3 pm=il_sample_bilinear3(fastD0Srv,prevPos+float2(nx,ny),maxP);
                float3 ps=fastD0Srv.Load(int3(qn,0)).rgb;
                lCur+=dot(cb,kLw);
                lMov+=dot(pm,kLw);
                lSta+=dot(ps,kLw);
                lo=min(lo,cb);
                hi=max(hi,cb);
                if(nx==0 && ny==0) prevAtMv=pm;
            }
        }
        float em=abs(lCur-lMov)*(1.0f/9.0f);
        float es=abs(lCur-lSta)*(1.0f/9.0f);
        stay=smoothstep(0.0f,0.03f,em-es);
        if(stay>0.0f) inside=true;
        if(inside) {
            float tL=1.0f-smoothstep(0.025f,0.095f,min(em,es));
            float3 pv=lerp(prevAtMv,fastD0Srv.Load(int3(p.xy,0)).rgb,stay);
            prevBaseCenter=pv;
            float3 ov=max(pv-hi,lo-pv);
            float tB=1.0f-smoothstep(0.035f,0.14f,max(ov.r,max(ov.g,ov.b)));
            float tD=1.0f;
            if(hasDepth) {
                float prevD=il_sample_bilinear1(prevDepthTex,prevPos,maxP);
                float nc=depthInv ? dCur : (1.0f-dCur);
                float np=depthInv ? prevD : (1.0f-prevD);
                float rel=(np-nc)/max(max(nc,np),1e-4f);
                tD=lerp(1.0f-smoothstep(0.06f,0.22f,rel),1.0f,stay);
            }
            trust=min(tL,min(tB,tD));
        }
    }

    float3 warpedEdit=0.0f;
    float3 fbEdit=0.0f;
    if(ilValid && inside && trust>1e-4f) {
        float2 samplePos=lerp(prevPos,float2(p.xy),stay);
        warpedEdit=il_sample_bilinear3(fastT0Srv,samplePos,maxP);
        // Edge-preserving 3x3 bilateral decomposition:
        //   editBase = full multi-pass lighting/shading/mid-freq material edit (100% fed back)
        //   editHigh = 1px ultra-high-freq spike (damped 0.25x & clamped +-0.08 to guarantee zero ringing/shimmer)
        float3 sumE=0.0f;
        float sumW=0.0f;
        int2 cPrev=clamp(int2(round(samplePos)),int2(0,0),maxP);
        [unroll] for(int dy=-1;dy<=1;++dy) {
            [unroll] for(int dx=-1;dx<=1;++dx) {
                int2 q=clamp(cPrev+int2(dx,dy),int2(0,0),maxP);
                float3 nb=fastD0Srv.Load(int3(q,0)).rgb;
                float3 ne=fastT0Srv.Load(int3(q,0)).rgb;
                float3 dc=nb-prevBaseCenter;
                float d2=dot(dc,dc);
                float w=exp2(-d2*90.0f);
                sumE+=w*ne;
                sumW+=w;
            }
        }
        float3 editBase=(sumW>1e-5f) ? (sumE/sumW) : warpedEdit;
        float3 editHigh=warpedEdit-editBase;
        fbEdit=clamp(editBase+clamp(editHigh*0.25f,-0.08f,0.08f),-0.55f,0.55f);
    }

    // Geometric-series multi-pass gain scaled by pass2_tone (bits 12..19): 1 / (1 - fbGain)
    float baseFb=(ilPasses<=2u) ? 0.48f : ((ilPasses==3u) ? 0.64f : 0.72f);
    float p2t=float((fastCfg.z>>12u)&255u)*(1.0f/160.0f);
    float fbGain=clamp(baseFb*p2t,0.0f,0.80f);
    // Independent face/skin protection: keep skin smooth like 1-pass while full scene gets multi-pass depth!
    if((fastCfg.z&(1u<<28))!=0u) {
        float p2s=float((fastCfg.z>>20)&255u)*(1.0f/160.0f);
        fbGain*=lerp(1.0f,saturate(p2s),fp_skin_w(pRgb));
    }

    fastD0Uav[p.xy]=float4(pRgb,1.0f);
    currDepthTex[p.xy]=dCur;
    // Pass warpedEdit to IlCommit via fastT0Uav for micro-shimmer EMA comparison
    fastT0Uav[p.xy]=float4(warpedEdit,0.0f);
    fastG1Uav[p.xy]=float4(saturate(pRgb+trust*fbGain*fbEdit),trust);
}

groupshared float3 s_il_rgb[18][18];

[numthreads(16,16,1)]
void IlCommit(uint3 p : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID) {
    bool inBounds=(p.x<sizes.z && p.y<sizes.w);
    bool hdr=((fovea.w&4u)!=0u);
    bool ilValid=((lookCfg2.y&16u)!=0u);
    uint ilPasses=(fastCfg.z>>8)&7u;
    float skinSoften=asfloat(lookCfg.z);

    float3 origRaw=0.0f, origPos=0.0f, pRgb=0.0f, finalProxy=0.0f;
    float outAlpha=1.0f;
    if(inBounds) {
        origRaw=colorImage.Load(xy(p.x,p.y,bases.xy)).rgb;
        origPos=max(origRaw,0.0f);
        pRgb=hdr ? hybrid_encode(origPos) : saturate(origPos);
        float4 slotIn4=fastG1Srv.Load(int3(p.xy,0));
        float trust=slotIn4.a;
        float4 outPx=outputImage[p.xy];
        outAlpha=outPx.a;

        // Total multi-pass edit directly from raw game frame pRgb
        float3 rawEdit=clamp(outPx.rgb-pRgb,-1.0f,1.0f);

        // Smooth disocclusion gain compensation scaled by pass2_tone (bits 12..19)
        float baseDis=(ilPasses<=2u) ? 1.24f : ((ilPasses==3u) ? 1.40f : 1.52f);
        float p2t=float((fastCfg.z>>12u)&255u)*(1.0f/160.0f);
        float disoccScale=lerp(1.0f,baseDis,saturate(p2t));
        if((fastCfg.z&(1u<<28))!=0u) {
            float p2s=float((fastCfg.z>>20)&255u)*(1.0f/160.0f);
            disoccScale=lerp(disoccScale,lerp(1.0f,disoccScale,saturate(p2s)),fp_skin_w(pRgb));
        }
        float comp=lerp(disoccScale,1.0f,trust);
        float3 totalEdit=clamp(rawEdit*comp,-0.85f,0.85f);

        // Anti-shimmer temporal micro-EMA: ONLY damps tiny frame-to-frame shimmer (dl < 0.055), ZERO lag on real motion!
        if(ilValid && trust>0.01f) {
            float3 prevWarped=fastT0Uav[p.xy].rgb;
            float dl=length(totalEdit-prevWarped);
            float emaW=0.32f*trust*smoothstep(0.055f,0.008f,dl);
            totalEdit=lerp(totalEdit,prevWarped,emaW);
        }

        // Store full-res converged multi-pass edit for next frame
        fastT0Uav[p.xy]=float4(totalEdit,0.0f);
        finalProxy=saturate(pRgb+totalEdit);
    }

    // Optional gentle edge-preserving bilateral skin soften (0.00 ms when skinSoften == 0)
    if(skinSoften>0.0f) {
        s_il_rgb[gtid.y+1u][gtid.x+1u]=finalProxy;
        if(gtid.x==0u) s_il_rgb[gtid.y+1u][0u]=finalProxy;
        if(gtid.x==15u) s_il_rgb[gtid.y+1u][17u]=finalProxy;
        if(gtid.y==0u) s_il_rgb[0u][gtid.x+1u]=finalProxy;
        if(gtid.y==15u) s_il_rgb[17u][gtid.x+1u]=finalProxy;
        if(gtid.x==0u && gtid.y==0u) s_il_rgb[0u][0u]=finalProxy;
        if(gtid.x==15u && gtid.y==0u) s_il_rgb[0u][17u]=finalProxy;
        if(gtid.x==0u && gtid.y==15u) s_il_rgb[17u][0u]=finalProxy;
        if(gtid.x==15u && gtid.y==15u) s_il_rgb[17u][17u]=finalProxy;
        GroupMemoryBarrierWithGroupSync();
        if(inBounds) {
            float skinW=fp_skin_w(pRgb);
            if(skinW>0.01f) {
                float lc=fp_lab_l(finalProxy);
                float3 sumC=0.0f;
                float sumW=0.0f;
                [unroll] for(int dy=-1;dy<=1;++dy) {
                    [unroll] for(int dx=-1;dx<=1;++dx) {
                        float3 nc=s_il_rgb[int(gtid.y)+1+dy][int(gtid.x)+1+dx];
                        float dL=fp_lab_l(nc)-lc;
                        float w=exp2(-dL*dL*920.0f);
                        sumC+=w*nc;
                        sumW+=w;
                    }
                }
                if(sumW>1e-5f) finalProxy=lerp(finalProxy,sumC/sumW,skinSoften*skinW);
            }
        }
    }

    if(!inBounds) return;
    float3 outRgb=hdr ? apply_hdr_resolve(origPos,pRgb,clamp(finalProxy,0.0f,0.999999f)) : saturate(finalProxy);
    if((fovea.w&2u)!=0u) outRgb=apply_hud_fix(p.xy,origRaw,outRgb);
    if((fovea.z&1u)!=0u) outRgb=apply_colour_limit(origRaw,outRgb,!hdr);
    if(((lookClamp.w>>8)&255u)!=0u) outRgb=apply_black_restore(origRaw,outRgb);
    if((styleGrade.x&4u)!=0u) outRgb=apply_style_grade(origRaw,outRgb);
    outputImage[p.xy]=float4(outRgb,outAlpha);
}

// v5.1.0: Unified PostFinish (Single memory pass on B390 LPDDR5X):
//   0. 4D Frequency+Semantic Split (EnvGI, EnvTex, CharLight, CharSkin)
//   1. Single-pass edge-preserving bilateral skin soften
//   2. SLM sync -> Skin & Shadow-Protected FidelityFX CAS (true responsive sharpening, no [mn,mx] peak kill)
//   3. 4D Skin / Environment OKLab Fine-Tune
//   4. Real-Time ShowSkinMask preview & Split-Screen A/B Compare
//   (Samsung OLED path removed in v5.1.0)
groupshared float3 s_cas_rgb[18][18];
groupshared float3 s_orig_rgb[18][18];

[numthreads(16,16,1)]
void PostFinish(uint3 p : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID) {
    float casStr=float((lookClamp.w>>16)&255u)*(1.0f/255.0f);
    bool doCas=(casStr>1e-4f);
    float skinSoften=clamp(asfloat(lookCfg.z),0.0f,1.0f);
    bool doSkinSoften=(skinSoften>1e-4f);
    bool liteSplit=((lookClamp.w&(1u<<27u))!=0u);
    bool skin4dActive=((fovea.z&(1u<<29))!=0u);
    bool showSkinMask=((fovea.z&(1u<<30))!=0u);
    bool compareSplitOn=((fovea.z&(1u<<31))!=0u);
    if(!doCas && !doSkinSoften && !liteSplit && !skin4dActive && !showSkinMask && !compareSplitOn) return;

    bool needSharedOut=(doCas || doSkinSoften || liteSplit);
    if(needSharedOut) {
        int2 maxP=int2(sizes.zw)-1;
        int2 org=int2(gid.xy)*16;
        uint flat=gtid.y*16u+gtid.x;
        [loop] for(uint i=flat;i<324u;i+=256u) {
            uint ly=i/18u;
            uint lx=i-ly*18u;
            int2 sp=clamp(org-1+int2(int(lx),int(ly)),int2(0,0),maxP);
            s_cas_rgb[ly][lx]=max(outputImage[uint2(sp)].rgb,0.0f);
            if(liteSplit) {
                s_orig_rgb[ly][lx]=max(colorImage.Load(xy(uint(sp.x),uint(sp.y),bases.xy)).rgb,0.0f);
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }

    bool inBounds=!any(p.xy>=sizes.zw);
    bool casSkinGuard=(doCas && (lookClamp.w&(1u<<24))!=0u);
    bool hdrMode=((fovea.w&4u)!=0u);
    float4 curPx=inBounds ? outputImage[p.xy] : float4(0.0f,0.0f,0.0f,1.0f);
    float3 outRgb=needSharedOut ? s_cas_rgb[gtid.y+1u][gtid.x+1u] : max(curPx.rgb,0.0f);

    float3 origRaw=0.0f;
    float3 origProxy=0.0f;
    float skinW=0.0f;
    if(inBounds && (casSkinGuard || doSkinSoften || liteSplit || skin4dActive || showSkinMask || compareSplitOn)) {
        origRaw=liteSplit ? s_orig_rgb[gtid.y+1u][gtid.x+1u] : max(colorImage.Load(xy(p.x,p.y,bases.xy)).rgb,0.0f);
        if(casSkinGuard || doSkinSoften || liteSplit || skin4dActive || showSkinMask) {
            origProxy=hdrMode ? hybrid_encode(origRaw) : saturate(origRaw);
            skinW=fp_skin_w(origProxy);
        }
    }

    static const float3 kLwFast=float3(0.212639f,0.715169f,0.072192f);

    // 0. Fast Single-Pass 5-Tap Cross Frequency + Character/Environment Semantic Split
    //    Exact identity when (envGI, envTex, charLight, charSkin) == (1, 1, 1, 1)!
    if(inBounds && liteSplit) {
        float3 outP=hdrMode ? hybrid_encode(outRgb) : saturate(outRgb);
        float loC=dot(origProxy,kLwFast);
        float3 sumO=origProxy, sumN=outP;
        float sumW=1.0f;
        static const int2 kCross[4]={int2(0,-1),int2(-1,0),int2(1,0),int2(0,1)};
        [unroll] for(int k=0;k<4;++k) {
            int2 nb=int2(gtid.xy)+1+kCross[k];
            float3 oNb=s_orig_rgb[nb.y][nb.x];
            float3 nNb=s_cas_rgb[nb.y][nb.x];
            float3 oP=hdrMode ? hybrid_encode(oNb) : saturate(oNb);
            float3 nP=hdrMode ? hybrid_encode(nNb) : saturate(nNb);
            float dL=dot(oP,kLwFast)-loC;
            float w=exp2(-dL*dL*180.0f);
            sumO+=w*oP;
            sumN+=w*nP;
            sumW+=w;
        }
        float invW=rcp(sumW);
        float3 origLowP=sumO*invW;
        float3 nrLowP=sumN*invW;
        float envGI=float((fovea.w>>8u)&63u)*(1.0f/42.0f);
        float envTex=float((fovea.w>>14u)&63u)*(1.0f/42.0f);
        float charLight=float((fovea.w>>20u)&63u)*(1.0f/42.0f);
        float charSkin=float((fovea.w>>26u)&63u)*(1.0f/42.0f);
        float giGain=lerp(envGI,charLight,skinW);
        float detGain=lerp(envTex,charSkin,skinW);
        float3 giDelta=nrLowP-origLowP;
        float3 hiDelta=(outP-nrLowP)-(origProxy-origLowP);
        float3 splitP=saturate(origProxy+giDelta*giGain+hiDelta*detGain);
        outRgb=hdrMode ? apply_hdr_resolve(origRaw,origProxy,clamp(splitP,0.0f,0.999999f)) : splitP;
    }

    // 1. Fast Single-Pass 5-Tap Bilateral Skin Soften
    if(inBounds && doSkinSoften && skinW>0.01f) {
        float lc=dot(outRgb,kLwFast);
        float3 sumC=outRgb;
        float sumW=1.0f;
        static const int2 kCrossS[4]={int2(0,-1),int2(-1,0),int2(1,0),int2(0,1)};
        [unroll] for(int k=0;k<4;++k) {
            int2 nb=int2(gtid.xy)+1+kCrossS[k];
            float3 nc=s_cas_rgb[nb.y][nb.x];
            float dL=dot(nc,kLwFast)-lc;
            float w=exp2(-dL*dL*220.0f);
            sumC+=w*nc;
            sumW+=w;
        }
        outRgb=lerp(outRgb,sumC*rcp(sumW),skinSoften*skinW);
    }

    // Sync post-split/post-soften pixels back into SLM BEFORE CAS so neighbors match center!
    if(doCas && (liteSplit || doSkinSoften)) {
        GroupMemoryBarrierWithGroupSync();
        s_cas_rgb[gtid.y+1u][gtid.x+1u]=outRgb;
        if(gtid.x==0u)  s_cas_rgb[gtid.y+1u][0u]=outRgb;
        if(gtid.x==15u) s_cas_rgb[gtid.y+1u][17u]=outRgb;
        if(gtid.y==0u)  s_cas_rgb[0u][gtid.x+1u]=outRgb;
        if(gtid.y==15u) s_cas_rgb[17u][gtid.x+1u]=outRgb;
        GroupMemoryBarrierWithGroupSync();
    }

    if(!inBounds) return;

    // 2. Skin & Shadow-Protected FidelityFX CAS (v5.1.0: smooth anti-ringing, fully responsive 0.0 -> 1.0!)
    if(doCas) {
        float3 c=outRgb;
        float3 a=s_cas_rgb[gtid.y][gtid.x+1u];
        float3 b=s_cas_rgb[gtid.y+1u][gtid.x];
        float3 d=s_cas_rgb[gtid.y+1u][gtid.x+2u];
        float3 e=s_cas_rgb[gtid.y+2u][gtid.x+1u];

        float peakC=max(c.r,max(c.g,c.b));
        bool hdr=(peakC>1.0f);
        float invPeak=hdr ? rcp(peakC) : 1.0f;
        float3 cn=saturate(c*invPeak);
        float3 an=saturate(a*invPeak), bn=saturate(b*invPeak), dn=saturate(d*invPeak), en=saturate(e*invPeak);

        float3 mn=min(cn,min(min(an,bn),min(dn,en)));
        float3 mx=max(cn,max(max(an,bn),max(dn,en)));
        float3 amp=sqrt(saturate(min(mn,2.0f-mx)*rcp(max(mx,1e-5f))));
        float s=saturate(casStr);
        float peakW=-rcp(lerp(8.0f,4.2f,s));
        float3 w=amp*peakW;
        float3 casN=saturate((w*(an+bn+dn+en)+cn)*rcp(max(1.0f+4.0f*w,0.12f)));
        float3 span=max(mx-mn,0.02f);
        casN=clamp(casN,max(mn-0.35f*span,0.0f),min(mx+0.35f*span,1.0f));

        float lumaC=dot(cn,float3(0.2126f,0.7152f,0.0722f));
        float wShadow=smoothstep(0.015f,0.09f,lumaC);
        float wSkin=casSkinGuard ? (1.0f-0.40f*skinW) : 1.0f;
        float3 outN=lerp(cn,casN,saturate(s*1.15f)*wShadow*wSkin);
        outRgb=hdr ? (outN*peakC) : outN;
    }

    // 3. 4D Skin / Environment Fine-Tune (OKLab luminance + chroma decoupling)
    if(skin4dActive) {
        float skinDetail=float((fovea.z>>1u)&127u)*(1.0f/84.0f);
        float skinColor=float((fovea.z>>8u)&127u)*(1.0f/84.0f);
        float envDetail=float((fovea.z>>15u)&127u)*(1.0f/84.0f);
        float envColor=float((fovea.z>>22u)&127u)*(1.0f/84.0f);
        float detScale=lerp(envDetail,skinDetail,skinW);
        float colScale=lerp(envColor,skinColor,skinW);
        if(abs(detScale-1.0f)>1e-3f || abs(colScale-1.0f)>1e-3f) {
            float3 outP=hdrMode ? hybrid_encode(outRgb) : saturate(outRgb);
            float3 labO=fp_lab(origProxy);
            float3 labN=fp_lab(outP);
            float newL=clamp(labO.x+(labN.x-labO.x)*detScale,0.0f,1.0f);
            float2 newAB=labO.yz+(labN.yz-labO.yz)*colScale;
            float3 adjP=fp_srgb_enc(fp_gamut_lin(float3(newL,newAB)));
            outRgb=hdrMode ? apply_hdr_resolve(origRaw,origProxy,clamp(adjP,0.0f,0.999999f)) : saturate(adjP);
        }
    }

    // 4. Real-Time ShowSkinMask preview overlay
    if(showSkinMask && skinW>0.04f) {
        float peakM=max(1.0f,max(outRgb.r,max(outRgb.g,outRgb.b)));
        outRgb=lerp(outRgb,float3(1.0f,0.15f,0.65f)*peakM,0.55f*skinW);
    }

    // 5. Real-Time Split-Screen A/B Compare (Left = Neural Render, Right = Original)
    if(compareSplitOn) {
        float splitFrac=float((styleGrade.x>>4u)&255u)*(1.0f/255.0f);
        int splitX=int(round(splitFrac*float(sizes.z)));
        int px=int(p.x);
        if(abs(px-splitX)<=1) {
            float peakL=max(1.0f,max(outRgb.r,max(outRgb.g,outRgb.b)));
            outRgb=float3(0.92f,0.97f,1.0f)*min(peakL,1.5f);
        } else if(px>splitX) {
            outRgb=origRaw;
        }
    }

    outputImage[p.xy]=float4(outRgb,curPx.a);
}
