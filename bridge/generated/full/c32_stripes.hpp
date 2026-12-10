#pragma once

struct StripeRows {
    unsigned first, count;
    int tile_base;
};

using C32Stripe = std::array<StripeRows,4>;
struct C32Stripes {
    std::vector<C32Stripe> stripes;
    size_t words_a=0,words_b=0;
};

constexpr size_t fallback_l3=18*1024*1024;

inline C32Stripes plan_c32_stripes(const std::vector<Route>& passes,unsigned first,
                                 size_t l3_bytes,const std::string& option) {
    C32Stripes plan;
    if(option=="0") return plan;
    const auto* route=passes.data()+first;
    const unsigned tiles_x=route[0].pc[0],tiles_y=route[0].pc[14];
    const unsigned rows=route[3].grid[1];
    const size_t tile_row_words=size_t(tiles_x)*16*32;
    unsigned count=1;
    if(option=="auto"){
        // Two full-frame buffers can run without striping if both fit.
        if(2*tiles_y*tile_row_words*sizeof(uint8_t)*100<=85*l3_bytes) return plan;
        for(count=2;count<rows;++count){
            const size_t stripe_window_rows=(rows+count-1)/count;
            const size_t window_row_bytes=2*tile_row_words*sizeof(uint8_t);
            if(250*stripe_window_rows*window_row_bytes<=85*l3_bytes) break;
        }
    }else{
        size_t used=0;
        count=std::stoul(option,&used);
        if(used!=option.size() || count<2 || count>rows) throw std::runtime_error("Invalid NR_STAGE2_C32_STRIPES");
    }
    if(count<2) return plan;
    const auto row_span=[&](int lo,int hi,unsigned pass){
        const unsigned begin=unsigned(std::max(0,lo));
        const unsigned end=std::min(unsigned(hi+1),route[pass].grid[1]);
        if(end<=begin) throw std::runtime_error("Empty C32 dependency span");
        return StripeRows{begin,end-begin,std::max(0,2*int(begin)+route[pass].pc[15])};
    };
    if(route[0].pc[15]!=0 || route[1].pc[15]!=-1 || route[2].pc[15]!=0 || route[3].pc[15]!=-1)
        throw std::runtime_error("Unexpected C32 stripe shift order");
    for(unsigned i=0;i<count;++i){
        const int w0=i*rows/count,w1=(i+1)*rows/count-1;
        C32Stripe stripe{row_span(w0-2,w1+1,0),row_span(w0-1,w1+1,1),
                         row_span(w0-1,w1,2),row_span(w0,w1,3)};
        const auto words=[&](unsigned pass){
            const auto& s=stripe[pass];
            const int end=std::min(int(tiles_y),2*int(s.first+s.count)+route[pass].pc[15]);
            return size_t(end-s.tile_base)*tile_row_words;
        };
        plan.words_a=std::max(plan.words_a,words(1));
        plan.words_b=std::max({plan.words_b,words(0),words(2)});
        plan.stripes.push_back(stripe);
    }
    return plan;
}
