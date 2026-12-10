/*
 * retrores - Retro UTAU Resampler
 *
 * A UTAU-compatible resampler that reproduces the sound of the resampler
 * bundled with UTAU 0.4.19, including its "buzz". Written from black-box
 * measurements of the original's output only.
 *
 * Command line (same as UTAU's resampler):
 *   retrores in.wav out.wav tone velocity flags offset length consonant cutoff
 *           intensity modulation !tempo pitchbend
 *
 * Algorithm:
 *   1. Pitch-synchronous grains, each resampled by the pitch ratio and read
 *      with a 4-tap truncated sinc (the source of the buzz). The aperiodic
 *      residual ("breath") is overlap-added without resampling.
 *   2. In 1024-point frames, the spectral envelope is pulled back to the
 *      source's.
 *   3. Peak normalization, then the post-filters selected by flags.
 *
 * Flags:
 *   g<n>  formant shift, 2^(n/60)
 *   t<n>  pitch offset in cents
 *   B<n>  breathiness 0..100 (50 = default): <50 lowers breath, >50 lowers voice
 *   H<n>  one-pole low-pass on everything, coefficient sqrt(n/100)
 *   h<n>  the same low-pass on the voiced part only
 *   C<n> D<n> E<n>  blend with a cos^2 comb, zero at 22.05 / 11.025 / 7.35 kHz
 *   F<n>  formant-filter factor x n;  L<n>  factor = 4n (wins over F)
 *   a<n>  replaces the velocity argument
 *   P<n>  peak normalization strength 0..100 (default 86)
 *   N     skip the formant filter;  G  re-analyse and rewrite the .frq
 * Other letters are ignored.
 */
#define _CRT_SECURE_NO_WARNINGS
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef struct { float *x; int n; int sr; } Wave;
typedef struct { int hop; double avg; int n; double *f; double *a; } Frq;

/* ---------------------------------------------------------------- wav io */

static unsigned rd_u32(const unsigned char *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24); }
static unsigned rd_u16(const unsigned char *p) { return p[0] | (p[1] << 8); }

static int read_wav(const char *path, Wave *w)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    fseek(fp, 0, SEEK_END);
    long size = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    unsigned char *buf = (unsigned char *)malloc(size);
    if (!buf || fread(buf, 1, size, fp) != (size_t)size) { fclose(fp); free(buf); return 0; }
    fclose(fp);
    if (size < 12 || memcmp(buf, "RIFF", 4) || memcmp(buf + 8, "WAVE", 4)) { free(buf); return 0; }
    int fmt = 0, ch = 0, bits = 0, sr = 0;
    const unsigned char *data = NULL;
    unsigned dlen = 0;
    long p = 12;
    while (p + 8 <= size) {
        unsigned len = rd_u32(buf + p + 4);
        const unsigned char *c = buf + p + 8;
        if (!memcmp(buf + p, "fmt ", 4) && len >= 16) {
            fmt = rd_u16(c); ch = rd_u16(c + 2); sr = rd_u32(c + 4); bits = rd_u16(c + 14);
            if (fmt == 0xFFFE && len >= 26) fmt = rd_u16(c + 24);
        } else if (!memcmp(buf + p, "data", 4)) {
            data = c;
            dlen = len;
            if ((long)(p + 8 + dlen) > size) dlen = (unsigned)(size - p - 8);
            break;
        }
        p += 8 + len + (len & 1);
    }
    if (!data || ch < 1 || !(bits == 8 || bits == 16 || bits == 24 || bits == 32)) { free(buf); return 0; }
    int bps = bits / 8, frame = bps * ch;
    w->n = dlen / frame;
    w->sr = sr;
    w->x = (float *)calloc(w->n + 1, sizeof(float));
    for (int i = 0; i < w->n; i++) {
        double acc = 0;
        for (int k = 0; k < ch; k++) {
            const unsigned char *s = data + (size_t)i * frame + k * bps;
            double v;
            if (fmt == 3 && bits == 32) { float f; memcpy(&f, s, 4); v = f; }
            else if (bits == 8) v = (s[0] - 128) / 128.0;
            else if (bits == 16) v = (short)rd_u16(s) / 32768.0;
            else if (bits == 24) v = ((int)((s[0] << 8) | (s[1] << 16) | ((unsigned)s[2] << 24)) >> 8) / 8388608.0;
            else v = (int)rd_u32(s) / 2147483648.0;
            acc += v;
        }
        w->x[i] = (float)(acc / ch);
    }
    free(buf);
    return 1;
}

