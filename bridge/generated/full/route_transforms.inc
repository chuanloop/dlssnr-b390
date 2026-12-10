static void share_production_inputs(Plan& p,const NRGeometry& g) {
    size_t pre=p.buffers.size(),post=p.buffers.size();
    for(size_t i=0;i<p.buffers.size();++i){if(p.buffers[i].name==kPreImageName)pre=i;if(p.buffers[i].name==kPostImageName)post=i;}
    if(pre==p.buffers.size()||post==p.buffers.size()||p.buffers[pre].bytes!=g.pre_bytes||p.buffers[post].bytes!=g.post_bytes||p.buffers[pre].path!="-"||p.buffers[post].path!="-")throw std::runtime_error("production shared IO identity");
    if(p.history.size()!=2)throw std::runtime_error("production shared history count");
    const auto& a=p.history[0];const auto& z=p.history[1];
    if(a.destination!=pre||z.destination!=post||a.source!=z.source||a.sourceOffset!=z.sourceOffset||a.destinationOffset!=z.destinationOffset||a.bytes!=z.bytes||a.controlsOffset!=z.controlsOffset)throw std::runtime_error("production shared history identity");
    unsigned bindings=0;
    for(size_t i=0;i<p.passes.size();++i)for(auto& bind:p.passes[i].bindings)if(bind.resource==post){
        if(i+1!=p.passes.size()||bind.binding!=1||bind.offset||bind.bytes!=g.post_bytes)throw std::runtime_error("production shared F21 prefix identity");
        bind.resource=uint32_t(pre);++bindings;
    }
    if(bindings!=1)throw std::runtime_error("production shared F21 binding count");
    p.buffers[post].production_unused=true;p.history.pop_back();
}
// Reuse both already allocated history regions. Whole-buffer descriptors avoid
// imposing storage-offset alignment on the pre bundle's 80-byte controls gap.
static void route_production_history(Plan& p,const NRGeometry& g,const std::string& dir) {
    if(p.history.size()!=1)throw std::runtime_error("production history link identity");
    const auto& h=p.history.front();
    if(h.sourceOffset!=g.network.pixels()*16||h.destinationOffset!=uint64_t(g.history)*4||h.bytes!=g.network.pixels()*16||!p.buffers[h.source].resident||!p.buffers[h.destination].resident)throw std::runtime_error("production persistent history regions");
    auto& first=p.passes.front();auto& last=p.passes.back();
    if(first.bindings.size()!=8||last.bindings.size()!=8)throw std::runtime_error("production history shader ABI");
    first.spv=(std::filesystem::path(dir)/history_f01_spv).lexically_normal().string();
    last.spv=(std::filesystem::path(dir)/history_f21_spv).lexically_normal().string();
    first.bindings[6]={6,uint32_t(h.destination),0,p.buffers[h.destination].bytes};
    last.bindings.push_back({8,uint32_t(h.destination),0,p.buffers[h.destination].bytes});
    last.bindings.push_back({9,uint32_t(h.source),0,p.buffers[h.source].bytes});
}
// Production N=R only: no planar input/application buffer materialization.
// This route runs after C32 fusion; direct runner and diagnostic ABI are intact.
static std::string route_production_images(Plan& p,const NRGeometry& g,const std::string& dir) {
    if(g.render!=g.network || p.passes.back().name!=kC32ReorganizedPost)return {};
    auto& h=p.history.front();auto& first=p.passes.front();auto& last=p.passes.back();
    const bool flags=std::filesystem::path(last.spv).filename().string().find("-f1-h1.spv")!=std::string::npos;
    auto asset=[&](const char* n){return (std::filesystem::path(dir)/n).lexically_normal().string();};
    first.spv=asset("../assets/spv/94e55dcdd597cfb2928bb83fd85d6e5e7306c5d59856996046d933a6324b863e__host-image-front.spv");
    last.spv=asset(flags?"../assets/spv/4dfb8003feee55d3ebccbc81b8755d7e50b93b17ed0f3a91acdc16a2bd8b2dba__host-image-tail-f1-h0.spv":"../assets/spv/2e7c7743a135e26747929143e63ebb1fcbf7168e1141be0a3fe374fc7bc8b477__host-image-tail-f0-h0.spv");
    h.controlsOffset=0;h.destinationOffset=0;h.sourceOffset=0;
    p.buffers[h.destination].bytes=128;p.buffers[h.source].bytes=h.bytes;p.buffers[h.source].production_unused=true;
    // The source/motion/depth/history offsets are no longer read by these modules.
    first.push[24]=last.push[24]=0;first.push[25]=last.push[25]=0;last.push[29]=0;
    first.bindings.erase(std::remove_if(first.bindings.begin(),first.bindings.end(),[](const Binding& x){return x.binding==6;}),first.bindings.end());
    last.bindings.erase(std::remove_if(last.bindings.begin(),last.bindings.end(),[](const Binding& x){return x.binding==7||x.binding==8||x.binding==9;}),last.bindings.end());
    for(auto& pass:p.passes)for(auto& bind:pass.bindings) {
        if(bind.resource==h.source)throw std::runtime_error("direct_images unexpected binding to unused history source buffer");
        if(bind.resource==h.destination){bind.offset=0;bind.bytes=p.buffers[bind.resource].bytes;}
    }
    return asset(flags?"../assets/spv/10b0daf462ba26c4c8ab9abaa83a94b03cf3dcad635d8cec48e1603369cdb45a__host-image-tail-f1-h1.spv":"../assets/spv/53ad0b2c1006e12555245c430732da2f5c9705dd8df5c2235053a6c87ce6aecf__host-image-tail-f0-h1.spv");
}

