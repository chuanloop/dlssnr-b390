#pragma once
// Staged scenes store texelFetch results as FP32 (motion RG16F widened exactly).
// Each pitch is in texels and origin is in the corresponding actual image.
struct PixelIO {
    const float *color,*motion,*depth,*history;
    float *next,*rgba32;
    half *rgba16;
    unsigned color_pitch,motion_pitch,depth_pitch,history_pitch,output_pitch;
    int cx,cy,mx,my,dx,dy,ox,oy,w,h,hw,hh;
    unsigned seed;bool keep_alpha;
    float ctl[20];float history_gain;
    const half *history16;
    half *next16;
    const half *color16;
};
namespace pixels {
// Explicitly reproduce the frozen rgba16f store on hosts whose half emulator
// truncates subnormal conversion. Each input is IEEE binary32.
inline Word half_rne(float x) {
    uint32_t b=__builtin_bit_cast(uint32_t,x), sign=(b>>16)&0x8000u,e=(b>>23)&255u,m=b&0x7fffffu;
    if(e==255u)return Word(sign|0x7c00u|(m?0x200u:0u));
    if(e<102)return Word(sign);
    if(e<113){unsigned v=m|0x800000u,shift=126u-e,q=v>>shift,r=v&((1u<<shift)-1),tie=1u<<(shift-1);
        return Word(sign|(q+(r>tie||(r==tie&&(q&1)))));}
    if(e>142)return Word(sign|0x7c00u);
    return Word(sign|(((e-112u)<<10)+((m+0xfffu+((m>>13)&1u))>>13)));
}
inline half half_round(float x) {
#ifdef __SYCL_DEVICE_ONLY__
    return half(x);
#else
    return __builtin_bit_cast(half,half_rne(x));
#endif
}
inline half center(float x) {
    return half_round(float(half_round(float(half_round(x))-.5f))*.125f);
}
inline float math_floor(float v){int i=int(v);return float(i-(v<float(i)));}
#ifdef __SYCL_DEVICE_ONLY__
inline float math_fma(float a,float b,float c){return ee::fma(simd<float,1>(a),simd<float,1>(b),simd<float,1>(c))[0];}
inline float math_sqrt(float x){return es::sqrt(x);}
inline float math_log(float x){return es::log(x);}
inline float math_sin(float x){return es::sin(x);}
inline float math_cos(float x){return es::cos(x);}
inline float math_exp(float x){return es::exp(x);}
inline float math_pow(float x,float y){return es::pow(x,y);}
#else
inline float math_fma(float a,float b,float c){return std::fma(a,b,c);}
inline float math_sqrt(float x){return std::sqrt(x);}
inline float math_log(float x){return std::log(x);}
inline float math_sin(float x){return std::sin(x);}
inline float math_cos(float x){return std::cos(x);}
inline float math_exp(float x){return std::exp(x);}
inline float math_pow(float x,float y){return std::pow(x,y);}
#endif
struct XY {float x,y;};
struct RGB {float v[3];};
inline int bound(int i,int n){return i<0?0:(i>=n?n-1:i);}
inline int reflect(int v,int n){int j=v%(2*n);if(j<0)j+=2*n;return j<n?j:2*n-1-j;}
inline float clamp(float x,float a,float b){return x<a?a:(x>b?b:x);}
inline unsigned token(unsigned x,unsigned y,unsigned w){return ((y/4)*(w/4)+x/4)*16+(y%4)*4+x%4;}
inline float mix(float x,float y,float t){return (1.0f-t)*x+t*y;}
inline unsigned pcg(unsigned v){return ((v>>((v>>28)+4))^v)*0x108ef2d9u;}
inline float random01(unsigned v){const unsigned t=pcg(v);return float(((t>>30)^(t>>8))+1u)*0x1p-24f;}
struct Axis{float p0,pm,p2,w0,wc,w3;};
inline Axis axis(float pos,int n){
    float c=math_floor(pos-0.5f)+0.5f,t=clamp(pos-c,0,1),t2=t*t,t3=t2*t;
    float w0=(t+t3)*(-0.5f)+t2,w1=1.5f*t3-2.5f*t2+1,w3=0.5f*(t3-t2),w2=1-w0-w1-w3,wc=w1+w2;
    return {clamp(c-1,.5f,n-.5f),clamp(c+w2/wc,.5f,n-.5f),clamp(c+2,.5f,n-.5f),w0,wc,w3};
}
inline float bilinear(const PixelIO& p,float x,float y,int ch){
    const int ix=int(math_floor(x-.5f)),iy=int(math_floor(y-.5f));
    const float fx=x-.5f-ix,fy=y-.5f-iy;
    const auto at=[&](int u,int v){return p.history[(bound(v,p.hh)*p.history_pitch+bound(u,p.hw))*4+ch];};
    return mix(mix(at(ix,iy),at(ix+1,iy),fx),mix(at(ix,iy+1),at(ix+1,iy+1),fx),fy);
}
inline RGB history5(const PixelIO& p,XY pos){
    Axis a=axis(pos.x,p.hw),b=axis(pos.y,p.hh);RGB out{};
    const float l=a.w0*b.wc,u=b.w0*a.wc,c=a.wc*b.wc,d=b.w3*a.wc,r=a.w3*b.wc;
    for(int ch=0;ch<3;++ch)
        out.v[ch]=(l*bilinear(p,a.p0,b.pm,ch)+u*bilinear(p,a.pm,b.p0,ch)+c*bilinear(p,a.pm,b.pm,ch)+d*bilinear(p,a.pm,b.p2,ch)+r*bilinear(p,a.p2,b.pm,ch))/(l+u+c+d+r);
    return out;
}
inline XY motion(const PixelIO& p,float u,float v){
    const int x=reflect(int(math_floor((u*p.ctl[15]+p.ctl[17])*p.w)),p.w);
    const int y=reflect(int(math_floor((v*p.ctl[16]+p.ctl[18])*p.h)),p.h);
    const auto* m=p.motion+((y+p.my)*p.motion_pitch+x+p.mx)*2;
    return {m[0]*p.ctl[13],m[1]*p.ctl[14]};
}
inline XY closest(const PixelIO& p,int x,int y){
    int ax=x,ay=y;const auto at=[&](int u,int v){return p.depth[(bound(v,p.h)+p.dy)*p.depth_pitch+bound(u,p.w)+p.dx];};
    float best=at(x,y);
    for(int j=-1;j<=1;j+=2)for(int i=-1;i<=1;i+=2){
        float t=at(x+i,y+j);if(p.ctl[12]!=0?t>best:t<best){best=t;ax=x+i;ay=y+j;}
    }
    return {float(ax),float(ay)};
}
inline void features(const PixelIO& p,int px,int py,half* f){
    const int x=px<p.w?px:2*p.w-px-2,y=py<p.h?py:2*p.h-py-2;
    const float* rgb=p.color+((y+p.cy)*p.color_pitch+x+p.cx)*4;
    const float u=(x+.5f)/p.w,v=(y+.5f)/p.h;
    RGB hist{{rgb[0],rgb[1],rgb[2]}};
    if(p.ctl[8]!=0){
        const auto best=p.ctl[11]!=0?closest(p,x,y):XY{float(x),float(y)};
        const auto m=motion(p,(best.x+.5f)/p.w,(best.y+.5f)/p.h);
        hist=history5(p,{(u+m.x)*p.hw,(v+m.y)*p.hh});
    }
    unsigned h=pcg((unsigned(px)*0x8da6b343u)^(p.seed*0x9e3779b9u)^(unsigned(py)*0xd8163841u)^0x243f6a88u);h^=h>>22;
    float a=random01(h*0x2c9277b5u+0xac564b05u),b=random01(h*0xfa6dc5f9u+0x4712a88eu);
    float c=random01(h*0xcaa5b80du+0x21dd796bu),d=random01(h*0x83232c31u+0x3463e0acu);
    float ra=p.ctl[5]*math_sqrt(-2.f*math_log(a)),rc=p.ctl[5]*math_sqrt(-2.f*math_log(c));
    f[0]=half_round(ra*math_cos(b*6.28318530718f));f[1]=half_round(ra*math_sin(b*6.28318530718f));f[2]=half_round(rc*math_cos(d*6.28318530718f));f[3]=half_round(p.ctl[6]);
    for(int j=0;j<3;++j){f[4+j]=center(rgb[j]);f[7+j]=center(hist.v[j]);}
    for(int j=0;j<5;++j)f[10+j]=half_round(p.ctl[j]);f[15]=half(0);
}
inline void post(const PixelIO& p,int x,int y,const float* residual){
    auto* base=p.color+((y+p.cy)*p.color_pitch+x+p.cx)*4;
    RGB rgb;for(int i=0;i<3;++i)rgb.v[i]=clamp(base[i]+residual[i]*.25f,0,1);
    float blend=0;
    if(p.ctl[8]!=0){
        float u=(x+.5f)/p.w,v=(y+.5f)/p.h;const auto m=motion(p,u,v);
        RGB hist=history5(p,{(u+m.x)*p.hw,(v+m.y)*p.hh});
        blend=clamp(1.f/(1.f+math_exp(-residual[3]))*clamp(p.ctl[19]*p.history_gain,0,1),0,1);
        for(int j=0;j<3;++j)rgb.v[j]=mix(rgb.v[j],hist.v[j],blend);
    }
    auto* next=p.next+(y*p.history_pitch+x)*4;
    for(int j=0;j<3;++j){next[j]=rgb.v[j];rgb.v[j]=clamp(math_fma((p.ctl[7]<1.f?p.ctl[7]:1.f),rgb.v[j]-base[j],base[j]),0,1);}next[3]=blend;
    if(p.ctl[7]>1){
        constexpr float l[3]={.2126f,.7152f,.0722f};
        float ratio=(rgb.v[0]*l[0]+rgb.v[1]*l[1]+rgb.v[2]*l[2]+1.f/512)/(base[0]*l[0]+base[1]*l[1]+base[2]*l[2]+1.f/512);
        float v=(ratio>1e-6f?ratio:1e-6f),amp=clamp(math_pow(v,p.ctl[7]),.5f,2.f);
        for(int j=0;j<3;++j)rgb.v[j]=clamp(rgb.v[j]*(amp/v),0,1);
    }
    unsigned offset=((y+p.oy)*p.output_pitch+x+p.ox)*4;
    for(int j=0;j<4;++j){float value=j==3?(p.keep_alpha?base[3]:1.f):rgb.v[j];if(p.rgba16)p.rgba16[offset+j]=__builtin_bit_cast(half,half_rne(value));else p.rgba32[offset+j]=value;}
}
} // namespace pixels

