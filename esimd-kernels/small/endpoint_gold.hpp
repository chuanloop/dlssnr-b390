#pragma once

inline void endpoint_gold_probe(const fs::path& root, const fs::path& dir, bool compare_tail) {
    const auto capture=root/"cache/EXP-L0-ESIMD-STAGE2-20261126-GPU/slots/OrdinalGold-20261126-133718-8668561-19356/capture";
    using image_test::verified;
    using image_test::require;
    constexpr auto n=1280*720*4;
    const auto color=verified<float>(root/"work/EXP-720P-REAL-STREET-20261113/game-capture-01/staged/0/port_queue_backend_component_color.bin",n,
        "d71638055889802a3850663c941eb0439ddcae8f16adfd98c672b29be17a7029");
    const auto control=verified<float>(capture/"raw/o000-r445.bin",32,
        "c079df6df9877cd6907c0200eeb9ef59ef9a966f639d772bc18eac5cc874afa4");
    std::vector<float> dst(n),next(n);
    PixelIO io{};
    io.color=color.data();io.next=next.data();io.rgba32=dst.data();
    io.w=io.hw=1280;io.h=io.hh=720;io.color_pitch=io.history_pitch=io.output_pitch=1280;io.seed=769273823u;
    std::copy_n(control.begin(),20,io.ctl);
    require(io.ctl[8]==0.f,"gold probe reset frame");

    const Graph graph(root/"work/EXP-L0-ESIMD-STAGE2-20261126");
    const auto write_packed=[&](unsigned ordinal,const char* name){
        const auto& p=graph.passes[ordinal];
        const auto view=std::find_if(p.matrices.begin(),p.matrices.end(),[](const auto& v){return v.dest==0;});
        require(view!=p.matrices.end(),"gold projection matrix binding");
        const auto d=p.desc.at(view->slot);
        const auto& r=graph.resources.at(d.resource);
        const auto packed=pack_view(read_exact<Word>(r.file,r.bytes/2),*view,d.offset/2);
        std::ofstream out(dir/name,std::ios::binary);
        out.write(reinterpret_cast<const char*>(packed.data()),packed.size()*2);
        require(bool(out),"write packed QA sample");
    };
    write_packed(0,"front-lift.vnni");
    write_packed(192,"tail-project.vnni");
    {
        std::ofstream front(dir/"front-features.bin",std::ios::binary);
        for(const auto w:{std::array<unsigned,2>{84,48},{167,95}})for(unsigned c=0;c<4;++c) {
            auto values=pixels::tile::features(io,2*w[0]+c%2,2*w[1]+c/2);
            const auto bits=values.bit_cast_view<Word>().read();
            Word words[256];for(unsigned i=0;i<256;++i)words[i]=bits[i];
            front.write(reinterpret_cast<const char*>(words),sizeof(words));
        }
        require(bool(front),"write Front features QA sample");
    }
    const auto projected=dir/"tail-ordered-project.bin";
    if(!compare_tail)return;
    require(fs::is_regular_file(projected),"missing Tail CPU projection");
    const auto gold=verified<float>(capture/"rgba32.bin",n,"9badb1ae15233a71ce0a7f0c0942e4cdffa284a6c9aa784d4d9718f7c43ed9ad");
    std::ifstream in(projected,std::ios::binary);
    unsigned count=0;
    std::vector<pixels::tile::RGBA> residuals;
    while(in.peek()!=std::char_traits<char>::eof()) {
        uint32_t xy[2];float seq[256];
        in.read(reinterpret_cast<char*>(xy),sizeof(xy));in.read(reinterpret_cast<char*>(seq),sizeof(seq));
        require(bool(in) && xy[0]<320 && xy[1]<180,"Tail sample record");
        F128 top,bot;
        for(unsigned i=0;i<128;++i){top[i]=seq[i];bot[i]=seq[128+i];}
        residuals.push_back({endpoint_tensor::channel<0>(top,bot),endpoint_tensor::channel<1>(top,bot),
            endpoint_tensor::channel<2>(top,bot),endpoint_tensor::channel<3>(top,bot)});
        pixels::tile::post(io,xy[0],xy[1],residuals.back());
        for(unsigned row=0;row<4;++row) {
            const auto offset=4*pixels::tile::raster_row(xy[0],xy[1],row,1280);
            require(std::memcmp(dst.data()+offset,gold.data()+offset,16*sizeof(float))==0,"Tail SIMD16 final K6 RGBA32F bits");
        }
        count+=64;
    }
    require(count==384,"Tail real window sample coverage");
    std::cout<<"P2_K6_TAIL_SIMD16 CPU pixels="<<count/4<<" RGBA32F_words="<<count<<" bit_diff=0 PASS\n";
    // Isolate the early-out against an exhaustive no-skip traversal. Replay
    // identical real residual tiles in both paths; the check above uses K6
    // pixels as its independent projection/endpoint numerical oracle.
    const auto& tail=graph.passes.at(192);
    const auto draw=[&](bool skip){
        unsigned inactive=0,tiles=0;
        for(unsigned wy=0;wy<tail.grid[1];++wy) for(unsigned wx=0;wx<tail.grid[0];++wx){
            const int x=2*int(wx)+tail.pc[1],y=2*int(wy)+tail.pc[15];
            if(skip && endpoint_tensor::empty_tail_window(x,y,io.w,io.h)){++inactive;continue;}
            for(int id=0;id<4;++id){
                const int tx=x+id%2,ty=y+id/2;
                if(tx<0 || tx>=320 || ty<0 || ty>=180) continue;
                pixels::tile::post(io,tx,ty,residuals[(ty*320+tx)%residuals.size()]);
                ++tiles;
            }
        }
        require(tiles==57600 && inactive==(skip?1742:0),"Tail window ownership");
    };
    draw(false);
    const auto rgba_ref=dst, history_ref=next;
    std::fill(dst.begin(),dst.end(),-11.f);std::fill(next.begin(),next.end(),-12.f);
    draw(true);
    require(!std::memcmp(dst.data(),rgba_ref.data(),4*n) && !std::memcmp(next.data(),history_ref.data(),4*n),
            "Whole-frame Tail skip changed RGBA or history");
    std::cout<<"R4 Tail early-out skipped_WG=1742 RGBA32F_words="<<n<<" history_words="<<n<<" bit_diff=0\n";

}