static void wr_u32(FILE *fp, unsigned v) { unsigned char b[4] = { v & 255, (v >> 8) & 255, (v >> 16) & 255, v >> 24 }; fwrite(b, 1, 4, fp); }
static void wr_u16(FILE *fp, unsigned v) { unsigned char b[2] = { v & 255, (v >> 8) & 255 }; fwrite(b, 1, 2, fp); }

static int write_wav(const char *path, const float *x, int n, int sr)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) return 0;
    fwrite("RIFF", 1, 4, fp); wr_u32(fp, 36 + 2 * n); fwrite("WAVEfmt ", 1, 8, fp);
    wr_u32(fp, 16); wr_u16(fp, 1); wr_u16(fp, 1); wr_u32(fp, sr); wr_u32(fp, sr * 2); wr_u16(fp, 2); wr_u16(fp, 16);
    fwrite("data", 1, 4, fp); wr_u32(fp, 2 * n);
    for (int i = 0; i < n; i++) {
        double v = x[i] * 32767.0;
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        wr_u16(fp, (unsigned)(short)lrint(v) & 0xFFFF);
    }
    fclose(fp);
    return 1;
}

/* ---------------------------------------------------------------- frq io */

static int read_frq(const char *path, Frq *q)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    char magic[8];
    int ok = fread(magic, 1, 8, fp) == 8 && !memcmp(magic, "FREQ0003", 8);
    unsigned char pad[16];
    ok = ok && fread(&q->hop, 4, 1, fp) == 1 && fread(&q->avg, 8, 1, fp) == 1 && fread(pad, 1, 16, fp) == 16 && fread(&q->n, 4, 1, fp) == 1;
    if (!ok || q->n <= 0 || q->hop <= 0) { fclose(fp); return 0; }
    q->f = (double *)malloc(sizeof(double) * q->n);
    q->a = (double *)malloc(sizeof(double) * q->n);
    for (int i = 0; i < q->n && ok; i++) ok = fread(&q->f[i], 8, 1, fp) == 1 && fread(&q->a[i], 8, 1, fp) == 1;
    fclose(fp);
    return ok;
}

static void write_frq(const char *path, const Frq *q)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) return;
    unsigned char pad[16] = { 0 };
    fwrite("FREQ0003", 1, 8, fp); fwrite(&q->hop, 4, 1, fp); fwrite(&q->avg, 8, 1, fp); fwrite(pad, 1, 16, fp); fwrite(&q->n, 4, 1, fp);
    for (int i = 0; i < q->n; i++) { fwrite(&q->f[i], 8, 1, fp); fwrite(&q->a[i], 8, 1, fp); }
    fclose(fp);
}

/* Integer-lag YIN, one frame per 256 samples. The original also reports
 * whole-sample periods only, which makes non-integer pitches slightly flat. */
