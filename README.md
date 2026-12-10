# Retro UTAU Resampler

`retrores` is a UTAU-compatible resampler that reproduces the sound of the
resampler bundled with UTAU 0.4.19 (`resampler.exe`), including its
characteristic "buzz".

It was written from black-box measurements only: test signals were rendered
with the original and its output was measured. The original executable was
never disassembled, decompiled or inspected. This project is not affiliated
with UTAU or its author and contains no code from it.

[繁體中文](README.zh-TW.md)

## Accuracy

Compared with the original on two full songs (one CV and one VCV voicebank,
about 355 notes each):

- per-note level difference: mean +0.15 dB, standard deviation 0.5–0.6 dB
- buzz sideband on a sung "a" at F4: +79 Hz, −32 dB, the same as the original

Known differences: the last ~15 ms of a note rise a little less than in the
original, the buzz modulation at high notes is slightly weaker, and the
original's `W` and `X` flags are not implemented.

## Build

Requires CMake and a C compiler.

```
cmake -S retrores -B retrores/build
cmake --build retrores/build --config Release
```

The executable is `retrores/build/Release/retrores.exe` (MSVC) or
`retrores/build/retrores`. Tested on Windows; other platforms are untested.

## Use

- **UTAU**: copy `retrores.exe` into the UTAU folder and choose it as the
  resampler in the project settings.
- **OpenUtau**: put it in the `Resamplers` folder and select it for a track
  (CLASSIC renderer).

The command line is the same as UTAU's resampler:

```
retrores in.wav out.wav tone velocity flags offset length consonant cutoff intensity modulation !tempo pitchbend
```

`.frq` files next to the samples are used when present, including those that
UTAU's 32-bit tools wrote into `%LOCALAPPDATA%\VirtualStore`. Otherwise the
pitch is analysed and a `.frq` is written.

### Flags

| Flag | Effect |
|---|---|
| `g` | formant shift, `2^(g/60)` |
| `t` | pitch offset in cents |
| `B` | breathiness 0–100 (default 50): below 50 lowers the breath part, above 50 lowers the voiced part |
| `H` | one-pole low-pass on everything, coefficient `sqrt(H/100)` |
| `h` | the same low-pass on the voiced part only |
| `C` `D` `E` | blend with a comb filter, zero at 22.05 / 11.025 / 7.35 kHz |
| `F` | multiplies the formant-filter factor |
| `L` | sets the formant-filter factor to `4·L` (wins over `F`) |
| `a` | replaces the velocity argument |
| `P` | peak normalization strength 0–100 (default 86) |
| `N` | skip the formant filter |
| `G` | re-analyse the pitch and rewrite the `.frq` |

## How it works

1. **Pitch-synchronous resampling.** The source is split into a periodic part
   (the average of two neighbouring periods) and an aperiodic "breath" part.
   Grains of both parts are resampled by the pitch ratio and read with a 4-tap
   truncated sinc whose gain ripples with the fractional read position: this
   ripple is the buzz. The breath part is kept apart only for the `B` and `h`
   flags.
2. **Formant filter.** In 1024-point frames, the spectral envelope of the
   result is pulled back to the source's. Low bins may not be boosted, and
   each frame keeps its total spectral magnitude.
3. **Normalization.** Every note is peak-normalized (strength `P`), then the
   flag filters and the intensity are applied.

## License

[MIT](LICENSE)
