#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>

int main(int argc, char** argv) {
    if(argc!=5)return 2;
    const unsigned w=std::strtoul(argv[3],nullptr,10), h=std::strtoul(argv[4],nullptr,10);
    if(!w||!h)return 2;
    const size_t count=size_t(w)*h*4;
    std::vector<float> a(count),b(count);
    for(int i=1;i<=2;++i){
        auto& data=i==1?a:b;
        std::ifstream input(argv[i],std::ios::binary);
        if(!input.read(reinterpret_cast<char*>(data.data()),data.size()*sizeof(float))||
           input.peek()!=EOF)return 2;
    }
    size_t diff=0;
    double peak=0,sse=0;
    for(size_t i=0;i<count;++i){
        if(!std::isfinite(a[i])||!std::isfinite(b[i]))return 2;
        diff+=std::memcmp(&a[i],&b[i],sizeof(float))!=0;
        const double d=double(a[i])-double(b[i]);
        peak=std::max(peak,std::abs(d));
        if(i%4!=3)sse+=d*d;
    }
    double ssim=0;
    size_t blocks=0;
    for(unsigned y=0;y<h;y+=8)for(unsigned x=0;x<w;x+=8){
        const unsigned ymax=std::min(h,y+8),xmax=std::min(w,x+8);
        const double n=(ymax-y)*(xmax-x);
        for(unsigned c=0;c<3;++c){
            double sa=0,sb=0,aa=0,bb=0,ab=0;
            for(unsigned row=y;row<ymax;++row)for(unsigned col=x;col<xmax;++col){
                const size_t i=(size_t(row)*w+col)*4+c;
                const double p=a[i],q=b[i];
                sa+=p;sb+=q;aa+=p*p;bb+=q*q;ab+=p*q;
            }
            const double ma=sa/n,mb=sb/n,ca=aa/n-ma*ma,cb=bb/n-mb*mb,cab=ab/n-ma*mb;
            ssim+=((2*ma*mb+0.0001)*(2*cab+0.0009))/((ma*ma+mb*mb+0.0001)*(ca+cb+0.0009));
            ++blocks;
        }
    }
    std::printf("{\"float_bit_diff\":%zu,\"max_abs_rgba\":%.9g,\"psnr_rgb_db\":",diff,peak);
    if(sse==0)std::printf("null");
    else std::printf("%.9g",10*std::log10((3.*w*h)/sse));
    std::printf(",\"psnr_infinite\":%s,\"ssim_rgb_8x8\":%.9g}\n",sse==0?"true":"false",ssim/blocks);
}

