// XLETH Mono / Speech / Hybrid / Spectral voice engines. See VoiceShift.h.
#include "VoiceShift.h"
#include <emmintrin.h>
#include <algorithm>
#include <cmath>
#include <complex>
#include <map>

namespace xleth::dsp {

namespace {
const double PI = 3.14159265358979323846;
using Vec = std::vector<double>;
double At(const Vec& x, long long i) { return i >= 0 && i < (long long)x.size() ? x[(size_t)i] : 0; }
float At(const float* x, int ch, int frames, long long i, int c) { return i >= 0 && i < frames ? x[i * ch + c] : 0.f; }
double Fade(int i, int n) { double s = sin(PI / 2 * (i + 1) / n); return s * s * s; }   // outgoing side is 1 - Fade

// Normalised match of the W samples around c with the same span one lag earlier, for lags lo..hi.
void Similarity(const Vec& x, long long c, int lo, int hi, int W, std::vector<float>& s) {
    std::vector<float> seg(W), ref(W + hi - lo);
    long long a = c - W / 2; double es = 0, er = 0;
    for (int i = 0; i < W; i++) { seg[i] = (float)At(x, a + i); es += (double)seg[i] * seg[i]; }
    for (int i = 0; i < (int)ref.size(); i++) ref[i] = (float)At(x, a - hi + i);
    for (int i = 0; i < W; i++) er += (double)ref[i] * ref[i];
    s.resize(hi - lo + 1);
    for (int k = 0; k <= hi - lo; k++) {          // k = 0 is lag hi
        const float *r = &ref[k], *g = seg.data(); float q[8] = {}; int i = 0;
        for (; i + 8 <= W; i += 8) for (int j = 0; j < 8; j++) q[j] += r[i + j] * g[i + j];
        double d = 0; for (float v : q) d += v;
        for (; i < W; i++) d += r[i] * g[i];
        s[hi - lo - k] = (float)(2 * d / (std::max(er, 0.0) + es + 1e-9));
        if (k < hi - lo) er += (double)ref[k + W] * ref[k + W] - (double)ref[k] * ref[k];
    }
}

// ---------------------------------------------------------------- Monophonic: pitch-synchronous grains
const int HOP = 128;
std::vector<double> Periods(const Vec& x, int sr) {
    double k = sr / 44100.0; int lo = (int)(32 * k), hi = (int)(500 * k), W = (int)(1000 * k);
    Vec T; std::vector<char> voiced; std::vector<float> s;
    for (size_t c = 0; c < x.size(); c += HOP) {
        Similarity(x, (long long)c, lo, hi, W, s);
        std::vector<int> pk; float best = 0;
        for (int i = 1; i + 1 < (int)s.size(); i++) if (s[i] >= s[i - 1] && s[i] >= s[i + 1]) { pk.push_back(i); best = std::max(best, s[i]); }
        int pick = -1;
        if (best > 0.5f) { for (int i : pk) if (s[i] >= 0.88f * best) { pick = i; break; } }
        voiced.push_back(pick >= 0);
        if (pick < 0) for (int i = 0; i < (int)s.size(); i++) if (lo + i > 70 * k && lo + i < 125 * k && (pick < 0 || s[i] > s[pick])) pick = i;   // unvoiced: short period
        T.push_back(lo + pick);
    }
    Vec M = T;                                    // median over voiced neighbours removes octave slips
    for (int i = 0; i < (int)T.size(); i++) if (voiced[i]) {
        Vec n; for (int j = std::max(0, i - 4); j < std::min((int)T.size(), i + 5); j++) if (voiced[j]) n.push_back(T[j]);
        std::sort(n.begin(), n.end()); size_t h = n.size() / 2; M[i] = n.size() % 2 ? n[h] : (n[h - 1] + n[h]) / 2;
    }
    return M;
}

std::vector<long long> Marks(const Vec& x, const Vec& T) {   // one per period, where the cycle's short-term energy peaks
    Vec t = T; std::sort(t.begin(), t.end()); size_t h = t.size() / 2;
    int n = (int)(0.25 * (t.size() % 2 ? t[h] : (t[h - 1] + t[h]) / 2)) | 1;
    Vec e(x.size()), w(n); double sum = 0;
    for (int i = 0; i < n; i++) sum += w[i] = 0.5 - 0.5 * cos(2 * PI * (i + 1) / (n + 1));
    for (long long i = 0; i < (long long)x.size(); i++) for (int j = 0; j < n; j++) { double v = At(x, i + j - n / 2); e[i] += w[j] / sum * v * v; }
    long long m0 = std::max_element(e.begin(), e.end()) - e.begin(); std::vector<long long> out{ m0 };
    for (int d : { 1, -1 }) for (long long m = m0;;) {
        double p = T[std::min((size_t)m / HOP, T.size() - 1)];
        long long a = m + d * (long long)(p * .85), b = m + d * (long long)(p * 1.15); if (a > b) std::swap(a, b);
        if (a < 0 || b >= (long long)x.size()) break;
        double mx = 1e-9, best = -1e9; long long at = a;
        for (long long i = a; i <= b; i++) mx = std::max(mx, e[i]);
        for (long long i = a; i <= b; i++) { double u = (i - m - d * p) / p, sc = e[i] / mx - 2 * u * u; if (sc > best) { best = sc; at = i; } }
        out.push_back(m = at);
    }
    std::sort(out.begin(), out.end());
    return out;
}

void Monophonic(const float* in, int ch, int frames, const Vec& mix, int sr, double pitch, double stretch, std::vector<float>& out) {
    Vec T = Periods(mix, sr); auto a = Marks(mix, T); long long n = (long long)out.size() / ch;
    auto gap = [&](size_t j) { return a.size() < 2 ? T[0] : (double)(a[std::min(j, a.size() - 2) + 1] - a[std::min(j, a.size() - 2)]); };
    double last = gap(a.size()); size_t j = 0;
    for (double o = a[0] * stretch; o < n + last;) {
        while (j + 1 < a.size() && fabs(a[j + 1] - o / stretch) < fabs(a[j] - o / stretch)) j++;   // mark nearest the nominal source time
        long long m = llrint(o); double step = gap(j); int L = std::max(8, (int)lrint(std::min(step, step / pitch)));
        for (int i = -L + 1; i <= L; i++) {       // rise ends on the mark, fall starts there
            if (m + i < 0 || m + i >= n || a[j] + i < 0 || a[j] + i >= frames) continue;
            float w = (float)(i <= 0 ? Fade(i + L - 1, L) : 1 - Fade(i - 1, L));
            for (int c = 0; c < ch; c++) out[(m + i) * ch + c] += w * in[(a[j] + i) * ch + c];
        }
        o += step / pitch;
    }
}

// ---------------------------------------------------------------- Speech: splice whole periods, then resample
void Splice(const float* in, int ch, int frames, const Vec& mix, int sr, double stretch, long long n, std::vector<float>& y) {
    double k = sr / 44100.0; int lo = (int)(200 * k), hi = (int)(510 * k), W = (int)(700 * k);
    y.assign((size_t)n * ch, 0.f); std::map<long long, int> lagAt; std::vector<float> s;
    auto bestLag = [&](long long src) {           // looked up on a 32-sample grid, so huge stretches stay cheap
        long long key = (src + 16) / 32; auto it = lagAt.find(key); if (it != lagAt.end()) return it->second;
        Similarity(mix, key * 32, lo, hi, W, s); float best = *std::max_element(s.begin(), s.end()); size_t j = 0;
        while (s[j] < best - 0.03f * fabs(best)) j++;      // shortest lag that matches nearly as well
        while (j + 1 < s.size() && s[j + 1] > s[j]) j++;
        return lagAt[key] = lo + (int)j;
    };
    for (long long o = 0, src = 0; o < n;) {
        double d = src - o / stretch; int T = 0; long long to = 0;
        if (fabs(d) >= lo / 2.0 && (d > 0) == (stretch > 1)) { T = bestLag(src); if (fabs(d) < T / 2.0) T = 0; }
        if (T) to = src - (d > 0 ? 1 : -1) * std::max(1LL, llrint(fabs(d) / T)) * T;
        if (T && std::max(src, to) + T > frames) T = 0;   // never blend with audio that isn't there
        if (!T && src + hi + 32 >= frames && n - o > frames - src) {
            const int P = bestLag(src);                   // out of input: repeat the last period, not silence
            if (src + P + 32 >= frames && src >= P && src < frames) { T = (int)std::min<long long>(P, frames - src); to = src - P; }
        }
        if (T) {                                  // half a period off: crossfade to a whole number of periods away
            for (int i = 0; i < T && o + i < n; i++) { float f = (float)Fade(i, T);
                for (int c = 0; c < ch; c++) y[(o + i) * ch + c] = (1 - f) * At(in, ch, frames, src + i, c) + f * At(in, ch, frames, to + i, c); }
            o += T; src = to + T;
        } else {
            for (int i = 0; i < 32 && o + i < n; i++) for (int c = 0; c < ch; c++) y[(o + i) * ch + c] = At(in, ch, frames, src + i, c);
            o += 32; src += 32;
        }
    }
}

void ShortResample(const std::vector<float>& x, int ch, double step, std::vector<float>& out) {
    // Short 6-tap Kaiser sinc (beta 9, cutoff 0.9, gain 0.9893), widened when shifting up. Cheap, slightly dull: the classic sound.
    static const int RES = 1024; static const std::vector<float> K = [] {
        auto i0 = [](double v) { double t = 1, r = 1; for (int i = 1; i < 60; i++) r += t *= v * v / 4 / i / i; return r; };
        std::vector<float> k(3 * RES + 2, 0.f);
        for (int i = 0; i < 3 * RES; i++) { double d = (double)i / RES, u = PI * 0.9023 * d; k[i] = (float)(0.8931 * (i ? sin(u) / u : 1) * i0(9 * sqrt(1 - d * d / 9)) / i0(9)); }
        return k; }();
    double fc = std::min(1.0, 1 / step); int half = (int)ceil(3 / fc), frames = (int)(x.size() / ch); long long n = (long long)out.size() / ch;
    for (long long o = 0; o < n; o++) {
        double t = o * step; long long i0 = (long long)floor(t);
        for (long long i = std::max(0LL, i0 - half + 1); i <= std::min<long long>(frames - 1, i0 + half); i++) {
            double d = fabs(t - i) * fc * RES; int q = (int)d; if (q >= 3 * RES) continue;
            float g = (float)(fc * (K[q] + (K[q + 1] - K[q]) * (d - q)));
            for (int c = 0; c < ch; c++) out[o * ch + c] += g * x[i * ch + c];
        }
    }
}
// ================================================================ Plus engines: the same designs with their weak spots fixed
double Kaiser(double d, int half) {               // long clean interpolator
    if (fabs(d) >= half) return 0;
    auto i0 = [](double v) { double t = 1, r = 1; for (int i = 1; i < 40; i++) r += t *= v * v / 4 / i / i; return r; };
    double u = PI * d; return (fabs(u) < 1e-9 ? 1 : sin(u) / u) * i0(8 * sqrt(1 - d * d / half / half)) / i0(8);
}

// Fractional periods down to 40 Hz, plus a 0..1 "has a pitch" value per hop.
void PeriodsPlus(const Vec& x, int sr, Vec& T, Vec& voiced) {
    double k = sr / 44100.0; int lo = (int)(32 * k), hi = (int)(1110 * k), W = (int)(1400 * k); std::vector<float> s; Vec raw; std::vector<char> v;
    for (size_t c = 0; c < x.size(); c += HOP) {
        Similarity(x, (long long)c, lo, hi, W, s); float best = 0; int pick = -1;
        auto peak = [&](int i) { return s[i] >= s[i - 1] && s[i] >= s[i + 1]; };
        for (int i = 1; i + 1 < (int)s.size(); i++) if (peak(i)) best = std::max(best, s[i]);
        if (best > 0.5f) for (int i = 1; i + 1 < (int)s.size(); i++) if (peak(i) && s[i] >= 0.88f * best) { pick = i; break; }
        double t = 100 * k;
        if (pick >= 0) { double a = s[pick - 1], b = s[pick], d = s[pick + 1], q = a - 2 * b + d; t = lo + pick + (q < -1e-9 ? std::clamp(0.5 * (a - d) / q, -0.5, 0.5) : 0); }
        raw.push_back(t); v.push_back(pick >= 0);
    }
    int n = (int)raw.size(); T = raw; Vec g(n); voiced.assign(n, 0);
    for (int i = 0; i < n; i++) {                 // median fixes octave slips; pitched areas grow by 3 hops so attacks are kept
        Vec m; for (int j = std::max(0, i - 4); j < std::min(n, i + 5); j++) if (v[j]) m.push_back(raw[j]);
        if (m.size()) { std::sort(m.begin(), m.end()); double md = m[m.size() / 2]; if (!v[i] || fabs(raw[i] / md - 1) > 0.2) T[i] = md; }
        for (int j = std::max(0, i - 3); j < std::min(n, i + 4); j++) if (v[j]) g[i] = 1;
    }
    for (int i = 0; i < n; i++) { double q = 0; for (int j = -2; j <= 2; j++) q += g[std::clamp(i + j, 0, n - 1)] / 5; voiced[i] = q; }
}

Vec MarksPlus(const Vec& x, const Vec& T) {       // start from the energy marks, then lock each to its neighbour by waveform match
    Vec fixedT = T; auto a = Marks(x, fixedT); Vec m(a.size()); for (size_t i = 0; i < a.size(); i++) m[i] = static_cast<double>(a[i]);
    for (size_t j = 1; j < m.size(); j++) {
        double t = T[std::min((size_t)a[j] / HOP, T.size() - 1)]; int r = std::max(3, (int)(t * 0.12)), h = (int)(t * 0.6); long long p0 = llrint(m[j - 1]);
        Vec c(2 * r + 1); int c0 = (int)llrint(m[j - 1] + t);
        for (int q = -r; q <= r; q++) { double n = 0, e = 1e-9; for (int i = -h; i <= h; i++) { double u = At(x, p0 + i), w = At(x, c0 + q + i); n += u * w; e += w * w + u * u; } c[q + r] = 2 * n / e; }
        int b = (int)(std::max_element(c.begin(), c.end()) - c.begin()); if (c[b] < 0.5) continue;
        double f = 0; if (b > 0 && b < 2 * r) { double q = c[b - 1] - 2 * c[b] + c[b + 1]; if (q < -1e-9) f = std::clamp(0.5 * (c[b - 1] - c[b + 1]) / q, -0.5, 0.5); }
        double locked = c0 + (b - r) + f + (m[j - 1] - p0);
        if (fabs(locked - a[j]) < 0.35 * t) m[j] = locked + 0.03 * (a[j] - locked);   // slow pull back to the energy peak
    }
    return m;
}

void SplicePlus(const float* in, int ch, int frames, const Vec& mix, int sr, double stretch, long long n, std::vector<float>& y);

void MonophonicPlus(const float* in, int ch, int frames, const Vec& mix, int sr, double pitch, double stretch, std::vector<float>& out) {
    Vec T, V; PeriodsPlus(mix, sr, T, V); Vec a = MarksPlus(mix, T); long long n = (long long)out.size() / ch;
    auto hop = [&](double s) { return (size_t)std::clamp<long long>((long long)(s / HOP), 0, (long long)T.size() - 1); };
    const int H = 12; size_t j = 0; double o = a[0] * stretch;
    { double s = T[hop(a[0])] / pitch; while (o - s > 0) o -= s; }
    for (; o < n + T.back() / pitch;) {
        // Morph: each output pulse blends the two source pulses either side of the nominal source time,
        // so a stretched or pitched-up note glides from cycle to cycle instead of repeating one and jumping.
        while (j + 1 < a.size() && a[j + 1] <= o / stretch) j++;
        size_t j2 = std::min(j + 1, a.size() - 1); double f = j2 > j ? std::clamp((o / stretch - a[j]) / (a[j2] - a[j]), 0.0, 1.0) : 0;
        double t = (1 - f) * T[hop(a[j])] + f * T[hop(a[j2])], step = t / pitch, R = std::min(t, step);
        // Fades run between pulses. When pulses move apart they reach further out, but stop short of the neighbouring pulse.
        double flat = 0.35 * R, end = std::min(step - 0.1 * R, 0.95 * R), start = -std::min(step - 0.35 * R, 0.9 * R), full = -0.1 * R;
        long long m = (long long)floor(o); long long p0[2]; double k[2][2 * H], g[2] = { 1 - f, f };   // sub-sample placement of both pulses
        for (int e = 0; e < 2; e++) { double pos = a[e ? j2 : j] - (o - m); p0[e] = (long long)floor(pos); for (int q = 0; q < 2 * H; q++) k[e][q] = g[e] * Kaiser(q - H + 1 - (pos - p0[e]), H); }
        for (long long i = (long long)ceil(start); i <= (long long)end + 1; i++) {
            if (m + i < 0 || m + i >= n) continue;
            double u = i - (o - m), w = u < full ? (u - start) / (full - start) : u > flat ? 1 - (u - flat) / (end - flat) : 1;
            if (w <= 0) continue; w = 0.5 - 0.5 * cos(PI * std::min(w, 1.0));   // flat over the pulse, neighbours still sum to 1
            for (int c = 0; c < ch; c++) {
                double v = 0; for (int e = 0; e < 2; e++) if (g[e] > 0) for (int q = 0; q < 2 * H; q++) v += k[e][q] * At(in, ch, frames, p0[e] + i + q - H + 1, c);
                out[(m + i) * ch + c] += (float)(w * v);
            }
        }
        o += step;
    }
    std::vector<float> dry;                       // breaths, consonants, noise: the original audio, not a made-up pitch
    if (stretch == 1) dry.assign(in, in + (size_t)frames * ch); else SplicePlus(in, ch, frames, mix, sr, stretch, n, dry);
    for (long long i = 0; i < n; i++) {
        double h = std::min(i / stretch / HOP, (double)V.size() - 1); size_t q = (size_t)h; double g = V[q] + (V[std::min(q + 1, V.size() - 1)] - V[q]) * (h - q);
        for (int c = 0; c < ch; c++) out[i * ch + c] = (float)(g * out[i * ch + c] + (1 - g) * dry[i * ch + c]);
    }
}

void SplicePlus(const float* in, int ch, int frames, const Vec& mix, int sr, double stretch, long long n, std::vector<float>& y) {
    double k = sr / 44100.0; int lo = (int)(200 * k), hi = (int)(510 * k), W = (int)(700 * k);
    y.assign((size_t)n * ch, 0.f); std::map<long long, std::pair<int, float>> memo; std::vector<float> s;
    std::vector<long long> attacks;               // sudden 4x energy jumps
    { const int B = 128; Vec e(frames / B + 1); double top = 0; for (int i = 0; i < frames; i++) e[i / B] += mix[i] * mix[i]; for (double v : e) top = std::max(top, v);
      for (int i = 0; i < (int)e.size(); i++) { double before = 0; for (int j = 1; j <= 6; j++) before = std::max(before, i >= j ? e[i - j] : 0); if (e[i] > 1e-3 * top && e[i] > 4 * before) attacks.push_back((long long)i * B); } }
    auto hasAttack = [&](long long a, long long b) { auto it = std::lower_bound(attacks.begin(), attacks.end(), a - 128); return it != attacks.end() && *it < b; };
    auto lag = [&](long long src) {
        long long key = (src + 16) / 32; auto it = memo.find(key); if (it != memo.end()) return it->second;
        Similarity(mix, key * 32, lo, hi, W, s); float best = *std::max_element(s.begin(), s.end()); size_t j = 0;
        while (s[j] < best - 0.03f * fabs(best)) j++;
        while (j + 1 < s.size() && s[j + 1] > s[j]) j++;
        return memo[key] = { lo + (int)j, std::clamp(s[j], 0.f, 1.f) };
    };
    // Two read heads a whole number of periods apart, with a blend that slides from the first to the second and then
    // hands over. On pitched audio the blend runs the whole time at the speed that keeps the mix on the nominal source
    // time, so each cycle morphs into the next instead of being repeated or skipped. Noisy audio (poor period match)
    // gets short crossfades instead, since a long blend of unrelated noise sounds phasey.
    const double rho = fabs(1 - 1 / stretch); const int dir = stretch > 1 ? -1 : 1, K0 = std::max(1, (int)ceil(rho - 1e-9));
    long long src = 0, off = 0; double f = 0, df = 0; float r = 1;   // off: second head relative to src, 0 = not blending
    for (long long o = 0; o < n; o++, src++) {
        double behind = dir * (o / stretch - src);   // how far src is from the nominal time, in the direction a hand-over fixes
        if (!off && rho > 1e-9) {
            auto l = lag(src); int T = l.first, K = K0; r = l.second; double m = std::clamp((r - 0.6) / 0.3, 0.0, 1.0);
            if (behind > T) { m = 0; K = std::max(K0, (int)llround(behind / T + rho)); }   // catching up after waiting out an attack
            double Lb = T + m * (std::min(K * T / rho, 8.0 * T) - T);
            const long long left = frames - src, ahead = dir > 0 ? (long long)K * T : 0;   // input left for the blend's leading head
            if (src >= T && left > 0 && left <= T && n - o > left) {   // out of input: repeat the last period, not silence
                off = -T; f = 0; df = 1.0 / left;
            } else if (ahead + T <= left && behind >= K * T / 2.0 - rho * Lb / 2
                && (behind >= 1800 * k || !hasAttack(src - (long long)K * T - 128, src + (long long)K * T + (long long)Lb + 128))) {   // never blend across an attack if it can wait
                off = dir * (long long)K * T; f = 0; df = 1 / std::min(Lb, (double)(left - ahead));
            }
        }
        double q = 0, g = 1;
        if (off) { f = std::min(1.0, f + df); q = f; g = 1 / sqrt(q * q + (1 - q) * (1 - q) + 2 * q * (1 - q) * r); }   // no level dip on noisy material
        for (int c = 0; c < ch; c++) y[o * ch + c] = (float)(off ? g * ((1 - q) * At(in, ch, frames, src, c) + q * At(in, ch, frames, src + off, c)) : At(in, ch, frames, src, c));
        if (off && f >= 1) { src += off; off = 0; }
    }
}

void LongResample(const std::vector<float>& x, int ch, double step, std::vector<float>& out) {
    static const int H = 24, RES = 512; static const std::vector<float> K = [] { std::vector<float> k(H * RES + 2, 0.f); for (int i = 0; i < H * RES; i++) k[i] = (float)Kaiser((double)i / RES, H); return k; }();
    double fc = std::min(1.0, 1 / step) * 0.97; int half = (int)ceil(H / fc), frames = (int)(x.size() / ch); long long n = (long long)out.size() / ch;
    for (long long o = 0; o < n; o++) {
        double t = o * step; long long i0 = (long long)floor(t);
        for (long long i = std::max(0LL, i0 - half + 1); i <= std::min<long long>(frames - 1, i0 + half); i++) {
            double d = fabs(t - i) * fc * RES; int q = (int)d; if (q >= H * RES) continue;
            float g = (float)(fc * (K[q] + (K[q + 1] - K[q]) * (d - q)));
            for (int c = 0; c < ch; c++) out[o * ch + c] += g * x[i * ch + c];
        }
    }
}

using Cx = std::complex<double>;
void Fft(std::vector<Cx>& a, bool inv) {
    size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; i++) { size_t b = n >> 1; for (; j & b; b >>= 1) j ^= b; j ^= b; if (i < j) std::swap(a[i], a[j]); }
    for (size_t len = 2; len <= n; len <<= 1) {
        std::vector<Cx> w(len / 2); for (size_t k = 0; k < len / 2; k++) w[k] = std::polar(1.0, (inv ? 2 : -2) * PI * k / len);
        for (size_t i = 0; i < n; i += len) for (size_t k = 0; k < len / 2; k++) { Cx u = a[i + k], v = a[i + k + len / 2] * w[k]; a[i + k] = u + v; a[i + k + len / 2] = u - v; }
    }
    if (inv) for (auto& v : a) v /= (double)n;
}

// Pre-warps the source's spectral envelope by 1/pitch, so the later resampling puts the formants back where they were.
void HoldFormants(const float* in, int ch, int frames, const Vec& mix, int sr, double pitch, bool tops, std::vector<float>& out) {
    const int N = 2048, S = 512; Vec T, V; PeriodsPlus(mix, sr, T, V);
    Vec w(N); for (int i = 0; i < N; i++) w[i] = sqrt(0.5 - 0.5 * cos(2 * PI * i / N));
    Vec acc((size_t)frames * ch); std::vector<Cx> b(N), c(N); Vec L(N / 2 + 1), E(N / 2 + 1), G(N / 2 + 1);
    for (long long at = -N + S; at < frames; at += S) {
        for (int i = 0; i < N; i++) b[i] = w[i] * At(mix, at + i);
        Fft(b, false); double top = 1e-12; for (int f = 0; f <= N / 2; f++) top = std::max(top, std::abs(b[f]));
        for (int f = 0; f <= N / 2; f++) E[f] = L[f] = log(std::abs(b[f]) + top * 1e-4);
        int cut = std::clamp((int)(0.5 * T[std::clamp<long long>((at + N / 2) / HOP, 0, (long long)T.size() - 1)]), 16, N / 4);
        if (tops) {                               // straight lines from one harmonic's peak to the next, level outside them
            size_t h = std::clamp<long long>((at + N / 2) / HOP, 0, (long long)T.size() - 1); const int R = V[h] > 0.5 ? std::clamp((int)llround(N / T[h]), 4, 60) : 20;
            for (int last = -1, c = R; c - R / 2 <= N / 2;) {
                int p = (int)(std::max_element(L.begin() + c - R / 2, L.begin() + std::min(N / 2, c + R / 2) + 1) - L.begin());
                for (int f = last + 1; f <= p; f++) E[f] = last < 0 ? L[p] : L[last] + (L[p] - L[last]) * (f - last) / (p - last);
                for (int f = p + 1; f <= N / 2; f++) E[f] = L[p];
                last = p; c = p + R;
            }
        } else for (int it = 0; it < 12; it++) {  // smooth curve over the tops of the harmonics ("true envelope")
            for (int f = 0; f < N; f++) { int g = f <= N / 2 ? f : N - f; c[f] = it ? std::max(L[g], E[g]) : L[g]; }
            Fft(c, true); for (int q = cut; q <= N - cut; q++) c[q] = 0;
            Fft(c, false); for (int f = 0; f <= N / 2; f++) E[f] = c[f].real();
        }
        for (int f = 0; f <= N / 2; f++) { double q = std::min(f * pitch, N / 2 - 1.0); int i = (int)q; G[f] = exp(std::clamp(E[i] + (E[i + 1] - E[i]) * (q - i) - E[f], -4.6, 3.45)); }   // -40..+30 dB
        for (int k = 0; k < ch; k++) {
            for (int i = 0; i < N; i++) b[i] = w[i] * At(in, ch, frames, at + i, k);
            Fft(b, false); for (int f = 0; f < N; f++) b[f] *= G[f <= N / 2 ? f : N - f]; Fft(b, true);
            for (int i = 0; i < N; i++) if (at + i >= 0 && at + i < frames) acc[(size_t)(at + i) * ch + k] += b[i].real() * w[i] / 2;
        }
    }
    out.resize(acc.size()); for (size_t i = 0; i < acc.size(); i++) out[i] = (float)acc[i];
    if (tops) return;
    double a = 1e-12, e = 1e-12; for (size_t i = 0; i < out.size(); i++) { a += (double)in[i] * in[i]; e += (double)out[i] * out[i]; }
    float g = (float)std::min(4.0, sqrt(a / e)); for (float& v : out) v *= g;      // same loudness as the source
}

// ================================================================ Spectral and Hybrid: phase vocoders
int Zoom(int sr) { return sr > 62000 ? sr > 125000 ? 4 : 2 : 1; }   // blocks grow with the sample rate

// Splits a spectrum into one region per peak: region[bin] = that region's peak bin. reach(bin) = how far a peak must dominate.
template <class R> void PeakRegions(const Vec& m, R reach, std::vector<int>& region) {
    int K = (int)m.size(), last = -1; region.assign(K, 0);
    for (int i = 0; i < K; i++) {
        int r = reach(i); bool top = m[i] > 0;
        for (int q = 1; q <= r && top; q++) top = (i < q || m[i] > m[i - q]) && (i + q >= K || m[i] >= m[i + q]);
        if (!top) continue;
        int cut = last < 0 ? 0 : (int)(std::min_element(m.begin() + last, m.begin() + i + 1) - m.begin());
        for (int j = cut; j < K; j++) region[j] = i;
        last = i;
    }
}

// Peak-locked phase vocoder. Bins around a spectral peak are rotated together, by the angle that keeps the peak's phase running on.
void Vocoder(const float* in, int ch, int frames, const Vec& mix, double stretch, long long n, const Vec& win, int hop, double top01, std::vector<float>& y) {
    const int N = (int)win.size(), K = N / 2 + 1; Vec w(N); for (int i = 0; i < N; i++) w[i] = sqrt(win[i]);
    std::vector<double> acc((size_t)n * ch); Vec den((size_t)n), m(K), ph(K), ph0(K), out(K), out0(K), rot(K); std::vector<Cx> b(N); std::vector<int> reg; bool first = true;
    for (long long f = 1 - N / 2 / hop; f * hop < frames + N / 2; f++) {   // from the first frame that touches the sound
        long long c = f * hop, o = llround(c * stretch);
        for (int i = 0; i < N; i++) b[(i + N / 2) % N] = w[i] * At(mix, c + i - N / 2);   // centred, so phases refer to the middle
        Fft(b, false); double top = 0; for (int j = 0; j < K; j++) { m[j] = std::abs(b[j]); ph[j] = std::arg(b[j]); top = std::max(top, m[j]); }
        if (first || top < 1e-9) { std::fill(rot.begin(), rot.end(), 0.0); first = top < 1e-9; }
        else {
            PeakRegions(m, [](int j) { return j < 150 ? 4 : j < 700 ? 5 : 6; }, reg);
            for (int j = 0; j < K; j++) { int p = reg[j]; double om = 2 * PI * p / N, d = ph[p] - ph0[p] - om * hop; d -= 2 * PI * std::round(d / (2 * PI)); rot[j] = out0[p] + (om + d / hop) * (hop * stretch) - ph[p]; }
        }
        for (int j = 0; j < K; j++) out0[j] = ph[j] + rot[j];
        ph0 = ph;
        for (int k = 0; k < ch; k++) {
            for (int i = 0; i < N; i++) b[(i + N / 2) % N] = w[i] * At(in, ch, frames, c + i - N / 2, k);
            Fft(b, false); for (int j = 0; j < K; j++) { b[j] *= std::polar(j <= top01 * (N / 2) ? 1.0 : 0.0, rot[j]); if (j && j < N / 2) b[N - j] = std::conj(b[j]); }
            b[0] = b[0].real(); b[N / 2] = b[N / 2].real(); Fft(b, true);
            for (int i = 0; i < N; i++) { long long q = o + i - N / 2; if (q >= 0 && q < n) acc[(size_t)q * ch + k] += b[(i + N / 2) % N].real() * w[i]; }
        }
        for (int i = 0; i < N; i++) { long long q = o + i - N / 2; if (q >= 0 && q < n) den[(size_t)q] += win[i]; }
    }
    y.resize(acc.size()); for (size_t i = 0; i < acc.size(); i++) y[i] = (float)(acc[i] / std::max(den[i / ch], 1e-6));
}

void Spectral(const float* in, int ch, int frames, const Vec& mix, int sr, double pitch, double stretch, long long n, std::vector<float>& y) {
    const int Z = Zoom(sr), N = 4096 * Z; Vec W(N); const double c[5] = { .285, .447, .2095, .0524, .0053 };   // analysis x synthesis window
    for (int i = 0; i < N; i++) { for (int k = 0; k < 5; k++) W[i] += c[k] * cos(2 * PI * k * (i - N / 2) / N); W[i] = std::max(W[i], 0.0); }
    Vocoder(in, ch, frames, mix, stretch, n, W, Z * (stretch <= 1.5 ? 1024 : stretch < 2.25 ? 512 : stretch < 3.25 ? 256 : 128), 1 / pitch, y);
}
void CubicResample(const std::vector<float>& x, int ch, double step, std::vector<float>& out) {   // Spectral's: 4-point Catmull-Rom
    int frames = (int)(x.size() / ch); long long n = (long long)out.size() / ch;
    for (long long o = 0; o < n; o++) {
        double t = o * step; long long i = (long long)floor(t); double u = t - i;
        for (int c = 0; c < ch; c++) { double a = At(x.data(), ch, frames, i - 1, c), b = At(x.data(), ch, frames, i, c), d = At(x.data(), ch, frames, i + 1, c), e = At(x.data(), ch, frames, i + 2, c);
            out[o * ch + c] = (float)(b + 0.5 * u * (d - a + u * (2 * a - 5 * b + 4 * d - e + u * (3 * (b - d) + e - a)))); }
    }
}

// The highs of Hybrid: play on until the read point has drifted too far, then crossfade to the best match inside a window around the target.
void SpliceHighs(const std::vector<float>& in, int ch, int frames, int sr, double stretch, long long n, std::vector<float>& y) {
    double k = sr / 44100.0; const int least = (int)(80 * k), half = (int)(120 * k), W = (int)(700 * k), X = (int)(256 * k), dir = stretch > 1 ? 1 : -1;
    Vec mix(frames); for (int i = 0; i < frames; i++) for (int c = 0; c < ch; c++) mix[i] += in[(size_t)i * ch + c] / ch;
    double r = 1 - 1 / stretch, limit = k * (stretch > 1 ? 132 + 270 * r : -170 - 390 * r), land = k * (stretch > 1 ? -134 + 493 * r : 45 - 215 * r);   // the highs run early on purpose
    y.assign((size_t)n * ch, 0.f); std::vector<float> s; long long src = 0, to = 0; int fade = 0;
    for (long long o = 0; o < n; o++, src++, to++) {
        double drift = src - o / stretch;
        if (!fade && o % 32 == 0 && stretch != 1 && dir * (drift - limit) > 0) {
            int centre = (int)llround(land - X * r - drift), a = centre - half, b = centre + half, jump = 0; double best = -9;   // jump lengths that land in the window
            if (dir > 0) b = std::min(b, -least); else a = std::max(a, least);
            for (int d = a; d <= b; d += 2) { long long c = std::max(src, src + d); int L = std::abs(d); Similarity(mix, c, L, L, W, s); if (s[0] > best) { best = s[0]; jump = d; } }
            to = src + jump; fade = X;
        }
        double f = fade ? 0.5 + 0.5 * cos(PI * fade / X) : 0;
        for (int c = 0; c < ch; c++) y[(size_t)o * ch + c] = (float)((1 - f) * At(in.data(), ch, frames, src, c) + (fade ? f * At(in.data(), ch, frames, to, c) : 0));
        if (fade && !--fade) src = to;
    }
}

void Hybrid(const float* in, int ch, int frames, const Vec& mix, int sr, double pitch, double stretch, long long n, std::vector<float>& y) {
    const int Z = Zoom(sr), N = 4096 * Z; Vec W(N); for (int i = 0; i < N; i++) W[i] = pow(sin(PI * i / N), 11.4);
    const bool alone = pitch == 1; const double DULL[3] = { alone ? .8928 : 1, alone ? .0585 : 0, alone ? -.0106 : 0 };   // slightly dull at every ratio, like ShortResample
    const int H = 256; Vec fir(H + 1); double sum = 0, fc = std::min(1800 * pow(std::max(stretch / pitch / 2.5, 1.0), 6.6) / sr, .5);   // past 2.5x output stretch the split climbs, until near 4x nothing is spliced
    for (int i = 0; i <= H; i++) { fir[i] = (i ? sin(2 * PI * fc * i) / (PI * i) : 2 * fc) * (0.5 + 0.5 * cos(PI * i / (H + 1))); sum += (i ? 2 : 1) * fir[i]; }
    std::vector<float> dull((size_t)frames * ch), low(dull.size()), high(dull.size()), a, b; Vec lm(frames);
    for (int i = 0; i < frames; i++) for (int c = 0; c < ch; c++) { double d = 0; for (int j = -2; j <= 2; j++) d += DULL[std::abs(j)] * At(in, ch, frames, i + j, c); dull[(size_t)i * ch + c] = (float)d; }
    for (int i = 0; i < frames; i++) for (int c = 0; c < ch; c++) {
        double d = dull[(size_t)i * ch + c], v = fir[0] * d;
        for (int j = 1; j <= H; j++) v += fir[j] * ((double)At(dull.data(), ch, frames, i - j, c) + At(dull.data(), ch, frames, i + j, c));
        low[(size_t)i * ch + c] = (float)(v / sum); high[(size_t)i * ch + c] = (float)(d - v / sum); lm[i] += low[(size_t)i * ch + c] / (double)ch;
    }
    (void)mix; Vocoder(low.data(), ch, frames, lm, stretch, n, W, Z * (stretch < 2.25 ? 512 : stretch < 3.25 || stretch / pitch < 2.75 ? 256 : 128), 1, a); SpliceHighs(high, ch, frames, sr, stretch, n, b);
    y.resize(a.size()); for (size_t i = 0; i < y.size(); i++) y[i] = a[i] + b[i];
}

// ---------------------------------------------------------------- Spectral+ / Hybrid+
// Attacks cut the sound into pieces. Each piece starts by playing its attack untouched, and no analysis frame looks across a cut, so
// attacks are neither smeared nor doubled. Within a piece the read point is nudged to where the waveform already lines up with what
// is being played, which leaves the vocoder little to rotate: that keeps voices solid instead of phasey.
struct Band { int N; double lo0, lo1, hi0, hi1; };   // block size; fade-in and fade-out edges in Hz
double Scale(int sr) { return exp2(std::round(std::log2(sr / 44100.0))); }   // sizes below are for 44.1 kHz
std::vector<int> Attacks(const Vec& x, int frames, double z) {
    const int B = (int)(128 * z); int n = frames / B + 1; Vec e(n), h(n); double te = 0, th = 0; std::vector<int> at{ 0 };
    for (int i = 0; i < frames; i++) { double d = x[i] - At(x, i - 1); e[i / B] += x[i] * x[i]; h[i / B] += d * d; }
    for (int i = 0; i < n; i++) { te = std::max(te, e[i]); th = std::max(th, h[i]); }
    auto jump = [&](const Vec& v, double top, int i) { double was = 0; for (int j = 1; j <= 8; j++) was = std::max(was, i >= j ? v[i - j] : 0); return v[i] > 4e-3 * top && v[i] > 6 * was; };
    for (int i = 0; i < n; i++) if (jump(e, te, i) || jump(h, th, i)) {
        double peak = 0; int a = i * B, p = a - B / 4; auto d = [&](int j) { return std::max(fabs(At(x, j)), 2 * fabs(At(x, j) - At(x, j - 1))); };   // the exact sample it starts on
        for (int j = a; j < a + 2 * B; j++) peak = std::max(peak, d(j));
        while (p < a + B && d(p) < 0.25 * peak) p++;
        double later = 0; for (int j = a; j < a + 16 * B; j++) later = std::max(later, d(j));
        if (peak < 0.5 * later) continue;         // still far from full level after 6 ms: a soft start, stretch it like the rest
        if (p - at.back() > z * (at.size() > 1 ? 2000 : 100)) at.push_back(p);   // the first one may follow a very short lead-in
    }
    return at;
}

void VocoderPlus(const float* in, int ch, int frames, const Vec& mix, int sr, double stretch, long long n, const std::vector<Band>& bands, int hop, std::vector<float>& y) {
    if (stretch == 1) { y.assign(in, in + (size_t)frames * ch); return; }
    const double k = sr / 44100.0, z = Scale(sr); const int SOFT = (int)(64 * z), D = std::max(1, (int)(4 * z)); auto cuts = Attacks(mix, frames, z); cuts.push_back(frames);
    double e0 = 0, top = 0; for (int i = 0, b = (int)(256 * z); i < frames; i += b) { double e = 0; for (int j = i; j < std::min(frames, i + b); j++) e += mix[j] * mix[j]; if (!i) e0 = e; top = std::max(top, e); }
    const bool startsHot = e0 > 0.1 * top;       // a trimmed sample opens on its attack; a quiet lead-in is not one
    Vec dec(frames / D + 1); for (size_t i = 0; i < dec.size(); i++) for (int j = 0; j < D; j++) dec[i] += At(mix, (long long)i * D + j) / D;
    Vec acc((size_t)n * ch);
    struct State { Vec w, gain, out0, rot, m; std::vector<Cx> a, b; std::vector<int> reg; }; std::vector<State> st(bands.size());
    for (size_t q = 0; q < bands.size(); q++) {
        int N = bands[q].N, K = N / 2 + 1; auto& s = st[q]; s.w.resize(N); s.gain.resize(K); s.out0.resize(K); s.rot.resize(K); s.m.resize(K); s.a.resize(N); s.b.resize(N);
        for (int i = 0; i < N; i++) s.w[i] = 0.5 - 0.5 * cos(2 * PI * i / N);
        for (int j = 0; j < K; j++) { double f = (double)j * sr / N, u = bands[q].lo1 > 0 ? std::clamp((f - bands[q].lo0) / (bands[q].lo1 - bands[q].lo0), 0.0, 1.0) : 1, d = bands[q].hi1 > 0 ? std::clamp((bands[q].hi1 - f) / (bands[q].hi1 - bands[q].hi0), 0.0, 1.0) : 1; s.gain[j] = u * d; }
    }
    for (size_t g = 0; g + 1 < cuts.size(); g++) {
        bool last = g + 2 == cuts.size(), head = g == 0; const int EARLY = (int)(48 * z);       // cut just ahead of each attack, and land the attack itself on time
        long long ia = cuts[g] - (head ? 0 : EARLY), ib = cuts[g + 1] - (last ? 0 : EARLY); double oa = cuts[g] * stretch - (head ? 0 : EARLY), ob = cuts[g + 1] * stretch - (last ? 0 : EARLY);
        const double lin = ib - ia, lout = ob - oa, lead = head ? 0 : EARLY;
        double hold = head && !startsHot ? 0 : std::min(900 * k, 0.4 * std::min(lin, lout)), back = std::min(lin, std::max(4 * hold, 2 * hold / stretch));
        auto source = [&](double u) {            // which input moment belongs at output offset u: attack untouched, then back on schedule soon after
            if (u <= hold) return u; double due = lead + (back - lead) * stretch;
            return u < due ? hold + (u - hold) * (back - hold) / (due - hold) : lead + (u - lead) / stretch;
        };
        long long start = (long long)floor(oa) - (head ? 0 : SOFT), len = std::min(n, (long long)ceil(ob)) - start; if (len <= 0) continue;
        std::vector<Vec> sum(bands.size(), Vec((size_t)len * ch)), den(bands.size(), Vec((size_t)len));
        auto edge = [&](double i, double from) { return std::clamp((i - from) / SOFT, 0.0, 1.0); };
        long long prev = 0; int shift0 = (int)(ia - llround(oa));
        for (long long f = 0;; f++) {
            long long o = llround(oa) + f * hop; if (o > ob + hop) break;
            bool held = o - oa <= hold; long long c = held ? o + shift0 : std::min<long long>(ib, llround(ia + source(o - oa)));
            if (!held) {                          // line up with the natural continuation of what is playing
                long long want = prev + hop; const int R = (int)(420 * k) / D, Wd = (int)(1100 * k) / D; auto score = [&](long long t, int step, const Vec& v, int half) {
                    double p = 0, e1 = 1e-9, e2 = 1e-9; long long a = want / step - half, b2 = t / step - half; for (int i = 0; i < 2 * half; i++) { double u = At(v, a + i), r = At(v, b2 + i); p += u * r; e1 += u * u; e2 += r * r; } return p / sqrt(e1 * e2); };
                double best = -9; long long at = c; for (int d = -R; d <= R; d++) { double v = score(c + d * D, D, dec, Wd / 2) - 0.4 * d * d / (double)(R * R); if (v > best) { best = v; at = c + d * D; } }
                best = -9; long long fine = at; for (int d = -D; d <= D; d++) { double v = score(at + d, 1, mix, (int)(300 * k)); if (v > best) { best = v; fine = at + d; } }
                c = std::clamp<long long>(fine, ia, ib);
            }
            double inFrom = held ? ia - SOFT : ia + hold - SOFT;
            auto mask = [&](long long i) { return (head && held ? 1.0 : edge((double)i, inFrom)) * (last ? 1.0 : 1 - edge((double)i, (double)ib)); };
            auto outMask = [&](long long p) { return held ? 1.0 : edge((double)p, oa + hold - SOFT); };
            for (size_t q = 0; q < bands.size(); q++) {
                auto& s = st[q]; int N = bands[q].N, K = N / 2 + 1;
                if (held) std::fill(s.rot.begin(), s.rot.end(), 0.0);
                for (int i = 0; i < N; i++) { long long p = c + i - N / 2; s.b[(i + N / 2) % N] = s.w[i] * mask(p) * At(mix, p); }
                Fft(s.b, false); for (int j = 0; j < K; j++) s.m[j] = std::abs(s.b[j]);
                if (!held) {                      // phase step measured over exactly one hop, so nothing needs unwrapping
                    for (int i = 0; i < N; i++) { long long p = c - hop + i - N / 2; s.a[(i + N / 2) % N] = s.w[i] * mask(p + hop) * At(mix, p); }
                    Fft(s.a, false); PeakRegions(s.m, [](int) { return 2; }, s.reg);
                    for (int j = 0; j < K; j++) { int p = s.reg[j]; s.rot[j] = s.out0[p] - std::arg(s.a[p]); }
                }
                for (int j = 0; j < K; j++) s.out0[j] = std::arg(s.b[j]) + s.rot[j];
                for (int e = 0; e < ch; e++) {
                    for (int i = 0; i < N; i++) { long long p = c + i - N / 2; s.a[(i + N / 2) % N] = s.w[i] * mask(p) * At(in, ch, frames, p, e); }
                    Fft(s.a, false); for (int j = 0; j < K; j++) { s.a[j] *= std::polar(s.gain[j], s.rot[j]); if (j && j < N / 2) s.a[N - j] = std::conj(s.a[j]); }
                    s.a[0] = s.a[0].real(); s.a[N / 2] = s.a[N / 2].real(); Fft(s.a, true);
                    for (int i = 0; i < N; i++) { long long p = o + i - N / 2, z = p - start; if (z >= 0 && z < len) sum[q][(size_t)z * ch + e] += s.a[(i + N / 2) % N].real() * s.w[i] * outMask(p); }
                }
                for (int i = 0; i < N; i++) { long long p = o + i - N / 2, z = p - start; if (z >= 0 && z < len) den[q][(size_t)z] += s.w[i] * s.w[i] * outMask(p) * mask(c + i - N / 2); }
            }
            prev = c;
        }
        for (long long i = 0; i < len; i++) {
            long long p = start + i; if (p < 0 || p >= n) continue;
            double fade = head ? 1 : edge((double)p, oa - SOFT); if (!last) fade *= 1 - edge((double)p, ob - SOFT);   // short joins between pieces
            for (size_t q = 0; q < bands.size(); q++) for (int e = 0; e < ch; e++) acc[(size_t)p * ch + e] += fade * sum[q][(size_t)i * ch + e] / std::max(den[q][(size_t)i], 0.05);
        }
    }
    y.resize(acc.size()); for (size_t i = 0; i < acc.size(); i++) y[i] = (float)acc[i];
}
void SpectralPlus(const float* in, int ch, int frames, const Vec& mix, int sr, double, double stretch, long long n, std::vector<float>& y) { const double z = Scale(sr); VocoderPlus(in, ch, frames, mix, sr, stretch, n, { { (int)(4096 * z), 0, 0, 0, 0 } }, (int)(512 * z), y); }
void HybridPlus(const float* in, int ch, int frames, const Vec& mix, int sr, double, double stretch, long long n, std::vector<float>& y) {   // long blocks for low notes, short ones for detail
    const double z = Scale(sr); VocoderPlus(in, ch, frames, mix, sr, stretch, n, { { (int)(4096 * z), 0, 0, 1000, 1500 }, { (int)(2048 * z), 1000, 1500, 4000, 6000 }, { (int)(1024 * z), 4000, 6000, 0, 0 } }, (int)(256 * z), y);
}
} // namespace

