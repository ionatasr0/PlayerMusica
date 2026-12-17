// Lume: perfil ASF Windows Media Audio Lossless, estéreo 16 bits.
// O pacote seguinte pode completar um quadro do pacote atual.
#include "AsfDemuxer.h"
#include "../engine/Decoder.h"
#include "../dsp/Bits.h"
#include <algorithm>

namespace pm {
namespace {
int width(uint32_t n) { return n ? 32 - __builtin_clz(n) : 0; }
int polarity(int x) { return (x > 0) - (x < 0); }

// Duas cópias do histórico deixam o produto interno contíguo na volta do anel.
struct Predictor {
    int n = 0, scale = 0, head = 0;
    std::vector<int16_t> memory, weights, delta;
    void init(int length) {
        n = length;
        head = 0;
        memory.assign(2*n,0);
        delta.assign(2*n,0);
        weights.assign(n,0);
    }
    int restore(int error, int speed) {
        uint32_t acc = (1u << scale) / 2;
        const int direction = polarity(error);
        for (int i=0; i<n; ++i) {
            acc += uint32_t(weights[i] * memory[head+i]);
            weights[i] = int16_t(weights[i] + direction * delta[head+i]);
        }
        const int x = int32_t(uint32_t(error) + (int32_t(acc) >> scale));
        head = head ? head-1 : n-1;
        memory[head] = memory[head+n] = int16_t(std::clamp(x,-32768,32767));
        delta[head] = delta[head+n] = int16_t(speed * polarity(x));
        for (int age : {n/16, n/8}) {
            int k = head + age;
            if (k >= n) k -= n;
            delta[k] = delta[k+n] = int16_t(delta[k] >> (age == n/16 ? 2 : 1));
        }
        return x;
    }
};

class Lossless final : public Decoder {
    static constexpr int count = 2048;
    AsfDemuxer asf;
    AsfDemuxer::Object ahead;
    BitBuf bits;
    std::vector<uint8_t> window;
    size_t limit = 0;
    int header = 0, flags = 0, shift = 0, factor = 1, acScale = 0;
    bool joint = false, ready = false, accelerated = false, failed = false;
    uint32_t average[2]{};
    std::vector<Predictor> chain[2];
    std::vector<int> taps;
    int past[2][16]{};
    int pcm[2][count]{};
    int cursor = 0, valid = 0;
    int64_t position = 0;
    bool more = false;

    bool packet() {
        if (ahead.data.empty()) return false;
        window.swap(ahead.data);
        ahead.data.clear();
        const size_t boundary = window.size()*8;
        bits.reset(window.data(),window.size());
        bits.skip(6);
        const size_t first = header + bits.get(header-6);
        if (bits.overrun() || first >= boundary) { failed = true; return false; }
        limit = boundary;
        if (asf.next(ahead)) {
            BitBuf next(ahead.data.data(),ahead.data.size());
            next.skip(6);
            size_t tail = next.get(header-6);
            if (next.overrun() || tail > next.bitsLeft()) { failed = true; return false; }
            limit += tail;
            for (;tail>=8;tail-=8) window.push_back(uint8_t(next.get(8)));
            if (tail) window.push_back(uint8_t(next.get(int(tail)) << (8-tail)));
        }
        bits.reset(window.data(),window.size());
        bits.setPos(first);
        return true;
    }

    bool restart() {
        if (bits.get1()) return false; // aritmético
        bool ac = bits.get1();
        joint = bits.get1();
        if (bits.get1()) return false; // MCLMS
        taps.clear();
        if (ac) {
            taps.resize(1+bits.get(4));
            acScale = bits.get(4);
            for (auto& a:taps) a = 1+bits.get(acScale);
        }
        memset(past,0,sizeof past);
        bool initial = bits.get1();
        for (auto& bank:chain) {
            bank.resize(1+bits.get(3));
            for (auto& p:bank) p.init(8*(1+bits.get(7)));
            for (auto& p:bank) p.scale = bits.get(4);
            if (initial) for (auto& p:bank) {
                int n = 1+bits.get(width(p.n-1));
                int w = 2+bits.get(width(p.scale));
                if (n>p.n || w>p.scale+2) return false;
                for(int i=0;i<n;++i)
                    p.weights[i]=int16_t(bits.get(w) << (p.scale+2-w));
            }
        }
        shift = bits.get(3);
        factor = 1+bits.get(8);
        average[0]=average[1]=0;
        ready = accelerated = true;
        return bits.pos()<=limit;
    }

    bool residual(int c, int n, bool key) {
        if (bits.get1()) bits.skip(width(n)-1);
        int start = 0;
        uint32_t& sum = average[c];
        if (key) {
            sum = bits.get(16) << (shift+1);
            int w = joint ? 17 : 16;
            pcm[c][start++] = int32_t(bits.get(w) << (32-w)) >> (32-w);
        }
        for(int i=start;i<n;++i) {
            uint32_t run=0;
            while(bits.get1()) if (++run > 65535) return false;
            if(run>=32) {
                int extra = 1+bits.get(5);
                run += bits.get(extra);
            }
            uint32_t mean=(sum+(1u<<shift))>>(shift+1);
            int k=mean>1 ? width(mean-1) : 0;
            uint32_t symbol=(run<<k) | bits.get(k);
            sum += symbol-(sum>>shift);
            pcm[c][i]=int32_t((symbol>>1) ^ (0u-(symbol&1)));
        }
        if(bits.pos()>limit) return false;
        for(auto it=chain[c].rbegin();it!=chain[c].rend();++it)
            for(int i=0;i<n;++i) pcm[c][i]=it->restore(pcm[c][i],key?16:8);
        return true;
    }

