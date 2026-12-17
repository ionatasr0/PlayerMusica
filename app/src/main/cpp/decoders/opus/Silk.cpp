// Decodificador SILK (RFC 6716 §4.2). Aritmética inteira bit-exata, reescrita para o
// PlayerMusica seguindo o algoritmo normativo da implementação de referência.
#include "Silk.h"
#include "silk_tables.inc"
#include <algorithm>
#include <cstring>

namespace pm {

namespace {

// ------------------------------------------------------------ aritmética de ponto fixo
inline int32_t SMULWB(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * (int16_t)b) >> 16); }
inline int32_t SMLAWB(int32_t a, int32_t b, int32_t c) { return (int32_t)((uint32_t)a + (uint32_t)SMULWB(b, c)); }
inline int32_t SMULWW(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 16); }
inline int32_t SMLAWW(int32_t a, int32_t b, int32_t c) { return (int32_t)((uint32_t)a + (uint32_t)SMULWW(b, c)); }
inline int32_t SMULBB(int32_t a, int32_t b) { return (int32_t)(int16_t)a * (int32_t)(int16_t)b; }
inline int32_t SMLABB(int32_t a, int32_t b, int32_t c) { return (int32_t)((uint32_t)a + (uint32_t)SMULBB(b, c)); }
inline int32_t SMMUL(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 32); }
inline int32_t RSHIFT_ROUND(int32_t a, int s) { return s == 1 ? (a >> 1) + (a & 1) : ((a >> (s - 1)) + 1) >> 1; }
inline int64_t RSHIFT_ROUND64(int64_t a, int s) { return s == 1 ? (a >> 1) + (a & 1) : ((a >> (s - 1)) + 1) >> 1; }
inline int32_t SAT16(int32_t a) { return a > 32767 ? 32767 : a < -32768 ? -32768 : a; }
inline int32_t LIMIT(int32_t a, int32_t lo, int32_t hi) { return lo > hi ? (a > lo ? lo : a < hi ? hi : a) : (a > hi ? hi : a < lo ? lo : a); }
inline int32_t LSHIFT_SAT32(int32_t a, int s) { return (int32_t)((uint32_t)LIMIT(a, INT32_MIN >> s, INT32_MAX >> s) << s); }
inline int32_t ADD_SAT32(int32_t a, int32_t b) {
    int64_t r = (int64_t)a + b;
    return r > INT32_MAX ? INT32_MAX : r < INT32_MIN ? INT32_MIN : (int32_t)r;
}
inline int32_t SUB_SAT32(int32_t a, int32_t b) {
    int64_t r = (int64_t)a - b;
    return r > INT32_MAX ? INT32_MAX : r < INT32_MIN ? INT32_MIN : (int32_t)r;
}
inline int16_t ADD_SAT16(int16_t a, int16_t b) { return (int16_t)SAT16((int32_t)a + b); }
inline int32_t SHL(int32_t a, int s) { return (int32_t)((uint32_t)a << s); }
inline int CLZ32(int32_t x) { return x ? __builtin_clz((uint32_t)x) : 32; }
inline int32_t ABS(int32_t x) { return x < 0 ? -x : x; }
inline int32_t MUL32_FRAC_Q(int32_t a, int32_t b, int q) { return (int32_t)RSHIFT_ROUND64((int64_t)a * b, q); }

int32_t DIV32_varQ(int32_t a32, int32_t b32, int Qres) {
    int a_headrm = CLZ32(ABS(a32)) - 1;
    int32_t a32_nrm = (int32_t)((uint32_t)a32 << a_headrm);
    int b_headrm = CLZ32(ABS(b32)) - 1;
    int32_t b32_nrm = (int32_t)((uint32_t)b32 << b_headrm);
    int32_t b32_inv = (INT32_MAX >> 2) / (int16_t)(b32_nrm >> 16);
    int32_t result = SMULWB(a32_nrm, b32_inv);
    a32_nrm = (int32_t)((uint32_t)a32_nrm - ((uint32_t)SMMUL(b32_nrm, result) << 3));
    result = SMLAWB(result, a32_nrm, b32_inv);
    int lshift = 29 + a_headrm - b_headrm - Qres;
    if (lshift < 0) return LSHIFT_SAT32(result, -lshift);
    return lshift < 32 ? result >> lshift : 0;
}
int32_t INVERSE32_varQ(int32_t b32, int Qres) {
    int b_headrm = CLZ32(ABS(b32)) - 1;
    int32_t b32_nrm = (int32_t)((uint32_t)b32 << b_headrm);
    int32_t b32_inv = (INT32_MAX >> 2) / (int16_t)(b32_nrm >> 16);
    int32_t result = (int32_t)((uint32_t)b32_inv << 16);
    int32_t err_Q32 = (int32_t)((uint32_t)((1 << 29) - SMULWB(b32_nrm, b32_inv)) << 3);
    result = SMLAWW(result, err_Q32, b32_inv);
    int lshift = 61 - b_headrm - Qres;
    if (lshift <= 0) return LSHIFT_SAT32(result, -lshift);
    return lshift < 32 ? result >> lshift : 0;
}
int32_t log2lin(int32_t inLog_Q7) {
    if (inLog_Q7 < 0) return 0;
    if (inLog_Q7 >= 3967) return INT32_MAX;
    int32_t out = 1 << (inLog_Q7 >> 7);
    int32_t frac = inLog_Q7 & 0x7F;
    int32_t t = SMLAWB(frac, SMULBB(frac, 128 - frac), -174);
    if (inLog_Q7 < 2048) out = out + ((out * t) >> 7);
    else out = out + (out >> 7) * t;
    return out;
}

// ------------------------------------------------------------ constantes
constexpr int MAX_LPC_ORDER = 16, LTP_ORDER = 5, MAX_NB_SUBFR = 4, MAX_FRAME_LENGTH = 320, MAX_SUB_FRAME_LENGTH = 80;
constexpr int TYPE_NO_VOICE_ACTIVITY = 0, TYPE_VOICED = 2;
constexpr int CODE_INDEPENDENTLY = 0, CODE_INDEPENDENTLY_NO_LTP_SCALING = 1, CODE_CONDITIONALLY = 2;
constexpr int NLSF_QUANT_MAX_AMPLITUDE = 4;
constexpr int N_LEVELS_QGAIN = 64, MIN_DELTA_GAIN_QUANT = -4, MAX_DELTA_GAIN_QUANT = 36;
constexpr int32_t GAIN_OFFSET = (2 * 128) / 6 + 16 * 128;
constexpr int32_t INV_SCALE_Q16 = (65536 * (((88 - 2) * 128) / 6)) / (N_LEVELS_QGAIN - 1);
constexpr int SHELL_LEN = 16;

struct NlsfCb {
    int nVectors, order;
    int16_t quantStepSize_Q16;
    const uint8_t* CB1_NLSF_Q8;
    const int16_t* CB1_Wght_Q9;
    const uint8_t* CB1_iCDF;
    const uint8_t* pred_Q8;
    const uint8_t* ec_sel;
    const uint8_t* ec_iCDF;
    const int16_t* deltaMin_Q15;
};
const NlsfCb kCbNbMb = {32, 10, 11796, kNLSF_CB1_NB_MB_Q8, kNLSF_CB1_Wght_Q9, kNLSF_CB1_iCDF_NB_MB, kNLSF_PRED_NB_MB_Q8,
                        kNLSF_CB2_SELECT_NB_MB, kNLSF_CB2_iCDF_NB_MB, kNLSF_DELTA_MIN_NB_MB_Q15};