using Engine = VoiceShiftEngine;
static void voiceShiftCore(const float* in, int ch, int frames, int sr, VoiceShiftEngine mode, double pitch, double stretch, std::vector<float>& out, bool keepFormants) {
    if (frames <= 0 || ch <= 0) { out.clear(); return; }
    if (pitch == 1 && stretch == 1) { out.assign(in, in + (size_t)frames * ch); return; }
    out.assign((size_t)llround(frames * stretch) * ch, 0.f);
    Vec mix(frames); for (int i = 0; i < frames; i++) for (int c = 0; c < ch; c++) mix[i] += in[(size_t)i * ch + c] / (double)ch;
    if (mode == VoiceShiftEngine::Mono) { Monophonic(in, ch, frames, mix, sr, pitch, stretch, out); return; }
    if (mode == VoiceShiftEngine::MonoPlus) { MonophonicPlus(in, ch, frames, mix, sr, pitch, stretch, out); return; }
    const bool plus = mode == Engine::SpeechPlus || mode == Engine::HybridPlus || mode == Engine::SpectralPlus;
    auto lengthen = [&](const float* x, double by, long long n, std::vector<float>& y) {
        switch (mode) {
            case Engine::Hybrid:       Hybrid(x, ch, frames, mix, sr, pitch, by, n, y); break;
            case Engine::Spectral:     Spectral(x, ch, frames, mix, sr, pitch, by, n, y); break;
            case Engine::HybridPlus:   HybridPlus(x, ch, frames, mix, sr, pitch, by, n, y); break;
            case Engine::SpectralPlus: SpectralPlus(x, ch, frames, mix, sr, pitch, by, n, y); break;
            case Engine::SpeechPlus:   SplicePlus(x, ch, frames, mix, sr, by, n, y); break;
            default:                   Splice(x, ch, frames, mix, sr, by, n, y); break;
        }
    };
    if (pitch == 1) { lengthen(in, stretch, (long long)out.size() / ch, out); return; }
    double s = pitch * stretch; std::vector<float> y, held;
    if ((plus || mode == Engine::Hybrid) && keepFormants) {
        HoldFormants(in, ch, frames, mix, sr, pitch, mode != Engine::SpeechPlus, held); in = held.data();
        for (int i = 0; i < frames; i++) { mix[i] = 0; for (int c = 0; c < ch; c++) mix[i] += in[(size_t)i * ch + c] / (double)ch; }
    }
    if ((mode == Engine::HybridPlus || mode == Engine::SpectralPlus) && pitch >= 4 && sr >= 11025) {   // very high notes push the source's top half out of range: drop it first, for speed
        const int hf = (frames + 1) / 2; std::vector<float> hs((size_t)hf * ch), src(in, in + (size_t)frames * ch); LongResample(src, ch, 2, hs);
        const size_t n = out.size(); voiceShiftCore(hs.data(), ch, hf, sr / 2, mode, pitch / 2, stretch * 2, out, false); out.resize(n); return;
    }
    if (s == 1) y.assign(in, in + (size_t)frames * ch); else lengthen(in, s, llround(frames * s), y);
    (plus ? LongResample : mode == Engine::Spectral ? CubicResample : ShortResample)(y, ch, pitch, out);
}

