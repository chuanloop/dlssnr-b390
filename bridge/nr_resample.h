#pragma once
#include <cmath>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>
struct NRFilterAxis {uint32_t offset=0,taps=0;};
// Same texel centers, clipped indices and normalized float32 tables as the
// retained Triton filter_table. No shader trigonometry or per-pixel table work.
inline NRFilterAxis nr_filter_axis(std::vector<uint32_t>& words,uint32_t source,uint32_t destination,unsigned kind){
    struct Tap {int index;double weight;};std::vector<std::vector<Tap>> rows(destination);
    double ratio=double(source)/destination;uint32_t taps=0;
    auto sinc=[](double x){return x==0?1.0:std::sin(3.14159265358979323846*x)/(3.14159265358979323846*x);};
    for(uint32_t out=0;out<destination;++out){
        auto& row=rows[out];double center=(out+0.5)*ratio-0.5;
        if(source==destination)row.push_back({int(out),1});
        else if(kind==1){double lo=out*ratio,hi=(out+1)*ratio;for(int i=int(std::floor(lo));i<int(std::ceil(hi));++i)row.push_back({i,(std::max)(0.0,(std::min)(hi,double(i+1))-(std::max)(lo,double(i)))});}
        else if(kind==0){double scale=(std::max)(1.0,ratio);for(int i=int(std::ceil(center-2*scale));i<=int(std::floor(center+2*scale));++i){double t=(i-center)/scale;row.push_back({i,std::abs(t)<2?sinc(t)*sinc(t/2):0});}}
        else {int base=int(std::floor(center));for(int i=base-1;i<base+3;++i){double t=std::abs(center-i);row.push_back({i,t<=1?(1.5*t-2.5)*t*t+1:t<2?((-.5*t+2.5)*t-4)*t+2:0});}}
        taps=(std::max)(taps,uint32_t(row.size()));
    }
    NRFilterAxis axis{uint32_t(words.size()),taps};
    for(auto& row:rows){double sum=0;for(auto t:row)sum+=t.weight;
        uint32_t lastIdx=row.empty()?0u:uint32_t((std::max)(0,(std::min)(int(source)-1,row.back().index)));
        for(uint32_t i=0;i<taps;++i){uint32_t index=i<row.size()?uint32_t((std::max)(0,(std::min)(int(source)-1,row[i].index))):lastIdx;
            float weight=i<row.size()?float(row[i].weight/sum):0;uint32_t bits;std::memcpy(&bits,&weight,4);words.push_back(index);words.push_back(bits);}
    }
    return axis;
}

struct NRFoveaAxis {
    double half_N = 0.0, half_M = 0.0, B = 0.0, P = 0.0, c = 1.0;

    NRFoveaAxis(uint32_t N, uint32_t M, double centre_frac) {
        half_N = 0.5 * double(N);
        half_M = 0.5 * double(M);
        B = 0.5 * centre_frac * double(N);
        // Ensure strictly monotonic C1 quadratic warp: edge slope 2c - 1 >= 0.10 => c >= 0.55.
        const double max_B = (half_M - 0.55 * half_N) / 0.45;
        B = (std::max)(0.0, (std::min)(B, max_B));
        P = half_N - B;
        const double A = half_M - B;
        c = (P > 0.0) ? (A / P) : 1.0;
    }

    double render_to_net(double x) const {
        const double d = x - half_N;
        const double ad = std::abs(d);
        if (ad <= B || P <= 0.0) return half_M + d;
        const double t = (std::min)(1.0, (ad - B) / P);
        const double v = t * (1.0 - (1.0 - c) * t);
        const double mag = B + P * v;
        return (d >= 0.0) ? (half_M + mag) : (half_M - mag);
    }

    double net_to_render(double w, double& slope) const {
        const double d = w - half_M;
        const double ad = std::abs(d);
        if (ad <= B || P <= 0.0) {
            slope = 1.0;
            return half_N + d;
        }
        const double A = c * P;
        const double q = (std::min)(c, (ad - B) / P);
        const double one_minus_c = 1.0 - c;
        double t = 0.0;
        if (std::abs(one_minus_c) < 1e-7 || A <= 0.0) {
            t = (c > 0.0) ? (q / c) : 0.0;
            slope = c;
        } else {
            const double disc = (std::max)(1e-4, 1.0 - 4.0 * one_minus_c * q);
            const double sdisc = std::sqrt(disc);
            t = (1.0 - sdisc) / (2.0 * one_minus_c);
            slope = (std::max)(0.10, (std::min)(1.0, sdisc));
        }
        const double mag = B + P * t;
        return (d >= 0.0) ? (half_N + mag) : (half_N - mag);
    }
};