const NlsfCb kCbWb = {32, 16, 9830, kNLSF_CB1_WB_Q8, kNLSF_CB1_WB_Wght_Q9, kNLSF_CB1_iCDF_WB, kNLSF_PRED_WB_Q8,
                      kNLSF_CB2_SELECT_WB, kNLSF_CB2_iCDF_WB, kNLSF_DELTA_MIN_WB_Q15};
const uint8_t* const kLtpGainIcdf[3] = {kLTP_gain_iCDF_0, kLTP_gain_iCDF_1, kLTP_gain_iCDF_2};
const int8_t* const kLtpVq[3] = {kLTP_gain_vq_0, kLTP_gain_vq_1, kLTP_gain_vq_2};

// ------------------------------------------------------------ reamostrador (8/12/16 kHz → 48 kHz)
struct Resampler {
    int32_t sIIR[6];
    int16_t sFIR[8];
    int16_t delayBuf[48];
    int batchSize = 0, Fs_in_kHz = 0, Fs_out_kHz = 0, inputDelay = 0;
    int32_t invRatio_Q16 = 0;

    void init(int fsIn, int fsOut) {
        memset(sIIR, 0, sizeof(sIIR));
        memset(sFIR, 0, sizeof(sFIR));
        memset(delayBuf, 0, sizeof(delayBuf));
        static const int8_t delayTo48[3] = {0, 4, 7};     // 8, 12, 16 kHz
        inputDelay = delayTo48[fsIn == 8000 ? 0 : fsIn == 12000 ? 1 : 2];
        Fs_in_kHz = fsIn / 1000;
        Fs_out_kHz = fsOut / 1000;
        batchSize = Fs_in_kHz * 10;
        const int up2x = 1;
        invRatio_Q16 = (int32_t)((uint32_t)(((int32_t)((uint32_t)fsIn << (14 + up2x))) / fsOut) << 2);
        while (SMULWW(invRatio_Q16, fsOut) < (fsIn << up2x)) invRatio_Q16++;
    }
    static void up2HQ(int32_t* S, int16_t* out, const int16_t* in, int len) {
        for (int k = 0; k < len; k++) {
            int32_t in32 = SHL(in[k], 10);
            int32_t Y = in32 - S[0];
            int32_t X = SMULWB(Y, kresampler_up2_hq_0[0]);
            int32_t out1 = S[0] + X;
            S[0] = in32 + X;
            Y = out1 - S[1];
            X = SMULWB(Y, kresampler_up2_hq_0[1]);
            int32_t out2 = S[1] + X;
            S[1] = out1 + X;
            Y = out2 - S[2];
            X = SMLAWB(Y, Y, kresampler_up2_hq_0[2]);
            out1 = S[2] + X;
            S[2] = out2 + X;
            out[2 * k] = (int16_t)SAT16(RSHIFT_ROUND(out1, 10));
            Y = in32 - S[3];
            X = SMULWB(Y, kresampler_up2_hq_1[0]);
            out1 = S[3] + X;
            S[3] = in32 + X;
            Y = out1 - S[4];
            X = SMULWB(Y, kresampler_up2_hq_1[1]);
            out2 = S[4] + X;
            S[4] = out1 + X;
            Y = out2 - S[5];
            X = SMLAWB(Y, Y, kresampler_up2_hq_1[2]);
            out1 = S[5] + X;
            S[5] = out2 + X;
            out[2 * k + 1] = (int16_t)SAT16(RSHIFT_ROUND(out1, 10));
        }
    }
    int16_t* interpol(int16_t* out, const int16_t* buf, int32_t maxIndex_Q16, int32_t inc_Q16) {
        for (int32_t idx = 0; idx < maxIndex_Q16; idx += inc_Q16) {
            int ti = SMULWB(idx & 0xFFFF, 12);
            const int16_t* b = &buf[idx >> 16];
            const int16_t* c0 = &kresampler_frac_FIR_12[ti * 4];
            const int16_t* c1 = &kresampler_frac_FIR_12[(11 - ti) * 4];
            int32_t r = SMULBB(b[0], c0[0]);
            r = SMLABB(r, b[1], c0[1]);
            r = SMLABB(r, b[2], c0[2]);
            r = SMLABB(r, b[3], c0[3]);
            r = SMLABB(r, b[4], c1[3]);
            r = SMLABB(r, b[5], c1[2]);
            r = SMLABB(r, b[6], c1[1]);
            r = SMLABB(r, b[7], c1[0]);
            *out++ = (int16_t)SAT16(RSHIFT_ROUND(r, 15));
        }
        return out;
    }
    void iirFir(int16_t* out, const int16_t* in, int inLen) {
        int16_t buf[2 * 160 + 8];
        memcpy(buf, sFIR, sizeof(sFIR));
        int nIn = 0;
        while (true) {
            nIn = std::min(inLen, batchSize);
            up2HQ(sIIR, &buf[8], in, nIn);
            out = interpol(out, buf, (int32_t)nIn << 17, invRatio_Q16);
            in += nIn;
            inLen -= nIn;
            if (inLen > 0) memcpy(buf, &buf[nIn << 1], 8 * sizeof(int16_t));
            else break;
        }
        memcpy(sFIR, &buf[nIn << 1], 8 * sizeof(int16_t));
    }
    void process(int16_t* out, const int16_t* in, int inLen) {
        int n = Fs_in_kHz - inputDelay;
        memcpy(&delayBuf[inputDelay], in, n * sizeof(int16_t));
        iirFir(out, delayBuf, Fs_in_kHz);
        iirFir(&out[Fs_out_kHz], &in[n], inLen - Fs_in_kHz);
        memcpy(delayBuf, &in[inLen - inputDelay], inputDelay * sizeof(int16_t));
    }
};

// ------------------------------------------------------------ estado por canal
struct Indices {
    int8_t GainsIndices[MAX_NB_SUBFR], LTPIndex[MAX_NB_SUBFR], NLSFIndices[MAX_LPC_ORDER + 1];
    int16_t lagIndex;
    int8_t contourIndex, signalType, quantOffsetType, NLSFInterpCoef_Q2, PERIndex, LTP_scaleIndex, Seed;
};
struct DecCtrl {
    int pitchL[MAX_NB_SUBFR];
    int32_t Gains_Q16[MAX_NB_SUBFR];
    int16_t PredCoef_Q12[2][MAX_LPC_ORDER];
    int16_t LTPCoef_Q14[LTP_ORDER * MAX_NB_SUBFR];
    int LTP_scale_Q14;
};

struct Channel {
    int32_t prev_gain_Q16;
    int32_t exc_Q14[MAX_FRAME_LENGTH];
    int32_t sLPC_Q14_buf[MAX_LPC_ORDER];
    int16_t outBuf[MAX_FRAME_LENGTH + 2 * MAX_SUB_FRAME_LENGTH];
    int lagPrev;
    int8_t LastGainIndex;
    int fs_kHz, fs_API_hz, nb_subfr, frame_length, subfr_length, ltp_mem_length, LPC_order;
    int16_t prevNLSF_Q15[MAX_LPC_ORDER];
    int first_frame_after_reset;
    const uint8_t* pitch_lag_low_bits_iCDF;
    const uint8_t* pitch_contour_iCDF;
    int nFramesDecoded, nFramesPerPacket, ec_prevSignalType;
    int16_t ec_prevLagIndex;
    int VAD_flags[3], LBRR_flag, LBRR_flags[3];
    Resampler resampler;
    const NlsfCb* cb;
    Indices indices;
    int lossCnt, prevSignalType;

