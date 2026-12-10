struct AsyncStatusWriter {
    std::string path, pending;
    std::mutex mutex;
    std::condition_variable changed;
    bool dirty=false, stop=false;
    std::thread worker;
    explicit AsyncStatusWriter(const char* p):path(p),worker([this]{run();}){}
    void publish(std::string text){
        {std::lock_guard<std::mutex> lock(mutex);pending=std::move(text);dirty=true;}
        changed.notify_one();
    }
    void run(){
        std::unique_lock<std::mutex> lock(mutex);
        for(;;){
            changed.wait(lock,[this]{return dirty||stop;});
            if(!dirty&&stop)break;
            auto text=std::move(pending);dirty=false;
            lock.unlock();
            FILE* f=nullptr;
            if(!fopen_s(&f,path.c_str(),"w")&&f){fwrite(text.data(),1,text.size(),f);fclose(f);}
            lock.lock();
            changed.wait_for(lock,std::chrono::milliseconds(250),[this]{return stop;});
        }
    }
    ~AsyncStatusWriter(){
        {std::lock_guard<std::mutex> lock(mutex);stop=true;}
        changed.notify_one();worker.join();
    }
};
static void resolve_model_controls(float c20[20], const NRB_Frame* f, NRSize network,
                                   float img_noise=1.0f, float history_strength=1.0f, int depth_neighborhood=0) {
    const NRB_Controls& n = f->controls;
    const bool mask = n.auto_mask != 0;
    const float structure = n.local_structure;         // AMD --local-structure-strength（默认 1）
    const float skin = n.skin_structure;               // AMD --skin-structure-strength（默认 -1）
    const float mask_skin  = mask ? (skin < 0 ? structure : skin) : -1.0f;
    const float mask_other = mask ? structure : -1.0f;
    const int style = n.style <= 2 ? (int)n.style : 0; // standard/natural/film → 0/1/2
    c20[0]  = float(style) / 128.0f;                   // nr_graph.cpp:2002 s434
    c20[1]  = n.local_tone;                            // :2003 aux0（--local-tone-strength 默认 1）
    c20[2]  = mask ? 1.0f : structure;                 // :2004 aux1
    c20[3]  = mask_skin;                               // :2005 gate0
    c20[4]  = mask_other;                              // :2006 gate1
    c20[5]  = std::clamp(img_noise, 0.0f, 1.0f);       // :2017 --img-noise（默认 1，可调 0..1）
    c20[6]  = 1.0f;                                    // :2026 --img-const 现役默认 1
    c20[7]  = n.model_intensity;                       // surface: min(ctl7,1) 强度，>1 走特殊路径
    c20[8]  = f->reset_history ? 0.0f : 1.0f;          // temporal 开关（首帧/reset/epoch 变化由后端再压 0）
    c20[9]  = float(network.w);                        // history stays in N
    c20[10] = float(network.h);
    c20[11] = depth_neighborhood ? 1.0f : 0.0f;        // depth-neighborhood（默认关，可开）
    c20[12] = f->depth_inverted ? 1.0f : 0.0f;         // inverted selection（帧参数直传）
    c20[13] = f->motion_scale_x / float(network.w);    // gathered motion is N pixels
    c20[14] = f->motion_scale_y / float(network.h);
    c20[15] = 1.0f;                                    // motion UV scale（native 采样，恒等）
    c20[16] = 1.0f;
    c20[17] = 0.0f;                                    // motion UV bias（native 恒等）
    c20[18] = 0.0f;
    c20[19] = std::clamp(history_strength, 0.0f, 1.0f);// history_strength（默认 1，可调 0..1）
}