juce::AudioBuffer<float> processVoiceShift(const juce::AudioBuffer<float>& input, const VoiceShiftParams& params)
{
    const int ch = input.getNumChannels(), n = input.getNumSamples();
    const double ratio = params.stretchRatio > 0.0 ? params.stretchRatio : 1.0;
    const int outLen = static_cast<int>(std::llround(n * ratio));
    juce::AudioBuffer<float> out(ch, std::max(outLen, 0));
    out.clear();
    if (ch <= 0 || n <= 0 || outLen <= 0) return out;

    std::vector<float> inter(static_cast<size_t>(n) * ch), res;
    for (int c = 0; c < ch; ++c) {
        const float* s = input.getReadPointer(c);
        for (int i = 0; i < n; ++i) inter[static_cast<size_t>(i) * ch + c] = s[i];
    }
    const double pitch = std::pow(2.0, params.pitchShiftSemitones / 12.0);
    const int sr = std::max(8000, static_cast<int>(std::lround(params.sampleRate)));
    voiceShiftCore(inter.data(), ch, n, sr, params.engine, pitch, ratio, res,
                   params.formantPreserve);
    const int got = std::min(outLen, static_cast<int>(res.size() / ch));
    for (int c = 0; c < ch; ++c) {
        float* d = out.getWritePointer(c);
        for (int i = 0; i < got; ++i) d[i] = res[static_cast<size_t>(i) * ch + c];
    }
    return out;
}

