#pragma once
struct EndpointMemory {
    PixelIO* parameters{};
    float* rgba{};
    fs::path gold;
    unsigned width{},height{},pitch{};
    void reserve(DeviceOrCpu& dev) {
        parameters=reinterpret_cast<PixelIO*>(dev.reserve(sizeof(PixelIO)));
    }
    void upload(DeviceOrCpu& dev,const fs::path& table,const Route& tail,const Graph& g) {
        auto& gpu=*dev.gpu;
        std::ifstream in(table);PixelIO p{};unsigned flags;std::string line;
        if(!(in>>p.seed>>flags))throw std::runtime_error("Missing MARK24 image table");
        std::getline(in,line);
        width=tail.pc[20];height=tail.pc[21];pitch=(width+3)/4*4;
        const size_t padded_pixels=size_t(pitch)*((height+3)/4*4);
        const auto plane=[&](unsigned channels){
            if(!std::getline(in,line)||line.empty())throw std::runtime_error("Missing image plane");
            auto h=read_exact<float>(fs::u8path(line),size_t(width)*height*channels);
            if(padded_pixels!=size_t(width)*height){
                std::vector<float> padded(padded_pixels*channels);
                for(unsigned y=0;y<height;++y)
                    std::copy_n(h.data()+size_t(y)*width*channels,width*channels,
                                padded.data()+size_t(y)*pitch*channels);
                h.swap(padded);
            }
            auto* dest=gpu.alloc<float>(h.size());
            gpu.copy(dest,h.data(),h.size()*sizeof(float));
            return dest;
        };
        p.color=plane(4);p.motion=plane(2);p.depth=plane(1);
        if(!std::getline(in,line))throw std::runtime_error("Missing frozen controls");
        auto controls=read_exact<float>(fs::u8path(line),32);
        std::copy_n(controls.begin(),20,p.ctl);
        uint32_t origins[8];std::memcpy(origins,controls.data()+20,sizeof(origins));
        if(std::any_of(origins,origins+8,[](unsigned x){return x!=0;})||p.ctl[8]!=0||
           p.ctl[9]!=width||p.ctl[10]!=height)
            throw std::runtime_error("Expected tight reset MARK24 capture");
        if(!std::getline(in,line))throw std::runtime_error("Missing final image reference");
        gold=fs::u8path(line);p.w=p.hw=width;p.h=p.hh=height;
        p.color_pitch=p.motion_pitch=p.depth_pitch=p.history_pitch=p.output_pitch=pitch;
        p.keep_alpha=bool(flags&1);
        p.history=p.color; // On this captured reset frame ctl[8] suppresses history reads.
        p.next=gpu.alloc<float>(padded_pixels*4);rgba=p.rgba32=gpu.alloc<float>(padded_pixels*4);
        auto desc=tail.desc.at(6);
        const auto& gain=g.resources[desc.resource];
        auto words=read_exact<Word>(gain.file,gain.bytes/2);half h;
        Word raw=words.at(desc.offset/2+tail.pc[31]); std::memcpy(&h,&raw,2);p.history_gain=float(h);
        gpu.copy(parameters,&p,sizeof(p));
    }
    void read_rgba(NativeList& gpu,std::vector<float>& out) const {
        if(pitch==width){
            gpu.copy(out.data(),rgba,out.size()*sizeof(float));
            return;
        }
        std::vector<float> padded(size_t(pitch)*((height+3)/4*4)*4);
        gpu.copy(padded.data(),rgba,padded.size()*sizeof(float));
        for(unsigned y=0;y<height;++y)
            std::copy_n(padded.data()+size_t(y)*pitch*4,width*4,out.data()+size_t(y)*width*4);
    }

};