static void make_frq(const Wave *w, Frq *q)
{
    const int hop = 256, win = 1024;
    int minLag = w->sr / 1000, maxLag = w->sr / 60;
    q->hop = hop;
    q->n = w->n / hop + 1;
    q->f = (double *)calloc(q->n, sizeof(double));
    q->a = (double *)calloc(q->n, sizeof(double));
    double *d = (double *)malloc(sizeof(double) * (maxLag + 1));
    double sum = 0;
    int cnt = 0;
    for (int fi = 0; fi < q->n; fi++) {
        int s0 = fi * hop - win / 2;
        double e = 0;
        for (int j = 0; j < win; j++) { int k = s0 + j; double v = (k >= 0 && k < w->n) ? w->x[k] : 0; e += v * v; }
        q->a[fi] = sqrt(e / win) * 32768.0;
        if (e / win < 1e-7) continue;
        double run = 0;
        int best = -1;
        for (int lag = 1; lag <= maxLag; lag++) {
            double acc = 0;
            for (int j = 0; j < win - maxLag; j++) {
                int k = s0 + j;
                double a = (k >= 0 && k < w->n) ? w->x[k] : 0;
                double b = (k + lag >= 0 && k + lag < w->n) ? w->x[k + lag] : 0;
                acc += (a - b) * (a - b);
            }
            run += acc;
            d[lag] = run > 0 ? acc * lag / run : 1;
        }
        for (int lag = minLag; lag < maxLag; lag++) {
            if (d[lag] < 0.15) {
                while (lag + 1 < maxLag && d[lag + 1] < d[lag]) lag++;
                best = lag;
                break;
            }
        }
        if (best > 0) { q->f[fi] = (double)w->sr / best; sum += q->f[fi]; cnt++; }
    }
    q->avg = cnt ? sum / cnt : 0;
    free(d);
}

/* ---------------------------------------------------------- utau inputs */

static double note_hz(const char *s)
{
    static const int base[7] = { 9, 11, 0, 2, 4, 5, 7 }; /* A..G */
    int L = toupper((unsigned char)s[0]);
    if (L < 'A' || L > 'G') return 440.0;
    int semi = base[L - 'A'], i = 1;
    if (s[i] == '#') { semi++; i++; } else if (s[i] == 'b') { semi--; i++; }
    int midi = (atoi(s + i) + 1) * 12 + semi;
    return 440.0 * pow(2.0, (midi - 69) / 12.0);
}

static int b64v(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return 0;
}

/* UTAU pitch bend: pairs of base64 digits (12-bit signed cents), "#n#" repeats the last value n times. */
static int parse_pb(const char *s, int **out)
{
    int cap = 256, n = 0, last = 0;
    int *v = (int *)malloc(sizeof(int) * cap);
    for (const char *p = s; *p;) {
        int add, cnt = 1;
        if (*p == '#') {
            cnt = atoi(++p);
            while (*p && *p != '#') p++;
            if (*p) p++;
            add = last;
        } else {
            if (!p[1]) break;
            add = b64v(p[0]) * 64 + b64v(p[1]);
            if (add >= 2048) add -= 4096;
            p += 2;
        }
        for (int k = 0; k < cnt; k++) {
            if (n == cap) { cap *= 2; v = (int *)realloc(v, sizeof(int) * cap); }
            v[n++] = add;
        }
        last = add;
    }
    *out = v;
    return n;
}

/* Value of the flag `name` followed by a number, e.g. g-20; `def` if absent. */
static double flag_val(const char *flags, char name, double def)
{
    for (const char *p = flags; *p; p++) {
        if (*p == name && (isdigit((unsigned char)p[1]) || p[1] == '-' || p[1] == '+')) return atof(p + 1);
    }
    return def;
}
static int has_flag(const char *flags, char name) { return strchr(flags, name) != NULL; }

/* --------------------------------------------------------------- engine */

/* Truncated sinc with `half` taps per side, neither windowed nor normalized.
 * Its DC gain is 1 at whole samples and ~0.92 half-way, so the level ripples
 * with the fractional read position: that ripple is the buzz. */
static double sample_trunc_sinc(const Wave *w, double pos, int half)
{
    int i = (int)floor(pos);
    double f = pos - i;
    if (f < 1e-12) return (i >= 0 && i < w->n) ? w->x[i] : 0;
    double acc = 0;
    for (int k = -half + 1; k <= half; k++) {
        int j = i + k;
        if (j < 0 || j >= w->n) continue;
        double x = k - f;
        acc += w->x[j] * sin(M_PI * x) / (M_PI * x);
    }
    return acc;
}