// ================================================================ Realtime form (sampler voices)

static void analyseSpectral(const juce::AudioBuffer<float>& source, const Vec& mix, int sr, VoiceAnalysis& a)
{
    const int ch = source.getNumChannels(), n = source.getNumSamples(); const double k = sr / 44100.0;
    a.scale = SpectralPool::scaleFor(sr);
    if (a.engine == VoiceShiftEngine::Hybrid) {
        const int H = 256; Vec fir(H + 1); double sum = 0; const double fc = 1800.0 / sr;
        for (int i = 0; i <= H; i++) { fir[(size_t)i] = (i ? sin(2 * PI * fc * i) / (PI * i) : 2 * fc) * (0.5 + 0.5 * cos(PI * i / (H + 1))); sum += (i ? 2 : 1) * fir[(size_t)i]; }
        a.low.setSize(ch, n); a.high.setSize(ch, n);
        for (int c = 0; c < ch; c++) {
            const float* s = source.getReadPointer(c); float *lo = a.low.getWritePointer(c), *hi = a.high.getWritePointer(c);
            for (int i = 0; i < n; i++) {
                double v = fir[0] * s[i];
                for (int j = 1; j <= H; j++) v += fir[(size_t)j] * ((i >= j ? s[i - j] : 0.0) + (i + j < n ? s[i + j] : 0.0));
                lo[i] = (float)(v / sum); hi[i] = s[i] - lo[i];
            }
        }
        Vec hm((size_t)n, 0.0); for (int c = 0; c < ch; c++) { const float* s = a.high.getReadPointer(c); for (int i = 0; i < n; i++) hm[(size_t)i] += s[i] / (double)ch; }
        const int lo = (int)(150 * k), hi = (int)(420 * k), W = (int)(700 * k); std::vector<float> s;
        for (int c = 0; c < n; c += HOP) { Similarity(hm, c, lo, hi, W, s); a.highLag.push_back((float)(lo + (int)(std::max_element(s.begin(), s.end()) - s.begin()))); }
    } else if (a.engine != VoiceShiftEngine::Spectral) {
        a.cuts = Attacks(mix, n, a.scale); a.cuts.push_back(n);
        double e0 = 0, top = 0; for (int i = 0, b = 256 * a.scale; i < n; i += b) { double e = 0; for (int j = i; j < std::min(n, i + b); j++) e += mix[(size_t)j] * mix[(size_t)j]; if (!i) e0 = e; top = std::max(top, e); }
        a.startsHot = e0 > 0.1 * top;             // a trimmed sample opens on its attack; a quiet lead-in is not one
        const int D = 4 * a.scale; a.mix.assign(mix.begin(), mix.end()); a.mixLow.assign((size_t)(n / D + 1), 0.f);
        for (int i = 0; i < n; i++) a.mixLow[(size_t)(i / D)] += a.mix[(size_t)i] / (float)D;
    }
}

