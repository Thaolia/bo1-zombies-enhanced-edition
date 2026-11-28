/*
 * WMA v2 decoder for xWMA data, derived from FFmpeg 7.1 (libavcodec/wma.c, wmadec.c)
 * Copyright (c) 2002-2007 The FFmpeg Project
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library (COPYING.LGPLv2.1); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#include "wmav2.h"

#include "wmav2_data.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace wmav2
{
namespace
{

constexpr int kVlcBits = 9;
constexpr int kExpVlcBits = 8;
constexpr int kHgainVlcBits = 9;
constexpr int kMinCacheBits = 25;
constexpr int kFlags2 = 31; // what FFmpeg's xwma demuxer hands the decoder: xWMA carries no extradata
constexpr double kLog2Of10 = 3.32192809488736234787;
constexpr double kPi = 3.14159265358979323846;

enum Phase
{
    kIdle,
    kReservoir,
    kPacketFrames,
};

/** pow(10, i / 16.0) for i in -60..95 */
#include "wmav2_powtab.h"

int Log2(unsigned v)
{
    int n = 0;
    while (v >>= 1)
        ++n;
    return n;
}

double Exp10(double x)
{
    return std::exp2(kLog2Of10 * x);
}

// --- bit reader (FFmpeg's get_bits; bits past the end read as zero, as its padding does) ---

void InitBits(Bits &b, const uint8_t *buf, int sizeBits)
{
    b.buf = buf;
    b.sizeBits = sizeBits < 0 ? 0 : sizeBits;
    b.pos = 0;
}

uint32_t ShowBits(const Bits &b, int n)
{
    if (n == 0)
        return 0;
    const int sizeBytes = (b.sizeBits + 7) >> 3;
    const int byte = b.pos >> 3;
    uint64_t acc = 0;
    for (int i = 0; i < 8; ++i)
    {
        const int at = byte + i;
        acc = (acc << 8) | (at >= 0 && at < sizeBytes ? b.buf[at] : 0u);
    }
    return uint32_t((acc << (b.pos & 7)) >> (64 - n));
}

void SkipBits(Bits &b, int n)
{
    b.pos += n;
}

uint32_t GetBits(Bits &b, int n)
{
    const uint32_t v = ShowBits(b, n);
    b.pos += n;
    return v;
}

int GetBits1(Bits &b)
{
    return int(GetBits(b, 1));
}

int BitsLeft(const Bits &b)
{
    return b.sizeBits - b.pos;
}

// --- VLC (FFmpeg's multi-level tables: a first table of `bits` bits, subtables for longer codes) ---

struct Code
{
    uint32_t bits; // left-aligned remaining code bits
    int len;       // remaining length
    int sym;
};

int BuildLevel(Vlc &vlc, const std::vector<Code> &codes, int nbBits)
{
    const int base = int(vlc.table.size());
    vlc.table.resize(base + (1 << nbBits), Vlc::Elem{0, 0});
    for (const Code &c : codes)
    {
        if (c.len > nbBits)
            continue;
        const uint32_t prefix = c.bits >> (32 - nbBits);
        const uint32_t count = 1u << (nbBits - c.len);
        for (uint32_t j = 0; j < count; ++j)
            vlc.table[base + prefix + j] = Vlc::Elem{c.sym, int8_t(c.len)};
    }
    for (uint32_t prefix = 0; prefix < (1u << nbBits); ++prefix)
    {
        std::vector<Code> sub;
        int maxLen = 0;
        for (const Code &c : codes)
        {
            if (c.len <= nbBits || (c.bits >> (32 - nbBits)) != prefix)
                continue;
            sub.push_back(Code{c.bits << nbBits, c.len - nbBits, c.sym});
            maxLen = std::max(maxLen, c.len - nbBits);
        }
        if (sub.empty())
            continue;
        const int subBits = std::min(maxLen, nbBits);
        const int index = BuildLevel(vlc, sub, subBits);
        vlc.table[base + prefix] = Vlc::Elem{index, int8_t(-subBits)};
    }
    return base;
}

void BuildVlc(Vlc &vlc, int nbBits, int n, const uint8_t *lens, const uint32_t *codes)
{
    std::vector<Code> list;
    for (int i = 0; i < n; ++i)
        if (lens[i])
            list.push_back(Code{codes[i] << (32 - lens[i]), lens[i], i});
    vlc.bits = nbBits;
    vlc.table.clear();
    BuildLevel(vlc, list, nbBits);
}

// ff_vlc_init_from_lengths: codes are given in increasing order by their lengths alone.
void BuildVlcFromLengths(Vlc &vlc, int nbBits, int n, const uint8_t (*symLen)[2], int offset)
{
    std::vector<Code> list;
    uint64_t code = 0;
    for (int i = 0; i < n; ++i)
    {
        const int len = symLen[i][1];
        list.push_back(Code{uint32_t(code), len, symLen[i][0] + offset});
        code += uint64_t(1) << (32 - len);
    }
    vlc.bits = nbBits;
    vlc.table.clear();
    BuildLevel(vlc, list, nbBits);
}