namespace pixels::tile {

constexpr unsigned side=4, lanes=side*side, front_width=1344, front_height=768;
constexpr unsigned width=1280, height=720, group_width=8;
using F=simd<float,lanes>;
using I=simd<int,lanes>;
using U=simd<unsigned,lanes>;
using H=simd<half,lanes>;
struct XY {F x,y;};
struct RGBA {F r,g,b,a;};

constexpr unsigned tensor_row(unsigned tx,unsigned ty) {
    return (ty*(front_width/side)+tx)*lanes;
}
constexpr unsigned raster_row(unsigned tx,unsigned ty,unsigned row,unsigned pitch) {
    return (ty*side+row)*pitch+tx*side;
}
ESIMD_INLINE I x(unsigned tx) {return int(tx*side)+I(0,1)%int(side);}
ESIMD_INLINE I y(unsigned ty) {return int(ty*side)+I(0,1)/int(side);}

#ifdef __SYCL_DEVICE_ONLY__
constexpr auto align4_cached = es::properties{
    es::alignment<4>,
    es::cache_hint_L1<es::cache_hint::cached>,
    es::cache_hint_L2<es::cache_hint::cached>};
constexpr auto align8_cached = es::properties{
    es::alignment<8>,
    es::cache_hint_L1<es::cache_hint::cached>,
    es::cache_hint_L2<es::cache_hint::cached>};
#endif

template<int V> ESIMD_INLINE simd<float,lanes*V> read(const float* address,I pixel) {
#ifdef __SYCL_DEVICE_ONLY__
    return es::gather<float,lanes*V,V>(address,U(pixel)*unsigned(V*sizeof(float)),cached);
#else
    simd<float,lanes*V> value;
    // A vector-size V LSC gather returns V SIMD vectors, one per channel.
    for(int v=0;v<V;++v)for(unsigned i=0;i<lanes;++i)value[v*lanes+i]=address[pixel[i]*V+v];
    return value;
#endif
}
ESIMD_INLINE RGBA rgba(simd<float,lanes*4> values) {
    return {values.select<lanes,1>(0).read(),values.select<lanes,1>(lanes).read(),
            values.select<lanes,1>(2*lanes).read(),values.select<lanes,1>(3*lanes).read()};
}

struct Controls {
    F lo;
    simd<float,4> hi;
    template<unsigned N> ESIMD_INLINE float at() const {
        if constexpr(N<16)return lo[N];
        else return hi[N-16];
    }
};
ESIMD_INLINE Controls controls(const PixelIO& p) {
#ifdef __SYCL_DEVICE_ONLY__
    constexpr auto props=es::properties{es::alignment<4>,es::cache_hint_L1<es::cache_hint::cached>,
        es::cache_hint_L2<es::cache_hint::cached>};
    return {es::block_load<float,16>(p.ctl,props),es::block_load<float,4>(p.ctl+16,props)};
#else
    Controls c;
    for(unsigned i=0;i<16;++i)c.lo[i]=p.ctl[i];
    for(unsigned i=0;i<4;++i)c.hi[i]=p.ctl[16+i];
    return c;
#endif
}

template<class T> ESIMD_INLINE simd<T,lanes> clamp(simd<T,lanes> v,T lo,T hi) {
    v.merge(lo,v<lo); v.merge(hi,v>hi); return v;
}
ESIMD_INLINE F floor(F v) {
    const I truncated=v;
    const F whole=truncated;
    F out=whole;
    out.merge(whole-1.f,v<whole);
    return out;
}
ESIMD_INLINE F mix(F a,F b,F t) {return (1.f-t)*a+t*b;}
ESIMD_INLINE F fma(F a,F b,F c) {
#ifdef __SYCL_DEVICE_ONLY__
    return ee::fma(a,b,c);
#else
    F out;
    for(unsigned i=0;i<lanes;++i)out[i]=std::fma(a[i],b[i],c[i]);
    return out;
#endif
}
enum class Math { Radius,Cos,Sin,Exp,Pow };
template<Math M> ESIMD_INLINE F math(F a,float exponent=0.f) {
#ifdef __SYCL_DEVICE_ONLY__
    if constexpr(M==Math::Radius)return es::sqrt(-2.f*es::log(a));
    if constexpr(M==Math::Cos)return es::cos(a);
    if constexpr(M==Math::Sin)return es::sin(a);
    if constexpr(M==Math::Exp)return es::exp(a);
    if constexpr(M==Math::Pow)return es::pow(a,exponent);
#else
    F out;
    for(unsigned i=0;i<lanes;++i) {
        const float t=a[i];
        if constexpr(M==Math::Radius)out[i]=std::sqrt(-2.f*std::log(t));
        if constexpr(M==Math::Cos)out[i]=std::cos(t);
        if constexpr(M==Math::Sin)out[i]=std::sin(t);
        if constexpr(M==Math::Exp)out[i]=std::exp(t);
        if constexpr(M==Math::Pow)out[i]=std::pow(t,exponent);
    }
    return out;
#endif
}
ESIMD_INLINE simd<Word,lanes> half_bits(F v) {
    const U bits=v.bit_cast_view<unsigned>().read();
    const U e=(bits>>23)&255u,m=bits&0x7fffffu;
    // Clamp the shift before evaluating all lanes, including NaN and zero.
    const U shift=clamp(U(126u-e),14u,24u), mantissa=m|0x800000u;
    const U q=mantissa>>shift,r=mantissa&((U(1u)<<shift)-1u),tie=U(1u)<<(shift-1u);
    U sub=q;
    sub.merge(q+1u,(r>tie)|((r==tie)&((q&1u)!=0u)));
    U out=((e-112u)<<10)+((m+0xfffu+((m>>13)&1u))>>13);
    out.merge(sub,e<113u);
    out.merge(0u,e<102u);
    out.merge(0x7c00u,e>142u);
    out.merge(0x7e00u,(e==255u)&(m!=0u));
    return (out|((bits>>16)&0x8000u));
}
ESIMD_INLINE H narrow(F v) {
#ifdef __SYCL_DEVICE_ONLY__
    return H(v);
#else
    auto bits=half_bits(v);
    return bits.bit_cast_view<half>().read();
#endif
}
ESIMD_INLINE F widen(H v) {
#ifdef __SYCL_DEVICE_ONLY__
    return F(v);
#else
    const auto bits=v.bit_cast_view<Word>().read();
    F out;
    for(unsigned i=0;i<lanes;++i)out[i]=float(__builtin_bit_cast(half,Word(bits[i])));
    return out;
#endif
}
ESIMD_INLINE H center(F v) {return narrow(widen(narrow(widen(narrow(v))-.5f))*.125f);}

// Keep modulo-2^32 PCG products in integer GRFs. Dword mul/macl can use
// the implicit accumulator on BMG alongside the lane-variable shifts.
template<unsigned Factor> ESIMD_INLINE U pcg_mul(U v) {
    using W=simd<uint16_t,lanes>;
    const W low=v,high=v>>16;
    const U low_product=U(low)*uint16_t(Factor);
    const W cross=W(high*uint16_t(Factor))+W(low*uint16_t(Factor>>16));
    return low_product+(U(cross)<<16);
}
ESIMD_INLINE U pcg(U v) {return pcg_mul<0x108ef2d9u>((v>>((v>>28)+4u))^v);}
ESIMD_INLINE F random01(U h) {
    U t=pcg(h);return F(((t>>30)^(t>>8))+1u)*0x1p-24f;
}
ESIMD_INLINE F depth(const PixelIO& p,I x,I y) {
    const I at=(clamp(y,0,p.h-1)+p.dy)*int(p.depth_pitch)+clamp(x,0,p.w-1)+p.dx;
    return read<1>(p.depth,at);
}
ESIMD_INLINE XY closest(const PixelIO& p,const Controls& c,I x,I y) {
    I bx=x,by=y;
    F best=depth(p,x,y);
    const bool reverse=c.at<12>()!=0.f;
    #pragma unroll
    for(int j=-1;j<=1;j+=2) {
        #pragma unroll
        for(int i=-1;i<=1;i+=2) {
            const F v=depth(p,x+i,y+j);
            const auto better=reverse ? v>best : v<best;
            best.merge(v,better);bx.merge(x+i,better);by.merge(y+j,better);
        }
    }
    return {F(bx),F(by)};
}
ESIMD_INLINE I reflect(I x,int n) {
    if(!((x<0)|(x>=n)).any()) return x;
    const int two_n=2*n;
    I j=x;
    j.merge(j+two_n,j<0);
    j.merge(j-two_n,j>=two_n);
    while(((j<0)|(j>=two_n)).any()) {
        j.merge(j+two_n,j<0);
        j.merge(j-two_n,j>=two_n);
    }
    j.merge(two_n-1-j,j>=n);
    return j;
}
ESIMD_INLINE XY motion(const PixelIO& p,const Controls& c,F u,F v) {
    const I mx=I(floor((u*c.at<15>()+c.at<17>())*p.w));
    const I my=I(floor((v*c.at<16>()+c.at<18>())*p.h));
#ifdef __SYCL_DEVICE_ONLY__
    const I ix=reflect(mx,p.w),iy=reflect(my,p.h);
#else
    I ix,iy;
    for(unsigned i=0;i<lanes;++i){ix[i]=pixels::reflect(mx[i],p.w);iy[i]=pixels::reflect(my[i],p.h);}
#endif
    auto mv=read<2>(p.motion,(iy+p.my)*int(p.motion_pitch)+ix+p.mx);
    return {mv.select<lanes,1>(0).read()*c.at<13>(),mv.select<lanes,1>(lanes).read()*c.at<14>()};
}
struct AxisFast {I i0,c,r,i2;F f,w0,wc,w3;};
ESIMD_INLINE AxisFast axis_fast(F pos,int n) {
    const F cf=floor(pos-.5f),c=cf+.5f;
    const F t=clamp(F(pos-c),0.f,1.f),t2=t*t,t3=t2*t;
    const F w0=(t+t3)*(-.5f)+t2,w1=1.5f*t3-2.5f*t2+1.f,w3=.5f*(t3-t2),w2=1.f-w0-w1-w3,wc=w1+w2;
    const float end=n-.5f;
    const I ic=cf;
    const F pm=clamp(F(c+w2/wc),.5f,end);
    const I ipm=floor(pm-.5f);
    const F f=pm-.5f-F(ipm);
    return {clamp(I(ic-1),0,n-1),clamp(ipm,0,n-1),clamp(I(ipm+1),0,n-1),clamp(I(ic+2),0,n-1),f,w0,wc,w3};
}
ESIMD_INLINE RGBA read_hist16(const half* base,I pixel) {
#ifdef __SYCL_DEVICE_ONLY__
    auto raw=es::gather<uint64_t,lanes>(reinterpret_cast<const uint64_t*>(base),U(pixel)*8u,cached);
    auto h=raw.bit_cast_view<half>().read();
    return {F(h.select<lanes,4>(0).read()),F(h.select<lanes,4>(1).read()),F(h.select<lanes,4>(2).read()),F(0.f)};
#else
    RGBA out{};
    for(unsigned i=0;i<lanes;++i){
        const half* q=base+pixel[i]*4;
        out.r[i]=float(q[0]); out.g[i]=float(q[1]); out.b[i]=float(q[2]); out.a[i]=0.f;
    }
    return out;
#endif
}
ESIMD_INLINE RGBA read_hist16_slm(unsigned slm_base,I lx,I ly) {
#ifdef __SYCL_DEVICE_ONLY__
    const U off=U(slm_base)+U((ly<<3)|lx)*8u;
    auto raw=es::slm_gather<uint64_t,lanes>(off);
    auto h=raw.bit_cast_view<half>().read();
    return {F(h.select<lanes,4>(0).read()),F(h.select<lanes,4>(1).read()),F(h.select<lanes,4>(2).read()),F(0.f)};
#else
    (void)slm_base;(void)lx;(void)ly;
    return {};
#endif
}
ESIMD_INLINE RGBA read_hist_sample(const PixelIO& p,I pixel) {
    if(p.history16) return read_hist16(p.history16,pixel);
    return rgba(read<4>(p.history,pixel));
}
ESIMD_INLINE RGBA history5(const PixelIO& p,XY pos,int slm_base=-1) {
    const AxisFast a=axis_fast(pos.x,p.hw),b=axis_fast(pos.y,p.hh);
    const int pitch=int(p.history_pitch);
    const F l=a.w0*b.wc,u=b.w0*a.wc,c=a.wc*b.wc,d=b.w3*a.wc,r=b.w3*b.wc;
    const F den=l+u+c+d+r;
#ifdef __SYCL_DEVICE_ONLY__
    if(slm_base>=0 && p.history16 && p.hw>=8 && p.hh>=8) {
        const int min_x=es::hmin<int>(a.i0), max_x=es::hmax<int>(a.i2);
        const int min_y=es::hmin<int>(b.i0), max_y=es::hmax<int>(b.i2);
        if(max_x-min_x<8 && max_y-min_y<8) {
            const int bx=(min_x<=p.hw-8)?min_x:(p.hw-8);
            const int by=(min_y<=p.hh-8)?min_y:(p.hh-8);
            const uint64_t* base64=reinterpret_cast<const uint64_t*>(p.history16);
            const unsigned sb=unsigned(slm_base);
            #pragma unroll
            for(int rr=0;rr<8;++rr) {
                auto row=es::block_load<uint64_t,8>(base64+(by+rr)*pitch+bx,align8_cached);
                es::slm_block_store<uint64_t,8>(sb+unsigned(rr)*64u,row);
            }
            const I x0=a.i0-bx, xc=a.c-bx, xr=a.r-bx, x2=a.i2-bx;
            const I y0=b.i0-by, yc=b.c-by, yr=b.r-by, y2=b.i2-by;
            RGBA left{},up{},center{},down{},right{};
            {
                const RGBA s0=read_hist16_slm(sb,x0,yc),s1=read_hist16_slm(sb,x0,yr);
                left.r=mix(s0.r,s1.r,b.f); left.g=mix(s0.g,s1.g,b.f); left.b=mix(s0.b,s1.b,b.f);
            }
            {
                const RGBA s0=read_hist16_slm(sb,xc,y0),s1=read_hist16_slm(sb,xr,y0);
                up.r=mix(s0.r,s1.r,a.f); up.g=mix(s0.g,s1.g,a.f); up.b=mix(s0.b,s1.b,a.f);
            }
            {
                const RGBA a0=read_hist16_slm(sb,xc,yc),a1=read_hist16_slm(sb,xr,yc);
                const RGBA b0=read_hist16_slm(sb,xc,yr),b1=read_hist16_slm(sb,xr,yr);
                center.r=mix(mix(a0.r,a1.r,a.f),mix(b0.r,b1.r,a.f),b.f);
                center.g=mix(mix(a0.g,a1.g,a.f),mix(b0.g,b1.g,a.f),b.f);
                center.b=mix(mix(a0.b,a1.b,a.f),mix(b0.b,b1.b,a.f),b.f);
            }
            {
                const RGBA s0=read_hist16_slm(sb,xc,y2),s1=read_hist16_slm(sb,xr,y2);
                down.r=mix(s0.r,s1.r,a.f); down.g=mix(s0.g,s1.g,a.f); down.b=mix(s0.b,s1.b,a.f);
            }
            {
                const RGBA s0=read_hist16_slm(sb,x2,yc),s1=read_hist16_slm(sb,x2,yr);
                right.r=mix(s0.r,s1.r,b.f); right.g=mix(s0.g,s1.g,b.f); right.b=mix(s0.b,s1.b,b.f);
            }
            return {(l*left.r+u*up.r+c*center.r+d*down.r+r*right.r)/den,
                    (l*left.g+u*up.g+c*center.g+d*down.g+r*right.g)/den,
                    (l*left.b+u*up.b+c*center.b+d*down.b+r*right.b)/den,F(0.f)};
        }
    }
#endif
    RGBA left{},up{},center{},down{},right{};
    const I y0=b.i0*pitch,ty=b.c*pitch,by=b.r*pitch,y2=b.i2*pitch;
    {
        const RGBA s0=read_hist_sample(p,ty+a.i0),s1=read_hist_sample(p,by+a.i0);
        left.r=mix(s0.r,s1.r,b.f); left.g=mix(s0.g,s1.g,b.f); left.b=mix(s0.b,s1.b,b.f);
    }
    {
        const RGBA s0=read_hist_sample(p,y0+a.c),s1=read_hist_sample(p,y0+a.r);
        up.r=mix(s0.r,s1.r,a.f); up.g=mix(s0.g,s1.g,a.f); up.b=mix(s0.b,s1.b,a.f);
    }
    {
        const RGBA a0=read_hist_sample(p,ty+a.c),a1=read_hist_sample(p,ty+a.r);
        const RGBA b0=read_hist_sample(p,by+a.c),b1=read_hist_sample(p,by+a.r);
        center.r=mix(mix(a0.r,a1.r,a.f),mix(b0.r,b1.r,a.f),b.f);
        center.g=mix(mix(a0.g,a1.g,a.f),mix(b0.g,b1.g,a.f),b.f);
        center.b=mix(mix(a0.b,a1.b,a.f),mix(b0.b,b1.b,a.f),b.f);
    }
    {
        const RGBA s0=read_hist_sample(p,y2+a.c),s1=read_hist_sample(p,y2+a.r);
        down.r=mix(s0.r,s1.r,a.f); down.g=mix(s0.g,s1.g,a.f); down.b=mix(s0.b,s1.b,a.f);
    }
    {
        const RGBA s0=read_hist_sample(p,ty+a.i2),s1=read_hist_sample(p,by+a.i2);
        right.r=mix(s0.r,s1.r,b.f); right.g=mix(s0.g,s1.g,b.f); right.b=mix(s0.b,s1.b,b.f);
    }
    return {(l*left.r+u*up.r+c*center.r+d*down.r+r*right.r)/den,
            (l*left.g+u*up.g+c*center.g+d*down.g+r*right.g)/den,
            (l*left.b+u*up.b+c*center.b+d*down.b+r*right.b)/den,F(0.f)};
}
ESIMD_INLINE RGBA read_color16(const PixelIO& p,I pixel) {
#ifdef __SYCL_DEVICE_ONLY__
    simd<uint64_t,lanes> raw=es::gather<uint64_t,lanes>(reinterpret_cast<const uint64_t*>(p.color16),U(pixel)*8u,cached);
    auto h=raw.bit_cast_view<half>();
    return {F(h.select<lanes,4>(0).read()),F(h.select<lanes,4>(1).read()),
            F(h.select<lanes,4>(2).read()),F(h.select<lanes,4>(3).read())};
#else
    F r,g,b,a;
    for(unsigned i=0;i<lanes;++i) {
        const half* px=p.color16+pixel[i]*4;
        r[i]=float(px[0]);g[i]=float(px[1]);b[i]=float(px[2]);a[i]=float(px[3]);
    }
    return {r,g,b,a};
#endif
}
ESIMD_INLINE RGBA load_color_tile(const PixelIO& p,int tx,int ty) {
#ifdef __SYCL_DEVICE_ONLY__
    if(p.color16) {
        RGBA out;
        const int base_x=tx*4+p.cx,base_y=ty*4+p.cy,pitch=int(p.color_pitch);
        #pragma unroll
        for(int row=0;row<4;++row) {
            auto v=es::block_load<half,16>(p.color16+4*((base_y+row)*pitch+base_x),align4_cached);
            out.r.select<4,1>(unsigned(row)*4)=simd<float,4>(v.select<4,4>(0).read());
            out.g.select<4,1>(unsigned(row)*4)=simd<float,4>(v.select<4,4>(1).read());
            out.b.select<4,1>(unsigned(row)*4)=simd<float,4>(v.select<4,4>(2).read());
            out.a.select<4,1>(unsigned(row)*4)=simd<float,4>(v.select<4,4>(3).read());
        }
        return out;
    }
    RGBA out;
    const int base_x=tx*4+p.cx,base_y=ty*4+p.cy,pitch=int(p.color_pitch);
    #pragma unroll
    for(int row=0;row<4;++row) {
        auto v=es::block_load<float,16>(p.color+4*((base_y+row)*pitch+base_x),align4_cached);
        out.r.select<4,1>(unsigned(row)*4)=v.select<4,4>(0).read();
        out.g.select<4,1>(unsigned(row)*4)=v.select<4,4>(1).read();
        out.b.select<4,1>(unsigned(row)*4)=v.select<4,4>(2).read();
        out.a.select<4,1>(unsigned(row)*4)=v.select<4,4>(3).read();
    }
    return out;
#else
    const I idx=(y(unsigned(ty))+p.cy)*int(p.color_pitch)+x(unsigned(tx))+p.cx;
    return p.color16 ? read_color16(p,idx) : rgba(read<4>(p.color,idx));
#endif
}
ESIMD_INLINE F extract_4x4(simd<float,8> (&dr)[6],unsigned r0,unsigned c0) {
    F out;
    #pragma unroll
    for(unsigned r=0;r<4;++r) out.select<4,1>(r*4)=dr[r0+r].select<4,1>(c0).read();
    return out;
}
ESIMD_INLINE XY closest_interior(const PixelIO& p,const Controls& c,int tx,int ty,I ix,I iy) {
#ifdef __SYCL_DEVICE_ONLY__
    simd<float,8> dr[6];
    const int base_x=tx*4-1+p.dx,base_y=ty*4-1+p.dy,pitch=int(p.depth_pitch);
    #pragma unroll
    for(int r=0;r<6;++r)
        dr[r]=es::block_load<float,8>(p.depth+(base_y+r)*pitch+base_x,align4_cached);
    I bx=ix,by=iy;
    F best=extract_4x4(dr,1u,1u);
    const bool reverse=c.at<12>()!=0.f;
    #pragma unroll
    for(int j=-1;j<=1;j+=2) {
        #pragma unroll
        for(int i=-1;i<=1;i+=2) {
            const F v=extract_4x4(dr,unsigned(1+j),unsigned(1+i));
            const auto better=reverse ? v>best : v<best;
            best.merge(v,better); bx.merge(ix+i,better); by.merge(iy+j,better);
        }
    }
    return {F(bx),F(by)};
#else
    return closest(p,c,ix,iy);
#endif
}
ESIMD_INLINE XY load_motion_tile(const PixelIO& p,const Controls& c,int tx,int ty) {
#ifdef __SYCL_DEVICE_ONLY__
    F mvx,mvy;
    const int base_x=tx*4+p.mx,base_y=ty*4+p.my,pitch=int(p.motion_pitch);
    #pragma unroll
    for(int row=0;row<4;++row) {
        auto v=es::block_load<float,8>(p.motion+2*((base_y+row)*pitch+base_x),align4_cached);
        mvx.select<4,1>(unsigned(row)*4)=v.select<4,2>(0).read();
        mvy.select<4,1>(unsigned(row)*4)=v.select<4,2>(1).read();
    }
    return {mvx*c.at<13>(),mvy*c.at<14>()};
#else
    const I ix=x(unsigned(tx)),iy=y(unsigned(ty));
    auto mv=read<2>(p.motion,(iy+p.my)*int(p.motion_pitch)+ix+p.mx);
    return {mv.select<lanes,1>(0).read()*c.at<13>(),mv.select<lanes,1>(lanes).read()*c.at<14>()};
#endif
}
ESIMD_INLINE H256 features(const PixelIO& p,int tx,int ty,int slm_base=-1) {
    const Controls c=controls(p);
    const I px=x(unsigned(tx)),py=y(unsigned(ty));
    I ix=px,iy=py;
    const bool in_bounds=(tx>=0 && ty>=0 && tx*4+3<p.w && ty*4+3<p.h);
    RGBA rgb;
    if(in_bounds) {
        rgb=load_color_tile(p,tx,ty);
    } else {
        ix.merge(2*p.w-px-2,px>=p.w); iy.merge(2*p.h-py-2,py>=p.h);
        const I cidx=(iy+p.cy)*int(p.color_pitch)+ix+p.cx;
        rgb=p.color16 ? read_color16(p,cidx) : rgba(read<4>(p.color,cidx));
    }
    RGBA hist=rgb;
    if(c.at<8>()!=0.f) {
        const F u=(F(ix)+.5f)/p.w,v=(F(iy)+.5f)/p.h;
        XY mv;
        const bool unit_mv=in_bounds && c.at<15>()==1.f && c.at<16>()==1.f && c.at<17>()==0.f && c.at<18>()==0.f;
        if(c.at<11>()!=0.f){
            const bool depth_in=tx*4>=1 && tx*4+4<p.w && tx*4+6<int(p.depth_pitch) && ty*4>=1 && ty*4+4<p.h;
            const auto best=depth_in ? closest_interior(p,c,tx,ty,ix,iy) : closest(p,c,ix,iy);
            mv=motion(p,c,(best.x+.5f)/p.w,(best.y+.5f)/p.h);
        } else if(unit_mv) {
            mv=load_motion_tile(p,c,tx,ty);
        } else {
            mv=motion(p,c,u,v);
        }
        hist=history5(p,{(u+mv.x)*p.hw,(v+mv.y)*p.hh},slm_base);
    }
    H256 result(half(0));
    if(c.at<5>()!=0.f) {
        U rng=pcg(pcg_mul<0x8da6b343u>(U(px))^(p.seed*0x9e3779b9u)^pcg_mul<0xd8163841u>(U(py))^0x243f6a88u);
        rng^=rng>>22;
        const F a=random01(pcg_mul<0x2c9277b5u>(rng)+0xac564b05u),b=random01(pcg_mul<0xfa6dc5f9u>(rng)+0x4712a88eu);
        const F g=random01(pcg_mul<0xcaa5b80du>(rng)+0x21dd796bu),d=random01(pcg_mul<0x83232c31u>(rng)+0x3463e0acu);
        const F ra=c.at<5>()*math<Math::Radius>(a),rc=c.at<5>()*math<Math::Radius>(g);
        result.select<lanes,lanes>(0)=narrow(ra*math<Math::Cos>(b*6.28318530718f));
        result.select<lanes,lanes>(1)=narrow(ra*math<Math::Sin>(b*6.28318530718f));
        result.select<lanes,lanes>(2)=narrow(rc*math<Math::Cos>(d*6.28318530718f));
    }
    result.select<lanes,lanes>(3)=narrow(F(c.at<6>()));
    result.select<lanes,lanes>(4)=center(rgb.r);
    result.select<lanes,lanes>(5)=center(rgb.g);
    result.select<lanes,lanes>(6)=center(rgb.b);
    result.select<lanes,lanes>(7)=center(hist.r);
    result.select<lanes,lanes>(8)=center(hist.g);
    result.select<lanes,lanes>(9)=center(hist.b);
    result.select<lanes,lanes>(10)=narrow(F(c.at<0>()));
    result.select<lanes,lanes>(11)=narrow(F(c.at<1>()));
    result.select<lanes,lanes>(12)=narrow(F(c.at<2>()));
    result.select<lanes,lanes>(13)=narrow(F(c.at<3>()));
    result.select<lanes,lanes>(14)=narrow(F(c.at<4>()));
    return result;
}

template<class T> ESIMD_INLINE void store(T* dst,unsigned pitch,unsigned tx,unsigned ty,simd<T,64> values) {
    #pragma unroll
    for(unsigned row=0;row<side;++row) {
        auto v=values.template select<16,1>(row*16).read();
        T* target=dst+4*raster_row(tx,ty,row,pitch);
#ifdef __SYCL_DEVICE_ONLY__
        constexpr auto props=es::properties{es::alignment<4>,es::cache_hint_L1<es::cache_hint::uncached>,
            es::cache_hint_L2<es::cache_hint::write_back>};
        es::block_store<T,16>(target,v,props);
#else
        if constexpr(std::is_same_v<T,half>) {
            const auto bits=v.template bit_cast_view<Word>().read();
            for(unsigned i=0;i<16;++i)target[i]=__builtin_bit_cast(half,Word(bits[i]));
        } else for(unsigned i=0;i<16;++i)target[i]=v[i];
#endif
    }
}
ESIMD_INLINE simd<float,64> interleave(RGBA rgba) {
    simd<float,64> values;
    values.select<lanes,4>(0)=rgba.r;values.select<lanes,4>(1)=rgba.g;
    values.select<lanes,4>(2)=rgba.b;values.select<lanes,4>(3)=rgba.a;
    return values;
}
ESIMD_INLINE void post(const PixelIO& p,int tx,int ty,RGBA residual,int slm_base=-1) {
    const Controls c=controls(p);
    const bool in_bounds=(tx>=0 && ty>=0 && tx*4+3<p.w && ty*4+3<p.h);
    const I ix=x(unsigned(tx)),iy=y(unsigned(ty));
    const auto base=in_bounds ? load_color_tile(p,tx,ty)
                              : (p.color16 ? read_color16(p,(iy+p.cy)*int(p.color_pitch)+ix+p.cx)
                                           : rgba(read<4>(p.color,(iy+p.cy)*int(p.color_pitch)+ix+p.cx)));
    RGBA out{clamp(F(base.r+residual.r*.25f),0.f,1.f),clamp(F(base.g+residual.g*.25f),0.f,1.f),
             clamp(F(base.b+residual.b*.25f),0.f,1.f),F(0.f)};
    if(c.at<8>()!=0.f) {
        const F u=(F(ix)+.5f)/p.w,v=(F(iy)+.5f)/p.h;
        const bool unit_mv=in_bounds && c.at<15>()==1.f && c.at<16>()==1.f && c.at<17>()==0.f && c.at<18>()==0.f;
        const auto mv=unit_mv ? load_motion_tile(p,c,tx,ty) : motion(p,c,u,v);
        const auto hist=history5(p,{(u+mv.x)*p.hw,(v+mv.y)*p.hh},slm_base);
        out.a=clamp(F((1.f/(1.f+math<Math::Exp>(-residual.a)))*pixels::clamp(c.at<19>()*p.history_gain,0.f,1.f)),0.f,1.f);
        out.r=mix(out.r,hist.r,out.a);out.g=mix(out.g,hist.g,out.a);out.b=mix(out.b,hist.b,out.a);
    }
    if(p.next16) {
#ifdef __SYCL_DEVICE_ONLY__
        simd<half,64> hnext;
        hnext.select<lanes,4>(0)=narrow(out.r);hnext.select<lanes,4>(1)=narrow(out.g);
        hnext.select<lanes,4>(2)=narrow(out.b);hnext.select<lanes,4>(3)=narrow(out.a);
        store(p.next16,p.history_pitch,unsigned(tx),unsigned(ty),hnext);
#else
        simd<Word,64> hnext;
        hnext.select<lanes,4>(0)=half_bits(out.r);hnext.select<lanes,4>(1)=half_bits(out.g);
        hnext.select<lanes,4>(2)=half_bits(out.b);hnext.select<lanes,4>(3)=half_bits(out.a);
        store(p.next16,p.history_pitch,unsigned(tx),unsigned(ty),hnext.bit_cast_view<half>().read());
#endif
    } else {
        store(p.next,p.history_pitch,unsigned(tx),unsigned(ty),interleave(out));
    }
    const float strength=c.at<7>();
    const F scale=strength<1.f?strength:1.f;
    out.r=clamp(fma(scale,out.r-base.r,base.r),0.f,1.f);
    out.g=clamp(fma(scale,out.g-base.g,base.g),0.f,1.f);
    out.b=clamp(fma(scale,out.b-base.b,base.b),0.f,1.f);
    if(strength>1.f) {
        F v=(out.r*.2126f+out.g*.7152f+out.b*.0722f+1.f/512)/(base.r*.2126f+base.g*.7152f+base.b*.0722f+1.f/512);
        v.merge(1e-6f,v<=1e-6f);
        const F factor=clamp(math<Math::Pow>(v,strength),.5f,2.f)/v;
        out.r=clamp(F(out.r*factor),0.f,1.f);out.g=clamp(F(out.g*factor),0.f,1.f);out.b=clamp(F(out.b*factor),0.f,1.f);
    }
    out.a=p.keep_alpha?base.a:F(1.f);
    const int origin=p.oy*int(p.output_pitch)+p.ox;
    if(p.rgba16) {
#ifdef __SYCL_DEVICE_ONLY__
        simd<half,64> values;
        values.select<lanes,4>(0)=narrow(out.r);values.select<lanes,4>(1)=narrow(out.g);
        values.select<lanes,4>(2)=narrow(out.b);values.select<lanes,4>(3)=narrow(out.a);
        store(p.rgba16+4*origin,p.output_pitch,unsigned(tx),unsigned(ty),values);
#else
        simd<Word,64> values;
        values.select<lanes,4>(0)=half_bits(out.r);values.select<lanes,4>(1)=half_bits(out.g);
        values.select<lanes,4>(2)=half_bits(out.b);values.select<lanes,4>(3)=half_bits(out.a);
        store(p.rgba16+4*origin,p.output_pitch,unsigned(tx),unsigned(ty),values.bit_cast_view<half>().read());
#endif
    } else store(p.rgba32+4*origin,p.output_pitch,unsigned(tx),unsigned(ty),interleave(out));
}
} // namespace pixels::tile

class Stage2FrontFeatures;
class Stage2ImagePost;
