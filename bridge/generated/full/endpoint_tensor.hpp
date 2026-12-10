#pragma once

#include "small.hpp"

inline void endpoint_front(StageQueue& q,const Bindings& b,const PixelIO* io) {
    small::front(q,b,io);
}

inline void endpoint_tail(StageQueue& q,const Bindings& b,const PixelIO* io) {
    small::tail(q,b,io);
}