std::shared_ptr<const VoiceAnalysis> analyseVoice(const juce::AudioBuffer<float>& source, double sampleRate, VoiceShiftEngine engine)
{
    auto a = std::make_shared<VoiceAnalysis>();
    a->engine = engine;
    const int ch = source.getNumChannels(), n = source.getNumSamples();
    if (ch <= 0 || n <= 0) return a;
    const int sr = std::max(8000, static_cast<int>(std::lround(sampleRate)));
    const double k = sr / 44100.0;
    a->k = k;
    Vec mix(static_cast<size_t>(n), 0.0);
    for (int c = 0; c < ch; ++c) { const float* s = source.getReadPointer(c); for (int i = 0; i < n; ++i) mix[(size_t)i] += s[i] / (double)ch; }

    if (engine == VoiceShiftEngine::Mono) {
        Vec T = Periods(mix, sr); auto m = Marks(mix, T);
        a->period.assign(T.begin(), T.end());
        for (long long v : m) a->marks.push_back((double)v);
    } else if (engine == VoiceShiftEngine::MonoPlus) {
        Vec T, V; PeriodsPlus(mix, sr, T, V);
        a->marks = MarksPlus(mix, T);
        a->period.assign(T.begin(), T.end());
        a->voiced.assign(V.begin(), V.end());
    } else {                                      // Speech / Speech+ (and the Hybrid / Spectral fallback): the splice lag of every hop, as Splice / SplicePlus pick it
        const int lo = (int)(200 * k), hi = (int)(510 * k), W = (int)(700 * k); std::vector<float> s;
        for (size_t c = 0; c < mix.size(); c += HOP) {
            Similarity(mix, (long long)c, lo, hi, W, s); float best = *std::max_element(s.begin(), s.end()); size_t j = 0;
            while (s[j] < best - 0.03f * fabs(best)) j++;
            while (j + 1 < s.size() && s[j + 1] > s[j]) j++;
            a->lag.push_back((float)(lo + (int)j)); a->match.push_back(std::clamp(s[j], 0.f, 1.f));
        }
        if (engine == VoiceShiftEngine::SpeechPlus) {   // sudden 4x energy jumps, one flag per hop
            Vec e((size_t)(n / HOP + 1)); double top = 0;
            for (int i = 0; i < n; i++) e[(size_t)(i / HOP)] += mix[(size_t)i] * mix[(size_t)i];
            for (double v : e) top = std::max(top, v);
            a->attack.assign(e.size(), 0);
            for (int i = 0; i < (int)e.size(); i++) { double before = 0; for (int j = 1; j <= 6; j++) before = std::max(before, i >= j ? e[(size_t)(i - j)] : 0); a->attack[(size_t)i] = e[(size_t)i] > 1e-3 * top && e[(size_t)i] > 4 * before; }
        }
    }
    if (isSpectralEngine(engine)) analyseSpectral(source, mix, sr, *a);
    return a;
}

