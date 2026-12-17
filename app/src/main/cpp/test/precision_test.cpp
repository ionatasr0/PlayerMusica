#include "../engine/Resampler.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <vector>

static std::vector<float> render(int in, int out, int block, int frames) {
    pm::Resampler r;
    r.configure(in, out);
    std::vector<float> src(2 * frames), dst;
    uint32_t seed = 536;
    for (auto& x : src) {
        seed = 1664525u * seed + 1013904223u;
        x = float(int(seed >> 16) - 32768) / 65536;
    }
    for (int i = 0; i < frames; i += block) {
        int n = std::min(block, frames-i);
        r.process(src.data()+2*i,n,dst);
        assert(int64_t(dst.size()/2)+r.delayedFrames() ==
               (int64_t(i+n)*out+in-1)/in);
    }
    r.drain(dst);
    r.drain(dst);
    assert(dst.size() == 2 * ((int64_t(frames)*out+in-1)/in));
    if (in == out) assert(src == dst);
    return dst;
}
int main() {
    int cases = 0;
    for (int in : {8000, 22050, 44100, 48000, 96000, 192000, 768000})
        for (int out : {8000, 44100, 48000, 96000})
            for (int n : {0, 1, 15, 16, 17, 2048, 4097, 44100}) {
                assert(render(in,out,37,n)==render(in,out,2048,n));
                ++cases;
            }
    std::printf("%d cases passed\n",cases);
}
