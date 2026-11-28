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

// FFmpeg's wmav2 decoder, cut down to what XAudio2's xWMA needs (WMA v2, 1 or 2 channels, the flags of ffmpeg's xwma
// demuxer) and split in two: a Setup holds what depends only on the format (band layout, VLC tables, windows, MDCT
// twiddles); a Stream holds one playback's decoder state and walks its packets one frame (frame_len samples) at a
// time, so a caller on an audio thread never decodes a whole packet at once. See README.md for what changed.

#ifndef BO1_WMAV2_H
#define BO1_WMAV2_H

#include <cstdint>
#include <vector>

namespace wmav2
{

constexpr int kMaxChannels = 2;
constexpr int kBlockMinBits = 7;
constexpr int kBlockMaxBits = 11;
constexpr int kBlockMaxSize = 1 << kBlockMaxBits;
constexpr int kBlockNbSizes = kBlockMaxBits - kBlockMinBits + 1;
constexpr int kHighBandMaxSize = 16;
constexpr int kMaxCodedSuperframeSize = 32768;
constexpr int kNoiseTabSize = 8192;
constexpr int kMaxFrameLen = kBlockMaxSize;

struct Vlc
{
    struct Elem
    {
        int32_t sym; // the symbol for a leaf, the subtable's first index otherwise
        int8_t len;  // bits a leaf takes at this level; -bits of the subtable; 0 for no code
    };
    std::vector<Elem> table;
    int bits = 0;
};

// What depends only on the stream format. Read-only once InitSetup succeeded; any number of Streams share one.
struct Setup
{
    int channels = 0;
    int sampleRate = 0;
    int frameLenBits = 0;
    int frameLen = 0;
    int nbBlockSizes = 0;
    int useNoiseCoding = 0;
    int byteOffsetBits = 0;
    int coefsStart = 0;
    int exponentSizes[kBlockNbSizes] = {};
    uint16_t exponentBands[kBlockNbSizes][25] = {};
    int highBandStart[kBlockNbSizes] = {};
    int coefsEnd[kBlockNbSizes] = {};
    int exponentHighSizes[kBlockNbSizes] = {};
    int exponentHighBands[kBlockNbSizes][kHighBandMaxSize] = {};
    float noiseMult = 0.0f;
    float noiseTable[kNoiseTabSize] = {};
    std::vector<float> windows[kBlockNbSizes];
    std::vector<float> mdctCos[kBlockNbSizes], mdctSin[kBlockNbSizes]; // the IMDCT's pre/post twiddles
    std::vector<float> fftCos[kBlockNbSizes], fftSin[kBlockNbSizes];   // its quarter-size FFT
    std::vector<uint16_t> fftRev[kBlockNbSizes];
    Vlc expVlc, hgainVlc, coefVlc[2];
    std::vector<uint16_t> runTable[2];
    std::vector<float> levelTable[2];
};

// xWMA's WMA v2 flags (exponent VLCs, bit reservoir, variable block lengths). Fails on a format FFmpeg refuses.
bool InitSetup(Setup &setup, int channels, int sampleRate, int bitRate);

struct Bits
{
    const uint8_t *buf = nullptr;
    int sizeBits = 0;
    int pos = 0;
};

// Per-frame scratch, needed only during a NextFrame call: share one between Streams decoded on the same thread.
struct Scratch
{
    float coefs1[kMaxChannels][kBlockMaxSize];
    float coefs[kMaxChannels][kBlockMaxSize];
    float output[kBlockMaxSize * 2];
};

// One playback: packets of blockAlign bytes, decoded in order from the first.
struct Stream
{
    const Setup *setup = nullptr;
    const uint8_t *data = nullptr;
    int packetCount = 0;
    int blockAlign = 0;

    int nextPacket = 0;
    int phase = 0;      // nothing pending, the reservoir frame, or the frames of the current packet
    int framesLeft = 0; // frames of the current packet still to decode
    const uint8_t *packet = nullptr;
    int packetPos = 0;  // bit position of the current packet's first full frame
    int skip = 0;       // frames still to drop: the decoder's two-frame delay, as FFmpeg's skip_samples
    int eofDone = 0;
    int tailDone = 0;   // the frame left in the bit reservoir after the last packet was tried

    Bits gb;
    int resetBlockLengths = 0;
    int blockLenBits = 0, nextBlockLenBits = 0, prevBlockLenBits = 0;
    int blockLen = 0, blockNum = 0, blockPos = 0;
    uint8_t msStereo = 0;
    uint8_t channelCoded[kMaxChannels] = {};
    int exponentsBsize[kMaxChannels] = {};
    int exponentsInitialized[kMaxChannels] = {};
    float maxExponent[kMaxChannels] = {};
    int highBandCoded[kMaxChannels][kHighBandMaxSize] = {};
    int highBandValues[kMaxChannels][kHighBandMaxSize] = {};
    int noiseIndex = 0;
    float exponents[kMaxChannels][kBlockMaxSize];
    float frameOut[kMaxChannels][kBlockMaxSize * 2];
    uint8_t lastSuperframe[kMaxCodedSuperframeSize + 64];
    int lastBitoffset = 0;
    int lastSuperframeLen = 0;
};

// Starts (or restarts) a playback at its first sample. data must hold packetCount * blockAlign bytes.
void Start(Stream &st, const Setup *setup, const uint8_t *data, int packetCount, int blockAlign);

// Decodes the next setup->frameLen samples of each channel into out[ch]. Returns 1 when it wrote a frame, 0 once
// the stream is over (the last call that returns 1 gives the tail FFmpeg outputs at the end of the stream). A packet
// that does not decode is dropped whole, as FFmpeg does.
int NextFrame(Stream &st, Scratch &scratch, float *const out[kMaxChannels]);

} // namespace wmav2

#endif // BO1_WMAV2_H