// Returns the symbol, or INT32_MIN for a bit string that is no code (FFmpeg returns -1 there; every caller treats
// it as an error or as a value no table holds).
int ReadVlc(Bits &b, const Vlc &vlc)
{
    int nb = vlc.bits;
    const Vlc::Elem *e = &vlc.table[ShowBits(b, nb)];
    while (e->len < 0)
    {
        SkipBits(b, nb);
        nb = -e->len;
        e = &vlc.table[e->sym + int(ShowBits(b, nb))];
    }
    if (e->len == 0)
        return INT32_MIN;
    SkipBits(b, e->len);
    return e->sym;
}

// --- IMDCT (FFmpeg's former ff_imdct_calc: pre-twiddle, n/4-point complex FFT, post-twiddle, mirror) ---

void Fft(const Setup &s, int bsize, float *re, float *im, int n)
{
    const std::vector<uint16_t> &rev = s.fftRev[bsize];
    for (int i = 0; i < n; ++i)
    {
        const int j = rev[i];
        if (j > i)
        {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    const float *wc = s.fftCos[bsize].data();
    const float *ws = s.fftSin[bsize].data();
    for (int len = 2; len <= n; len <<= 1)
    {
        const int half = len >> 1;
        const int step = n / len;
        for (int i = 0; i < n; i += len)
        {
            for (int k = 0; k < half; ++k)
            {
                const float c = wc[k * step], sn = ws[k * step];
                const int a = i + k, b = a + half;
                const float tr = re[b] * c - im[b] * sn;
                const float ti = re[b] * sn + im[b] * c;
                re[b] = re[a] - tr;
                im[b] = im[a] - ti;
                re[a] += tr;
                im[a] += ti;
            }
        }
    }
}

void Imdct(const Setup &s, int bsize, float *output, const float *input)
{
    const int n = 2 << (s.frameLenBits - bsize); // full transform size: 2 * block_len
    const int n2 = n >> 1, n4 = n >> 2, n8 = n >> 3;
    const float *tcos = s.mdctCos[bsize].data();
    const float *tsin = s.mdctSin[bsize].data();
    float re[kBlockMaxSize / 2], im[kBlockMaxSize / 2];

    const float *in1 = input;
    const float *in2 = input + n2 - 1;
    for (int k = 0; k < n4; ++k)
    {
        re[k] = *in2 * tcos[k] - *in1 * tsin[k];
        im[k] = *in2 * tsin[k] + *in1 * tcos[k];
        in1 += 2;
        in2 -= 2;
    }
    Fft(s, bsize, re, im, n4);

    float *z = output + n4; // imdct_half writes the middle half
    for (int k = 0; k < n8; ++k)
    {
        const int a = n8 - k - 1, b = n8 + k;
        const float r0 = im[a] * tsin[a] - re[a] * tcos[a];
        const float i1 = im[a] * tcos[a] + re[a] * tsin[a];
        const float r1 = im[b] * tsin[b] - re[b] * tcos[b];
        const float i0 = im[b] * tcos[b] + re[b] * tsin[b];
        z[2 * a] = r0;
        z[2 * a + 1] = i0;
        z[2 * b] = r1;
        z[2 * b + 1] = i1;
    }
    for (int k = 0; k < n4; ++k)
    {
        output[k] = -output[n2 - k - 1];
        output[n - k - 1] = output[n2 + k];
    }
}

// --- decoding (wmadec.c) ---

int DecodeExpVlc(Stream &st, int ch)
{
    const Setup &s = *st.setup;
    const float *ptab = pow_tab + 60;
    const uint16_t *ptr = s.exponentBands[s.frameLenBits - st.blockLenBits];
    float *q = st.exponents[ch];
    float *const qEnd = q + st.blockLen;
    float maxScale = 0;
    int lastExp = 36;
    while (q < qEnd)
    {
        const int code = ReadVlc(st.gb, s.expVlc);
        if (code == INT32_MIN)
            return -1;
        // NOTE: this offset is the same as MPEG-4 AAC!
        lastExp += code - 60;
        if (unsigned(lastExp + 60) >= sizeof(pow_tab) / sizeof(pow_tab[0]))
            return -1;
        const float v = ptab[lastExp];
        if (v > maxScale)
            maxScale = v;
        int n = *ptr++;
        if (n > int(qEnd - q))
            return -1;
        while (n-- > 0)
            *q++ = v;
    }
    st.maxExponent[ch] = maxScale;
    return 0;
}

void Window(Stream &st, const float *in, float *out)
{
    const Setup &s = *st.setup;
    int blockLen, bsize, n;

    // left part
    if (st.blockLenBits <= st.prevBlockLenBits)
    {
        blockLen = st.blockLen;
        bsize = s.frameLenBits - st.blockLenBits;
        const float *w = s.windows[bsize].data();
        for (int i = 0; i < blockLen; ++i)
            out[i] = in[i] * w[i] + out[i];
    }
    else
    {
        blockLen = 1 << st.prevBlockLenBits;
        n = (st.blockLen - blockLen) / 2;
        bsize = s.frameLenBits - st.prevBlockLenBits;
        const float *w = s.windows[bsize].data();
        for (int i = 0; i < blockLen; ++i)
            out[n + i] = in[n + i] * w[i] + out[n + i];
        std::memcpy(out + n + blockLen, in + n + blockLen, n * sizeof(float));
    }

    out += st.blockLen;
    in += st.blockLen;

    // right part
    if (st.blockLenBits <= st.nextBlockLenBits)
    {
        blockLen = st.blockLen;
        bsize = s.frameLenBits - st.blockLenBits;
        const float *w = s.windows[bsize].data();
        for (int i = 0; i < blockLen; ++i)
            out[i] = in[i] * w[blockLen - 1 - i];
    }
    else
    {
        blockLen = 1 << st.nextBlockLenBits;
        n = (st.blockLen - blockLen) / 2;
        bsize = s.frameLenBits - st.nextBlockLenBits;
        const float *w = s.windows[bsize].data();
        std::memcpy(out, in, n * sizeof(float));
        for (int i = 0; i < blockLen; ++i)
            out[n + i] = in[n + i] * w[blockLen - 1 - i];
        std::memset(out + n + blockLen, 0, n * sizeof(float));
    }
}

int RunLevelDecode(Bits &gb, const Vlc &vlc, const float *levelTable, const uint16_t *runTable, float *ptr,
                   int numCoefs, int blockLen, int frameLenBits, int coefNbBits)
{
    const unsigned coefMask = unsigned(blockLen) - 1;
    int offset = 0;
    for (; offset < numCoefs; ++offset)
    {
        const int code = ReadVlc(gb, vlc);
        if (code > 1)
        {
            // normal code
            offset += runTable[code];
            const int sign = GetBits1(gb) - 1;
            uint32_t bits;
            std::memcpy(&bits, &levelTable[code], 4);
            bits ^= uint32_t(sign) & 0x80000000u;
            std::memcpy(&ptr[unsigned(offset) & coefMask], &bits, 4);
        }
        else if (code == 1)
        {
            break; // EOB
        }
        else if (code == 0)
        {
            // escape
            const int level = int(GetBits(gb, coefNbBits));
            // NOTE: this is rather suboptimal. reading block_len_bits would be better
            offset += int(GetBits(gb, frameLenBits));
            const int sign = GetBits1(gb) - 1;
            ptr[unsigned(offset) & coefMask] = float((level ^ sign) - sign);
        }
        else
        {
            return -1;
        }
    }
    // NOTE: EOB can be omitted
    if (offset > numCoefs)
        return -1;
    return 0;
}

int TotalGainToBits(int totalGain)
{
    if (totalGain < 15)
        return 13;
    if (totalGain < 32)
        return 12;
    if (totalGain < 40)
        return 11;
    if (totalGain < 45)
        return 10;
    return 9;
}

// @return 0 if OK. 1 if last block of frame. return -1 if unrecoverable error.
int DecodeBlock(Stream &st, Scratch &sc)
{
    const Setup &s = *st.setup;
    const int channels = s.channels;
    int n, v, a, ch, bsize;
    int coefNbBits, totalGain;
    int nbCoefs[kMaxChannels];
    float mdctNorm;

    // compute current block length
    n = Log2(unsigned(s.nbBlockSizes - 1)) + 1;
    if (st.resetBlockLengths)
    {
        st.resetBlockLengths = 0;
        v = int(GetBits(st.gb, n));
        if (v >= s.nbBlockSizes)
            return -1;
        st.prevBlockLenBits = s.frameLenBits - v;
        v = int(GetBits(st.gb, n));
        if (v >= s.nbBlockSizes)
            return -1;
        st.blockLenBits = s.frameLenBits - v;
    }
    else
    {
        // update block lengths
        st.prevBlockLenBits = st.blockLenBits;
        st.blockLenBits = st.nextBlockLenBits;
    }
    v = int(GetBits(st.gb, n));
    if (v >= s.nbBlockSizes)
        return -1;
    st.nextBlockLenBits = s.frameLenBits - v;

    if (s.frameLenBits - st.blockLenBits >= s.nbBlockSizes)
        return -1;

    // now check if the block length is coherent with the frame length
    st.blockLen = 1 << st.blockLenBits;
    if (st.blockPos + st.blockLen > s.frameLen)
        return -1;

    if (channels == 2)
        st.msStereo = uint8_t(GetBits1(st.gb));
    v = 0;
    for (ch = 0; ch < channels; ++ch)
    {
        a = GetBits1(st.gb);
        st.channelCoded[ch] = uint8_t(a);
        v |= a;
    }

    bsize = s.frameLenBits - st.blockLenBits;

    // if no channel coded, no need to go further
    if (v)
    {
        // read total gain and extract corresponding number of bits for coef escape coding
        totalGain = 1;
        for (;;)
        {
            if (BitsLeft(st.gb) < 7)
                return -1;
            a = int(GetBits(st.gb, 7));
            totalGain += a;
            if (a != 127)
                break;
        }

        coefNbBits = TotalGainToBits(totalGain);

        // compute number of coefficients
        n = s.coefsEnd[bsize] - s.coefsStart;
        for (ch = 0; ch < channels; ++ch)
            nbCoefs[ch] = n;

        // complex coding
        if (s.useNoiseCoding)
        {
            for (ch = 0; ch < channels; ++ch)
            {
                if (st.channelCoded[ch])
                {
                    const int nb = s.exponentHighSizes[bsize];
                    for (int i = 0; i < nb; ++i)
                    {
                        a = GetBits1(st.gb);
                        st.highBandCoded[ch][i] = a;
                        // if noise coding, the coefficients are not transmitted
                        if (a)
                            nbCoefs[ch] -= s.exponentHighBands[bsize][i];
                    }
                }
            }
            for (ch = 0; ch < channels; ++ch)
            {
                if (st.channelCoded[ch])
                {
                    const int nb = s.exponentHighSizes[bsize];
                    int val = INT32_MIN;
                    for (int i = 0; i < nb; ++i)
                    {
                        if (st.highBandCoded[ch][i])
                        {
                            if (val == INT32_MIN)
                            {
                                val = int(GetBits(st.gb, 7)) - 19;
                            }
                            else
                            {
                                const int code = ReadVlc(st.gb, s.hgainVlc);
                                if (code == INT32_MIN)
                                    return -1;
                                val += code;
                            }
                            st.highBandValues[ch][i] = val;
                        }
                    }
                }
            }
        }

        // exponents can be reused in short blocks.
        if (st.blockLenBits == s.frameLenBits || GetBits1(st.gb))
        {
            for (ch = 0; ch < channels; ++ch)
            {
                if (st.channelCoded[ch])
                {
                    if (DecodeExpVlc(st, ch) < 0)
                        return -1;
                    st.exponentsBsize[ch] = bsize;
                    st.exponentsInitialized[ch] = 1;
                }
            }
        }

        for (ch = 0; ch < channels; ++ch)
            if (st.channelCoded[ch] && !st.exponentsInitialized[ch])
                return -1;

        // parse spectral coefficients : just RLE encoding
        for (ch = 0; ch < channels; ++ch)
        {
            if (st.channelCoded[ch])
            {
                // special VLC tables are used for ms stereo because there is potentially less energy there
                const int tindex = (ch == 1 && st.msStereo);
                float *ptr = sc.coefs1[ch];
                std::memset(ptr, 0, st.blockLen * sizeof(float));
                if (RunLevelDecode(st.gb, s.coefVlc[tindex], s.levelTable[tindex].data(), s.runTable[tindex].data(),
                                   ptr, nbCoefs[ch], st.blockLen, s.frameLenBits, coefNbBits) < 0)
                    return -1;
            }
        }

        // normalize
        {
            const int n4 = st.blockLen / 2;
            mdctNorm = 1.0f / float(n4);
        }

        // finally compute the MDCT coefficients
        for (ch = 0; ch < channels; ++ch)
        {
            if (!st.channelCoded[ch])
                continue;
            const float *coefs1 = sc.coefs1[ch];
            const float *exponents = st.exponents[ch];
            const int esize = st.exponentsBsize[ch];
            float mult = float(Exp10(totalGain * 0.05) / st.maxExponent[ch]);
            mult *= mdctNorm;
            float *coefs = sc.coefs[ch];
            if (s.useNoiseCoding)
            {
                float mult1 = mult;
                float expPower[kHighBandMaxSize];
                int lastHighBand = 0;
                // very low freqs : noise
                for (int i = 0; i < s.coefsStart; ++i)
                {
                    *coefs++ = s.noiseTable[st.noiseIndex] * exponents[i << bsize >> esize] * mult1;
                    st.noiseIndex = (st.noiseIndex + 1) & (kNoiseTabSize - 1);
                }

                const int n1 = s.exponentHighSizes[bsize];

                // compute power of high bands
                exponents = st.exponents[ch] + (s.highBandStart[bsize] << bsize >> esize);
                for (int j = 0; j < n1; ++j)
                {
                    const int nb = s.exponentHighBands[s.frameLenBits - st.blockLenBits][j];
                    if (st.highBandCoded[ch][j])
                    {
                        float e2 = 0;
                        for (int i = 0; i < nb; ++i)
                        {
                            const float e = exponents[i << bsize >> esize];
                            e2 += e * e;
                        }
                        expPower[j] = e2 / nb;
                        lastHighBand = j;
                    }
                    exponents += nb << bsize >> esize;
                }

                // main freqs and high freqs
                exponents = st.exponents[ch] + (s.coefsStart << bsize >> esize);
                for (int j = -1; j < n1; ++j)
                {
                    int nb;
                    if (j < 0)
                        nb = s.highBandStart[bsize] - s.coefsStart;
                    else
                        nb = s.exponentHighBands[s.frameLenBits - st.blockLenBits][j];
                    if (j >= 0 && st.highBandCoded[ch][j])
                    {
                        // use noise with specified power
                        mult1 = float(std::sqrt(double(expPower[j] / expPower[lastHighBand])));
                        mult1 = float(mult1 * Exp10(st.highBandValues[ch][j] * 0.05));
                        mult1 = mult1 / (st.maxExponent[ch] * s.noiseMult);
                        mult1 *= mdctNorm;
                        for (int i = 0; i < nb; ++i)
                        {
                            const float noise = s.noiseTable[st.noiseIndex];
                            st.noiseIndex = (st.noiseIndex + 1) & (kNoiseTabSize - 1);
                            *coefs++ = noise * exponents[i << bsize >> esize] * mult1;
                        }
                        exponents += nb << bsize >> esize;
                    }
                    else
                    {
                        // coded values + small noise
                        for (int i = 0; i < nb; ++i)
                        {
                            const float noise = s.noiseTable[st.noiseIndex];
                            st.noiseIndex = (st.noiseIndex + 1) & (kNoiseTabSize - 1);
                            *coefs++ = ((*coefs1++) + noise) * exponents[i << bsize >> esize] * mult;
                        }
                        exponents += nb << bsize >> esize;
                    }
                }

                // very high freqs : noise
                const int nb = st.blockLen - s.coefsEnd[bsize];
                mult1 = mult * exponents[(-(1 << bsize)) >> esize];
                for (int i = 0; i < nb; ++i)
                {
                    *coefs++ = s.noiseTable[st.noiseIndex] * mult1;
                    st.noiseIndex = (st.noiseIndex + 1) & (kNoiseTabSize - 1);
                }
            }
            else
            {
                for (int i = 0; i < s.coefsStart; ++i)
                    *coefs++ = 0.0f;
                const int nb = nbCoefs[ch];
                for (int i = 0; i < nb; ++i)
                    *coefs++ = coefs1[i] * exponents[i << bsize >> esize] * mult;
                const int tail = st.blockLen - s.coefsEnd[bsize];
                for (int i = 0; i < tail; ++i)
                    *coefs++ = 0.0f;
            }
        }

        if (st.msStereo && st.channelCoded[1])
        {
            // nominal case for ms stereo: we do it before mdct
            if (!st.channelCoded[0])
            {
                std::memset(sc.coefs[0], 0, sizeof(float) * st.blockLen);
                st.channelCoded[0] = 1;
            }
            for (int i = 0; i < st.blockLen; ++i)
            {
                const float t = sc.coefs[0][i] - sc.coefs[1][i];
                sc.coefs[0][i] += sc.coefs[1][i];
                sc.coefs[1][i] = t;
            }
        }
    }

    // next:
    for (ch = 0; ch < channels; ++ch)
    {
        const int n4 = st.blockLen / 2;
        if (st.channelCoded[ch])
            Imdct(s, bsize, sc.output, sc.coefs[ch]);
        else if (!(st.msStereo && ch == 1))
            std::memset(sc.output, 0, sizeof(sc.output));

        // multiply by the window and add in the frame
        const int index = (s.frameLen / 2) + st.blockPos - n4;
        Window(st, sc.output, &st.frameOut[ch][index]);
    }

    // update block number
    st.blockNum++;
    st.blockPos += st.blockLen;
    return st.blockPos >= s.frameLen ? 1 : 0;
}

// decode a frame of frame_len samples
int DecodeFrame(Stream &st, Scratch &sc, float *const out[kMaxChannels])
{
    const Setup &s = *st.setup;
    st.blockNum = 0;
    st.blockPos = 0;
    for (;;)
    {
        const int ret = DecodeBlock(st, sc);
        if (ret < 0)
            return -1;
        if (ret)
            break;
    }
    for (int ch = 0; ch < s.channels; ++ch)
    {
        // copy current block to output
        std::memcpy(out[ch], st.frameOut[ch], s.frameLen * sizeof(float));
        // prepare for next block
        std::memmove(&st.frameOut[ch][0], &st.frameOut[ch][s.frameLen], s.frameLen * sizeof(float));
    }
    return 0;
}

// wma_decode_superframe up to its first frame: the header, the bit reservoir, where the packet's frames start.
// Leaves the stream in kReservoir, kPacketFrames or (a packet with no frame start, or a bad one) kIdle.
void BeginPacket(Stream &st)
{
    const Setup &s = *st.setup;
    const uint8_t *buf = st.data + size_t(st.nextPacket) * size_t(st.blockAlign);
    const int bufSize = st.blockAlign;
    st.nextPacket++;
    st.packet = buf;
    st.phase = kIdle;

    InitBits(st.gb, buf, bufSize * 8);
    // read super frame header
    SkipBits(st.gb, 4); // super frame index
    int nbFrames = int(GetBits(st.gb, 4)) - (st.lastSuperframeLen <= 0);
    if (nbFrames <= 0)
    {
        const bool isError = nbFrames < 0 || BitsLeft(st.gb) <= 8;
        if (isError || st.lastSuperframeLen + bufSize - 1 > kMaxCodedSuperframeSize)
        {
            st.lastSuperframeLen = 0;
            return;
        }
        uint8_t *q = st.lastSuperframe + st.lastSuperframeLen;
        for (int len = bufSize - 1; len > 0; --len)
            *q++ = uint8_t(GetBits(st.gb, 8));
        std::memset(q, 0, 64);
        st.lastSuperframeLen += 8 * bufSize - 8; // FFmpeg's own arithmetic, kept as is
        return;
    }

    const int bitOffset = int(GetBits(st.gb, s.byteOffsetBits + 3));
    if (bitOffset > BitsLeft(st.gb))
    {
        st.lastSuperframeLen = 0;
        return;
    }

    st.framesLeft = nbFrames;
    if (st.lastSuperframeLen > 0)
    {
        // add bit_offset bits to last frame
        if (st.lastSuperframeLen + ((bitOffset + 7) >> 3) > kMaxCodedSuperframeSize)
        {
            st.lastSuperframeLen = 0;
            return;
        }
        uint8_t *q = st.lastSuperframe + st.lastSuperframeLen;
        int len = bitOffset;
        while (len > 7)
        {
            *q++ = uint8_t(GetBits(st.gb, 8));
            len -= 8;
        }
        if (len > 0)
            *q++ = uint8_t(GetBits(st.gb, len) << (8 - len));
        std::memset(q, 0, 64);
        st.phase = kReservoir;
    }
    else
    {
        st.phase = kPacketFrames;
    }

    st.packetPos = bitOffset + 4 + 4 + s.byteOffsetBits + 3;
    if (st.packetPos >= kMaxCodedSuperframeSize * 8 || st.packetPos > bufSize * 8)
    {
        st.phase = kIdle;
        st.lastSuperframeLen = 0;
        return;
    }
    if (st.phase == kReservoir)
    {
        // this frame is stored in the last superframe and in the current one
        InitBits(st.gb, st.lastSuperframe, st.lastSuperframeLen * 8 + bitOffset);
        if (st.lastBitoffset > 0)
            SkipBits(st.gb, st.lastBitoffset);
    }
}

// The frames of the current packet start here (after its reservoir frame, if any).
void SeekPacketFrames(Stream &st)
{
    const int pos = st.packetPos;
    InitBits(st.gb, st.packet + (pos >> 3), (st.blockAlign - (pos >> 3)) * 8);
    if (pos & 7)
        SkipBits(st.gb, pos & 7);
    st.resetBlockLengths = 1;
    st.phase = kPacketFrames;
}

// we copy the end of the frame in the last frame buffer
bool EndPacket(Stream &st)
{
    int pos = st.gb.pos + (st.packetPos & ~7);
    st.lastBitoffset = pos & 7;
    pos >>= 3;
    const int len = st.blockAlign - pos;
    st.phase = kIdle;
    if (len > kMaxCodedSuperframeSize || len < 0)
    {
        st.lastSuperframeLen = 0;
        return false;
    }
    st.lastSuperframeLen = len;
    std::memcpy(st.lastSuperframe, st.packet + pos, size_t(len));
    return true;
}

void FailPacket(Stream &st)
{
    // when error, we reset the bit reservoir
    st.lastSuperframeLen = 0;
    st.phase = kIdle;
}

int RawFrame(Stream &st, Scratch &sc, float *const out[kMaxChannels])
{
    const Setup &s = *st.setup;
    for (;;)
    {
        if (st.phase == kReservoir)
        {
            const int r = DecodeFrame(st, sc, out);
            if (r < 0)
            {
                FailPacket(st);
                continue;
            }
            st.framesLeft--;
            SeekPacketFrames(st);
            if (st.framesLeft == 0 && !EndPacket(st))
                st.lastSuperframeLen = 0;
            return 1;
        }
        if (st.phase == kPacketFrames)
        {
            if (st.framesLeft == 0)
            {
                EndPacket(st);
                continue;
            }
            const int r = DecodeFrame(st, sc, out);
            if (r < 0)
            {
                FailPacket(st);
                continue;
            }
            if (--st.framesLeft == 0)
                EndPacket(st);
            return 1;
        }
        if (st.nextPacket < st.packetCount)
        {
            BeginPacket(st);
            if (st.phase == kPacketFrames)
                SeekPacketFrames(st);
            continue;
        }
        if (st.eofDone)
            return 0;
        if (st.lastSuperframeLen > 0 && !st.tailDone)
        {
            st.tailDone = 1;
            InitBits(st.gb, st.lastSuperframe, st.lastSuperframeLen * 8);
            if (st.lastBitoffset > 0)
                SkipBits(st.gb, st.lastBitoffset);
            if (DecodeFrame(st, sc, out) == 0)
                return 1;
        }
        for (int ch = 0; ch < s.channels; ++ch)
            std::memcpy(out[ch], st.frameOut[ch], s.frameLen * sizeof(float));
        st.lastSuperframeLen = 0;
        st.eofDone = 1;
        return 1;
    }
}

} // namespace

bool InitSetup(Setup &s, int channels, int sampleRate, int bitRate)
{
    const int flags2 = kFlags2;
    if (sampleRate <= 0 || sampleRate > 50000 || channels <= 0 || channels > 2 || bitRate <= 0)
        return false;
    s.channels = channels;
    s.sampleRate = sampleRate;

    // compute MDCT block size (ff_wma_get_frame_len_bits, version 2)
    if (sampleRate <= 16000)
        s.frameLenBits = 9;
    else if (sampleRate <= 22050)
        s.frameLenBits = 10;
    else
        s.frameLenBits = 11;
    s.frameLen = 1 << s.frameLenBits;

    // use_variable_block_len is set by xWMA's flags
    {
        int nb = ((flags2 >> 3) & 3) + 1;
        if ((bitRate / channels) >= 32000)
            nb += 2;
        const int nbMax = s.frameLenBits - kBlockMinBits;
        if (nb > nbMax)
            nb = nbMax;
        s.nbBlockSizes = nb + 1;
    }

    // init rate dependent parameters
    s.useNoiseCoding = 1;
    float highFreq = float(sampleRate * 0.5);

    // if version 2, then the rates are normalized
    int sampleRate1 = sampleRate;
    if (sampleRate1 >= 44100)
        sampleRate1 = 44100;
    else if (sampleRate1 >= 22050)
        sampleRate1 = 22050;
    else if (sampleRate1 >= 16000)
        sampleRate1 = 16000;
    else if (sampleRate1 >= 11025)
        sampleRate1 = 11025;
    else if (sampleRate1 >= 8000)
        sampleRate1 = 8000;

    const float bps = float(bitRate) / float(channels * sampleRate);
    s.byteOffsetBits = Log2(unsigned(int(bps * s.frameLen / 8.0 + 0.5))) + 2;
    if (s.byteOffsetBits + 3 > kMinCacheBits)
        return false;

    // compute high frequency value and choose if noise coding should be activated
    float bps1 = bps;
    if (channels == 2)
        bps1 = float(bps * 1.6);
    if (sampleRate1 == 44100)
    {
        if (bps1 >= 0.61)
            s.useNoiseCoding = 0;
        else
            highFreq = float(highFreq * 0.4);
    }
    else if (sampleRate1 == 22050)
    {
        if (bps1 >= 1.16)
            s.useNoiseCoding = 0;
        else if (bps1 >= 0.72)
            highFreq = float(highFreq * 0.7);
        else
            highFreq = float(highFreq * 0.6);
    }
    else if (sampleRate1 == 16000)
    {
        if (bps > 0.5)
            highFreq = float(highFreq * 0.5);
        else
            highFreq = float(highFreq * 0.3);
    }
    else if (sampleRate1 == 11025)
        highFreq = float(highFreq * 0.7);
    else if (sampleRate1 == 8000)
    {
        if (bps <= 0.625)
            highFreq = float(highFreq * 0.5);
        else if (bps > 0.75)
            s.useNoiseCoding = 0;
        else
            highFreq = float(highFreq * 0.65);
    }
    else
    {
        if (bps >= 0.8)
            highFreq = float(highFreq * 0.75);
        else if (bps >= 0.6)
            highFreq = float(highFreq * 0.6);
        else
            highFreq = float(highFreq * 0.5);
    }

    // compute the scale factor band sizes for each MDCT block size
    s.coefsStart = 0;
    for (int k = 0; k < s.nbBlockSizes; ++k)
    {
        const int blockLen = s.frameLen >> k;
        const uint8_t *table = nullptr;
        int a = s.frameLenBits - kBlockMinBits - k;
        if (a < 3)
        {
            if (sampleRate >= 44100)
                table = exponent_band_44100[a];
            else if (sampleRate >= 32000)
                table = exponent_band_32000[a];
            else if (sampleRate >= 22050)
                table = exponent_band_22050[a];
        }
        if (table)
        {
            const int n = *table++;
            for (int i = 0; i < n; ++i)
                s.exponentBands[k][i] = table[i];
            s.exponentSizes[k] = n;
        }
        else
        {
            int j = 0, lpos = 0;
            for (int i = 0; i < 25; ++i)
            {
                a = ff_wma_critical_freqs[i];
                const int b = sampleRate;
                int pos = ((blockLen * 2 * a) + (b << 1)) / (4 * b);
                pos <<= 2;
                if (pos > blockLen)
                    pos = blockLen;
                if (pos > lpos)
                    s.exponentBands[k][j++] = uint16_t(pos - lpos);
                if (pos >= blockLen)
                    break;
                lpos = pos;
            }
            s.exponentSizes[k] = j;
        }

        // max number of coefs
        s.coefsEnd[k] = (s.frameLen - ((s.frameLen * 9) / 100)) >> k;
        // high freq computation
        s.highBandStart[k] = int((blockLen * 2 * highFreq) / sampleRate + 0.5);
        const int n = s.exponentSizes[k];
        int j = 0, pos = 0;
        for (int i = 0; i < n; ++i)
        {
            int start = pos;
            pos += s.exponentBands[k][i];
            int end = pos;
            if (start < s.highBandStart[k])
                start = s.highBandStart[k];
            if (end > s.coefsEnd[k])
                end = s.coefsEnd[k];
            if (end > start)
                s.exponentHighBands[k][j++] = end - start;
        }
        s.exponentHighSizes[k] = j;
    }

    // init MDCT windows : simple sine window
    for (int i = 0; i < s.nbBlockSizes; ++i)
    {
        const int n = 1 << (s.frameLenBits - i);
        s.windows[i].resize(size_t(n));
        for (int k = 0; k < n; ++k)
            s.windows[i][k] = sinf(float((k + 0.5) * (kPi / (2.0 * n))));
    }

    if (s.useNoiseCoding)
    {
        // init the noise generator (use_exp_vlc is set by xWMA's flags)
        s.noiseMult = 0.02f;
        unsigned int seed = 1;
        const float norm = float((1.0 / double(1LL << 31)) * std::sqrt(3.0) * s.noiseMult);
        for (int i = 0; i < kNoiseTabSize; ++i)
        {
            seed = seed * 314159u + 1u;
            s.noiseTable[i] = float(int(seed)) * norm;
        }
        BuildVlcFromLengths(s.hgainVlc, kHgainVlcBits, int(sizeof(ff_wma_hgain_hufftab) / 2), ff_wma_hgain_hufftab,
                            -18);
    }

    BuildVlc(s.expVlc, kExpVlcBits, int(sizeof(ff_aac_scalefactor_bits)), ff_aac_scalefactor_bits,
             ff_aac_scalefactor_code);

    // choose the VLC tables for the coefficients
    int coefVlcTable = 2;
    if (sampleRate >= 32000)
    {
        if (bps1 < 0.72)
            coefVlcTable = 0;
        else if (bps1 < 1.16)
            coefVlcTable = 1;
    }
    for (int t = 0; t < 2; ++t)
    {
        const CoefVLCTable &vt = coef_vlcs[coefVlcTable * 2 + t];
        BuildVlc(s.coefVlc[t], kVlcBits, vt.n, vt.huffbits, vt.huffcodes);
        s.runTable[t].assign(size_t(vt.n), 0);
        s.levelTable[t].assign(size_t(vt.n), 0.0f);
        int i = 2, level = 1, k = 0;
        while (i < vt.n)
        {
            const int l = vt.levels[k++];
            for (int j = 0; j < l; ++j)
            {
                s.runTable[t][i] = uint16_t(j);
                s.levelTable[t][i] = float(level);
                i++;
            }
            level++;
        }
    }

    // MDCT of 2 * block_len, scale 1 / 32768 (FFmpeg's ff_mdct_init twiddles; theta 1/8 for a positive scale)
    for (int i = 0; i < s.nbBlockSizes; ++i)
    {
        const int n = 2 << (s.frameLenBits - i);
        const int n4 = n >> 2;
        const double scale = std::sqrt(1.0 / 32768.0);
        s.mdctCos[i].resize(size_t(n4));
        s.mdctSin[i].resize(size_t(n4));
        for (int k = 0; k < n4; ++k)
        {
            const double alpha = 2 * kPi * (k + 1.0 / 8.0) / n;
            s.mdctCos[i][k] = float(-std::cos(alpha) * scale);
            s.mdctSin[i][k] = float(-std::sin(alpha) * scale);
        }
        // the n/4-point FFT, exp(+2 pi i jk / n4) as FFmpeg's inverse FFT
        const int bits = Log2(unsigned(n4));
        s.fftRev[i].resize(size_t(n4));
        for (int k = 0; k < n4; ++k)
        {
            int r = 0;
            for (int b = 0; b < bits; ++b)
                r |= ((k >> b) & 1) << (bits - 1 - b);
            s.fftRev[i][k] = uint16_t(r);
        }
        s.fftCos[i].resize(size_t(n4 / 2 > 0 ? n4 / 2 : 1));
        s.fftSin[i].resize(s.fftCos[i].size());
        for (size_t k = 0; k < s.fftCos[i].size(); ++k)
        {
            const double w = 2 * kPi * double(k) / n4;
            s.fftCos[i][k] = float(std::cos(w));
            s.fftSin[i][k] = float(std::sin(w));
        }
    }
    return true;
}

void Start(Stream &st, const Setup *setup, const uint8_t *data, int packetCount, int blockAlign)
{
    st.setup = setup;
    st.data = data;
    st.packetCount = packetCount;
    st.blockAlign = blockAlign;
    st.nextPacket = 0;
    st.phase = kIdle;
    st.framesLeft = 0;
    st.packet = nullptr;
    st.packetPos = 0;
    st.skip = 2;
    st.eofDone = 0;
    st.tailDone = 0;
    st.gb = Bits();
    st.resetBlockLengths = 1;
    st.blockLenBits = st.nextBlockLenBits = st.prevBlockLenBits = setup->frameLenBits;
    st.blockLen = st.blockNum = st.blockPos = 0;
    st.msStereo = 0;
    for (int ch = 0; ch < kMaxChannels; ++ch)
    {
        st.channelCoded[ch] = 0;
        st.exponentsBsize[ch] = 0;
        st.exponentsInitialized[ch] = 0;
        st.maxExponent[ch] = 1.0f;
    }
    std::memset(st.highBandCoded, 0, sizeof(st.highBandCoded));
    std::memset(st.highBandValues, 0, sizeof(st.highBandValues));
    st.noiseIndex = 0;
    std::memset(st.frameOut, 0, sizeof(st.frameOut));
    st.lastBitoffset = 0;
    st.lastSuperframeLen = 0;
}

int NextFrame(Stream &st, Scratch &scratch, float *const out[kMaxChannels])
{
    for (;;)
    {
        const int r = RawFrame(st, scratch, out);
        if (r <= 0)
            return r;
        if (st.skip == 0)
            return 1;
        st.skip--;
    }
}

} // namespace wmav2