/* in-place radix-2 complex FFT; inv=1 for inverse (unscaled) */
static void fft(double *re, double *im, int n, int inv)
{
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { double t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= n; len <<= 1) {
        double ang = 2 * M_PI / len * (inv ? 1 : -1);
        for (int i = 0; i < n; i += len) {
            for (int k = 0; k < len / 2; k++) {
                double wr = cos(ang * k), wi = sin(ang * k);
                double ur = re[i + k], ui = im[i + k];
                double vr = re[i + k + len / 2] * wr - im[i + k + len / 2] * wi;
                double vi = re[i + k + len / 2] * wi + im[i + k + len / 2] * wr;
                re[i + k] = ur + vr; im[i + k] = ui + vi;
                re[i + k + len / 2] = ur - vr; im[i + k + len / 2] = ui - vi;
            }
        }
    }
}

#define FN 1024
#define FHOP 512
/* Output time (samples, may lie outside the note) -> source position. */
static double g_off, g_cons, g_velRatio = 1, g_consOut, g_stretch = 1;
static double src_pos(double tt)
{
    return tt < g_consOut ? g_off + tt / g_velRatio : g_off + g_cons + (tt - g_consOut) / g_stretch;
}

/* The output buffer holds PAD extra samples on both sides of the note, so
 * every formant-filter frame that touches the note is full. A half-empty
 * frame would get a large gain and leave a spike that then sets the peak
 * normalization. */
#define PAD FN

/* |FFT| smoothed with a triangular kernel of half-width `hw` bins (fractional),
 * normalized by the weights that fall inside 0..FN/2. */
static void tri_env(const double *re, const double *im, double *env, double hw)
{
    double mag[FN / 2 + 1];
    for (int k = 0; k <= FN / 2; k++) mag[k] = sqrt(re[k] * re[k] + im[k] * im[k]);
    if (hw < 1) hw = 1;
    int h = (int)ceil(hw);
    for (int k = 0; k <= FN / 2; k++) {
        double s = 0, ws = 0;
        for (int j = k - h; j <= k + h; j++) {
            if (j < 0 || j > FN / 2) continue;
            double wt = 1.0 - fabs((double)(j - k)) / hw;
            if (wt <= 0) continue;
            s += wt * mag[j]; ws += wt;
        }
        env[k] = ws > 0 ? s / ws : mag[k];
    }
}

/* Formant filter (stage 2):
 *   - envelopes: |FFT| smoothed by a triangle one harmonic spacing wide: the
 *     source pitch for the source frame (`srcBins`), the actual output pitch,
 *     pitch bend included, for the stage-1 frame (`outBins`)
 *   - gain G = envSrc(k * gen) / envOut(k); bins k <= factor are never boosted
 *   - below the output fundamental, gain fades in as sin(pi/2 * k / source
 *     pitch in bins)
 *   - each frame keeps its sum of |Y|
 *   - sqrt-Hann analysis and synthesis windows, hop N/2
 * `aux` (may be NULL) is a part of `out` (the breath component) that gets the
 * same per-frame gains, so voice and breath can be weighted afterwards. */