template <size_t Count>
static void replace_combo_shader(Plan& plan, const size_t (&ordinals)[Count],
                                 const char* old_name, const char* new_name, bool split_z = false) {
    for (const size_t ordinal : ordinals) {
        auto& pass = plan.passes.at(ordinal);
        const auto shader = std::filesystem::path(pass.spv);
        if (shader.filename() != old_name || (split_z && pass.gz != 1))
            throw std::runtime_error("unexpected frozen COMBO4 production route: " + pass.name);
        pass.spv = (shader.parent_path() / new_name).string();
        if (split_z)
            pass.gz = 2;
    }
}

static uint32_t k_c256_window_dim(uint32_t level4_dim, uint32_t shift_word) {
    const int32_t shift = static_cast<int32_t>(shift_word);
    return static_cast<uint32_t>((static_cast<int32_t>(level4_dim) - 4 * shift + 7) / 8);
}

static void route_combo4(Plan& plan, const NRGeometry& geometry, bool direct_images) {
    (void)geometry;
    (void)direct_images;

    constexpr size_t p0_1[]{41, 45, 49, 53, 57, 61, 65, 69, 115, 119, 123, 127, 131, 135, 139, 143};
    replace_combo_shader(plan, p0_1,
        "8d7d03250f7f7f779bcde2971a7c2bd7b7753e59b059150a9ec7dc4f84109e53__production-f09-p2-m16-reuse.spv",
        "ebe31177134944b727729e3ca7417468d6e2555ed342e10f2c93ccc10ccd894c__wave1-production-f09-p2-m16-reuse.spv");

    constexpr size_t p0_4[]{43, 47, 51, 55, 59, 63, 67, 71, 117, 121, 125, 129, 133, 137, 141, 145};
    replace_combo_shader(plan, p0_4,
        "7a1319889095424aff2ac25d6916c529beea016ad5b138d9c5f90584b7a12e9d__production-f10-l2-q8.spv",
        "3aeffc4251b179a1e452d0c66fd1ff440c57520e946e021f84b0ab3943be8f18__wave1-production-f10-l2-q8.spv");

    constexpr size_t p0_5[]{19, 22, 25, 28, 31, 34, 37, 151, 154, 157, 160, 163, 166, 169, 172};
    replace_combo_shader(plan, p0_5,
        "eccc7bc21a0ed9a50729856d363679dba909b75b773958efe5f109854914b62b__production-f06-8f592cf9576f.spv",
        "d6fb2560560074d1da9b82661832c28cf7c6352604f07b32ad46c6d43b612c12__wave1-production-f06-8f592cf9576f.spv", true);

    constexpr size_t p11[]{18, 21, 24, 27, 30, 33, 36, 39, 150, 153, 156, 159, 162, 165, 168, 171};
    replace_combo_shader(plan, p11,
        "f0f97fdb02e7fa12f6b184023d1f2ae47388e86bcc2fd92fd931d9c9636ef41c__production-f05-236aad961967.spv",
        "16919f344a5a78c2cbdc9bb2f7a6f4336242b2987bb1a3893c7979fa3957d307__wave2-p1-1-production-f05-236aad961967.spv");
}