    void reset() {
        memset((void*)this, 0, sizeof(*this));
        first_frame_after_reset = 1;
        prev_gain_Q16 = 65536;
    }
    void setFs(int fsKHz, int fsApi) {
        subfr_length = 5 * fsKHz;
        int frameLength = nb_subfr * subfr_length;
        if (fs_kHz != fsKHz || fs_API_hz != fsApi) {
            resampler.init(fsKHz * 1000, fsApi);
            fs_API_hz = fsApi;
        }
        if (fs_kHz != fsKHz || frameLength != frame_length) {
            if (fsKHz == 8) pitch_contour_iCDF = nb_subfr == 4 ? kpitch_contour_NB_iCDF : kpitch_contour_10_ms_NB_iCDF;
            else pitch_contour_iCDF = nb_subfr == 4 ? kpitch_contour_iCDF : kpitch_contour_10_ms_iCDF;
            if (fs_kHz != fsKHz) {
                ltp_mem_length = 20 * fsKHz;
                if (fsKHz == 8 || fsKHz == 12) { LPC_order = 10; cb = &kCbNbMb; }
                else { LPC_order = 16; cb = &kCbWb; }
                pitch_lag_low_bits_iCDF = fsKHz == 16 ? kuniform8_iCDF : fsKHz == 12 ? kuniform6_iCDF : kuniform4_iCDF;
                first_frame_after_reset = 1;
                lagPrev = 100;
                LastGainIndex = 10;
                prevSignalType = TYPE_NO_VOICE_ACTIVITY;
                memset(outBuf, 0, sizeof(outBuf));
                memset(sLPC_Q14_buf, 0, sizeof(sLPC_Q14_buf));
            }
            fs_kHz = fsKHz;
            frame_length = frameLength;
        }
    }
};

// ------------------------------------------------------------ decodificação de índices e pulsos
void nlsfUnpack(int16_t* ec_ix, uint8_t* pred_Q8, const NlsfCb* cb, int cb1) {
    const uint8_t* sel = &cb->ec_sel[cb1 * cb->order / 2];
    for (int i = 0; i < cb->order; i += 2) {
        uint8_t e = *sel++;
        ec_ix[i] = (int16_t)(((e >> 1) & 7) * (2 * NLSF_QUANT_MAX_AMPLITUDE + 1));
        pred_Q8[i] = cb->pred_Q8[i + (e & 1) * (cb->order - 1)];
        ec_ix[i + 1] = (int16_t)(((e >> 5) & 7) * (2 * NLSF_QUANT_MAX_AMPLITUDE + 1));
        pred_Q8[i + 1] = cb->pred_Q8[i + ((e >> 4) & 1) * (cb->order - 1) + 1];
    }
}

void decodeIndices(Channel& d, RangeDecoder& ec, int frameIndex, int decodeLBRR, int condCoding) {
    Indices& ix = d.indices;
    int Ix;
    if (decodeLBRR || d.VAD_flags[frameIndex]) Ix = ec.icdf(ktype_offset_VAD_iCDF, 8) + 2;
    else Ix = ec.icdf(ktype_offset_no_VAD_iCDF, 8);
    ix.signalType = (int8_t)(Ix >> 1);
    ix.quantOffsetType = (int8_t)(Ix & 1);
    if (condCoding == CODE_CONDITIONALLY) {
        ix.GainsIndices[0] = (int8_t)ec.icdf(kdelta_gain_iCDF, 8);
    } else {
        ix.GainsIndices[0] = (int8_t)(ec.icdf(&kgain_iCDF[ix.signalType * 8], 8) << 3);
        ix.GainsIndices[0] += (int8_t)ec.icdf(kuniform8_iCDF, 8);
    }
    for (int i = 1; i < d.nb_subfr; i++) ix.GainsIndices[i] = (int8_t)ec.icdf(kdelta_gain_iCDF, 8);

    ix.NLSFIndices[0] = (int8_t)ec.icdf(&d.cb->CB1_iCDF[(ix.signalType >> 1) * d.cb->nVectors], 8);
    int16_t ec_ix[MAX_LPC_ORDER];
    uint8_t pred_Q8[MAX_LPC_ORDER];
    nlsfUnpack(ec_ix, pred_Q8, d.cb, ix.NLSFIndices[0]);
    for (int i = 0; i < d.cb->order; i++) {
        Ix = ec.icdf(&d.cb->ec_iCDF[ec_ix[i]], 8);
        if (Ix == 0) Ix -= ec.icdf(kNLSF_EXT_iCDF, 8);
        else if (Ix == 2 * NLSF_QUANT_MAX_AMPLITUDE) Ix += ec.icdf(kNLSF_EXT_iCDF, 8);
        ix.NLSFIndices[i + 1] = (int8_t)(Ix - NLSF_QUANT_MAX_AMPLITUDE);
    }
    ix.NLSFInterpCoef_Q2 = d.nb_subfr == MAX_NB_SUBFR ? (int8_t)ec.icdf(kNLSF_interpolation_factor_iCDF, 8) : 4;

    if (ix.signalType == TYPE_VOICED) {
        int absolute = 1;
        if (condCoding == CODE_CONDITIONALLY && d.ec_prevSignalType == TYPE_VOICED) {
            int delta = ec.icdf(kpitch_delta_iCDF, 8);
            if (delta > 0) {
                ix.lagIndex = (int16_t)(d.ec_prevLagIndex + delta - 9);
                absolute = 0;
            }
        }
        if (absolute) {
            ix.lagIndex = (int16_t)(ec.icdf(kpitch_lag_iCDF, 8) * (d.fs_kHz >> 1));
            ix.lagIndex += (int16_t)ec.icdf(d.pitch_lag_low_bits_iCDF, 8);
        }
        d.ec_prevLagIndex = ix.lagIndex;
        ix.contourIndex = (int8_t)ec.icdf(d.pitch_contour_iCDF, 8);
        ix.PERIndex = (int8_t)ec.icdf(kLTP_per_index_iCDF, 8);
        for (int k = 0; k < d.nb_subfr; k++) ix.LTPIndex[k] = (int8_t)ec.icdf(kLtpGainIcdf[ix.PERIndex], 8);
        ix.LTP_scaleIndex = condCoding == CODE_INDEPENDENTLY ? (int8_t)ec.icdf(kLTPscale_iCDF, 8) : 0;
    }
    d.ec_prevSignalType = ix.signalType;
    ix.Seed = (int8_t)ec.icdf(kuniform4_iCDF, 8);
}

void decodeSplit(int16_t* c1, int16_t* c2, RangeDecoder& ec, int p, const uint8_t* table) {
    if (p > 0) {
        c1[0] = (int16_t)ec.icdf(&table[kshell_code_table_offsets[p]], 8);
        c2[0] = (int16_t)(p - c1[0]);
    } else {
        c1[0] = c2[0] = 0;
    }
}