static void formant_filter(double *out, double *aux, int outLen, const Wave *w, int factor, double gen,
                           const double *srcBins, const double *outBins)
{
    double *res = (double *)calloc(outLen + FN, sizeof(double));
    double *resA = aux ? (double *)calloc(outLen + FN, sizeof(double)) : NULL;
    double are[FN], aim[FN];
    double win[FN], sre[FN], sim[FN], ore[FN], oim[FN], senv[FN / 2 + 1], oenv[FN / 2 + 1], G[FN / 2 + 1];
    for (int i = 0; i < FN; i++) win[i] = sqrt(0.5 - 0.5 * cos(2 * M_PI * i / FN));
    int fi = 0;
    for (int c = -FN / 2; c < outLen + FN / 2; c += FHOP, fi++) {
        double s = src_pos(c - PAD);
        int s0 = (int)floor(s + 0.5) - FN / 2, o0 = c - FN / 2;
        double oe = 0;
        for (int i = 0; i < FN; i++) {
            int si = s0 + i, oi = o0 + i;
            sre[i] = (si >= 0 && si < w->n ? w->x[si] : 0) * win[i]; sim[i] = 0;
            ore[i] = (oi >= 0 && oi < outLen ? out[oi] : 0) * win[i]; oim[i] = 0;
            if (aux) { are[i] = (oi >= 0 && oi < outLen ? aux[oi] : 0) * win[i]; aim[i] = 0; }
            oe += ore[i] * ore[i];
        }
        if (oe < 1e-18) continue; /* silent frame */
        fft(sre, sim, FN, 0);
        fft(ore, oim, FN, 0);
        if (aux) fft(are, aim, FN, 0);
        tri_env(sre, sim, senv, srcBins[fi]);
        tri_env(ore, oim, oenv, outBins[fi]);
        double sumG = 0, sumY = 0;
        for (int k = 0; k <= FN / 2; k++) {
            double ks = k * gen;
            int k0 = (int)ks;
            double se = k0 + 1 <= FN / 2 ? senv[k0] + (senv[k0 + 1] - senv[k0]) * (ks - k0) : 0;
            double g = fmin(se / (oenv[k] + 1e-12), 1000.0);
            if (k <= factor && g > 1) g = 1;
            /* below the output fundamental: quarter-sine fade-in from DC up to the source pitch */
            if (k < outBins[fi] - 2) g *= sin(M_PI / 2 * fmin(1.0, k / srcBins[fi]));
            double mag = sqrt(ore[k] * ore[k] + oim[k] * oim[k]);
            sumG += g * mag; sumY += mag;
            G[k] = g;
        }
        double sc = sumG > 0 ? sumY / sumG : 1;
        for (int k = 0; k <= FN / 2; k++) {
            double g = G[k] * sc;
            ore[k] *= g; oim[k] *= g;
            if (k > 0 && k < FN / 2) { ore[FN - k] *= g; oim[FN - k] *= g; }
            if (aux) {
                are[k] *= g; aim[k] *= g;
                if (k > 0 && k < FN / 2) { are[FN - k] *= g; aim[FN - k] *= g; }
            }
        }
        fft(ore, oim, FN, 1);
        if (aux) fft(are, aim, FN, 1);
        for (int i = 0; i < FN; i++) {
            int oi = o0 + i;
            if (oi < 0 || oi >= outLen) continue;
            double sw = win[i] / FN;
            res[oi] += ore[i] * sw;
            if (aux) resA[oi] += are[i] * sw;
        }
    }
    memcpy(out, res, sizeof(double) * outLen);
    if (aux) memcpy(aux, resA, sizeof(double) * outLen);
    free(res);
    free(resA);
}

/* y[n] = (1 - a) x[n] + a y[n-1] with a = sqrt(H/100): the H and h flags */
static void one_pole(double *x, int n, double hval)
{
    double a = sqrt(fmin(fmax(hval, 0), 100) / 100.0), y = 0;
    for (int i = 0; i < n; i++) { y = (1 - a) * x[i] + a * y; x[i] = y; }
}

/* Blend with a cos^2 comb (zero-phase), gain 1 - v (1 - cos^2(k pi f / fs)):
 * the C (k=1), D (k=2) and E (k=3) flags. */
static void comb_blend(double *x, int n, int k, double v)
{
    v = fmin(fmax(v, 0), 100) / 100.0;
    if (v <= 0) return;
    double *y = (double *)malloc(sizeof(double) * n);
    for (int i = 0; i < n; i++) {
        double a = i - k >= 0 ? x[i - k] : 0, b = i + k < n ? x[i + k] : 0;
        double c = (a + 2 * x[i] + b) / 4;
        y[i] = x[i] - v * (x[i] - c);
    }
    memcpy(x, y, sizeof(double) * n);
    free(y);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: retrores in.wav out.wav tone velocity flags offset length consonant cutoff intensity modulation !tempo pitchbend\n");
        return 1;
    }
    const char *inPath = argv[1], *outPath = argv[2];
    const char *tone = argc > 3 ? argv[3] : "C4";
    double vel = argc > 4 ? atof(argv[4]) : 100;
    const char *flags = argc > 5 ? argv[5] : "";
    double offMs = argc > 6 ? atof(argv[6]) : 0;
    double lenMs = argc > 7 ? atof(argv[7]) : 1000;
    double consMs = argc > 8 ? atof(argv[8]) : 0;
    double cutMs = argc > 9 ? atof(argv[9]) : 0;
    double intensity = argc > 10 ? atof(argv[10]) : 100;
    double mod = argc > 11 ? atof(argv[11]) : 0;
    double tempo = (argc > 12 && argv[12][0] == '!') ? atof(argv[12] + 1) : 120;
    int *pb = NULL, npb = parse_pb(argc > 13 ? argv[13] : "", &pb);
    vel = flag_val(flags, 'a', vel);

    Wave w;
    if (!read_wav(inPath, &w)) { fprintf(stderr, "cannot read %s\n", inPath); return 1; }
    const double sr = w.sr;

    /* .frq cache next to the wav, UTAU naming: name_wav.frq */
    char frqPath[4096];
    snprintf(frqPath, sizeof frqPath, "%s", inPath);
    char *dot = strrchr(frqPath, '.');
    if (dot) *dot = '_';
    strncat(frqPath, ".frq", sizeof frqPath - strlen(frqPath) - 1);
    Frq q;
    int haveFrq = read_frq(frqPath, &q);
