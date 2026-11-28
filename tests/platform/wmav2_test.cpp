// The xWMA decoder (third_party/wmav2) against Microsoft's. Given an xWMA file and xWMAEncode's own decode of it
// (tests/platform/wmav2_vectors.py makes both from a synthetic signal), it decodes the file frame by frame as the
// posix sound driver does and checks:
//   - every sample but those of the last two frames matches the reference within one int16 step (the reference is
//     16-bit, the decoder float);
//   - the last two frames, where the encoder's tail lies and Microsoft's end-of-stream handling differs slightly,
//     stay within 0.1 of it;
//   - the decoder gives at least the reference's length;
//   - a restarted stream (a loop's wrap) decodes the same samples again.
//
//   wmav2_test <file.xwma> <reference.wav>

#include <wmav2/wmav2.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
std::vector<uint8_t> ReadFile(const char *path)
{
    std::vector<uint8_t> data;
    FILE *f = std::fopen(path, "rb");
    if (!f)
        return data;
    std::fseek(f, 0, SEEK_END);
    data.resize(size_t(std::ftell(f)));
    std::fseek(f, 0, SEEK_SET);
    if (std::fread(data.data(), 1, data.size(), f) != data.size())
        data.clear();
    std::fclose(f);
    return data;
}

uint32_t U32(const uint8_t *p)
{
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
uint16_t U16(const uint8_t *p)
{
    return uint16_t(uint16_t(p[0]) | uint16_t(p[1]) << 8);
}

struct Riff
{
    int formatTag = 0, channels = 0, rate = 0, avgBytes = 0, blockAlign = 0, bits = 0;
    const uint8_t *data = nullptr;
    uint32_t dataSize = 0;
};

bool ParseRiff(const std::vector<uint8_t> &f, Riff &r)
{
    if (f.size() < 12 || std::memcmp(f.data(), "RIFF", 4) != 0)
        return false;
    for (size_t o = 12; o + 8 <= f.size();)
    {
        const uint32_t size = U32(&f[o + 4]);
        if (o + 8 + size > f.size())
            return false;
        const uint8_t *c = &f[o + 8];
        if (std::memcmp(&f[o], "fmt ", 4) == 0 && size >= 16)
        {
            r.formatTag = U16(c);
            r.channels = U16(c + 2);
            r.rate = int(U32(c + 4));
            r.avgBytes = int(U32(c + 8));
            r.blockAlign = U16(c + 12);
            r.bits = U16(c + 14);
        }
        else if (std::memcmp(&f[o], "data", 4) == 0)
        {
            r.data = c;
            r.dataSize = size;
        }
        o += 8 + size + (size & 1);
    }
    return r.data != nullptr && r.channels > 0;
}

// Decodes the whole stream, interleaved.
std::vector<float> Decode(wmav2::Stream &st, wmav2::Scratch &sc, const wmav2::Setup &setup, const Riff &x,
                          int maxFrames)
{
    std::vector<float> out;
    static float planar[wmav2::kMaxChannels][wmav2::kMaxFrameLen];
    float *const dst[wmav2::kMaxChannels] = {planar[0], planar[1]};
    wmav2::Start(st, &setup, x.data, int(x.dataSize / unsigned(x.blockAlign)), x.blockAlign);
    for (int n = 0; n < maxFrames && wmav2::NextFrame(st, sc, dst) == 1; ++n)
        for (int i = 0; i < setup.frameLen; ++i)
            for (int c = 0; c < setup.channels; ++c)
                out.push_back(planar[c][i]);
    return out;
}
} // namespace

int main(int argc, char **argv)
{
    if (argc != 3)
    {
        std::printf("usage: wmav2_test <file.xwma> <reference.wav>\n");
        return 2;
    }
    const std::vector<uint8_t> xf = ReadFile(argv[1]);
    const std::vector<uint8_t> rf = ReadFile(argv[2]);
    Riff x, ref;
    if (!ParseRiff(xf, x) || x.formatTag != 0x161 || x.blockAlign <= 0)
    {
        std::printf("FAIL: %s is not an xWMA (WMA v2) file\n", argv[1]);
        return 1;
    }
    if (!ParseRiff(rf, ref) || ref.formatTag != 1 || ref.bits != 16 || ref.channels != x.channels)
    {
        std::printf("FAIL: %s is not a 16-bit PCM WAV with %d channels\n", argv[2], x.channels);
        return 1;
    }

    static wmav2::Setup setup;
    static wmav2::Stream st;
    static wmav2::Scratch sc;
    // The bit rate the XAudio2 driver gives every xWMA voice is the file's own: avg bytes per second * 8.
    if (!wmav2::InitSetup(setup, x.channels, x.rate, x.avgBytes * 8))
    {
        std::printf("FAIL: no decoder for %d ch, %d Hz, %d bytes/s\n", x.channels, x.rate, x.avgBytes);
        return 1;
    }

    const std::vector<float> mine = Decode(st, sc, setup, x, 1 << 30);
    const size_t refSamples = ref.dataSize / 2;
    const size_t refFrames = refSamples / size_t(ref.channels);
    const size_t gotFrames = mine.size() / size_t(x.channels);
    if (gotFrames < refFrames)
    {
        std::printf("FAIL: decoded %zu frames, Microsoft %zu\n", gotFrames, refFrames);
        return 1;
    }

    const size_t tailStart = refFrames > size_t(2 * setup.frameLen) ? refFrames - size_t(2 * setup.frameLen) : 0;
    double bodyMax = 0, tailMax = 0;
    size_t bodyWorst = 0;
    int bodyOver = 0;
    for (size_t i = 0; i < refSamples; ++i)
    {
        const float r = float(int16_t(U16(ref.data + 2 * i))) / 32768.0f;
        const double d = std::fabs(double(mine[i]) - r);
        if (i / size_t(x.channels) < tailStart)
        {
            // a sample the reference clipped at full scale is not a mismatch: it is 16-bit, the decoder float
            if (std::fabs(mine[i]) >= 1.0f && std::fabs(r) >= 32767.0f / 32768.0f)
                continue;
            if (d > bodyMax)
            {
                bodyMax = d;
                bodyWorst = i / size_t(x.channels);
            }
            if (d > 1.0 / 32768.0)
                ++bodyOver;
        }
        else if (d > tailMax)
        {
            tailMax = d;
        }
    }
    if (bodyOver)
    {
        std::printf("FAIL: %d samples differ from Microsoft by more than one int16 step (worst %.3g at frame %zu)\n",
                    bodyOver, bodyMax, bodyWorst);
        return 1;
    }
    if (tailMax > 0.1)
    {
        std::printf("FAIL: the last two frames differ from Microsoft by %.3g\n", tailMax);
        return 1;
    }

    // A loop's wrap restarts the stream: the first frames must come out the same.
    const std::vector<float> again = Decode(st, sc, setup, x, 3);
    if (again.size() != size_t(3 * setup.frameLen * x.channels) ||
        std::memcmp(again.data(), mine.data(), again.size() * sizeof(float)) != 0)
    {
        std::printf("FAIL: a restarted stream decodes differently\n");
        return 1;
    }

    std::printf("PASS: %zu frames (%d ch, %d Hz) match Microsoft's decode within one int16 step (worst %.3g), the "
                "last two frames within %.3g, and a restart decodes the same\n",
                refFrames, x.channels, x.rate, bodyMax, tailMax);
    return 0;
}