void shellDecoder(int16_t* p0, RangeDecoder& ec, int p4) {
    int16_t p3[2], p2[4], p1[8];
    decodeSplit(&p3[0], &p3[1], ec, p4, kshell_code_table3);
    decodeSplit(&p2[0], &p2[1], ec, p3[0], kshell_code_table2);
    decodeSplit(&p1[0], &p1[1], ec, p2[0], kshell_code_table1);
    decodeSplit(&p0[0], &p0[1], ec, p1[0], kshell_code_table0);
    decodeSplit(&p0[2], &p0[3], ec, p1[1], kshell_code_table0);
    decodeSplit(&p1[2], &p1[3], ec, p2[1], kshell_code_table1);
    decodeSplit(&p0[4], &p0[5], ec, p1[2], kshell_code_table0);
    decodeSplit(&p0[6], &p0[7], ec, p1[3], kshell_code_table0);
    decodeSplit(&p2[2], &p2[3], ec, p3[1], kshell_code_table2);
    decodeSplit(&p1[4], &p1[5], ec, p2[2], kshell_code_table1);
    decodeSplit(&p0[8], &p0[9], ec, p1[4], kshell_code_table0);
    decodeSplit(&p0[10], &p0[11], ec, p1[5], kshell_code_table0);
    decodeSplit(&p1[6], &p1[7], ec, p2[3], kshell_code_table1);
    decodeSplit(&p0[12], &p0[13], ec, p1[6], kshell_code_table0);
    decodeSplit(&p0[14], &p0[15], ec, p1[7], kshell_code_table0);
}

void decodePulses(RangeDecoder& ec, int16_t* pulses, int signalType, int quantOffsetType, int frameLength) {
    int sum[20], nLs[20];
    int rate = ec.icdf(&krate_levels_iCDF[(signalType >> 1) * 9], 8);
    int iter = frameLength >> 4;
    if (iter * SHELL_LEN < frameLength) iter++;
    const uint8_t* cdf = &kpulses_per_block_iCDF[rate * 18];
    for (int i = 0; i < iter; i++) {
        nLs[i] = 0;
        sum[i] = ec.icdf(cdf, 8);
        while (sum[i] == 17) {
            nLs[i]++;
            sum[i] = ec.icdf(&kpulses_per_block_iCDF[9 * 18] + (nLs[i] == 10), 8);
        }
    }
    for (int i = 0; i < iter; i++) {
        if (sum[i] > 0) shellDecoder(&pulses[i * SHELL_LEN], ec, sum[i]);
        else memset(&pulses[i * SHELL_LEN], 0, SHELL_LEN * sizeof(int16_t));
    }
    for (int i = 0; i < iter; i++) {
        if (nLs[i] > 0) {
            int16_t* p = &pulses[i * SHELL_LEN];
            for (int k = 0; k < SHELL_LEN; k++) {
                int a = p[k];
                for (int j = 0; j < nLs[i]; j++) a = (a << 1) + ec.icdf(klsb_iCDF, 8);
                p[k] = (int16_t)a;
            }
            sum[i] |= nLs[i] << 5;
        }
    }
    // sinais
    uint8_t icdf[2] = {0, 0};
    const uint8_t* icdfPtr = &ksign_iCDF[7 * (quantOffsetType + (signalType << 1))];
    int len = (frameLength + SHELL_LEN / 2) >> 4;
    int16_t* q = pulses;
    for (int i = 0; i < len; i++) {
        int p = sum[i];
        if (p > 0) {
            icdf[0] = icdfPtr[std::min(p & 0x1F, 6)];
            for (int j = 0; j < SHELL_LEN; j++)
                if (q[j] > 0) q[j] = (int16_t)(q[j] * ((ec.icdf(icdf, 8) << 1) - 1));
        }
        q += SHELL_LEN;
    }
}

// ------------------------------------------------------------ parâmetros
void gainsDequant(int32_t* gain_Q16, const int8_t* ind, int8_t* prev_ind, int conditional, int nb_subfr) {
    for (int k = 0; k < nb_subfr; k++) {
        if (k == 0 && conditional == 0) {
            *prev_ind = (int8_t)std::max<int>(ind[k], *prev_ind - 16);
        } else {
            int t = ind[k] + MIN_DELTA_GAIN_QUANT;
            int thr = 2 * MAX_DELTA_GAIN_QUANT - N_LEVELS_QGAIN + *prev_ind;
            if (t > thr) *prev_ind = (int8_t)(*prev_ind + 2 * t - thr);
            else *prev_ind = (int8_t)(*prev_ind + t);
        }
        *prev_ind = (int8_t)LIMIT(*prev_ind, 0, N_LEVELS_QGAIN - 1);
        gain_Q16[k] = log2lin(std::min<int32_t>(SMULWB(INV_SCALE_Q16, *prev_ind) + GAIN_OFFSET, 3967));
    }
}

void nlsfStabilize(int16_t* NLSF, const int16_t* dMin, int L) {
    int loops;
    for (loops = 0; loops < 20; loops++) {
        int32_t minDiff = NLSF[0] - dMin[0];
        int I = 0;
        for (int i = 1; i <= L - 1; i++) {
            int32_t diff = NLSF[i] - (NLSF[i - 1] + dMin[i]);
            if (diff < minDiff) { minDiff = diff; I = i; }
        }
        int32_t diff = (1 << 15) - (NLSF[L - 1] + dMin[L]);
        if (diff < minDiff) { minDiff = diff; I = L; }
        if (minDiff >= 0) return;
        if (I == 0) NLSF[0] = dMin[0];
        else if (I == L) NLSF[L - 1] = (int16_t)((1 << 15) - dMin[L]);
        else {
            int32_t minCenter = 0;
            for (int k = 0; k < I; k++) minCenter += dMin[k];
            minCenter += dMin[I] >> 1;
            int32_t maxCenter = 1 << 15;
            for (int k = L; k > I; k--) maxCenter -= dMin[k];
            maxCenter -= dMin[I] >> 1;
            int16_t center = (int16_t)LIMIT(RSHIFT_ROUND((int32_t)NLSF[I - 1] + NLSF[I], 1), minCenter, maxCenter);
            NLSF[I - 1] = (int16_t)(center - (dMin[I] >> 1));
            NLSF[I] = (int16_t)(NLSF[I - 1] + dMin[I]);
        }
    }
    // último recurso
    for (int i = 1; i < L; i++) {
        int16_t v = NLSF[i];
        int j;
        for (j = i - 1; j >= 0 && v < NLSF[j]; j--) NLSF[j + 1] = NLSF[j];
        NLSF[j + 1] = v;
    }
    NLSF[0] = (int16_t)std::max<int>(NLSF[0], dMin[0]);
    for (int i = 1; i < L; i++) NLSF[i] = (int16_t)std::max<int>(NLSF[i], ADD_SAT16(NLSF[i - 1], dMin[i]));
    NLSF[L - 1] = (int16_t)std::min<int>(NLSF[L - 1], (1 << 15) - dMin[L]);
    for (int i = L - 2; i >= 0; i--) NLSF[i] = (int16_t)std::min<int>(NLSF[i], NLSF[i + 1] - dMin[i + 1]);
}

void nlsfDecode(int16_t* NLSF_Q15, const int8_t* idx, const NlsfCb* cb) {
    uint8_t pred_Q8[MAX_LPC_ORDER];
    int16_t ec_ix[MAX_LPC_ORDER], res_Q10[MAX_LPC_ORDER];
    nlsfUnpack(ec_ix, pred_Q8, cb, idx[0]);
    // desquantização do resíduo
    int out_Q10 = 0;
    for (int i = cb->order - 1; i >= 0; i--) {
        int pred_Q10 = SMULBB(out_Q10, (int16_t)pred_Q8[i]) >> 8;
        out_Q10 = idx[1 + i] * 1024;
        if (out_Q10 > 0) out_Q10 = (int16_t)(out_Q10 - 102);
        else if (out_Q10 < 0) out_Q10 = (int16_t)(out_Q10 + 102);
        out_Q10 = SMLAWB(pred_Q10, out_Q10, cb->quantStepSize_Q16);
        res_Q10[i] = (int16_t)out_Q10;
    }
    const uint8_t* el = &cb->CB1_NLSF_Q8[idx[0] * cb->order];
    const int16_t* w = &cb->CB1_Wght_Q9[idx[0] * cb->order];
    for (int i = 0; i < cb->order; i++) {
        int32_t t = ((int32_t)res_Q10[i] * 16384) / w[i] + ((int32_t)(int16_t)el[i] << 7);
        NLSF_Q15[i] = (int16_t)LIMIT(t, 0, 32767);
    }
    nlsfStabilize(NLSF_Q15, cb->deltaMin_Q15, cb->order);
}

