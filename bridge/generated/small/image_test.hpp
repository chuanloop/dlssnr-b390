#pragma once

#include <bcrypt.h>
#include <limits>
#pragma comment(lib,"bcrypt.lib")

namespace image_test {

constexpr int width=1280,height=720;
constexpr unsigned pixels_count=width*height;

inline void require(bool ok,const char* message) {
    if(!ok) throw std::runtime_error(std::string("MARK24 image CPU: ")+message);
}

template<class T> std::vector<T> verified(const fs::path& path,std::size_t count,const char* expected) {
    auto data=read_exact<T>(path,count);
    BCRYPT_ALG_HANDLE sha=nullptr;
    require(BCryptOpenAlgorithmProvider(&sha,BCRYPT_SHA256_ALGORITHM,nullptr,0)>=0,"open SHA-256");
    std::array<unsigned char,32> hash{};
    const auto status=BCryptHash(sha,nullptr,0,reinterpret_cast<unsigned char*>(data.data()),
        static_cast<ULONG>(count*sizeof(T)),hash.data(),static_cast<ULONG>(hash.size()));
    BCryptCloseAlgorithmProvider(sha,0);
    require(status>=0,"SHA-256 calculation");
    std::string hex;
    for(auto byte:hash){hex+="0123456789abcdef"[byte>>4];hex+="0123456789abcdef"[byte&15];}
    if(hex!=expected) throw std::runtime_error("MARK24 SHA-256 mismatch: "+path.string());
    return data;
}

inline Word bits(half x) {
    Word u;
    std::memcpy(&u,&x,sizeof(u));
    return u;
}

inline Word half_rne(float x) {
    // Independent spacing-based oracle for the frozen integer bit conversion.
    const Word sign=std::signbit(x) ? 0x8000 : 0;
    const double magnitude=std::abs(double(x));
    if(std::isnan(magnitude)) return Word(sign|0x7e00);
    if(magnitude>=65520) return Word(sign|0x7c00);
    const bool subnormal=magnitude<0x1p-14;
    const int exponent=subnormal ? -14 : std::ilogb(magnitude);
    const double scaled=std::ldexp(magnitude,10-exponent);
    const unsigned lo=static_cast<unsigned>(std::floor(scaled));
    const double distance=scaled-lo;
    const unsigned rounded=lo+(distance>.5 || (distance==.5 && (lo&1)));
    if(subnormal) return Word(sign|rounded);
    return Word(sign|(((exponent+15)*1024)+rounded-1024));
}

inline float unpack(Word u) {
    const unsigned e=(u>>10)&31, m=u&1023;
    if(e==31) return m ? std::numeric_limits<float>::quiet_NaN() :
        std::copysign(std::numeric_limits<float>::infinity(),u&0x8000 ? -1.f : 1.f);
    const float value=e==0 ? std::ldexp(float(m),-24) : std::ldexp(float(m+1024),int(e)-25);
    return u&0x8000 ? -value : value;
}

inline float round_half(float x){return unpack(half_rne(x));}
inline double unit(double x){return std::clamp(x,0.0,1.0);}
inline bool within(double x,double y,double tolerance=3e-5){return std::isfinite(x) && std::abs(x-y)<=tolerance;}

inline int reflect_once(int x,int n){return x<n ? x : 2*(n-1)-x;}

inline int mirrored_texel(int x,int n) {
    // Floor division before reflection makes negative bins independent of '%' sign.
    const int tile=int(std::floor(double(x)/n)), inner=x-tile*n;
    return tile&1 ? n-1-inner : inner;
}

inline std::array<int,2> nearest_depth(const PixelIO& p,int x,int y,bool reverse) {
    const std::array<std::array<int,2>,5> locations{{{x,y},{x-1,y-1},{x+1,y-1},{x-1,y+1},{x+1,y+1}}};
    const auto at=[&](auto coord){
        const int u=std::clamp(coord[0],0,p.w-1), v=std::clamp(coord[1],0,p.h-1);
        return p.depth[(v+p.dy)*p.depth_pitch+u+p.dx];
    };
    const auto best=std::min_element(locations.begin(),locations.end(),[&](auto a,auto b){return reverse?at(a)>at(b):at(a)<at(b);});
    return *best;
}

inline std::array<double,2> motion_at(const PixelIO& p,int x,int y) {
    const auto u=(x+.5)/p.w*p.ctl[15]+p.ctl[17];
    const auto v=(y+.5)/p.h*p.ctl[16]+p.ctl[18];
    const int col=mirrored_texel(int(std::floor(u*p.w)),p.w)+p.mx;
    const int row=mirrored_texel(int(std::floor(v*p.h)),p.h)+p.my;
    const auto* m=p.motion+(row*p.motion_pitch+col)*2;
    return {double(m[0])*p.ctl[13],double(m[1])*p.ctl[14]};
}

inline std::array<double,4> cubic_weights(double t) {
    return {-.5*t*(1-t)*(1-t),1+t*t*(1.5*t-2.5),t*(.5+t*(2-1.5*t)),-.5*t*t*(1-t)};
}

inline std::array<double,3> twelve_history_terms(const PixelIO& p,double x,double y) {
    const int cx=int(std::floor(x-.5)),cy=int(std::floor(y-.5));
    const auto wx=cubic_weights(x-.5-cx),wy=cubic_weights(y-.5-cy);
    // The five bilinear samples expand to this 4x4 footprint minus four corners.
    std::array<double,3> result{};
    double den=0;
    for(int j=0;j<4;++j) for(int i=0;i<4;++i) {
        if((i==0 || i==3) && (j==0 || j==3)) continue;
        const double weight=wx[i]*wy[j];
        const int u=std::clamp(cx+i-1,0,p.hw-1), v=std::clamp(cy+j-1,0,p.hh-1);
        const auto* rgb=p.history+(v*p.history_pitch+u)*4;
        for(int k=0;k<3;++k) result[k]+=weight*rgb[k];
        den+=weight;
    }
    for(auto& term:result) term/=den;
    return result;
}

inline std::array<double,3> history_at(const PixelIO& p,int x,int y,int motion_x,int motion_y) {
    const auto m=motion_at(p,motion_x,motion_y);
    return twelve_history_terms(p,((x+.5)/p.w+m[0])*p.hw,((y+.5)/p.h+m[1])*p.hh);
}

inline std::uint32_t pcg_oracle(std::uint32_t state) {
    const auto shift=4+(state>>28);
    return std::uint32_t(std::uint64_t(state^(state>>shift))*0x108ef2d9u);
}

inline std::array<double,3> gaussian(const PixelIO& p,int px,int py) {
    const std::uint32_t z=pcg_oracle(0x8da6b343u*unsigned(px)^0x9e3779b9u*p.seed^0xd8163841u*unsigned(py)^0x243f6a88u);
    const auto h=z^(z>>22);
    const auto uniform=[](std::uint32_t stream){
        const auto v=pcg_oracle(stream);
        return std::ldexp(double(((v>>30)^(v>>8))+1u),-24);
    };
    const auto a=uniform(h*0x2c9277b5u+0xac564b05u), b=uniform(h*0xfa6dc5f9u+0x4712a88eu);
    const auto c=uniform(h*0xcaa5b80du+0x21dd796bu), d=uniform(h*0x83232c31u+0x3463e0acu);
    const double pi=std::acos(-1.0), r=std::sqrt(-2*std::log(a)), s=std::sqrt(-2*std::log(c));
    return {p.ctl[5]*r*std::cos(2*pi*b),p.ctl[5]*r*std::sin(2*pi*b),p.ctl[5]*s*std::cos(2*pi*d)};
}

inline void check_features(const PixelIO& p,int px,int py) {
    std::array<half,16> got{};
    pixels::features(p,px,py,got.data());
    const int x=reflect_once(px,p.w),y=reflect_once(py,p.h);
    const auto* rgb=p.color+((y+p.cy)*p.color_pitch+x+p.cx)*4;
    const auto center=[](float a){return half_rne(round_half(round_half(a)-.5f)*.125f);};
    const auto noise=gaussian(p,px,py);
    for(int ch=0;ch<3;++ch)
        require(std::abs(int(bits(got[ch]))-int(half_rne(float(noise[ch]))))<=1,"Box-Muller half result");
    require(bits(got[3])==half_rne(p.ctl[6]),"constant feature");
    const auto closest=p.ctl[11] ? nearest_depth(p,x,y,p.ctl[12]!=0) : std::array<int,2>{x,y};
    const auto h=p.ctl[8] ? history_at(p,x,y,closest[0],closest[1]) : std::array<double,3>{rgb[0],rgb[1],rgb[2]};
    for(int ch=0;ch<3;++ch) {
        require(bits(got[4+ch])==center(rgb[ch]),"pixel reflection / half color rounding");
        require(within(float(got[7+ch]),unpack(center(float(h[ch]))),p.ctl[8] ? 1.3e-4 : 0.0),"history color feature");
    }
    for(int ch=0;ch<5;++ch) require(bits(got[10+ch])==half_rne(p.ctl[ch]),"style and model controls");
    require(bits(got[15])==0,"last feature lane must be zero");
}

inline void check_post(PixelIO& p,int x,int y,const std::array<float,4>& residual) {
    pixels::post(p,x,y,residual.data());
    const auto* base=p.color+((y+p.cy)*p.color_pitch+x+p.cx)*4;
    const auto* next=p.next+(y*p.history_pitch+x)*4;
    const double strength=p.ctl[7];
    const double blend=p.ctl[8] ? unit(double(p.ctl[19])*p.history_gain)/(1+std::exp(-double(residual[3]))) : 0;
    const auto h=history_at(p,x,y,x,y);
    std::array<double,3> presented{};
    for(int i=0;i<3;++i) {
        const double corrected=unit(base[i]+double(residual[i])*.25);
        const double history_color=corrected+(h[i]-corrected)*blend;
        require(within(next[i],history_color),"pre-display history RGB and logistic blend");
        presented[i]=unit(base[i]+std::min(strength,1.0)*(history_color-base[i]));
    }
    require(within(next[3],blend,1e-6),"history alpha stores blend");
    if(strength>1) {
        const double lit=presented[0]*.2126+presented[1]*.7152+presented[2]*.0722;
        const double src=base[0]*.2126+base[1]*.7152+base[2]*.0722;
        const double ratio=std::max((lit+1.0/512)/(src+1.0/512),1e-6);
        const double multiplier=std::clamp(std::pow(ratio,strength),.5,2.0)/ratio;
        for(auto& v:presented) v=unit(v*multiplier);
    }
    const unsigned dst=((y+p.oy)*p.output_pitch+x+p.ox)*4;
    for(int i=0;i<4;++i) {
        const double expected=i==3 ? (p.keep_alpha ? base[3] : 1.0) : presented[i];
        if(p.rgba16) require(std::abs(int(bits(p.rgba16[dst+i]))-int(half_rne(float(expected))))<=1,"RGBA16F output rounding");
        else require(within(p.rgba32[dst+i],expected),"RGBA32F clamp, tone, and alpha");
    }
}

inline void check_tile_features(const PixelIO& p,unsigned tx,unsigned ty) {
    namespace t=pixels::tile;
    auto packed=t::features(p,tx,ty);
    const auto lanes_x=t::x(tx),lanes_y=t::y(ty);
    const auto raw=packed.bit_cast_view<Word>().read();
    for(unsigned lane=0;lane<t::lanes;++lane) {
        const int x=tx*4+lane%4,y=ty*4+lane/4;
        require(lanes_x[lane]==x && lanes_y[lane]==y,"SIMD16 pixel coordinates");
        require(t::tensor_row(tx,ty)+lane==pixels::token(x,y,t::front_width),"SIMD16 feature/tensor row");
        half expected[16];pixels::features(p,x,y,expected);
        for(unsigned j=0;j<16;++j)require(raw[lane*16+j]==bits(expected[j]),"SIMD16 feature versus scalar half words");
    }
}

inline void check_tile_post(const PixelIO& p,unsigned tx,unsigned ty) {
    namespace t=pixels::tile;
    F128 top(-8.f),bottom(-9.f);
    for(unsigned i=0;i<t::lanes;++i) {
        auto& dst=i<8?top:bottom;
        const unsigned base=(i%8)*16;
        dst[base]=.875f+float(i)*.125f;
        dst[base+1]=float(i)*.5f-5.f;
        dst[base+2]=.125f-float(i)*.03125f;
        dst[base+3]=.75f-float(i)*.125f;
    }
    t::post(p,tx,ty,{endpoint_tensor::channel<0>(top,bottom),endpoint_tensor::channel<1>(top,bottom),
                     endpoint_tensor::channel<2>(top,bottom),endpoint_tensor::channel<3>(top,bottom)});
    const auto equal=[&](float a,float b) {
        return p.ctl[8]==0.f ? __builtin_bit_cast(uint32_t,a)==__builtin_bit_cast(uint32_t,b) : within(a,b,2e-6);
    };
    for(unsigned lane=0;lane<t::lanes;++lane) {
        const int x=tx*4+lane%4,y=ty*4+lane/4;
        const unsigned out=4*((y+p.oy)*p.output_pitch+x+p.ox),hist=4*(y*p.history_pitch+x);
        require(t::raster_row(tx,ty,lane/4,p.output_pitch)+lane%4==unsigned(y*p.output_pitch+x),"SIMD16 tile raster address");
        const auto& src=lane<8?top:bottom;
        const unsigned base=(lane%8)*16;
        const float residual[4]{src[base],src[base+1],src[base+2],src[base+3]};
        float next[4],rgba[4];Word rgba16[4];
        std::copy_n(p.next+hist,4,next);
        if(p.rgba16)for(unsigned c=0;c<4;++c)rgba16[c]=bits(p.rgba16[out+c]);
        else std::copy_n(p.rgba32+out,4,rgba);
        pixels::post(p,x,y,residual);
        for(unsigned c=0;c<4;++c) {
            require(equal(p.next[hist+c],next[c]),"SIMD16 next-history store versus scalar");
            if(p.rgba16)require(bits(p.rgba16[out+c])==rgba16[c],"SIMD16 RGBA16F store versus scalar RNE");
            else require(equal(p.rgba32[out+c],rgba[c]),"SIMD16 RGBA32F store versus scalar");
        }
    }
}

inline void check_origins(const PixelIO& scene) {
    constexpr int n=8,pitch=16;
    std::array<float,pitch*pitch*4> color{},history{},out{},next{};
    std::array<float,pitch*pitch*2> motion{};
    std::array<float,pitch*pitch> depth{};
    std::array<half,pitch*pitch*4> out_half{};
    out.fill(-8);
    // Direct-image origins are uint32 words bit-copied after the float controls.
    const std::array<std::uint32_t,8> bases{2,1,3,2,1,3,4,2};
    float controls[28]{};
    std::copy_n(scene.ctl,20,controls);
    std::memcpy(controls+20,bases.data(),sizeof(bases));
    std::array<std::uint32_t,8> decoded{};
    std::memcpy(decoded.data(),controls+20,sizeof(decoded));
    require(decoded==bases && controls[20]!=float(bases[0]),"raw uint32 subrect words");
    PixelIO p=scene;
    p.color=color.data();p.motion=motion.data();p.depth=depth.data();p.history=history.data();
    p.next=next.data();p.rgba32=out.data();p.rgba16=nullptr;
    p.color_pitch=p.motion_pitch=p.depth_pitch=p.history_pitch=p.output_pitch=pitch;
    p.cx=decoded[0];p.cy=decoded[1];p.mx=decoded[2];p.my=decoded[3];p.dx=decoded[4];p.dy=decoded[5];p.ox=decoded[6];p.oy=decoded[7];
    p.w=p.h=p.hw=p.hh=n;p.ctl[8]=1;p.ctl[9]=p.ctl[10]=n;p.ctl[11]=1;p.ctl[15]=.75f;p.ctl[17]=-.2f;
    p.ctl[13]=p.ctl[14]=1.f/n;p.history_gain=.875f;
    for(int y=0;y<n;++y) for(int x=0;x<n;++x) {
        const auto from=(340+y)*width+620+x;
        const auto cp=((y+p.cy)*pitch+x+p.cx)*4;
        std::copy_n(scene.color+from*4,4,color.data()+cp);
        color[cp+3]=.625f;
        std::copy_n(scene.history+from*4,4,history.data()+(y*pitch+x)*4);
        std::copy_n(scene.motion+from*2,2,motion.data()+((y+p.my)*pitch+x+p.mx)*2);
        depth[(y+p.dy)*pitch+x+p.dx]=scene.depth[from];
    }
    check_features(p,0,3);
    check_tile_features(p,0,0);
    p.keep_alpha=false;p.ctl[7]=.375f;
    const std::array<float,4> residual{.875f,-5.f,.125f,.75f};
    check_post(p,0,3,residual);
    check_tile_post(p,0,0);
    require(out[3*pitch*4]==-8,"output origin protection");
    p.keep_alpha=true;p.rgba16=out_half.data();p.ctl[7]=1.75f;
    check_post(p,0,3,residual);
    check_tile_post(p,0,0);
    require(bits(out_half[((p.oy+3)*pitch+p.ox)*4+3])==half_rne(.625f),"preserve non-unit alpha");
}

inline void check_pixel_ties() {
    const float tiny=std::nextafter(0x1p-25f,1.f);
    const float color[4]{}, motion[2]{}, depth[1]{};
    float next[4]{};
    half out[4]{};
    PixelIO p{};
    p.color=color;p.depth=depth;p.motion=motion;p.history=color;p.next=next;p.rgba16=out;
    p.color_pitch=p.motion_pitch=p.depth_pitch=p.history_pitch=p.output_pitch=1;
    p.w=p.h=p.hw=p.hh=1;
    p.ctl[7]=1;
    const float values[3]{tiny,0x1.8p-24f,0x1.006p-1f};
    const float residual[4]{4*values[0],4*values[1],4*values[2],0};
    pixels::post(p,0,0,residual);
    for(int i=0;i<3;++i) require(bits(out[i])==half_rne(values[i]),"production RGBA16F exact tie conversion");
    p.ctl[6]=tiny;
    p.ctl[0]=0x1.8p-24f;
    half features[16]{};
    pixels::features(p,0,0,features);
    require(bits(features[3])==1 && bits(features[10])==2,"production feature subnormal control conversion");
}

inline void check_tail_source(const fs::path& root) {
    const auto dir=root/"work/SMALL-COLOR-CORRECTNESS-SOL-XHIGH-20261105/gpu-validation-20261105/reference-v6";
    const auto coarse=verified<Word>(dir/"decoder/block29_out.bin",672*384*32,
        "46f73ad40458fb5b9541924b607855653df79ae54171005664c884fd80b808ae");
    const auto skip=verified<Word>(dir/"encoder/skip0.bin",1344*768*32,
        "a729985659e4090bb15411678a1f0549d768014f0f247724df9e2d83e07de2f4");
    const auto weight=root/"work/EXP-K6-BASELINE-20261118/K6/candidate/model/assets/cold/30d41093e99ed24e214cb39bea50bacdba2c49decfc26ad3a154c00f4d70c8f8__ioport_70_ioport_pack_tail_mma.fp16.bin";
    const auto w=verified<Word>(weight,18240,"30d41093e99ed24e214cb39bea50bacdba2c49decfc26ad3a154c00f4d70c8f8");
    const auto frozen=[&](unsigned x,unsigned y,unsigned c,unsigned cols){return (y/4*cols+x/4)*512+(c/16)*256+(y%4*4+x%4)*16+c%16;};
    std::size_t checked=0;
    for(auto xy:{std::array<unsigned,2>{0,0},{624,352},{1340,764}}) {
        const auto x=xy[0],y=xy[1];
        const auto tile=(y/4)*336+x/4;
        for(unsigned j=0;j<16;++j) for(unsigned c=0;c<32;++c) {
            const unsigned x1=x+j%4,y1=y+j/4;
            const auto fs=frozen(x1,y1,c,336),fc=frozen(x1/2,y1/2,c,168);
            const auto xs=j%4/2,ys=j/8;
            const auto native_coarse=pixels::token(x/2+xs,y/2+ys,672);
            const auto native_skip=tile*16+j;
            const auto raster16=[&](unsigned row){return (row/16)*512+(c/16)*256+(row%16)*16+c%16;};
            require(fs==raster16(native_skip) && fc==raster16(native_coarse),"tail gather raster16 / row-major addresses");
            const auto oracle=half_rne(round_half(unpack(coarse[fc])*unpack(w[17696+c]))+
                                       round_half(unpack(skip[fs])*unpack(w[17664+c])));
            const half main=half(unpack(coarse[raster16(native_coarse)]))*half(unpack(w[17696+c]));
            const half side=half(unpack(skip[raster16(native_skip)]))*half(unpack(w[17664+c]));
            require(bits(main+side)==oracle,"tail gather separate half products and sum");
            ++checked;
        }
    }
    std::cout<<"TAIL_SOURCE_CPU historical_small_values="<<checked<<" K6_gains=SHA256 source_math_only=1 PASS\n";
}

} // namespace image_test