static void route_expand(Plan& plan, const NRGeometry& geometry, bool direct_images) {
    (void)direct_images;

    const uint32_t live = static_cast<uint32_t>(geometry.levels[6].pixels());
    const uint32_t expected_old_gx = (live + 31u) / 32u;
    const uint32_t new_gx = (live + 63u) / 64u;
    constexpr size_t ordinals[]{74, 79, 84, 89, 94, 99, 104, 109};
    for (const size_t ordinal : ordinals) {
        auto& pass = plan.passes.at(ordinal);
        const auto shader = std::filesystem::path(pass.spv);
        if (shader.filename() != "85584519e2c55e0249536834ce3107d058387c93cbbf218d9c01c4a25dce2ca3__vit-complete-expand.spv" ||
            pass.gx != expected_old_gx || pass.gy != 32 || pass.gz != 1 || pass.subgroup != 32 || pass.push.at(0) != live)
            throw std::runtime_error("unexpected frozen Expand route: " + pass.name);
        if (live % 32u == 0u) {
            pass.spv = (shader.parent_path() / "6261ca3cede6669088181ae9d3ae304e46e113091afbf92b94f4306c00d879a6__wave4-k2-vit-expand.spv").string();
            pass.gx = new_gx;
            pass.gy = 32;
        } else if (live % 16u == 0u) {
            pass.spv = (shader.parent_path() / "90178722b89bdaf3ee516eee48e7e98c3f9a64f7c8fafcc628dddbc5c3d621b7__wave4-k2-vit-expand-tail.spv").string();
            pass.gx = new_gx;
            pass.gy = 32;
        }
    }
}