namespace {
float Cubic(const juce::AudioBuffer<float>& b, int c, double pos, double lo, double hi) {
    pos = std::clamp(pos, lo, hi);
    const float* x = b.getReadPointer(c); const int n = b.getNumSamples(), i0 = (int)pos; const float t = (float)(pos - i0);
    auto g = [&](int i) { return x[std::clamp(i, 0, n - 1)]; };
    const float ym1 = g(i0 - 1), y0 = g(i0), y1 = g(i0 + 1), y2 = g(i0 + 2);
    const float c1 = 0.5f * (y1 - ym1), c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2, c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
    return ((c3 * t + c2) * t + c1) * t + y0;
}
template <class V> double HopAt(const std::vector<V>& v, double pos) {   // per-hop table, linearly interpolated
    if (v.empty()) return 0;
    const double h = std::clamp(pos / HOP, 0.0, (double)v.size() - 1); const size_t q = (size_t)h;
    return v[q] + ((double)v[std::min(q + 1, v.size() - 1)] - v[q]) * (h - q);
}
double FadeC(double x) { double s = sin(PI / 2 * std::clamp(x, 0.0, 1.0)); return s * s * s; }   // continuous Fade()
}

// ---------------------------------------------------------------- live Hybrid / Spectral
// The source is stretched by pitch / speed into a ring buffer, block by block, just ahead of a read head that runs
// through it at the note's pitch. So pitch may move on every sample, while blocks only care where the time head is.
using Cf = std::complex<float>;
// Radix-4 Stockham FFT, SSE2. JUCE's portable one made note starts too heavy.
struct FastFft {
    int n; std::vector<Cf> tw;
    explicit FastFft(int size) : n(size), tw((size_t)size) { for (int i = 0; i < n; i++) tw[(size_t)i] = Cf((float)cos(2 * PI * i / n), (float)-sin(2 * PI * i / n)); }
    static __m128 mul(__m128 a, Cf w) { return _mm_add_ps(_mm_mul_ps(a, _mm_set1_ps(w.real())), _mm_mul_ps(_mm_shuffle_ps(a, a, 0xB1), _mm_setr_ps(-w.imag(), w.imag(), -w.imag(), w.imag()))); }
    static __m128 mulj(__m128 a) { return _mm_mul_ps(_mm_shuffle_ps(a, a, 0xB1), _mm_setr_ps(-1, 1, -1, 1)); }
    void run(Cf* x, Cf* out, bool inverse) const noexcept {   // overwrites x
        if (inverse) for (int i = 0; i < n; i++) x[i] = std::conj(x[i]);
        Cf *a = x, *b = out; int s = 1, m = n;
        for (; m >= 4; std::swap(a, b), s *= 4, m /= 4) for (int p = 0, h = m / 4; p < h; p++) {
            const Cf w1 = tw[(size_t)(p * s)], w2 = tw[(size_t)(2 * p * s)], w3 = tw[(size_t)(3 * p * s)];
            const float *A = (const float*)(a + s * p), *B = (const float*)(a + s * (p + h)), *C = (const float*)(a + s * (p + 2 * h)), *E = (const float*)(a + s * (p + 3 * h)); float* o = (float*)(b + s * 4 * p);
            __m128 r0, r1, r2, r3; auto turn = [&](__m128 va, __m128 vb, __m128 vc, __m128 vd) {
                const __m128 ac = _mm_add_ps(va, vc), am = _mm_sub_ps(va, vc), bd = _mm_add_ps(vb, vd), jb = mulj(_mm_sub_ps(vb, vd));
                r0 = _mm_add_ps(ac, bd); r1 = mul(_mm_sub_ps(am, jb), w1); r2 = mul(_mm_sub_ps(ac, bd), w2); r3 = mul(_mm_add_ps(am, jb), w3); };
            if (s == 1) { auto one = [](const float* f) { return _mm_loadl_pi(_mm_setzero_ps(), (const __m64*)f); }; turn(one(A), one(B), one(C), one(E)); _mm_storeu_ps(o, _mm_movelh_ps(r0, r1)); _mm_storeu_ps(o + 4, _mm_movelh_ps(r2, r3)); }
            else for (int q = 0; q < 2 * s; q += 4) { turn(_mm_loadu_ps(A + q), _mm_loadu_ps(B + q), _mm_loadu_ps(C + q), _mm_loadu_ps(E + q)); _mm_storeu_ps(o + q, r0); _mm_storeu_ps(o + 2 * s + q, r1); _mm_storeu_ps(o + 4 * s + q, r2); _mm_storeu_ps(o + 6 * s + q, r3); }
        }
        if (m == 2) { for (int q = 0; q < s; q++) { const Cf u = a[q], v = a[q + s]; b[q] = u + v; b[q + s] = u - v; } std::swap(a, b); }
        if (a != out) std::copy(a, a + n, out);
        if (inverse) for (int i = 0; i < n; i++) out[i] = std::conj(out[i]) * (1.0f / (float)n);
    }
};
struct SpectralPool::Scratch {                    // used within one block, so all notes of a pool share it
    std::array<std::unique_ptr<FastFft>, 5> fft; std::vector<Cf> in, a, b, rot; std::vector<float> mag, hann[5], classic[2]; std::vector<int> region;
};
struct SpectralState {
    bool busy = false; SpectralPool::Scratch* sc = nullptr; int cap = 0;   // cap: longest block
    struct BandBuf { int size = 0; std::vector<float> l, r, den; std::vector<Cf> out; };
    std::array<BandBuf, 3> band; std::vector<float> ringL, ringR, tailL, tailR;
    bool started = false, first = true, edged = false; int dir = 1;
    double rd = 0, last = 0, lastVel = 0, c0 = 0, hold = 0, err = 0, due = 1, srcTo = 0, lead = 0; long long next = 0, made = 0, prev = 0;   // positions in stretched samples; c0, srcTo, prev in source samples
    double tail = 0, tailEnd = 0, fade = 0;
    double hr = 0, hoff = 0, hf = 0;              // Hybrid's highs: read head, second head, fade
};
void SpectralGiveBack::operator()(SpectralState* s) const noexcept { s->busy = false; }

SpectralPool::SpectralPool(int notes, int scale) : scale_(std::clamp(scale, 1, 4)), scratch_(std::make_unique<Scratch>())
{
    const int N = 4096 * scale_; auto& s = *scratch_;
    for (int o = 0; (1024 << o) <= N; o++) s.fft[(size_t)o] = std::make_unique<FastFft>(1024 << o);
    s.in.resize(N); s.a.resize(N); s.b.resize(N); s.rot.resize(N / 2 + 1); s.mag.resize(N / 2 + 1); s.region.resize(N / 2 + 1);
    for (int q = 0; q < 5; q++) for (int i = 0, M = N >> q; i < M; i++) s.hann[q].push_back((float)(0.5 - 0.5 * cos(2 * PI * i / M)));   // + engines: Hann, applied twice
    for (int i = 0; i < N; i++) {                 // classic windows, see Spectral() and Hybrid()
        const double u = 2 * PI * (i - N / 2) / N, spec = .285 + .447 * cos(u) + .2095 * cos(2 * u) + .0524 * cos(3 * u) + .0053 * cos(4 * u);
        s.classic[0].push_back((float)sqrt(std::max(spec, 0.0))); s.classic[1].push_back((float)pow(sin(PI * i / N), 5.7));
    }
    for (int n = 0; n < notes; n++) {
        auto st = std::make_unique<SpectralState>(); st->sc = &s; st->cap = N;
        for (int q = 0; q < 3; q++) { auto& b = st->band[(size_t)q]; b.size = q ? N : 2 * N; b.l.resize(b.size); b.r.resize(b.size); b.den.resize(b.size); b.out.resize((N >> q) / 2 + 1); }
        st->ringL.resize(2 * N); st->ringR.resize(2 * N); st->tailL.resize(260 * scale_ + 8); st->tailR.resize(st->tailL.size());
        states_.push_back(std::move(st));
    }
}
SpectralPool::~SpectralPool() = default;
int SpectralPool::scaleFor(double sampleRate) noexcept { return std::clamp((int)exp2(std::round(std::log2(std::max(sampleRate, 8000.0) / 44100.0))), 1, 4); }
SpectralLease SpectralPool::take() noexcept {
    for (auto& s : states_) if (!s->busy) { s->busy = true; s->started = false; return SpectralLease(s.get()); }
    return {};
}

namespace {
struct LiveBand { int shift; double lo0, lo1, hi0, hi1; };   // block = longest >> shift; fade-in and fade-out edges in Hz
const LiveBand ONE[1] = { { 0, 0, 0, 0, 0 } }, THREE[3] = { { 0, 0, 0, 1000, 1500 }, { 1, 1000, 1500, 4000, 6000 }, { 2, 4000, 6000, 0, 0 } };

struct SpectralRender {
    SpectralState& s; const juce::AudioBuffer<float>& src; const VoiceAnalysis& a; double lo, hi;
    const bool hybrid = a.engine == VoiceShiftEngine::Hybrid, plus = a.engine == VoiceShiftEngine::HybridPlus || a.engine == VoiceShiftEngine::SpectralPlus, three = a.engine == VoiceShiftEngine::HybridPlus;
    const LiveBand* bands = three ? THREE : ONE; const int nb = three ? 3 : 1, z = a.scale, N0 = 4096 * z, hop = (three ? 512 : 1024) * z, RING = (int)s.ringL.size() - 1;
    const double soft = 64.0 * z, early = 48.0 * z;

    // Source time runs forward in here: a reversed note reads the sample mirrored.
    void begin(double at, double pos, double rate, bool noteStart = false) {   // at: the source sample to start on while the time head is at pos
        for (int q = 0; q < nb; q++) { auto& b = s.band[(size_t)q]; std::fill(b.l.begin(), b.l.end(), 0.f); std::fill(b.r.begin(), b.r.end(), 0.f); std::fill(b.den.begin(), b.den.end(), 0.f); }
        s.rd = 0; s.next = 0; s.made = 0; s.first = true; s.c0 = at; s.hold = 0; s.edged = false; s.srcTo = 1e18; s.hr = at; s.hoff = 0; s.hf = 0; s.lead = 0;
        if (plus && s.dir > 0) {
            int cut = -1; for (size_t i = 0; i + 1 < a.cuts.size() && a.cuts[i] <= at + early + 1; i++) cut = (int)i;   // the attack this piece starts on
            const bool onAttack = cut >= 0 && fabs(at - a.cuts[(size_t)cut]) < 200 * z && (cut > 0 || a.startsHot);
            size_t next = (size_t)(cut + 1); if (onAttack) while (next + 1 < a.cuts.size() && a.cuts[next] < at + 500 * a.k) next++;   // onsets this close are one attack
            if (next + 1 < a.cuts.size()) s.srcTo = a.cuts[next] - early;   // and the one it must stop before
            const double left = std::min(s.srcTo, (double)src.getNumSamples()) - at;   // every piece opens as recorded, attack or not
            if (noteStart && !onAttack && s.srcTo < at + 500 * a.k) { s.c0 = s.srcTo - left / rate; s.lead = 1e18; return; }   // a few ms before the first attack: play them straight, so that it lands on time
            s.hold = std::max(0.0, std::min(900 * a.k, 0.4 * std::min(left, left / rate)));
            s.edged = cut > 0 && onAttack;
        }
        if (s.hold > 6 * soft) s.lead = s.hold - soft;
        s.err = at - pos + s.hold * (1 - rate); s.due = std::max(4 * s.hold / rate, 2 * s.hold);
    }

