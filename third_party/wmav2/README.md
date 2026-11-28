# wmav2: FFmpeg's WMA v2 decoder, for xWMA

The posix sound driver (`src/platform/posix/snd_driver_sdl2.cpp`) plays the RAM sounds XAudio2 decodes itself on
Windows: xWMA (WMA v2), which most short sounds of the zones use (zombie vocals, footsteps, impacts). This folder is
FFmpeg 7.1's decoder for it, cut down to that use.

- Origin: FFmpeg 7.1 (`ffmpeg-7.1.tar.xz` from ffmpeg.org), `libavcodec/wma.c`, `wmadec.c`, `wma_common.c`
  (`wmav2.cpp`), and the tables of `libavcodec/wmadata.h`, `wma_freqs.c` and `aactab.c` (`wmav2_data.h`), plus
  `wmadec.c`'s `pow_tab` (`wmav2_powtab.h`).
- Licence: GNU LGPL 2.1 or later, as FFmpeg's files (`COPYING.LGPLv2.1`). The rest of this repository does not
  become LGPL by linking it.

## What changed from FFmpeg

- Only WMA v2 with xWMA's flags: FFmpeg's xwma demuxer hands the decoder a fake extradata whose flags are 31
  (exponent VLCs, bit reservoir, variable block lengths); the LSP exponents and WMA v1 are gone.
- No libavcodec around it: a small bit reader, VLC tables built the way `vlc_init` and `ff_vlc_init_from_lengths`
  build theirs, and the inverse MDCT FFmpeg used before `av_tx` (`ff_imdct_calc`: pre-twiddle, quarter-size complex
  FFT, post-twiddle, mirror) on a plain radix-2 FFT.
- Split in two: `Setup` holds what depends on the format (bands, VLCs, windows, twiddles, noise table) and is shared;
  `Stream` holds one playback's state and decodes one frame (2048 samples at 44.1 and 48 kHz) a call, so a caller on
  an audio thread never decodes a whole packet (up to 15 frames) at once.
- At the end of the stream the frame still held in the bit reservoir is decoded before the final overlap is output.
  FFmpeg drops it; Microsoft's decoder (`xWMAEncode.exe`, the one XAudio2's xWMA comes from) plays it, and the
  zones' `frame_count` counts it (two Kino sounds are 512 frames longer than FFmpeg decodes them).
- The decoder's two-frame delay is dropped inside `NextFrame`, as FFmpeg's `skip_samples` does: the output lines up
  with Microsoft's sample for sample.

## Verification

`tests/platform/wmav2_test.cpp` against Microsoft's decode of a synthetic signal (`tests/platform/wmav2_vectors.py`
makes the vectors with the DirectX SDK's `xWMAEncode.exe`): every sample within one int16 step. Checked once on the
26 xWMA sounds Kino played (not committed: game data): within one int16 step of Microsoft's decode except where
Microsoft's 16-bit output clips (two sounds peak above full scale) and in the last two frames of two sounds (up to
0.028, the last 25 ms of a footstep).
