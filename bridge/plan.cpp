#include "engine_api.hpp"
#include <cstdlib>
#include <exception>
#include <cstdio>

int main(int argc, const char* argv[]) {
    if (argc != 4) return 2;
    try {
        unsigned launches=engine_plan_check(argv[1],std::strtoul(argv[2],nullptr,10),std::strtoul(argv[3],nullptr,10));
        std::printf("OFFLINE passes=%u resolution=%sx%s\n",launches,argv[2],argv[3]);
    } catch(const std::exception& e) {
        std::fprintf(stderr,"%s\n",e.what());
        return 1;
    }
}