    static float score(const std::vector<float>& v, long long a0, long long b0, int n) {   // normalised match of two spans
        const long long L = (long long)v.size(); const long long m = std::max(0LL, std::max(-a0, -b0)), e = std::min<long long>(n, L - std::max(a0, b0)); if (e - m < 8) return 0;
        const float *x = v.data() + a0 + m, *y = v.data() + b0 + m; const int c = (int)(e - m); float p[8] = {}, ex[8] = {}, ey[8] = {}; int i = 0;
        for (; i + 8 <= c; i += 8) for (int j = 0; j < 8; j++) { p[j] += x[i + j] * y[i + j]; ex[j] += x[i + j] * x[i + j]; ey[j] += y[i + j] * y[i + j]; }
        float P = 0, X = 1e-9f, Y = 1e-9f; for (int j = 0; j < 8; j++) { P += p[j]; X += ex[j]; Y += ey[j]; }
        return P / std::sqrt(X * Y);
    }
    long long lineUp(long long c, long long want) const {   // nudge c to where the waveform continues what is playing
        const int D = 4 * z, R = (int)(420 * a.k) / D, half = (int)(550 * a.k) / D, fineHalf = (int)(300 * a.k); float best = -9; long long at = c;
        for (int d = -R; d <= R; d++) { const float v = score(a.mixLow, want / D - half, (c + (long long)d * D) / D - half, 2 * half) - 0.4f * d * d / (float)(R * R); if (v > best) { best = v; at = c + (long long)d * D; } }
        best = -9; long long fine = at; for (int d = -D; d <= D; d++) { const float v = score(a.mix, want - fineHalf, at + d - fineHalf, 2 * fineHalf); if (v > best) { best = v; fine = at + d; } }
        return fine;
    }

    void block(double pos, double rate, double cut) {   // adds the block centred on stretched sample s.next
        auto& sc = *s.sc; const long long o = s.next; const bool held = s.first || (double)o <= s.hold;
        long long c;
        if (held) c = llround(s.c0) + o;
        else {
            c = llround(pos + ((double)o - s.rd) * rate + s.err * std::max(0.0, 1 - (o - s.hold) / std::max(1.0, s.due - s.hold)));
            c = std::min<long long>(c, (long long)std::min(s.srcTo, s.dir > 0 ? hi : -lo));
            if (plus && s.dir > 0) c = std::clamp<long long>(lineUp(c, s.prev + hop), (long long)s.c0, (long long)std::max(s.c0, std::min(s.srcTo, hi)));
        }
        const juce::AudioBuffer<float>& from = hybrid ? a.low : src;
        const float *x0 = from.getReadPointer(0), *x1 = from.getReadPointer(from.getNumChannels() > 1 ? 1 : 0);
        const long long rlo = (long long)ceil(lo), rhi = (long long)floor(hi);
        const double inFrom = held ? (s.edged ? s.c0 - soft : -1e18) : s.hold > 0 ? s.c0 + s.hold - soft : -1e18, outFrom = held || s.hold <= 0 ? -1e18 : s.hold - soft;
        auto edge = [&](double i, double f) { return f < -1e17 ? 1.f : (float)std::clamp((i - f) / soft, 0.0, 1.0); };
        auto whole = [&](long long p0, long long p1) { return (double)p0 >= inFrom + soft && (double)p1 <= s.srcTo; };   // mask() is 1 all the way
        auto mask = [&](long long p) { return edge((double)p, inFrom) * (s.srcTo > 1e17 ? 1.f : 1 - edge((double)p, s.srcTo)); };
        for (int q = 0; q < nb; q++) {
            const int N = N0 >> bands[q].shift, H = N / 2;
            const int K = bands[q].hi1 > 0 ? std::min(H + 1, (int)(bands[q].hi1 / (44100 * a.k) * N) + 50) : H + 1;   // bins above are silent in this band; the margin is for peaks just outside
            const std::vector<float>& w = plus ? sc.hann[bands[q].shift + (s.cap == N0 ? 0 : s.cap == 2 * N0 ? 1 : 2)] : sc.classic[hybrid ? 1 : 0]; const int wStep = plus ? 1 : s.cap / N;
            int order = 0; while ((1024 << order) < N) order++; const auto& fft = *sc.fft[(size_t)order]; auto& b = s.band[(size_t)q];
            auto grab = [&](long long at, long long maskAt) {
                if (s.dir > 0 && at - H >= rlo && at + H <= rhi && whole(at - H + maskAt, at + H + maskAt)) {
                    const float *l = x0 + at - H, *r = x1 + at - H, *v = w.data(); float* in = (float*)sc.in.data();
                    for (int half = 0; half < 2; half++) { float* to = in + (half ? 0 : N); for (int i = half * H, e = i + H; i < e; i++, to += 2) { const float g = v[i * wStep]; to[0] = g * l[i]; to[1] = g * r[i]; } }
                    return;
                }
                for (int i = 0; i < N; i++) {
                    const long long p = at + i - H, r = s.dir > 0 ? p : -p; const float g = r >= rlo && r <= rhi ? w[(size_t)(i * wStep)] * mask(p + maskAt) : 0.f;
                    sc.in[(size_t)(i < H ? i + H : i - H)] = g != 0.f ? Cf(g * x0[r], g * x1[r]) : Cf();
                }
            };
            auto mid = [&](const std::vector<Cf>& f, int j) { const Cf u = f[(size_t)j], v = std::conj(f[(size_t)(j ? N - j : 0)]); const Cf d = u - v; return 0.25f * (u + v + Cf(d.imag(), -d.real())); };   // spectrum of (L + R) / 2 out of the packed pair
            auto unit = [](Cf v) { const float m = std::sqrt(v.real() * v.real() + v.imag() * v.imag()); return m > 1e-12f ? v / m : Cf(1, 0); };
            grab(c, 0); fft.run(sc.in.data(), sc.b.data(), false);
            if (held) std::fill(sc.rot.begin(), sc.rot.begin() + K, Cf(1, 0));
            else {                                // turn each peak's region by what the peak still owes after exactly one hop
                for (int j = 0; j < K; j++) { const Cf m = mid(sc.b, j); sc.mag[(size_t)j] = m.real() * m.real() + m.imag() * m.imag(); }
                regions(K);
                grab(c - hop, hop); fft.run(sc.in.data(), sc.a.data(), false);
                for (int j = 0, was = -1; j < K; j++) { const int p = sc.region[(size_t)j]; if (p == was) { sc.rot[(size_t)j] = sc.rot[(size_t)(j - 1)]; continue; } was = p; sc.rot[(size_t)j] = b.out[(size_t)p] * std::conj(unit(mid(sc.a, p))); }
            }
            for (int j = 0; j < K; j++) {
                b.out[(size_t)j] = unit(mid(sc.b, j)) * sc.rot[(size_t)j];
                const double f = (double)j / N; const double hz = f * 44100 * a.k; double g = f < cut ? 1 : 0;
                if (bands[q].lo1 > 0) g *= std::clamp((hz - bands[q].lo0) / (bands[q].lo1 - bands[q].lo0), 0.0, 1.0);
                if (bands[q].hi1 > 0) g *= std::clamp((bands[q].hi1 - hz) / (bands[q].hi1 - bands[q].hi0), 0.0, 1.0);
                const Cf r = sc.rot[(size_t)j] * (float)g; const int m = N - j;
                if (j == 0 || j == H) sc.b[(size_t)j] *= r.real(); else { sc.b[(size_t)j] *= r; sc.b[(size_t)m] *= std::conj(r); }
            }
            if (K <= H) { std::fill(sc.b.begin() + K, sc.b.begin() + (N - K + 1), Cf()); std::fill(b.out.begin() + K, b.out.end(), Cf(1, 0)); }
            fft.run(sc.b.data(), sc.in.data(), true);
            const int R = b.size - 1; const bool even = whole(c - H, c + H);
            for (int i = (int)std::max(0LL, s.made - o + H); i < N; i++) {   // from what has not been played yet
                const long long p = o + i - H;
                const float v = w[(size_t)(i * wStep)] * edge((double)p, outFrom); if (v == 0.f) continue;
                const Cf y = sc.in[(size_t)(i < H ? i + H : i - H)]; const size_t t = (size_t)(p & R);
                b.l[t] += y.real() * v; b.r[t] += y.imag() * v; b.den[t] += v * w[(size_t)(i * wStep)] * (even ? 1.f : mask(c + i - H));
            }
        }
        s.prev = c; s.first = false; s.next += hop;
        const long long done = s.next - N0 / 2 + N0 / 32;   // the next block's window is still ~0 there
        for (long long p = s.made; p < done; p++) {
            float l = 0, r = 0;
            for (int q = 0; q < nb; q++) { auto& b = s.band[(size_t)q]; const size_t t = (size_t)(p & (b.size - 1)); const float d = 1 / std::max(b.den[t], 0.05f); l += b.l[t] * d; r += b.r[t] * d; b.l[t] = b.r[t] = b.den[t] = 0; }
            s.ringL[(size_t)(p & RING)] = l; s.ringR[(size_t)(p & RING)] = r;
        }
        s.made = std::max(s.made, done);
    }

    void regions(int K) {                  // region[bin] = the peak whose region it is in; borders at the quietest bin between
        auto& m = s.sc->mag; auto& g = s.sc->region; int last = -1, from = 0;
        for (int i = 0; i < K; i++) {
            if (!(m[(size_t)i] > 0)) continue;
            const int r = plus ? 2 : i < 150 ? 4 : i < 700 ? 5 : 6; bool top = true;
            for (int q = 1; q <= r && top; q++) top = (i < q || m[(size_t)i] > m[(size_t)(i - q)]) && (i + q >= K || m[(size_t)i] >= m[(size_t)(i + q)]);
            if (!top) continue;
            if (last >= 0) { const int cut = (int)(std::min_element(m.begin() + last, m.begin() + i + 1) - m.begin()); std::fill(g.begin() + from, g.begin() + cut, last); from = cut; }
            last = i;
        }
        std::fill(g.begin() + from, g.begin() + K, std::max(last, 0));
    }

    static float hermite(float ym1, float y0, float y1, float y2, float t) {
        const float c1 = 0.5f * (y1 - ym1), c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2, c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1); return ((c3 * t + c2) * t + c1) * t + y0;
    }
    float ring(const std::vector<float>& v, double at) const {
        const long long i = (long long)at; auto g = [&](long long k) { return k < 0 ? 0.f : v[(size_t)(k & RING)]; }; return hermite(g(i - 1), g(i), g(i + 1), g(i + 2), (float)(at - i));
    }

    // The opening of a piece is the source as recorded, so until s.lead it is read straight from the sample. That leaves
    // time to compute its blocks a few at a time: a chord would otherwise compute five blocks per note in one callback.
    void direct(double at, double cut, float out[2]) const {
        const int c1 = src.getNumChannels() > 1 ? 1 : 0; out[0] = out[1] = 0;
        if (cut >= 0.5) { if (at < lo || at > hi) return; out[0] = (float)Cubic(src, 0, at, lo, hi); out[1] = (float)Cubic(src, c1, at, lo, hi); return; }
        const double W = 8 / cut; const long long from = std::max((long long)ceil(at - W), (long long)ceil(lo)), to = std::min((long long)floor(at + W), (long long)floor(hi));
        const float *x0 = src.getReadPointer(0), *x1 = src.getReadPointer(c1); double l = 0, r = 0;   // windowed sinc
        const double w = 2 * PI * cut, h = PI / W; double u = (double)from - at; Cx a1 = std::polar(1.0, w * u), a2 = std::polar(1.0, h * u); const Cx d1 = std::polar(1.0, w), d2 = std::polar(1.0, h);
        for (long long i = from; i <= to; i++, u += 1, a1 *= d1, a2 *= d2) { const double g = (fabs(u) < 1e-6 ? 2 * cut : a1.imag() / (PI * u)) * (0.5 + 0.5 * a2.real()); l += g * x0[i]; r += g * x1[i]; }
        out[0] = (float)l; out[1] = (float)r;
    }