inline void test_image_cpu(const fs::path& root) {
    using namespace image_test;
    const auto run=root/"work/EXP-K6-BASELINE-20261118/run-20261118-164609-855";
    const auto staged=root/"work/EXP-720P-REAL-STREET-20261113/game-capture-01/staged";
    const auto job=verified<char>(run/"job.json",828,"91a00806b7825d2b0d3d6eca99c0199f6615834e29c8f43dde1a46d9952e5946");
    const auto receipt=verified<char>(run/"MARK24-input.json",2745,"fdd2e84f225c66e46441a60efa3c5f5f469b29b5c4366ddddaf9584c4651bfc8");
    require(std::string(job.begin(),job.end()).find("game-capture-01\\\\staged")!=std::string::npos,"replay job media path");
    require(std::string(receipt.begin(),receipt.end()).find("\"source_frame_id\": 4720")!=std::string::npos,"MARK24 receipt frame");
    const auto metadata=verified<char>(staged/"0/capture-metadata.json",5557,"e90824501fab971b724f2082e7cc8abddbbe8e33ce3b717ea8ce2d8794987c5f");
    const std::string media(metadata.begin(),metadata.end());
    require(media.find("\"depth_inverted\": true")!=std::string::npos &&
            media.find("\"motion_origin\": \"DLSS_NGX\"")!=std::string::npos &&
            media.find("\"style\": 1")!=std::string::npos && media.find("\"auto_mask\": 1")!=std::string::npos,
            "staged style/auto-mask, reverse depth and motion provenance");
    const auto color=verified<float>(staged/"0/port_queue_backend_component_color.bin",pixels_count*4,
        "d71638055889802a3850663c941eb0439ddcae8f16adfd98c672b29be17a7029");
    const auto motion=verified<float>(staged/"0/port_queue_backend_component_motion.bin",pixels_count*2,
        "0f2b7352db1f3a95968035b3d23889fd876f5c67f4421f647401a6444f12886c");
    const auto depth=verified<float>(staged/"0/port_queue_backend_component_depth.bin",pixels_count,
        "e9cd593402c9ec5c0eb7553baafbc891a828ba65adf231fda43627ccaeb888a4");
    const auto hist=verified<float>(staged/"1/port_queue_backend_component_color.bin",pixels_count*4,
        "184770a64847fe6b482cddc3c61a97c095b0d3d9decfd89224d4f32918bb89d1");
    std::vector<float> next(color.size(),-8),rgba32(color.size(),-8);
    std::vector<half> rgba16(color.size());
    PixelIO p{};
    p.color=color.data();p.motion=motion.data();p.depth=depth.data();p.history=hist.data();
    p.next=next.data();p.rgba32=rgba32.data();p.keep_alpha=true;
    p.color_pitch=p.motion_pitch=p.depth_pitch=p.history_pitch=p.output_pitch=width;
    p.w=p.hw=width;p.h=p.hh=height;
    constexpr std::uint64_t replay_frame=24;
    p.seed=std::uint32_t((replay_frame*6364136223846793005ULL+1442695040888963407ULL)>>33);
    const std::array<float,20> reset{1.f/128,1,1,1,1,1,1,1,0,width,height,1,1,1.f/width,1.f/height,1,1,0,0,1};
    std::copy(reset.begin(),reset.end(),p.ctl);
    p.history_gain=1;
    for(std::size_t i=0;i<motion.size();i+=257) require(float(half(motion[i]))==motion[i],"captured RG16F widening");
    const std::array<std::pair<float,Word>,8> half_cases{{
        {0x1p-25f,0},{std::nextafter(0x1p-25f,1.f),1},{0x1.8p-24f,2},{0x1.006p-14f,0x402},
        {0x1.002p0f,0x3c00},{0x1.006p0f,0x3c02},{-0x1.002p0f,0xbc00},{65520.f,0x7c00}
    }};
    unsigned host_half_diffs=0;
    for(auto [value,expected]:half_cases) {
        require(half_rne(value)==expected,"frozen RNE oracle, normal/subnormal/overflow boundaries");
        require(pixels::half_rne(value)==expected,"production RNE helper, normal/subnormal/overflow boundaries");
        const auto actual=bits(half(value));
        if(actual!=expected) {
            // oneAPI's host conversion truncates subnormals and the lowest normal exponent bin.
            // Device code uses a separate native _Float16 conversion.
            require(value>0 && value<0x1p-13f && actual+1==expected,"unexpected host half conversion");
            ++host_half_diffs;
        }
    }
    {
        namespace t=pixels::tile;
        t::F ties;
        for(unsigned i=0;i<t::lanes;++i)ties[i]=(i<8?1.f:-1.f)*half_cases[i%8].first;
        const auto packed=t::half_bits(ties);
        for(unsigned i=0;i<t::lanes;++i)require(packed[i]==half_rne(ties[i]),"SIMD16 signed half ties and overflow");
    }
    for(auto xy:{std::array<int,2>{0,0},{621,346},{1279,719},{1280,720},{1343,767}}) {
        check_features(p,xy[0],xy[1]);
        const unsigned expected=((xy[1]/4)*336+xy[0]/4)*16+4*(xy[1]%4)+xy[0]%4;
        require(pixels::token(xy[0],xy[1],1344)==expected,"4x4 feature tile order");
    }
    unsigned nontrivial=0;
    for(auto xy:{std::array<int,2>{0,0},{621,346},{901,602},{1279,719}}) {
        for(bool reverse:{false,true}) {
            p.ctl[12]=reverse ? 1.f : 0.f;
            const auto ref=nearest_depth(p,xy[0],xy[1],reverse);
            const auto got=pixels::closest(p,xy[0],xy[1]);
            require(got.x==ref[0] && got.y==ref[1],"center + four diagonal depth, strict comparison");
            nontrivial+=ref!=xy;
        }
    }
    for(bool reverse:{false,true}) {
        namespace t=pixels::tile;
        p.ctl[12]=reverse ? 1.f : 0.f;
        for(auto xy:{std::array<unsigned,2>{0,0},{155,86},{319,179}}) {
            const auto ix=t::x(xy[0]),iy=t::y(xy[1]);
            const auto got=t::closest(p,t::controls(p),ix,iy);
            for(unsigned i=0;i<t::lanes;++i) {
                const auto ref=nearest_depth(p,ix[i],iy[i],reverse);
                require(got.x[i]==ref[0] && got.y[i]==ref[1],"SIMD16 captured depth selection in both modes");
            }
        }
    }
    require(nontrivial!=0,"real depth did not exercise diagonal selection");
    p.ctl[12]=1;
    const std::array<float,4> residual{.875f,-5.f,.125f,.75f};
    check_post(p,621,346,residual);
    const auto captured=root/"cache/EXP-L0-ESIMD-STAGE2-20261126-GPU/slots/OrdinalGold-20261126-133718-8668561-19356/capture";
    const auto captured_receipt=verified<char>(captured/"capture-receipt.json",46041,
        "f8c84cc1ef4c95d884eb1980547f675856162ca61f1de3c4a5222700421ca8d0");
    require(std::string(captured_receipt.begin(),captured_receipt.end()).find("\"front_seed\": 769273823")!=std::string::npos,
            "capture seed provenance");
    const auto captured_controls=verified<float>(captured/"raw/o000-r445.bin",32,
        "c079df6df9877cd6907c0200eeb9ef59ef9a966f639d772bc18eac5cc874afa4");
    require(std::equal(reset.begin(),reset.end(),captured_controls.begin()),"capture reset controls");
    p.seed=769273823u;
    p.keep_alpha=false;
    for(auto xy:{std::array<unsigned,2>{0,0},{155,86},{319,179},{320,180},{335,191}})
        check_tile_features(p,xy[0],xy[1]);
    for(auto xy:{std::array<unsigned,2>{0,0},{155,86},{319,179}})check_tile_post(p,xy[0],xy[1]);
    // Frame 0 was reset. Frame 1 real RGB is a separate history-content proxy.
    p.ctl[8]=1;p.history_gain=.875f;p.ctl[19]=.75f;p.keep_alpha=true;
    for(auto pos:{std::array<float,2>{-1.75f,.65f},{637.28125f,307.6875f},{1279.625f,719.625f}}) {
        const auto got=pixels::history5(p,{pos[0],pos[1]});
        const auto ref=twelve_history_terms(p,pos[0],pos[1]);
        for(int i=0;i<3;++i) require(within(got.v[i],ref[i]),"five bilinear taps and clamped footprint");
    }
    check_features(p,621,346);
    check_features(p,1343,767);
    p.ctl[11]=0;
    check_features(p,901,602);
    p.ctl[7]=1.75f;
    check_post(p,621,346,residual);
    check_tile_features(p,155,86);
    check_tile_features(p,335,191);
    check_tile_post(p,155,86);
    p.rgba16=rgba16.data();
    check_post(p,621,346,residual);
    check_tile_post(p,319,179);
    check_origins(p);
    check_pixel_ties();
    check_tail_source(root);
    std::cout<<"MARK24_IMAGE_CPU frame=4720 replay_frame=24 seed="<<p.seed
             <<" SHA256=color,motion,depth,metadata,job,receipt,proxy_history reverse_depth_diagonal="<<nontrivial
             <<" history_proxy=4721-color sampler_reference=expanded-12-tap CPU_transcendentals=1"
             <<" host_half_RNE_only_differences="<<host_half_diffs<<" PASS\n";
    std::cout<<"MARK24_IMAGE_SIMD16_CPU front_threads=64512 tail_threads=57600 real_feature_words=1792"
             <<" real_post_pixels=80 origin_proxy_feature_words=256 origin_proxy_post_pixels=32"
             <<" depth_lanes=96 reset_float_bitwise=1 history_float_abs=2e-6"
             <<" capture_seed="<<p.seed<<" host_memory_and_transcendentals=1 PASS\n";
}