void bwexpander32(int32_t* ar, int d, int32_t chirp_Q16) {
    int32_t cm1 = chirp_Q16 - 65536;
    for (int i = 0; i < d - 1; i++) {
        ar[i] = SMULWW(chirp_Q16, ar[i]);
        chirp_Q16 += RSHIFT_ROUND(chirp_Q16 * cm1, 16);
    }
    ar[d - 1] = SMULWW(chirp_Q16, ar[d - 1]);
}

void lpcFit(int16_t* a_QOUT, int32_t* a_QIN, int QOUT, int QIN, int d) {
    int i, idx = 0;
    for (i = 0; i < 10; i++) {
        int32_t maxabs = 0;
        for (int k = 0; k < d; k++) {
            int32_t a = ABS(a_QIN[k]);
            if (a > maxabs) { maxabs = a; idx = k; }
        }
        maxabs = RSHIFT_ROUND(maxabs, QIN - QOUT);
        if (maxabs > 32767) {
            maxabs = std::min<int32_t>(maxabs, 163838);
            int32_t chirp = 65470 - (int32_t)(((uint32_t)(maxabs - 32767) << 14) / (uint32_t)((maxabs * (idx + 1)) >> 2));
            bwexpander32(a_QIN, d, chirp);
        } else break;
    }
    if (i == 10) {
        for (int k = 0; k < d; k++) {
            a_QOUT[k] = (int16_t)SAT16(RSHIFT_ROUND(a_QIN[k], QIN - QOUT));
            a_QIN[k] = SHL(a_QOUT[k], QIN - QOUT);
        }
    } else {
        for (int k = 0; k < d; k++) a_QOUT[k] = (int16_t)RSHIFT_ROUND(a_QIN[k], QIN - QOUT);
    }
}

int32_t lpcInversePredGain(const int16_t* A_Q12, int order) {
    constexpr int QA = 24;
    constexpr int32_t A_LIMIT = (int32_t)(0.99975 * (1 << QA) + 0.5);
    constexpr int32_t MIN_INV_GAIN = (int32_t)(1.0 / 1e4 * (1 << 30) + 0.5);
    int32_t A[MAX_LPC_ORDER];
    int32_t dc = 0;
    for (int k = 0; k < order; k++) { dc += A_Q12[k]; A[k] = SHL(A_Q12[k], QA - 12); }
    if (dc >= 4096) return 0;
    int32_t invGain = 1 << 30;
    int k;
    for (k = order - 1; k > 0; k--) {
        if (A[k] > A_LIMIT || A[k] < -A_LIMIT) return 0;
        int32_t rc_Q31 = -(int32_t)((uint32_t)A[k] << (31 - QA));
        int32_t rc1_Q30 = (1 << 30) - SMMUL(rc_Q31, rc_Q31);
        invGain = (int32_t)((uint32_t)SMMUL(invGain, rc1_Q30) << 2);
        if (invGain < MIN_INV_GAIN) return 0;
        int mult2Q = 32 - CLZ32(ABS(rc1_Q30));
        int32_t rc2 = INVERSE32_varQ(rc1_Q30, mult2Q + 30);
        for (int n = 0; n < (k + 1) >> 1; n++) {
            int32_t t1 = A[n], t2 = A[k - n - 1];
            int64_t v = RSHIFT_ROUND64((int64_t)SUB_SAT32(t1, MUL32_FRAC_Q(t2, rc_Q31, 31)) * rc2, mult2Q);
            if (v > INT32_MAX || v < INT32_MIN) return 0;
            A[n] = (int32_t)v;
            v = RSHIFT_ROUND64((int64_t)SUB_SAT32(t2, MUL32_FRAC_Q(t1, rc_Q31, 31)) * rc2, mult2Q);
            if (v > INT32_MAX || v < INT32_MIN) return 0;
            A[k - n - 1] = (int32_t)v;
        }
    }
    if (A[k] > A_LIMIT || A[k] < -A_LIMIT) return 0;
    int32_t rc_Q31 = -(int32_t)((uint32_t)A[0] << (31 - QA));
    int32_t rc1_Q30 = (1 << 30) - SMMUL(rc_Q31, rc_Q31);
    invGain = (int32_t)((uint32_t)SMMUL(invGain, rc1_Q30) << 2);
    if (invGain < MIN_INV_GAIN) return 0;
    return invGain;
}

void nlsf2aFindPoly(int32_t* out, const int32_t* cLSF, int dd) {
    constexpr int QA = 16;
    out[0] = 1 << QA;
    out[1] = -cLSF[0];
    for (int k = 1; k < dd; k++) {
        int32_t f = cLSF[2 * k];
        out[k + 1] = SHL(out[k - 1], 1) - (int32_t)RSHIFT_ROUND64((int64_t)f * out[k], QA);
        for (int n = k; n > 1; n--) out[n] += out[n - 2] - (int32_t)RSHIFT_ROUND64((int64_t)f * out[n - 1], QA);
        out[1] -= f;
    }
}

void nlsf2a(int16_t* a_Q12, const int16_t* NLSF, int d) {
    constexpr int QA = 16;
    static const uint8_t ord16[16] = {0, 15, 8, 7, 4, 11, 12, 3, 2, 13, 10, 5, 6, 9, 14, 1};
    static const uint8_t ord10[10] = {0, 9, 6, 3, 4, 5, 8, 1, 2, 7};
    const uint8_t* ord = d == 16 ? ord16 : ord10;
    int32_t cosLSF[MAX_LPC_ORDER] = {}, P[MAX_LPC_ORDER / 2 + 1], Q[MAX_LPC_ORDER / 2 + 1], a32[MAX_LPC_ORDER];
    for (int k = 0; k < d; k++) {
        int32_t fi = NLSF[k] >> 8;
        int32_t ff = NLSF[k] - (fi << 8);
        int32_t c = kLSFCosTab_FIX_Q12[fi];
        int32_t delta = kLSFCosTab_FIX_Q12[fi + 1] - c;
        cosLSF[ord[k]] = RSHIFT_ROUND(SHL(c, 8) + delta * ff, 20 - QA);
    }
    int dd = d >> 1;
    nlsf2aFindPoly(P, &cosLSF[0], dd);
    nlsf2aFindPoly(Q, &cosLSF[1], dd);
    for (int k = 0; k < dd; k++) {
        int32_t Pt = P[k + 1] + P[k];
        int32_t Qt = Q[k + 1] - Q[k];
        a32[k] = -Qt - Pt;
        a32[d - k - 1] = Qt - Pt;
    }
    lpcFit(a_Q12, a32, 12, QA + 1, d);
    for (int i = 0; lpcInversePredGain(a_Q12, d) == 0 && i < 16; i++) {
        bwexpander32(a32, d, 65536 - (2 << i));
        for (int k = 0; k < d; k++) a_Q12[k] = (int16_t)RSHIFT_ROUND(a32[k], QA + 1 - 12);
    }
}