    void render(double pos, double vel, double dy, float out[2]) {
        const int dir = vel < 0 ? -1 : 1; const double rate = std::clamp(fabs(vel) / dy, 1e-3, 64.0), cut = std::min(0.5, 0.5 / dy); pos *= dir;   // cut: what the read head would fold back
        auto fill = [&](double upTo) { while ((double)s.made < upTo + 3) block(pos, rate, cut); };
        auto restart = [&](int len) {             // carry on into a fresh piece under a short crossfade
            const long long b = (long long)s.rd - 1; const bool open = s.rd + len + 4 < s.lead - soft; if (!open) fill(s.rd + len);
            for (int i = 0; i < len + 4; i++) if (open) { float o[2]; direct(s.c0 + (double)(b + i), cut, o); s.tailL[(size_t)i] = o[0]; s.tailR[(size_t)i] = o[1]; }
            else { const long long k = b + i; s.tailL[(size_t)i] = k < 0 ? 0.f : s.ringL[(size_t)(k & RING)]; s.tailR[(size_t)i] = k < 0 ? 0.f : s.ringR[(size_t)(k & RING)]; }
            s.tail = 1 + (s.rd - (double)(b + 1)); s.tailEnd = s.fade = len;
        };
        if (!s.started) { s.started = true; s.dir = dir; s.fade = 0; begin(pos, pos, rate, true); }
        else if (dir != s.dir || fabs(pos - s.last - s.lastVel) > soft) {   // the head jumped (loop) or turned round
            const double p = pos; pos = dir != s.dir ? -pos : s.last + s.lastVel; restart(256 * z); pos = p; s.dir = dir; begin(pos, pos, rate);
        } else if (pos >= s.srcTo + early - early * rate) { const double at = s.srcTo; restart((int)soft); begin(at, pos, rate); }   // the next attack is due
        s.last = pos; s.lastVel = fabs(vel);
        const double g = std::clamp((s.lead - s.rd) / soft, 0.0, 1.0);   // 1: read directly, 0: from the blocks
        if (g < 1) { fill(s.rd); out[0] = ring(s.ringL, s.rd); out[1] = ring(s.ringR, s.rd); }
        else if (s.lead < 1e17 && (double)s.next * (s.lead - soft) < s.rd * (s.lead + N0 / 2)) block(pos, rate, cut);
        if (g > 0) { float o[2]; direct(s.c0 + s.rd, cut, o); out[0] += (float)g * (o[0] - out[0]); out[1] += (float)g * (o[1] - out[1]); }
        if (hybrid) highs(pos, rate, dy, out);
        if (s.fade > 0) {
            const float g = (float)(s.fade / s.tailEnd); const long long i = (long long)s.tail; const float t = (float)(s.tail - i); auto old = [&](const std::vector<float>& v) { return hermite(v[(size_t)(i - 1)], v[(size_t)i], v[(size_t)(i + 1)], v[(size_t)(i + 2)], t); };
            out[0] = out[0] * (1 - g) + old(s.tailL) * g; out[1] = out[1] * (1 - g) + old(s.tailR) * g;
            s.fade -= dy; s.tail += dy;
        }
        s.rd += dy;
    }

    void highs(double pos, double rate, double dy, float out[2]) {   // see SpliceHighs()
        const double k = a.k, r = 1 - rate, X = 256 * k, limit = k * (rate < 1 ? 132 + 270 * r : -170 - 390 * r), land = k * (rate < 1 ? -134 + 493 * r : 45 - 215 * r), drift = s.hr - pos;
        if (s.hoff == 0 && fabs(r) > 1e-9 && (rate < 1 ? drift > limit : drift < limit)) {
            const double want = land - X * r - drift, L = std::max(8.0, HopAt(a.highLag, s.dir > 0 ? s.hr : -s.hr));
            s.hoff = (want < 0 ? -1 : 1) * L * std::max(1.0, std::round(fabs(want) / L)); s.hf = 0;
        }
        const double q = s.hoff != 0 ? 0.5 - 0.5 * cos(PI * std::min(1.0, s.hf / X)) : 0; const int c1 = a.high.getNumChannels() > 1 ? 1 : 0;
        auto read = [&](double p, double g) { p *= s.dir; if (p < lo || p > hi) return; out[0] += (float)(g * Cubic(a.high, 0, p, lo, hi)); out[1] += (float)(g * Cubic(a.high, c1, p, lo, hi)); };
        read(s.hr, 1 - q); if (q > 0) read(s.hr + s.hoff, q);
        if (s.hoff != 0 && (s.hf += dy) >= X) { s.hr += s.hoff; s.hoff = 0; }
        s.hr += dy;
    }
};
}

void VoiceShiftRT::reset() { grains = {}; untilGrain = 0; rd = 0; off = 0; f = df = 0; r = 1; started = false; spectral.reset(); }

void VoiceShiftRT::render(const juce::AudioBuffer<float>& src, const VoiceAnalysis& a, double pos, double vel, double pitch,
                          double srRatio, double lo, double hi, float out[2], SpectralPool* pool) noexcept
{
    out[0] = out[1] = 0.f;
    pitch = std::max(pitch, 1e-3); srRatio = std::max(srRatio, 1e-6);
    if (isSpectralEngine(a.engine)) {
        if (!started && pool != nullptr && pool->scale() >= a.scale) spectral = pool->take();
        if (spectral && spectral->cap < 4096 * a.scale) spectral.reset();   // the slot's sample changed under a held note
        if (spectral) { started = true; SpectralRender{ *spectral, src, a, lo, hi }.render(pos, vel, pitch * srRatio, out); return; }
    }   // no buffers left: this note plays as Speech
    if (!started) { rd = pos; started = true; }
    const int c1 = src.getNumChannels() > 1 ? 1 : 0;
    auto read = [&](double p, double g) { out[0] += (float)(g * Cubic(src, 0, p, lo, hi)); out[1] += (float)(g * Cubic(src, c1, p, lo, hi)); };
    const auto& m = a.marks;

    if (a.engine == VoiceShiftEngine::Mono || a.engine == VoiceShiftEngine::MonoPlus) {
        const bool plus = a.engine == VoiceShiftEngine::MonoPlus;
        if (untilGrain <= 0) {
            const double late = std::min(-untilGrain, 1.0);   // the grain was due this far before this sample: sub-sample placement
            untilGrain = std::max(untilGrain, -1.0);          // grains shorter than a sample: don't build a backlog
            Grain g; g.on = true;
            const double Te = HopAt(a.period, pos);
            if (!plus) {
                // Mark nearest where the time head will be when this grain peaks.
                const double target = pos + vel * std::max(8.0, std::min(Te, Te / pitch)) / srRatio;
                size_t j = (size_t)(std::lower_bound(m.begin(), m.end(), target) - m.begin());
                if (j >= m.size() || (j > 0 && target - m[j - 1] < m[j] - target)) j = j ? j - 1 : 0;
                const double step = std::clamp(j + 1 < m.size() ? m[j + 1] - m[j] : m[j] - m[j - 1], 8.0, 8192.0);
                const double L = std::max(8.0, std::min(step, step / pitch));
                g.src0 = m[j]; g.start = -L + 1; g.end = L; g.full = L;   // full = half-width for the Mono window
                untilGrain += step / (pitch * srRatio);
            } else {
                // Morph between the two source pulses either side of where the time head will be.
                const double sE = Te / pitch, RE = std::min(Te, sE);
                const double target = pos + vel * std::min(sE - 0.35 * RE, 0.9 * RE) / srRatio;
                size_t j = (size_t)std::max<std::ptrdiff_t>(0, (std::upper_bound(m.begin(), m.end(), target) - m.begin()) - 1);
                const size_t j2 = std::min(j + 1, m.size() - 1);
                const double fr = j2 > j ? std::clamp((target - m[j]) / (m[j2] - m[j]), 0.0, 1.0) : 0;
                const double t = (1 - fr) * HopAt(a.period, m[j]) + fr * HopAt(a.period, m[j2]), step = t / pitch, R = std::min(t, step);
                g.src0 = m[j]; g.src1 = m[j2]; g.g1 = (float)fr;
                g.flat = 0.35 * R; g.end = std::min(step - 0.1 * R, 0.95 * R); g.start = -std::min(step - 0.35 * R, 0.9 * R); g.full = -0.1 * R;
                untilGrain += step / srRatio;
            }
            g.u = g.start + late * srRatio;
            Grain* slot = &grains[0];
            for (auto& q : grains) { if (!q.on) { slot = &q; break; } if (q.u - q.start > slot->u - slot->start) slot = &q; }
            *slot = g;
        }
        double sum0 = 0, sum1 = 0;
        for (auto& g : grains) {
            if (!g.on) continue;
            double w;
            if (!plus) w = g.u <= 0 ? FadeC((g.u + g.full) / g.full) : 1 - FadeC(g.u / g.full);
            else {
                w = g.u < g.full ? (g.u - g.start) / (g.full - g.start) : g.u > g.flat ? 1 - (g.u - g.flat) / (g.end - g.flat) : 1;
                w = w <= 0 ? 0 : 0.5 - 0.5 * cos(PI * std::min(w, 1.0));
            }
            if (w > 0) {
                const float before0 = out[0], before1 = out[1];
                if (!plus) read(g.src0 + g.u, w);
                else { if (g.g1 < 1) read(g.src0 + g.u, w * (1 - g.g1)); if (g.g1 > 0) read(g.src1 + g.u, w * g.g1); }
                sum0 += out[0] - before0; sum1 += out[1] - before1;
            }
            g.u += srRatio;
            if (g.u > g.end) g.on = false;
        }
        untilGrain -= 1;
        if (plus) {                               // breaths, consonants, noise: the original audio at the time head
            const double v = HopAt(a.voiced, pos);
            out[0] = out[1] = 0.f; read(pos, 1 - v);
            out[0] += (float)(v * sum0); out[1] += (float)(v * sum1);
        }
        return;
    }

    // Speech / Speech+: a varispeed read head that hops whole periods back toward the time head.
    const bool plus = a.engine == VoiceShiftEngine::SpeechPlus;
    const double dy = pitch * srRatio;            // read-head travel per output sample
    if (off == 0) {
        const double d = rd - pos, behind = fabs(d), T = std::max(8.0, HopAt(a.lag, rd));
        const double sgn = d > 0 ? -1.0 : 1.0;
        if (!plus) {
            if (behind >= std::max(T / 2, 100 * a.k)) { off = sgn * std::max(1.0, std::round(behind / T)) * T; f = 0; df = 1 / T; }
        } else {
            const double rho = fabs(1 - fabs(vel) / dy);
            r = (float)HopAt(a.match, rd);
            double mq = std::clamp((r - 0.6) / 0.3, 0.0, 1.0); const int K0 = std::max(1, (int)ceil(rho - 1e-9)); int K = K0;
            if (behind > T) { mq = 0; K = std::max(K0, (int)llround(behind / T + rho)); }
            const double Lb = T + mq * (std::min(K * T / std::max(rho, 1e-9), 8 * T) - T);
            if (behind >= K * T / 2 - rho * Lb / 2 && behind >= 0.25 * T) {
                bool attack = false;                 // never blend across an attack if it can wait
                if (behind < 1800 * a.k && !a.attack.empty()) {
                    const long long h0 = std::max(0LL, (long long)((rd - K * T) / HOP) - 1), h1 = std::min((long long)a.attack.size() - 1, (long long)((rd + K * T + Lb) / HOP) + 1);
                    for (long long h = h0; h <= h1 && !attack; h++) attack = a.attack[(size_t)h] != 0;
                }
                if (!attack) { off = sgn * K * T; f = 0; df = 1 / Lb; }
            }
        }
    }
    if (off != 0) {
        const double q = plus ? f : FadeC(f);
        const double g = plus ? 1 / sqrt(q * q + (1 - q) * (1 - q) + 2 * q * (1 - q) * r) : 1;   // no level dip on noisy material
        read(rd, (1 - q) * g); read(rd + off, q * g);
        f += df * dy;
        if (f >= 1) { rd += off; off = 0; }
    } else read(rd, 1);
    rd += (vel < 0 ? -1 : 1) * dy;
}

} // namespace xleth::dsp