static void route_k4(Plan& plan, const NRGeometry& geometry, bool direct_images, std::string& image_tail16_spv) {
    (void)geometry;

    // 1. ViT Contract local256 + K64 prefetch [75, 80, 85, 90, 95, 100, 105, 110]
    constexpr size_t contract[]{75, 80, 85, 90, 95, 100, 105, 110};
    replace_combo_shader(plan, contract, "fac83b05e652a5281bee1e1812277d3dd741bd88af8d05eeecb0728ea9385bdd__vit-complete-contract.spv", "bfa12e05a408c3f1f65a651e0ca46d009738d309ad9685fc29fd644d6875e44a__vit-contract-local256-k64-prefetch.spv");

    // 2. f02 all-48 LCOL [1, 2, 3, 189, 190, 191] (Front ord 0 stays on d64x64t + sampler2D history)
    constexpr size_t f02_ordinals[]{1, 2, 3, 189, 190, 191};
    for (const size_t ordinal : f02_ordinals) {
        auto& pass = plan.passes.at(ordinal);
        const auto shader = std::filesystem::path(pass.spv);
        if (shader.filename() != "4e2fe9c74d75a27b98ee2571be2b9696e646feb88359ee9ed5c0afc7708c10cb__f02-4c034a532ce6.spv" ||
            pass.subgroup != 32 || pass.push.size() < 16 ||
            pass.push.at(4) != 9344 || pass.push.at(5) != 5248 ||
            pass.push.at(6) != 13440 || pass.push.at(7) != 0 ||
            pass.bindings.empty() || pass.bindings.at(0).binding != 0 ||
            pass.bindings.at(0).offset != 0 || pass.bindings.at(0).bytes != 33296)
            throw std::runtime_error("unexpected frozen f02 route: " + pass.name);
        auto& wbuf = plan.buffers.at(pass.bindings.at(0).resource);
        const auto wpath = std::filesystem::path(wbuf.path);
        const char* expected_w = nullptr;
        const char* packed_w = nullptr;
        switch (ordinal) {
        case 1: expected_w = "6d9e9c3ab473381568b14b7f7754b83c8de39135363d5dc784fe7347e88ccec1__swin_1_weights.fp16.bin"; packed_w = "5b6dd0015783d55216b69c609f11404004fa3273b9e5ce1d7e76e437ad68b6d7__swin_1_weights_k3_all48_lcol.fp16.bin"; break;
        case 2: expected_w = "f65c6517f2ac3a819dde69b6f17f02d6a10d941952fe359c37bf5101196af16c__swin_2_weights.fp16.bin"; packed_w = "fe78e536a32154b752392afd0ccbcc94d124b758a8aa58169524aa3919e69f70__swin_2_weights_k3_all48_lcol.fp16.bin"; break;
        case 3: expected_w = "6d4031fb05465c01d75b76648646bd19c94597c06616d208170bf9a752474289__swin_3_weights.fp16.bin"; packed_w = "56825e7df550109e06485a4c7e05ad2d521862705604e54eaa1189588e7a2389__swin_3_weights_k3_all48_lcol.fp16.bin"; break;
        case 189: expected_w = "ca05454198fe26a5dc12845ee6b476d942a31d5a805999c2a00239b5a1c9b63b__swin_67_weights.fp16.bin"; packed_w = "ae25be99b8d50cfbee6265d38ba917253ba93713412ad37663789aee7a6e36ae__swin_67_weights_k3_all48_lcol.fp16.bin"; break;
        case 190: expected_w = "2e21fee98f459f7097f9d1e38fb78012bb2310e571c0c721b55821b049c1323a__swin_68_weights.fp16.bin"; packed_w = "b2022b151747f289a08f6e457a08d9b1417819584975a191e252cf8beecc11a1__swin_68_weights_k3_all48_lcol.fp16.bin"; break;
        case 191: expected_w = "7a67e7fe6b65857d86f8cf3fb39d9d1f65fe9b85c02f17255fa7c2561cd17a70__swin_69_weights.fp16.bin"; packed_w = "f1e67c9388dae08040daa796ba11312786d6e133c40b5d2327fe8bc0fc58cf45__swin_69_weights_k3_all48_lcol.fp16.bin"; break;
        default: throw std::runtime_error("unexpected f02 ordinal");
        }
        if (wpath.filename() != expected_w)
            throw std::runtime_error("unexpected f02 weight asset: " + wbuf.path);
        pass.spv = (shader.parent_path() / "d0d040bf18f9450acde7c33d89736d678ec32832ebf5420264fcc8934cb5f0db__k3-f02-all48-lcol.spv").string();
        wbuf.path = (wpath.parent_path() / packed_w).string();
    }

    // 3. Tail 32->4 MMA + History sampler2D + rgba32f imageStore (ord 192 + 36,480B cold pack)
    if (direct_images) {
        auto& tail_pass = plan.passes.at(192);
        const auto tail_shader = std::filesystem::path(tail_pass.spv);
        const auto tail16 = std::filesystem::path(image_tail16_spv);
        if (tail_shader.filename() != "4dfb8003feee55d3ebccbc81b8755d7e50b93b17ed0f3a91acdc16a2bd8b2dba__host-image-tail-f1-h0.spv" || tail16.filename() != "10b0daf462ba26c4c8ab9abaa83a94b03cf3dcad635d8cec48e1603369cdb45a__host-image-tail-f1-h1.spv" ||
            tail_pass.bindings.empty() || tail_pass.bindings.at(0).binding != 0 ||
            tail_pass.bindings.at(0).offset != 0 || tail_pass.bindings.at(0).bytes != 35456)
            throw std::runtime_error("unexpected tail mma+history route: " + tail_pass.name);
        const size_t wres = tail_pass.bindings.at(0).resource;
        auto& wbuf = plan.buffers.at(wres);
        const auto wpath = std::filesystem::path(wbuf.path);
        if (wpath.filename() != "a5e8a86a379fb68c6702bdb410a1c208597af3d99e21f43f79571046c770e908__ioport_70_ioport_pack.fp16.bin" || wbuf.bytes != 35456)
            throw std::runtime_error("unexpected tail cold weight asset: " + wbuf.path);
        tail_pass.spv = (tail_shader.parent_path() / "24f12cb37ecc65ee832daf5c4e86334f9490229d55fa980e9ff0b68c6414cc62__k4-host-image-tail-f1-h0.spv").string();
        image_tail16_spv = (tail16.parent_path() / "9d188d72edcce7730d5640d0294c5cfc4d8a08448d4a4a6789ee15aa1e8d9e86__k4-host-image-tail-f1-h1.spv").string();
        wbuf.path = (wpath.parent_path() / "30d41093e99ed24e214cb39bea50bacdba2c49decfc26ad3a154c00f4d70c8f8__ioport_70_ioport_pack_tail_mma.fp16.bin").string();
        wbuf.bytes = 36480;
        for (auto& p : plan.passes) {
            for (auto& b : p.bindings) {
                if (b.resource == wres)
                    b.bytes = 36480;
            }
        }
    }
}