void decodePitch(int lagIndex, int contourIndex, int* lags, int fsKHz, int nb_subfr) {
    const int8_t* cbk;
    int size;
    if (fsKHz == 8) {
        if (nb_subfr == 4) { cbk = kCB_lags_stage2; size = 11; }
        else { cbk = kCB_lags_stage2_10_ms; size = 3; }
    } else {
        if (nb_subfr == 4) { cbk = kCB_lags_stage3; size = 34; }
        else { cbk = kCB_lags_stage3_10_ms; size = 12; }
    }
    int minLag = 2 * fsKHz, maxLag = 18 * fsKHz;
    int lag = minLag + lagIndex;
    for (int k = 0; k < nb_subfr; k++) lags[k] = LIMIT(lag + cbk[k * size + contourIndex], minLag, maxLag);
}

void decodeParameters(Channel& d, DecCtrl& c, int condCoding) {
    int16_t nlsf[MAX_LPC_ORDER], nlsf0[MAX_LPC_ORDER];
    gainsDequant(c.Gains_Q16, d.indices.GainsIndices, &d.LastGainIndex, condCoding == CODE_CONDITIONALLY, d.nb_subfr);
    nlsfDecode(nlsf, d.indices.NLSFIndices, d.cb);
    nlsf2a(c.PredCoef_Q12[1], nlsf, d.LPC_order);
    if (d.first_frame_after_reset == 1) d.indices.NLSFInterpCoef_Q2 = 4;
    if (d.indices.NLSFInterpCoef_Q2 < 4) {
        for (int i = 0; i < d.LPC_order; i++)
            nlsf0[i] = (int16_t)(d.prevNLSF_Q15[i] + ((d.indices.NLSFInterpCoef_Q2 * (nlsf[i] - d.prevNLSF_Q15[i])) >> 2));
        nlsf2a(c.PredCoef_Q12[0], nlsf0, d.LPC_order);
    } else {
        memcpy(c.PredCoef_Q12[0], c.PredCoef_Q12[1], d.LPC_order * sizeof(int16_t));
    }
    memcpy(d.prevNLSF_Q15, nlsf, d.LPC_order * sizeof(int16_t));
    if (d.indices.signalType == TYPE_VOICED) {
        decodePitch(d.indices.lagIndex, d.indices.contourIndex, c.pitchL, d.fs_kHz, d.nb_subfr);
        const int8_t* cbk = kLtpVq[d.indices.PERIndex];
        for (int k = 0; k < d.nb_subfr; k++) {
            int Ix = d.indices.LTPIndex[k];
            for (int i = 0; i < LTP_ORDER; i++) c.LTPCoef_Q14[k * LTP_ORDER + i] = (int16_t)(cbk[Ix * LTP_ORDER + i] * 128);
        }
        c.LTP_scale_Q14 = kLTPScales_table_Q14[d.indices.LTP_scaleIndex];
    } else {
        memset(c.pitchL, 0, sizeof(c.pitchL));
        memset(c.LTPCoef_Q14, 0, sizeof(c.LTPCoef_Q14));
        d.indices.PERIndex = 0;
        c.LTP_scale_Q14 = 0;
    }
}

// ------------------------------------------------------------ síntese
void lpcAnalysisFilter(int16_t* out, const int16_t* in, const int16_t* B, int len, int d) {
    for (int ix = d; ix < len; ix++) {
        const int16_t* p = &in[ix - 1];
        int32_t acc = SMULBB(p[0], B[0]);
        for (int j = 1; j < d; j++) acc = SMLABB(acc, p[-j], B[j]);
        acc = (int32_t)(((uint32_t)p[1] << 12) - (uint32_t)acc);
        out[ix] = (int16_t)SAT16(RSHIFT_ROUND(acc, 12));
    }
    memset(out, 0, d * sizeof(int16_t));
}

void decodeCore(Channel& d, DecCtrl& c, int16_t* xq, const int16_t* pulses) {
    int16_t sLTP[MAX_FRAME_LENGTH];
    int32_t sLTP_Q15[2 * MAX_FRAME_LENGTH];
    int32_t res_Q14[MAX_SUB_FRAME_LENGTH];
    int32_t sLPC_Q14[MAX_SUB_FRAME_LENGTH + MAX_LPC_ORDER];
    int lag = 0;
    int32_t offset_Q10 = kQuantization_Offsets_Q10[(d.indices.signalType >> 1) * 2 + d.indices.quantOffsetType];
    int interpFlag = d.indices.NLSFInterpCoef_Q2 < 4;
    int32_t seed = d.indices.Seed;
    for (int i = 0; i < d.frame_length; i++) {
        seed = (int32_t)(907633515u + (uint32_t)seed * 196314165u);
        int32_t e = SHL(pulses[i], 14);
        if (e > 0) e -= 80 << 4;
        else if (e < 0) e += 80 << 4;
        e += offset_Q10 << 4;
        if (seed < 0) e = -e;
        d.exc_Q14[i] = e;
        seed = (int32_t)((uint32_t)seed + (uint32_t)(int32_t)pulses[i]);
    }
    memcpy(sLPC_Q14, d.sLPC_Q14_buf, sizeof(d.sLPC_Q14_buf));
    const int32_t* pexc = d.exc_Q14;
    int16_t* pxq = xq;
    int sLTP_buf_idx = d.ltp_mem_length;
    for (int k = 0; k < d.nb_subfr; k++) {
        const int32_t* pres = res_Q14;
        const int16_t* A = c.PredCoef_Q12[k >> 1];
        int16_t* B = &c.LTPCoef_Q14[k * LTP_ORDER];
        int signalType = d.indices.signalType;
        int32_t Gain_Q10 = c.Gains_Q16[k] >> 6;
        int32_t invGain_Q31 = INVERSE32_varQ(c.Gains_Q16[k], 47);
        int32_t gainAdj_Q16;
        if (c.Gains_Q16[k] != d.prev_gain_Q16) {
            gainAdj_Q16 = DIV32_varQ(d.prev_gain_Q16, c.Gains_Q16[k], 16);
            for (int i = 0; i < MAX_LPC_ORDER; i++) sLPC_Q14[i] = SMULWW(gainAdj_Q16, sLPC_Q14[i]);
        } else {
            gainAdj_Q16 = 1 << 16;
        }
        d.prev_gain_Q16 = c.Gains_Q16[k];
        if (signalType == TYPE_VOICED) {
            lag = c.pitchL[k];
            if (k == 0 || (k == 2 && interpFlag)) {
                int start = d.ltp_mem_length - lag - d.LPC_order - LTP_ORDER / 2;
                if (start <= 0) start = 1;   // fluxo inválido: evita ler fora do buffer
                if (k == 2) memcpy(&d.outBuf[d.ltp_mem_length], xq, 2 * d.subfr_length * sizeof(int16_t));
                lpcAnalysisFilter(&sLTP[start], &d.outBuf[start + k * d.subfr_length], A, d.ltp_mem_length - start, d.LPC_order);
                if (k == 0) invGain_Q31 = (int32_t)((uint32_t)SMULWB(invGain_Q31, c.LTP_scale_Q14) << 2);
                for (int i = 0; i < lag + LTP_ORDER / 2 && i < d.ltp_mem_length; i++)
                    sLTP_Q15[sLTP_buf_idx - i - 1] = SMULWB(invGain_Q31, sLTP[d.ltp_mem_length - i - 1]);
            } else if (gainAdj_Q16 != 1 << 16) {
                for (int i = 0; i < lag + LTP_ORDER / 2; i++)
                    sLTP_Q15[sLTP_buf_idx - i - 1] = SMULWW(gainAdj_Q16, sLTP_Q15[sLTP_buf_idx - i - 1]);
            }
            const int32_t* pl = &sLTP_Q15[sLTP_buf_idx - lag + LTP_ORDER / 2];
            for (int i = 0; i < d.subfr_length; i++) {
                int32_t p = 2;
                p = SMLAWB(p, pl[0], B[0]);
                p = SMLAWB(p, pl[-1], B[1]);
                p = SMLAWB(p, pl[-2], B[2]);
                p = SMLAWB(p, pl[-3], B[3]);
                p = SMLAWB(p, pl[-4], B[4]);
                pl++;
                res_Q14[i] = (int32_t)((uint32_t)pexc[i] + ((uint32_t)p << 1));
                sLTP_Q15[sLTP_buf_idx] = (int32_t)((uint32_t)res_Q14[i] << 1);
                sLTP_buf_idx++;
            }
        } else {
            pres = pexc;
        }
        for (int i = 0; i < d.subfr_length; i++) {
            int32_t p = d.LPC_order >> 1;
            for (int j = 0; j < d.LPC_order; j++) p = SMLAWB(p, sLPC_Q14[MAX_LPC_ORDER + i - 1 - j], A[j]);
            sLPC_Q14[MAX_LPC_ORDER + i] = ADD_SAT32(pres[i], LSHIFT_SAT32(p, 4));
            pxq[i] = (int16_t)SAT16(RSHIFT_ROUND(SMULWW(sLPC_Q14[MAX_LPC_ORDER + i], Gain_Q10), 8));
        }
        memcpy(sLPC_Q14, &sLPC_Q14[d.subfr_length], MAX_LPC_ORDER * sizeof(int32_t));
        pexc += d.subfr_length;
        pxq += d.subfr_length;
    }
    memcpy(d.sLPC_Q14_buf, sLPC_Q14, sizeof(d.sLPC_Q14_buf));
}