#ifdef _WIN32
    /* UTAU's 32-bit tools are file-virtualized: .frq files they "wrote" into
     * Program Files really live in %LOCALAPPDATA%\VirtualStore. A 64-bit exe
     * does not see them, so look there too. */
    if (!haveFrq && getenv("LOCALAPPDATA") && strlen(frqPath) > 3 && frqPath[1] == ':') {
        char vs[4096];
        snprintf(vs, sizeof vs, "%s\\VirtualStore\\%s", getenv("LOCALAPPDATA"), frqPath + 3);
        haveFrq = read_frq(vs, &q);
    }
#endif
    if (!haveFrq || has_flag(flags, 'G')) { make_frq(&w, &q); write_frq(frqPath, &q); }

    /* Source pitch per frame; unvoiced frames (f = 0) are treated exactly like
     * the average, as the original does, so consonants are resampled too. */
    double avgF = q.avg > 0 ? q.avg : 200;
    #define SRC_F_RAW(pos) (q.f[(int)fmin(fmax(floor((pos) / q.hop), 0), q.n - 1)])
    #define SRC_F(pos) (SRC_F_RAW(pos) > 0 ? SRC_F_RAW(pos) : avgF)

    /* time map: consonant stretched by velocity, the rest stretched to fill */
    double off = offMs * sr / 1000, cons = consMs * sr / 1000;
    double end = cutMs < 0 ? off - cutMs * sr / 1000 : w.n - cutMs * sr / 1000;
    if (end > w.n) end = w.n;
    if (end < off + cons + 1) end = off + cons + 1;
    double velRatio = pow(2.0, 1.0 - vel / 100.0);
    int outLen = (int)((lenMs + 1) * sr / 1000 + 0.5); /* 1 ms -> 88 samples, 1000 ms -> 44144 */
    if (outLen < 1) outLen = 1;
    double consOut = fmin(cons * velRatio, outLen);
    double vowelOut = outLen - consOut;
    /* The vowel is never compressed: when the source is long enough it maps
     * 1:1 and the rest is dropped; it is only stretched when too short. */
    if (end - off - cons > vowelOut && vowelOut >= 1) end = off + cons + vowelOut;

    g_off = off; g_cons = cons; g_velRatio = velRatio; g_consOut = consOut;
    g_stretch = (vowelOut >= 1 && end - off - cons > 0) ? vowelOut / (end - off - cons) : 1.0;

    /* source pitch marks, whole-sample periods apart */
    double from = fmax(0, src_pos(-PAD) - 2 * sr / avgF), to = fmin(w.n, src_pos(outLen + PAD) + 2 * sr / avgF);
    if (to < from + 1) to = fmin(w.n, from + 1);
    double m0 = from, peak = -1;
    for (int i = (int)from; i < (int)fmin(to, from + sr / avgF); i++)
        if (fabs(w.x[i]) > peak) { peak = fabs(w.x[i]); m0 = i; }
    int nm = 0, capm = 1024;
    double *marks = (double *)malloc(sizeof(double) * capm);
    for (double m = m0; m < to; ) {
        if (nm == capm) { capm *= 2; marks = (double *)realloc(marks, sizeof(double) * capm); }
        marks[nm++] = m;
        m += floor(sr / SRC_F(m) + 0.5);
    }

    /* Split the source into a periodic part, (x[n] + x[n+P]) / 2, and the
     * aperiodic rest. Only the periodic part is resampled. */
    Wave per, resid;
    per.n = resid.n = w.n; per.sr = resid.sr = w.sr;
    per.x = (float *)calloc(w.n + 1, sizeof(float));
    resid.x = (float *)calloc(w.n + 1, sizeof(float));
    for (int i = 0; i < w.n; i++) {
        int P = (int)floor(sr / SRC_F(i) + 0.5);
        double s = w.x[i]; int c = 1;
        if (i + P < w.n) { s += w.x[i + P]; c++; }
        per.x[i] = (float)(s / c);
        resid.x[i] = w.x[i] - per.x[i];
    }

    double *obuf = (double *)calloc(outLen + 2 * PAD, sizeof(double));
    double *out = obuf + PAD; /* valid indices: -PAD .. outLen + PAD - 1 */
    /* the breath (aperiodic) part on its own, also contained in out, for B and h */
    double *bbuf = (double *)calloc(outLen + 2 * PAD, sizeof(double));
    double *br = bbuf + PAD;
    #define OUT_OK(n) ((n) >= -PAD && (n) < outLen + PAD)
    double pbStep = 60.0 / tempo / 96.0 * sr; /* one pitch-bend point per 1/96 beat */
    double baseHz = note_hz(tone) * pow(2.0, flag_val(flags, 't', 0) / 1200.0);
    /* actual output pitch per formant-filter frame */
    int nFrames = (outLen + 2 * PAD + FN) / FHOP + 2;
    double *frameHz = (double *)calloc(nFrames, sizeof(double));

    /* stage 1: pitch-synchronous resampled grains */
    for (double t = -PAD; t < outLen + PAD; ) {
        double s = fmin(fmax(src_pos(t), 0), w.n - 1);

        double cents = 0;
        if (npb > 0) {
            double k = t / pbStep;
            int i = (int)k;
            if (k < 0) cents = pb[0];
            else if (i >= npb) cents = 0;
            else if (i == npb - 1) cents = pb[i] * (1.0 - (k - i)); /* glides back to 0 after the last point */
            else cents = pb[i] + (pb[i + 1] - pb[i]) * (k - i);
        }
        double srcF = SRC_F(s);
        double tgtF = baseHz * pow(2.0, cents / 1200.0);
        /* modulation: linear in frequency around the .frq average */
        if (mod != 0) tgtF *= fmax(0.05, 1.0 + mod / 100.0 * (srcF / avgF - 1.0));
        /* the whole-sample source period is scaled by frq/target, so the output
         * pitch inherits the .frq rounding */
        double pSrc = sr / srcF;
        double pOut = floor(pSrc + 0.5) * srcF / tgtF;
        { int fi = (int)floor((t + PAD + FN / 2) / FHOP + 0.5); if (fi >= 0 && fi < nFrames) frameHz[fi] = sr / pOut; }

        /* nearest source mark */
        int lo = 0, hi = nm - 1;
        while (hi - lo > 1) { int mid = (lo + hi) / 2; if (marks[mid] <= s) lo = mid; else hi = mid; }
        double m = (fabs(marks[hi] - s) < fabs(marks[lo] - s)) ? marks[hi] : marks[lo];
        double d = t - m;

        double rate = pSrc / pOut;   /* source samples per output sample */
        double half = pSrc / rate;   /* triangle half-width in output samples */
        for (int n = (int)ceil(t - half); n <= (int)floor(t + half); n++) {
            if (!OUT_OK(n)) continue;
            double win = 1.0 - fabs(n - t) / half;
            if (win <= 0) continue;
            /* aperiodic residual: same grain position, not resampled, so breath
             * noise keeps its frequency while the periodic part moves */
            double wr = 1.0 - fabs(n - t) / pOut;
            if (wr > 0) {
                double v = wr * resid.x[(int)fmin(fmax(floor(n - d + 0.5), 0), resid.n - 1)];
                out[n] += v; br[n] += v;
            }
            out[n] += win * sample_trunc_sinc(&per, m + (n - t) * rate, 2);
        }
        t += pOut;
    }

    /* Stage 1 is cleared past the note end: the formant filter then sees
     * silence there, which makes the last ~15 ms rise like the original's. */
    for (int i = outLen; i < outLen + PAD; i++) out[i] = br[i] = 0;

    /* stage 2: formant filter; factor = round(note Hz / 43), F multiplies it,
     * L sets it to 4L (L wins), capped at 35 */
    if (!has_flag(flags, 'N')) {
        int factor = (int)floor(baseHz / 43.0 + 0.5);
        if (has_flag(flags, 'F')) factor = (int)floor(factor * flag_val(flags, 'F', 1) + 0.5);
        if (has_flag(flags, 'L')) factor = (int)floor(4 * flag_val(flags, 'L', 1) + 0.5);
        factor = (int)fmin(fmax(factor, 0), 35);
        double gen = pow(2.0, flag_val(flags, 'g', 0) / 60.0);
        double *srcBins = (double *)calloc(nFrames, sizeof(double)), *outBins = (double *)calloc(nFrames, sizeof(double));
        double last = baseHz;
        for (int fi = 0; fi < nFrames; fi++) if (frameHz[fi] > 0) { last = frameHz[fi]; break; }
        for (int fi = 0; fi < nFrames; fi++) {
            if (frameHz[fi] > 0) last = frameHz[fi];
            outBins[fi] = last * FN / sr;
            double sp = fmin(fmax(src_pos(-FN / 2 + fi * FHOP - PAD), 0), w.n - 1);
            srcBins[fi] = SRC_F(sp) * FN / sr;
        }
        formant_filter(obuf, bbuf, outLen + 2 * PAD, &w, factor, gen, srcBins, outBins);
    }

    /* Peak normalization toward 0.5, strength P (default 86):
     * gain = 1 + P/100 * (0.5/peak - 1). Intensity is applied afterwards. */
    double peakAbs = 0;
    for (int i = 0; i < outLen; i++) peakAbs = fmax(peakAbs, fabs(out[i]));
    double norm = fmin(fmax(flag_val(flags, 'P', 86), 0), 100) / 100.0;
    double gain = peakAbs > 1e-9 ? 1.0 + norm * (0.5 / peakAbs - 1.0) : 1.0;

    /* B, h, H, C, D and E act after the normalization peak is taken */
    double Bv = flag_val(flags, 'B', 50);
    if (Bv < 0 || Bv > 100) Bv = 50; /* out-of-range values behave like 50 */
    double breathGain = Bv < 50 ? Bv / 50 : 1, voiceGain = Bv > 50 ? (100 - Bv) / 50 : 1;
    double hv = flag_val(flags, 'h', 0);
    if (breathGain != 1 || voiceGain != 1 || hv > 0) {
        double *voice = (double *)malloc(sizeof(double) * outLen);
        for (int i = 0; i < outLen; i++) voice[i] = out[i] - br[i];
        if (hv > 0) one_pole(voice, outLen, hv);
        for (int i = 0; i < outLen; i++) out[i] = voiceGain * voice[i] + breathGain * br[i];
        free(voice);
    }
    if (flag_val(flags, 'H', 0) > 0) one_pole(out, outLen, flag_val(flags, 'H', 0));
    comb_blend(out, outLen, 1, flag_val(flags, 'C', 0));
    comb_blend(out, outLen, 2, flag_val(flags, 'D', 0));
    comb_blend(out, outLen, 3, flag_val(flags, 'E', 0));
    float *o = (float *)malloc(sizeof(float) * outLen);
    for (int i = 0; i < outLen; i++) o[i] = (float)(out[i] * gain * intensity / 100.0);
    if (!write_wav(outPath, o, outLen, w.sr)) { fprintf(stderr, "cannot write %s\n", outPath); return 1; }
    return 0;
}