static void route_k5(Plan& plan, const NRGeometry& geometry, bool direct_images) {

    // 1. Wave 3 Track 3A Front (ord 0: SG32 sampler2D history, single-reflection guarded)
    if (direct_images &&
        geometry.padded.w <= 2u * geometry.network.w - 1u &&
        geometry.padded.h <= 2u * geometry.network.h - 1u) {
        auto& fpass = plan.passes.at(0);
        const auto fshader = std::filesystem::path(fpass.spv);
        if (fshader.filename() != "94e55dcdd597cfb2928bb83fd85d6e5e7306c5d59856996046d933a6324b863e__host-image-front.spv")
            throw std::runtime_error("unexpected K4 front base SPV: " + fpass.spv);
        fpass.spv = (fshader.parent_path() / "badc0a0cfdeda47b5d8920466f6a74a32822862f6bf467d7adaf34e8b29c8244__k4-wave3-front-3a.spv").string();
    }

    // 2. Wave 3 Track 2 C64 subbar528 [5, 6, 7, 184, 185, 186, 187]
    {
        constexpr size_t c64_ordinals[]{5, 6, 7, 184, 185, 186, 187};
        for (const size_t ordinal : c64_ordinals) {
            auto& pass = plan.passes.at(ordinal);
            const auto shader = std::filesystem::path(pass.spv);
            if (shader.filename() != "eaae07202d0e4ca946a31b235c3f733a5b9c63ef6d9277ae66b046535c2ab20c__c64-complete-window.spv" ||
                pass.subgroup != 32 || pass.shared != 16384)
                throw std::runtime_error("unexpected K4 C64 route: " + pass.name);
            pass.spv = (shader.parent_path() / "a71fb9a60c26eaddd1668bfff58ed06aba77ac6dff12876552afd2487b43547a__wave3-c64-subbar528.spv").string();
        }
    }

    // 3. Wave 3 Track 1A f05 across all 16 c256 Swin f05 passes (39, 150 stay on 1A)
    {
        constexpr size_t f05_ordinals[]{18, 21, 24, 27, 30, 33, 36, 39, 150, 153, 156, 159, 162, 165, 168, 171};
        replace_combo_shader(plan, f05_ordinals,
            "16919f344a5a78c2cbdc9bb2f7a6f4336242b2987bb1a3893c7979fa3957d307__wave2-p1-1-production-f05-236aad961967.spv",
            "2bef181cc864dc60d3147a0af895247e8281b30f38be822cccb8a4f90ae912a1__wave3-1a-production-f05-236aad961967.spv");
    }

    // 4. Wave 3 Track 1B exact 42-dispatch gY closure + boundary guard (38, 39, 150, 151 untouched)
    {
        struct BlockTriple {
            uint32_t block;
            size_t ord_f04, ord_f05, ord_f06;
        };
        static constexpr BlockTriple triples[]{
            {15u, 17u, 18u, 19u},
            {16u, 20u, 21u, 22u},
            {17u, 23u, 24u, 25u},
            {18u, 26u, 27u, 28u},
            {19u, 29u, 30u, 31u},
            {20u, 32u, 33u, 34u},
            {21u, 35u, 36u, 37u},
            {49u, 152u, 153u, 154u},
            {50u, 155u, 156u, 157u},
            {51u, 158u, 159u, 160u},
            {52u, 161u, 162u, 163u},
            {53u, 164u, 165u, 166u},
            {54u, 167u, 168u, 169u},
            {55u, 170u, 171u, 172u}
        };

        auto find_binding6 = [](const Pass& p) -> const Binding& {
            for (const auto& b : p.bindings) {
                if (b.binding == 6)
                    return b;
            }
            throw std::runtime_error("missing binding 6 (gY) on " + p.name);
        };

        std::vector<bool> allowed_pass(plan.passes.size(), false);
        std::vector<bool> tiled_y_res(plan.buffers.size(), false);
        size_t tiled_y_count = 0;

        for (const auto& t : triples) {
            auto& p4 = plan.passes.at(t.ord_f04);
            auto& p5 = plan.passes.at(t.ord_f05);
            auto& p6 = plan.passes.at(t.ord_f06);
            const auto s4 = std::filesystem::path(p4.spv);
            const auto s5 = std::filesystem::path(p5.spv);
            const auto s6 = std::filesystem::path(p6.spv);
            const std::string prefix = "block" + std::to_string(t.block) + "_swin_body_";
            if (p4.name != prefix + "1" || p5.name != prefix + "3" || p6.name != prefix + "4")
                throw std::runtime_error("unexpected 1B block triple names: " + p4.name + ", " + p5.name + ", " + p6.name);
            if (s4.filename() != "2ff362800c1c984439551259b54185b942b8a4f8133c6d5c5e073fbffbbb83e1__production-f04-dc5f1634de7e.spv" ||
                s5.filename() != "2bef181cc864dc60d3147a0af895247e8281b30f38be822cccb8a4f90ae912a1__wave3-1a-production-f05-236aad961967.spv" ||
                s6.filename() != "d6fb2560560074d1da9b82661832c28cf7c6352604f07b32ad46c6d43b612c12__wave1-production-f06-8f592cf9576f.spv")
                throw std::runtime_error("unexpected 1B parent SPVs on block " + std::to_string(t.block));
            if (p4.push.size() < 23 || p5.push.size() < 23 || p6.push.size() < 23 ||
                p4.push.at(22) != 0 || p5.push.at(22) != 0 || p6.push.at(22) != 0)
                throw std::runtime_error("unexpected nonzero Y_half_base on block " + std::to_string(t.block));
            const uint32_t expected_gx = k_c256_window_dim(geometry.levels[4].w, p4.push.at(2));
            const uint32_t expected_gy = k_c256_window_dim(geometry.levels[4].h, p4.push.at(3));
            if (p4.subgroup != 32 || p5.subgroup != 32 || p6.subgroup != 32 ||
                p4.gx != expected_gx || p4.gy != expected_gy || p4.gz != 4 ||
                p5.gx != expected_gx || p5.gy != expected_gy || p5.gz != 4 ||
                p6.gx != expected_gx || p6.gy != expected_gy || p6.gz != 2)
                throw std::runtime_error("unexpected 1B dispatch grid on block " + std::to_string(t.block));

            const uint64_t required_bytes = uint64_t(expected_gx) * uint64_t(expected_gy) * 64ull * 256ull * 2ull;
            const auto& b4 = find_binding6(p4);
            const auto& b5 = find_binding6(p5);
            const auto& b6 = find_binding6(p6);
            if (b4.resource != b5.resource || b4.resource != b6.resource ||
                b4.offset != 0 || b5.offset != 0 || b6.offset != 0 ||
                b4.bytes != required_bytes || b5.bytes != required_bytes || b6.bytes != required_bytes)
                throw std::runtime_error("1B gY resource/range mismatch on block " + std::to_string(t.block));
            if (tiled_y_res.at(b4.resource))
                throw std::runtime_error("1B gY exact buffer fit / uniqueness check failed on block " + std::to_string(t.block));

            tiled_y_res[b4.resource] = true;
            ++tiled_y_count;
            allowed_pass[t.ord_f04] = true;
            allowed_pass[t.ord_f05] = true;
            allowed_pass[t.ord_f06] = true;
        }
        if (tiled_y_count != 14)
            throw std::runtime_error("expected 14 closed 1B gY buffers");

        for (size_t i = 0; i < plan.passes.size(); ++i) {
            for (const auto& b : plan.passes[i].bindings) {
                if (tiled_y_res.at(b.resource) && (!allowed_pass[i] || b.binding != 6))
                    throw std::runtime_error("1B gY closure violation at pass " + plan.passes[i].name);
            }
        }
        for (const auto& o : plan.outputs) {
            if (tiled_y_res.at(o.resource))
                throw std::runtime_error("1B gY buffer unexpectedly listed in outputs");
        }
        for (const auto& h : plan.history) {
            if (tiled_y_res.at(h.source) || tiled_y_res.at(h.destination))
                throw std::runtime_error("1B gY buffer unexpectedly listed in history");
        }

        auto check_untiled = [&](size_t ord, const char* expected_name, const char* expected_spv, uint32_t expected_gz) {
            const auto& p = plan.passes.at(ord);
            const auto& b6 = find_binding6(p);
            if (p.name != expected_name || std::filesystem::path(p.spv).filename() != expected_spv ||
                p.gz != expected_gz || tiled_y_res.at(b6.resource))
                throw std::runtime_error("1B boundary guard violation on " + p.name);
        };
        check_untiled(38, "block22_swin_body_1", "2ff362800c1c984439551259b54185b942b8a4f8133c6d5c5e073fbffbbb83e1__production-f04-dc5f1634de7e.spv", 4);
        check_untiled(39, "block22_swin_body_3", "2bef181cc864dc60d3147a0af895247e8281b30f38be822cccb8a4f90ae912a1__wave3-1a-production-f05-236aad961967.spv", 4);
        check_untiled(150, "block48_swin_body_3", "2bef181cc864dc60d3147a0af895247e8281b30f38be822cccb8a4f90ae912a1__wave3-1a-production-f05-236aad961967.spv", 4);
        check_untiled(151, "block48_swin_body_4", "d6fb2560560074d1da9b82661832c28cf7c6352604f07b32ad46c6d43b612c12__wave1-production-f06-8f592cf9576f.spv", 2);

        for (const auto& t : triples) {
            auto& p4 = plan.passes.at(t.ord_f04);
            auto& p5 = plan.passes.at(t.ord_f05);
            auto& p6 = plan.passes.at(t.ord_f06);
            p4.spv = (std::filesystem::path(p4.spv).parent_path() / "7a6f38a107ec74c43d6c06c5d4648e3c28641a3bcb0c1f738363696e20c44322__wave3-1b-production-f04-dc5f1634de7e.spv").string();
            p5.spv = (std::filesystem::path(p5.spv).parent_path() / "812249f89f8eb2f7446a071db70b5684e2524022643e4c67e8ef2da96ed6321e__wave3-1b-production-f05-236aad961967.spv").string();
            p6.spv = (std::filesystem::path(p6.spv).parent_path() / "08cd39c3db28d4e2f1d1883b75e3056c649c9e1e1f26df1989eced9220b37fe0__wave3-1b-production-f06-8f592cf9576f.spv").string();
        }
    }

    // 5. Wave 3 Track 5 Split L0 Unbind (16 passes, gy: 2 -> 8)
    {
        const uint32_t expected_split_gx = static_cast<uint32_t>((geometry.levels[5].pixels() + 15ull) / 16ull);
        constexpr size_t splitl0_ordinals[]{41, 45, 49, 53, 57, 61, 65, 69, 115, 119, 123, 127, 131, 135, 139, 143};
        for (const size_t ordinal : splitl0_ordinals) {
            auto& pass = plan.passes.at(ordinal);
            const auto shader = std::filesystem::path(pass.spv);
            if (shader.filename() != "ebe31177134944b727729e3ca7417468d6e2555ed342e10f2c93ccc10ccd894c__wave1-production-f09-p2-m16-reuse.spv" ||
                pass.gx != expected_split_gx || pass.gy != 2 || pass.gz != 1 || pass.subgroup != 32)
                throw std::runtime_error("unexpected K4 split-l0 route: " + pass.name);
            pass.spv = (shader.parent_path() / "6734339a40967a70d89b05e7cc2bea1f77f7045e14942ba7cccf7519a8873db0__wave3-production-f09-p2-m16-splitl0-unbind.spv").string();
            pass.gy = 8;
        }
    }

    // 6. Wave 3 Track 4B Split L2 procnorm-v2 (16 passes)
    {
        constexpr size_t splitl2_ordinals[]{43, 47, 51, 55, 59, 63, 67, 71, 117, 121, 125, 129, 133, 137, 141, 145};
        replace_combo_shader(plan, splitl2_ordinals,
            "3aeffc4251b179a1e452d0c66fd1ff440c57520e946e021f84b0ab3943be8f18__wave1-production-f10-l2-q8.spv",
            "2aeeffc01bb68611cbf3891ba0f47d0479bc9f15a84230716a76b6ab0e59e234__wave3-splitl2-4b-procnorm-v2.spv");
    }
}