inline NRFilterAxis nr_filter_axis_foveated(std::vector<uint32_t>& words, uint32_t source, uint32_t destination,
                                            double centre_frac, unsigned kind) {
    struct Tap { int index; double weight; };
    std::vector<std::vector<Tap>> rows(destination);
    uint32_t taps = 0;
    auto sinc = [](double x) {
        if (x == 0.0) return 1.0;
        const double pi_x = 3.14159265358979323846 * x;
        return std::sin(pi_x) / pi_x;
    };
    const uint32_t N = (kind == 2) ? destination : source;
    const uint32_t M = (kind == 2) ? source : destination;
    const NRFoveaAxis warp(N, M, centre_frac);

    for (uint32_t out = 0; out < destination; ++out) {
        auto& row = rows[out];
        if (source == destination) {
            row.push_back({int(out), 1.0});
        } else if (kind == 1) {
            double s0 = 1.0, s1 = 1.0;
            const double lo = warp.net_to_render(double(out), s0);
            const double hi = warp.net_to_render(double(out + 1u), s1);
            for (int i = int(std::floor(lo)); i < int(std::ceil(hi)); ++i) {
                const double w = (std::max)(0.0, (std::min)(hi, double(i + 1)) - (std::max)(lo, double(i)));
                row.push_back({i, w});
            }
        } else if (kind == 0) {
            double slope = 1.0;
            const double center = warp.net_to_render(double(out) + 0.5, slope) - 0.5;
            const double scale = (std::max)(1.0, (std::min)(4.0, 1.0 / slope));
            for (int i = int(std::ceil(center - 2.0 * scale)); i <= int(std::floor(center + 2.0 * scale)); ++i) {
                const double t = (double(i) - center) / scale;
                row.push_back({i, std::abs(t) < 2.0 ? sinc(t) * sinc(t * 0.5) : 0.0});
            }
        } else {
            const double center = warp.render_to_net(double(out) + 0.5) - 0.5;
            const int base = int(std::floor(center));
            for (int i = base - 1; i < base + 3; ++i) {
                const double t = std::abs(center - double(i));
                const double w = (t <= 1.0) ? ((1.5 * t - 2.5) * t * t + 1.0)
                               : (t < 2.0)  ? (((-0.5 * t + 2.5) * t - 4.0) * t + 2.0) : 0.0;
                row.push_back({i, w});
            }
        }
        taps = (std::max)(taps, uint32_t(row.size()));
    }

    NRFilterAxis axis{uint32_t(words.size()), taps};
    for (auto& row : rows) {
        double sum = 0.0;
        for (const auto& t : row) sum += t.weight;
        if (sum <= 0.0) sum = 1.0;
        const uint32_t lastIdx = row.empty() ? 0u : uint32_t((std::max)(0, (std::min)(int(source) - 1, row.back().index)));
        for (uint32_t i = 0; i < taps; ++i) {
            const uint32_t index = i < row.size()
                ? uint32_t((std::max)(0, (std::min)(int(source) - 1, row[i].index)))
                : lastIdx;
            const float weight = i < row.size() ? float(row[i].weight / sum) : 0.0f;
            uint32_t bits = 0;
            std::memcpy(&bits, &weight, 4);
            words.push_back(index);
            words.push_back(bits);
        }
    }
    return axis;
}

inline uint32_t nr_fovea_meta_axis(std::vector<uint32_t>& words, uint32_t N, uint32_t M, double centre_frac) {
    const uint32_t offset = uint32_t(words.size());
    const NRFoveaAxis warp(N, M, centre_frac);
    for (uint32_t out = 0; out < M; ++out) {
        double slope = 1.0;
        const double rx = warp.net_to_render(double(out) + 0.5, slope);
        const uint32_t idx = uint32_t((std::max)(0, (std::min)(int(N) - 1, int(std::floor(rx)))));
        const float mv_scale = float(slope);
        uint32_t bits = 0;
        std::memcpy(&bits, &mv_scale, 4);
        words.push_back(idx);
        words.push_back(bits);
    }
    return offset;
}