    bool tile(int n, int base) {
        bool key=bits.get1();
        if(key && !restart()) return false;
        bool raw=bits.get1();
        if(!raw && !ready) return false;
        bool coded[2]={true,true};
        if(!raw) {
            for(auto& on:coded) on=bits.get1();
            if((flags&256) && bits.get1()) return false;
        }
        int pad=bits.get1()?bits.get(5):0;
        if(pad>=16) return false;
        if(!key && accelerated) {
            for(auto& bank:chain) for(auto& p:bank) for(auto& d:p.delta) d/=2;
            accelerated=false;
        }
        for(int c=0;c<2;++c) {
            if(raw) {
                for(int i=0;i<n;++i) pcm[c][i]=int32_t(bits.get(16-pad)<<(16+pad))>>(16+pad);
            } else if(!coded[c]) std::fill_n(pcm[c],n,0);
            else if(!residual(c,n,key)) return false;
        }
        for(int i=0;i<n;++i) {
            if(joint && !raw) {
                pcm[0][i]=int32_t(uint32_t(pcm[0][i])-(pcm[1][i]>>1));
                pcm[1][i]=int32_t(uint32_t(pcm[1][i])+pcm[0][i]);
            }
            for(int c=0;c<2;++c) {
                uint32_t x=pcm[c][i];
                if(!raw) {
                    uint32_t pred=0;
                    for(size_t j=0;j<taps.size();++j) pred+=uint32_t(past[c][j])*taps[j];
                    x+=int32_t(pred)>>acScale;
                    if(!taps.empty()) {
                        for(size_t j=taps.size()-1;j>0;--j) past[c][j]=past[c][j-1];
                        past[c][0]=int32_t(x);
                    }
                    x*=factor;
                }
                output[2*(base+i)+c]=int16_t(x<<pad)*(1.f/32768);
            }
        }
        return bits.pos()<=limit;
    }
    float output[2*count]{};
    bool frame() {
        if (!more && !packet()) return false;
        failed=true;
        int sizes[16], groups=0;
        bool aligned=bits.get1();
        for(int left=count;left;) {
            if (!aligned && left!=128 && bits.get(2)!=3) return false;
            int size=left==128?128:128*(1+bits.get(4));
            if(size>left) return false;
            sizes[groups++]=size;
            left-=size;
        }
        if(flags&128) bits.skip(8);
        int trim=0;
        if(bits.get1()) {
            if(bits.get1()) bits.skip(12);
            if(bits.get1()) trim=bits.get(12);
        }
        for(int i=0, offset=0;i<groups;++i) {
            if(!tile(sizes[i],offset)) return false;
            offset+=sizes[i];
        }
        more=bits.get1();
        if(bits.pos()>limit || trim>=count) return false;
        valid=count-trim;
        cursor=0;
        failed=false;
        return true;
    }
public:
    bool open(Source* src,std::string* error) override {
        if(!asf.open(src,error)) return false;
        const auto& e=asf.extradata;
        flags=e.size()>=16 ? e[14]+256*e[15] : 0;
        if(asf.formatTag!=0x163 || asf.channels!=2 || asf.bitsPerSample!=16 ||
           (asf.sampleRate!=44100 && asf.sampleRate!=48000) || flags!=0x1a1 || asf.blockAlign<=0) {
            *error="Perfil WMA Lossless não suportado"; return false;
        }
        header=width(asf.blockAlign)+9;
        info_.channels=2;
        info_.codec="WMA Lossless";
        info_.bitsPerSample=16;
        info_.sampleRate=asf.sampleRate;
        info_.bitrateKbps=asf.avgBytesPerSec/125;
        int64_t ms=asf.playDuration100ns/10000;
        if(asf.prerollMs<0 || ms<asf.prerollMs) ms=0;
        else ms-=asf.prerollMs;
        info_.totalFrames=ms>0?ms*info_.sampleRate/1000:-1;
        if(!asf.next(ahead) || !frame()) { *error="WMA Lossless: quadro inicial inválido"; return false; }
        return true;
    }
    int read(float* out,int maxFrames) override {
        int done=0;
        while(done<maxFrames && !failed) {
            if(cursor==valid && !frame()) break;
            int n=std::min(valid-cursor,maxFrames-done);
            std::copy_n(output+2*cursor,2*n,out+2*done);
            cursor+=n; done+=n; position+=n;
        }
        return !done && failed ? -1 : done;
    }
    bool seek(int64_t target) override {
        if(target<0) return false;
        if(target<position || failed) {
            asf.rewind(); ahead.data.clear(); more=failed=ready=false;
            position=cursor=valid=0;
            if(!asf.next(ahead)) return false;
        }
        while(position<target) {
            if(cursor==valid && !frame()) return false;
            int n=int(std::min<int64_t>(target-position,valid-cursor));
            position+=n; cursor+=n;
        }
        return true;
    }
};
}
std::unique_ptr<Decoder> makeWmaLossless() { return std::make_unique<Lossless>(); }
} // namespace pm
