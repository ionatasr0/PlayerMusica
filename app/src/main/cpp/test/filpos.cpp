// Lista o bit do FIL/SBR de cada quadro ADTS (usado por tools/sbrgen.py).
// g++ -std=c++17 -O2 -I app/src/main/cpp -o filpos app/src/main/cpp/test/filpos.cpp app/src/main/cpp/decoders/AacCore.cpp app/src/main/cpp/decoders/AacSbr.cpp app/src/main/cpp/decoders/AacPs.cpp app/src/main/cpp/dsp/Mdct.cpp
#include "decoders/AacCore.h"
#include <cstdio>
#include <vector>
using namespace pm;
int main(int argc, char** argv) {
    FILE* f = fopen(argv[1], "rb"); std::vector<uint8_t> d(1 << 22); size_t n = fread(d.data(), 1, d.size(), f); d.resize(n);
    AacCore core; std::string err; bool cfg = false; size_t p = 0;
    while (p + 7 <= n) {
        const uint8_t* a = &d[p];
        int len = (a[3] & 3) << 11 | a[4] << 3 | a[5] >> 5; int hdr = (a[1] & 1) ? 7 : 9;
        if (!cfg) { core.configure((a[2] >> 6) + 1, (a[2] >> 2) & 15, (a[2] & 1) << 2 | a[3] >> 6, &err); cfg = true; }
        core.lastSbrFilBit = (size_t)-1;
        core.decode(a + hdr, len - hdr, nullptr);
        printf("%zu\n", core.lastSbrFilBit);
        p += len;
    }
}
