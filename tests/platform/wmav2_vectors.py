#!/usr/bin/env python3
"""Test vectors for wmav2_test: synthetic WAVs encoded to xWMA and decoded back by Microsoft's xWMAEncode.exe (June 2010
DirectX SDK, Utilities/bin/x86), the encoder and decoder XAudio2's xWMA comes from. No game data.

    tests/platform/wmav2_vectors.py <out dir> [path to xWMAEncode.exe]

Writes mono44.xwma / mono44.ms.wav (44.1 kHz mono, 48 kbps: the zones' 2230-byte packets) and stereo48.xwma /
stereo48.ms.wav (48 kHz stereo, 96 kbps: 4096-byte packets). Run from WSL; the .exe runs on the Windows side, so the
out dir must be on a Windows drive (/mnt/c/...).
"""
import math
import os
import random
import struct
import subprocess
import sys
import wave

DEFAULT_ENCODER = "/mnt/c/SDKs/DXSDK_Jun10/DXSDK/Utilities/bin/x86/xWMAEncode.exe"


def synth(path, rate, channels, seconds):
    rng = random.Random(1)
    frames = []
    n = int(rate * seconds)
    for i in range(n):
        t = i / rate
        # a decaying chirp, gated tones and some noise: transients make the encoder switch block lengths
        left = 0.4 * math.sin(2 * math.pi * (200 + 3000 * t / seconds) * t) * math.exp(-((t % 0.7) * 3))
        left += 0.05 * rng.gauss(0, 1)
        samples = [left]
        if channels == 2:
            right = 0.3 * math.sin(2 * math.pi * 440 * t) * (1.0 if (t % 0.25) < 0.12 else 0.0)
            samples.append(right + 0.05 * rng.gauss(0, 1))
        frames.append(b"".join(struct.pack("<h", max(-32767, min(32767, int(s * 32767)))) for s in samples))
    with wave.open(path, "wb") as w:
        w.setnchannels(channels)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(b"".join(frames))


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    out = sys.argv[1]
    encoder = sys.argv[2] if len(sys.argv) > 2 else DEFAULT_ENCODER
    os.makedirs(out, exist_ok=True)
    for name, rate, channels, bitrate in (("mono44", 44100, 1, 48000), ("stereo48", 48000, 2, 96000)):
        wav = os.path.join(out, name + ".wav")
        synth(wav, rate, channels, 3.0)
        # xWMAEncode takes Windows-side relative paths: run it in the out dir
        subprocess.run([encoder, "-b", str(bitrate), name + ".wav", name + ".xwma"], cwd=out, check=True,
                       stdout=subprocess.DEVNULL)
        subprocess.run([encoder, name + ".xwma", name + ".ms.wav"], cwd=out, check=True, stdout=subprocess.DEVNULL)
        print("wrote", os.path.join(out, name + ".xwma"), "and", name + ".ms.wav")
    return 0


if __name__ == "__main__":
    sys.exit(main())