void decodeFrame(Channel& d, RangeDecoder& ec, int16_t* out, int* pN, int lost, int condCoding) {
    DecCtrl c;
    memset(&c, 0, sizeof(c));
    const int L = d.frame_length;
    if (!lost) {
        int16_t pulses[MAX_FRAME_LENGTH + SHELL_LEN];
        decodeIndices(d, ec, d.nFramesDecoded, 0, condCoding);
        decodePulses(ec, pulses, d.indices.signalType, d.indices.quantOffsetType, L);
        decodeParameters(d, c, condCoding);
        decodeCore(d, c, out, pulses);
        int mv = d.ltp_mem_length - L;
        memmove(d.outBuf, &d.outBuf[L], mv * sizeof(int16_t));
        memcpy(&d.outBuf[mv], out, L * sizeof(int16_t));
        d.lossCnt = 0;
        d.prevSignalType = d.indices.signalType;
        d.first_frame_after_reset = 0;
    } else {
        // perda: silêncio (a ocultação completa não é necessária para arquivos)
        memset(out, 0, L * sizeof(int16_t));
        int mv = d.ltp_mem_length - L;
        memmove(d.outBuf, &d.outBuf[L], mv * sizeof(int16_t));
        memcpy(&d.outBuf[mv], out, L * sizeof(int16_t));
        d.lossCnt++;
    }
    d.lagPrev = c.pitchL[d.nb_subfr - 1];
    *pN = L;
}

void stereoDecodePred(RangeDecoder& ec, int32_t* pred_Q13) {
    int ix[2][3];
    int n = ec.icdf(kstereo_pred_joint_iCDF, 8);
    ix[0][2] = n / 5;
    ix[1][2] = n - 5 * ix[0][2];
    for (n = 0; n < 2; n++) {
        ix[n][0] = ec.icdf(kuniform3_iCDF, 8);
        ix[n][1] = ec.icdf(kuniform5_iCDF, 8);
    }
    for (n = 0; n < 2; n++) {
        ix[n][0] += 3 * ix[n][2];
        int32_t low = kstereo_pred_quant_Q13[ix[n][0]];
        int32_t step = SMULWB(kstereo_pred_quant_Q13[ix[n][0] + 1] - low, 6554);   // 0.5/5 em Q16
        pred_Q13[n] = SMLABB(low, step, 2 * ix[n][1] + 1);
    }
    pred_Q13[0] -= pred_Q13[1];
}

} // namespace

struct SilkDecoder::State {
    Channel ch[2];
    struct { int16_t pred_prev_Q13[2], sMid[2], sSide[2]; } stereo;
    int nChannelsAPI = 0, nChannelsInternal = 0, prevDecodeOnlyMiddle = 0;
};

SilkDecoder::SilkDecoder() : s_(new State) {
    s_->ch[0].reset();
    s_->ch[1].reset();
    memset(&s_->stereo, 0, sizeof(s_->stereo));
}
SilkDecoder::~SilkDecoder() { delete s_; }

void SilkDecoder::reset() {
    s_->ch[0].reset();
    s_->ch[1].reset();
    memset(&s_->stereo, 0, sizeof(s_->stereo));
    s_->prevDecodeOnlyMiddle = 0;
}

static void msToLR(int16_t* predPrev, int16_t* sMid, int16_t* sSide, int16_t* x1, int16_t* x2, const int32_t* pred_Q13,
                   int fsKHz, int frameLength) {
    memcpy(x1, sMid, 2 * sizeof(int16_t));
    memcpy(x2, sSide, 2 * sizeof(int16_t));
    memcpy(sMid, &x1[frameLength], 2 * sizeof(int16_t));
    memcpy(sSide, &x2[frameLength], 2 * sizeof(int16_t));
    int32_t pred0 = predPrev[0], pred1 = predPrev[1];
    int interp = 8 * fsKHz;
    int32_t denom_Q16 = (1 << 16) / interp;
    int32_t delta0 = RSHIFT_ROUND(SMULBB(pred_Q13[0] - predPrev[0], denom_Q16), 16);
    int32_t delta1 = RSHIFT_ROUND(SMULBB(pred_Q13[1] - predPrev[1], denom_Q16), 16);
    for (int n = 0; n < frameLength; n++) {
        if (n < interp) { pred0 += delta0; pred1 += delta1; }
        else if (n == interp) { pred0 = pred_Q13[0]; pred1 = pred_Q13[1]; }
        int32_t sum = SHL(x1[n] + (int32_t)x1[n + 2] + 2 * (int32_t)x1[n + 1], 9);
        sum = SMLAWB(SHL(x2[n + 1], 8), sum, pred0);
        sum = SMLAWB(sum, SHL(x1[n + 1], 11), pred1);
        x2[n + 1] = (int16_t)SAT16(RSHIFT_ROUND(sum, 8));
    }
    predPrev[0] = (int16_t)pred_Q13[0];
    predPrev[1] = (int16_t)pred_Q13[1];
    for (int n = 0; n < frameLength; n++) {
        int32_t sum = x1[n + 1] + (int32_t)x2[n + 1];
        int32_t diff = x1[n + 1] - (int32_t)x2[n + 1];
        x1[n + 1] = (int16_t)SAT16(sum);
        x2[n + 1] = (int16_t)SAT16(diff);
    }
}