static void route_k6(Plan& plan, const NRGeometry& geometry, bool direct_images) {
    (void)direct_images;

    // 1. Wave 5 Track W5-1 C64 score Q^T hoist [5, 6, 7, 184, 185, 186, 187]
    {
        constexpr size_t c64_ordinals[]{5, 6, 7, 184, 185, 186, 187};
        for (const size_t ordinal : c64_ordinals) {
            auto& pass = plan.passes.at(ordinal);
            const auto shader = std::filesystem::path(pass.spv);
            if (shader.filename() != "a71fb9a60c26eaddd1668bfff58ed06aba77ac6dff12876552afd2487b43547a__wave3-c64-subbar528.spv" ||
                pass.subgroup != 32 || pass.shared != 16384)
                throw std::runtime_error("unexpected K5 C64 route before K6: " + pass.name);
            pass.spv = (shader.parent_path() / "3555c8ff67905eae1e464b2d1062e85e610df98b4b393fe1013c159709a7ff7f__wave5-c64-qhoist.spv").string();
        }
    }

    // 2. Wave 5 Track W5-2 Arm 2B C256 f05 K + V^T wide SLM load (14 internal; 39, 150 kept on 1A)
    {
        constexpr size_t f05_internal[]{18u, 21u, 24u, 27u, 30u, 33u, 36u, 153u, 156u, 159u, 162u, 165u, 168u, 171u};
        for (const size_t ordinal : f05_internal) {
            auto& pass = plan.passes.at(ordinal);
            const auto shader = std::filesystem::path(pass.spv);
            if (shader.filename() != "812249f89f8eb2f7446a071db70b5684e2524022643e4c67e8ef2da96ed6321e__wave3-1b-production-f05-236aad961967.spv" ||
                pass.subgroup != 32 || pass.gz != 4)
                throw std::runtime_error("unexpected K5 f05 route before K6 2B: " + pass.name);
            pass.spv = (shader.parent_path() / "516df4e5e19a78cd909bcd539957e7878baabb5a0df0ac117ea808d8c3f8c926__wave5-2b-production-f05-236aad961967.spv").string();
        }
        for (const size_t boundary : {39u, 150u}) {
            const auto& bpass = plan.passes.at(boundary);
            if (std::filesystem::path(bpass.spv).filename() != "2bef181cc864dc60d3147a0af895247e8281b30f38be822cccb8a4f90ae912a1__wave3-1a-production-f05-236aad961967.spv" || bpass.gz != 4)
                throw std::runtime_error("unexpected K5 f05 boundary route before K6 2B: " + bpass.name);
        }
    }

    // 3. Wave 5 Track W5-3 C256 f04 cooperative mLocal[4096] preload (14 internal; ord 38 kept untiled)
    {
        constexpr size_t f04_internal[]{17, 20, 23, 26, 29, 32, 35, 152, 155, 158, 161, 164, 167, 170};
        const auto& boundary38 = plan.passes.at(38);
        if (boundary38.name != "block22_swin_body_1" ||
            std::filesystem::path(boundary38.spv).filename() != "2ff362800c1c984439551259b54185b942b8a4f8133c6d5c5e073fbffbbb83e1__production-f04-dc5f1634de7e.spv") {
            throw std::runtime_error("unexpected ord 38 boundary before K6 f04 mlocal");
        }
        for (const size_t ordinal : f04_internal) {
            auto& pass = plan.passes.at(ordinal);
            const auto shader = std::filesystem::path(pass.spv);
            if (pass.push.size() < 16)
                throw std::runtime_error("unexpected K5 f04 push size before K6 mlocal: " + pass.name);
            const uint32_t expected_gx = k_c256_window_dim(geometry.levels[4].w, pass.push.at(2));
            const uint32_t expected_gy = k_c256_window_dim(geometry.levels[4].h, pass.push.at(3));
            if (shader.filename() != "7a6f38a107ec74c43d6c06c5d4648e3c28641a3bcb0c1f738363696e20c44322__wave3-1b-production-f04-dc5f1634de7e.spv" ||
                pass.gx != expected_gx || pass.gy != expected_gy || pass.gz != 4 || pass.subgroup != 32) {
                throw std::runtime_error("unexpected K5 f04 route before K6 mlocal: " + pass.name);
            }
            pass.spv = (shader.parent_path() / "1a0e6dcf21454e52d944bee1b6c85f22ba89023e6a4029129014bdf99f97bdb7__wave5-production-f04-mlocal-dc5f1634de7e.spv").string();
        }
    }
}

static void route_production_plan(NRVK_Backend* backend, Plan plan, const char* manifest_dir) {
    reshape_plan(plan, backend->geometry);
    share_production_inputs(plan, backend->geometry);
    route_production_history(plan, backend->geometry, manifest_dir);
    route_window_union(plan, manifest_dir);
    backend->manifest_dir = manifest_dir;
    backend->plan = std::move(plan);
    backend->image_tail16_spv = route_production_images(backend->plan, backend->geometry, backend->manifest_dir);
    backend->direct_images = !backend->image_tail16_spv.empty();
    route_combo4(backend->plan, backend->geometry, backend->direct_images);
    route_expand(backend->plan, backend->geometry, backend->direct_images);
    route_k4(backend->plan, backend->geometry, backend->direct_images, backend->image_tail16_spv);
    route_k5(backend->plan, backend->geometry, backend->direct_images);
    route_k6(backend->plan, backend->geometry, backend->direct_images);
}