int SilkDecoder::decode(RangeDecoder& ec, int lostFlag, int newPacket, int nChInternal, int internalRate, int payloadMs,
                        int nChAPI, int16_t* out, int* nSamplesOut) {
    State& S = *s_;
    Channel* ch = S.ch;
    int decodeOnlyMiddle = 0;
    int32_t MS_pred_Q13[2] = {0, 0};
    if (newPacket)
        for (int n = 0; n < nChInternal; n++) ch[n].nFramesDecoded = 0;
    if (nChInternal > S.nChannelsInternal) ch[1].reset();
    int stereoToMono = nChInternal == 1 && S.nChannelsInternal == 2 && internalRate == 1000 * ch[0].fs_kHz;
    if (ch[0].nFramesDecoded == 0) {
        for (int n = 0; n < nChInternal; n++) {
            switch (payloadMs) {
                case 0: case 10: ch[n].nFramesPerPacket = 1; ch[n].nb_subfr = 2; break;
                case 20: ch[n].nFramesPerPacket = 1; ch[n].nb_subfr = 4; break;
                case 40: ch[n].nFramesPerPacket = 2; ch[n].nb_subfr = 4; break;
                case 60: ch[n].nFramesPerPacket = 3; ch[n].nb_subfr = 4; break;
                default: return -1;
            }
            int fsKHz = (internalRate >> 10) + 1;
            if (fsKHz != 8 && fsKHz != 12 && fsKHz != 16) return -1;
            ch[n].setFs(fsKHz, 48000);
        }
    }
    if (nChAPI == 2 && nChInternal == 2 && (S.nChannelsAPI == 1 || S.nChannelsInternal == 1)) {
        memset(S.stereo.pred_prev_Q13, 0, sizeof(S.stereo.pred_prev_Q13));
        memset(S.stereo.sSide, 0, sizeof(S.stereo.sSide));
        ch[1].resampler = ch[0].resampler;
    }
    S.nChannelsAPI = nChAPI;
    S.nChannelsInternal = nChInternal;

    if (!lostFlag && ch[0].nFramesDecoded == 0) {
        for (int n = 0; n < nChInternal; n++) {
            for (int i = 0; i < ch[n].nFramesPerPacket; i++) ch[n].VAD_flags[i] = ec.bitLogp(1);
            ch[n].LBRR_flag = ec.bitLogp(1);
        }
        for (int n = 0; n < nChInternal; n++) {
            memset(ch[n].LBRR_flags, 0, sizeof(ch[n].LBRR_flags));
            if (ch[n].LBRR_flag) {
                if (ch[n].nFramesPerPacket == 1) ch[n].LBRR_flags[0] = 1;
                else {
                    int sym = ec.icdf(ch[n].nFramesPerPacket == 2 ? kLBRR_flags_2_iCDF : kLBRR_flags_3_iCDF, 8) + 1;
                    for (int i = 0; i < ch[n].nFramesPerPacket; i++) ch[n].LBRR_flags[i] = (sym >> i) & 1;
                }
            }
        }
        // pula os dados LBRR (redundância para perda de pacotes)
        for (int i = 0; i < ch[0].nFramesPerPacket; i++) {
            for (int n = 0; n < nChInternal; n++) {
                if (!ch[n].LBRR_flags[i]) continue;
                int16_t pulses[MAX_FRAME_LENGTH + SHELL_LEN];
                if (nChInternal == 2 && n == 0) {
                    stereoDecodePred(ec, MS_pred_Q13);
                    if (ch[1].LBRR_flags[i] == 0) decodeOnlyMiddle = ec.icdf(kstereo_only_code_mid_iCDF, 8);
                }
                int cond = (i > 0 && ch[n].LBRR_flags[i - 1]) ? CODE_CONDITIONALLY : CODE_INDEPENDENTLY;
                decodeIndices(ch[n], ec, i, 1, cond);
                decodePulses(ec, pulses, ch[n].indices.signalType, ch[n].indices.quantOffsetType, ch[n].frame_length);
            }
        }
    }
    if (nChInternal == 2) {
        if (!lostFlag) {
            stereoDecodePred(ec, MS_pred_Q13);
            if (ch[1].VAD_flags[ch[0].nFramesDecoded] == 0) decodeOnlyMiddle = ec.icdf(kstereo_only_code_mid_iCDF, 8);
            else decodeOnlyMiddle = 0;
        } else {
            for (int n = 0; n < 2; n++) MS_pred_Q13[n] = S.stereo.pred_prev_Q13[n];
        }
    }
    if (nChInternal == 2 && decodeOnlyMiddle == 0 && S.prevDecodeOnlyMiddle == 1) {
        memset(ch[1].outBuf, 0, sizeof(ch[1].outBuf));
        memset(ch[1].sLPC_Q14_buf, 0, sizeof(ch[1].sLPC_Q14_buf));
        ch[1].lagPrev = 100;
        ch[1].LastGainIndex = 10;
        ch[1].prevSignalType = TYPE_NO_VOICE_ACTIVITY;
        ch[1].first_frame_after_reset = 1;
    }
    int16_t tmp[2][MAX_FRAME_LENGTH + 2];
    int hasSide = !lostFlag ? !decodeOnlyMiddle : !S.prevDecodeOnlyMiddle;
    int nDec = 0;
    for (int n = 0; n < nChInternal; n++) {
        if (n == 0 || hasSide) {
            int frameIndex = ch[0].nFramesDecoded - n;
            int cond;
            if (frameIndex <= 0) cond = CODE_INDEPENDENTLY;
            else if (n > 0 && S.prevDecodeOnlyMiddle) cond = CODE_INDEPENDENTLY_NO_LTP_SCALING;
            else cond = CODE_CONDITIONALLY;
            decodeFrame(ch[n], ec, &tmp[n][2], &nDec, lostFlag, cond);
        } else {
            memset(&tmp[n][2], 0, nDec * sizeof(int16_t));
        }
        ch[n].nFramesDecoded++;
    }
    if (nChAPI == 2 && nChInternal == 2) {
        msToLR(S.stereo.pred_prev_Q13, S.stereo.sMid, S.stereo.sSide, tmp[0], tmp[1], MS_pred_Q13, ch[0].fs_kHz, nDec);
    } else {
        memcpy(tmp[0], S.stereo.sMid, 2 * sizeof(int16_t));
        memcpy(S.stereo.sMid, &tmp[0][nDec], 2 * sizeof(int16_t));
    }
    *nSamplesOut = nDec * 48 / ch[0].fs_kHz;
    int16_t res[960];
    for (int n = 0; n < std::min(nChAPI, nChInternal); n++) {
        ch[n].resampler.process(res, &tmp[n][1], nDec);
        for (int i = 0; i < *nSamplesOut; i++) out[n + nChAPI * i] = res[i];
    }
    if (nChAPI == 2 && nChInternal == 1) {
        if (stereoToMono) {
            ch[1].resampler.process(res, &tmp[0][1], nDec);
            for (int i = 0; i < *nSamplesOut; i++) out[1 + 2 * i] = res[i];
        } else {
            for (int i = 0; i < *nSamplesOut; i++) out[1 + 2 * i] = out[2 * i];
        }
    }
    if (lostFlag) {
        for (int i = 0; i < S.nChannelsInternal; i++) S.ch[i].LastGainIndex = 10;
    } else {
        S.prevDecodeOnlyMiddle = decodeOnlyMiddle;
    }
    return 0;
}

} // namespace pm
