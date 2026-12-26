// XLETH Mono / Speech voice engines. See VoiceShift.h.
#include "VoiceShift.h"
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
void HoldFormants(const float* in, int ch, int frames, const Vec& mix, int sr, double pitch, std::vector<float>& out) {
    const int N = 2048, S = 512; Vec T, V; PeriodsPlus(mix, sr, T, V);
    Vec w(N); for (int i = 0; i < N; i++) w[i] = sqrt(0.5 - 0.5 * cos(2 * PI * i / N));
    Vec acc((size_t)frames * ch); std::vector<Cx> b(N), c(N); Vec L(N / 2 + 1), E(N / 2 + 1), G(N / 2 + 1);
    for (long long at = -N + S; at < frames; at += S) {
        for (int i = 0; i < N; i++) b[i] = w[i] * At(mix, at + i);
        Fft(b, false); double top = 1e-12; for (int f = 0; f <= N / 2; f++) top = std::max(top, std::abs(b[f]));
        for (int f = 0; f <= N / 2; f++) E[f] = L[f] = log(std::abs(b[f]) + top * 1e-4);
        int cut = std::clamp((int)(0.5 * T[std::clamp<long long>((at + N / 2) / HOP, 0, (long long)T.size() - 1)]), 16, N / 4);
        for (int it = 0; it < 12; it++) {         // smooth curve over the tops of the harmonics ("true envelope")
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
    double a = 1e-12, e = 1e-12; for (size_t i = 0; i < out.size(); i++) { a += (double)in[i] * in[i]; e += (double)out[i] * out[i]; }
    float g = (float)std::min(4.0, sqrt(a / e)); for (float& v : out) v *= g;      // same loudness as the source
}
} // namespace

static void voiceShiftCore(const float* in, int ch, int frames, int sr, VoiceShiftEngine mode, double pitch, double stretch, std::vector<float>& out, bool keepFormants) {
    if (frames <= 0 || ch <= 0) { out.clear(); return; }
    if (pitch == 1 && stretch == 1) { out.assign(in, in + (size_t)frames * ch); return; }
    out.assign((size_t)llround(frames * stretch) * ch, 0.f);
    Vec mix(frames); for (int i = 0; i < frames; i++) for (int c = 0; c < ch; c++) mix[i] += in[(size_t)i * ch + c] / (double)ch;
    if (mode == VoiceShiftEngine::Mono) { Monophonic(in, ch, frames, mix, sr, pitch, stretch, out); return; }
    if (mode == VoiceShiftEngine::MonoPlus) { MonophonicPlus(in, ch, frames, mix, sr, pitch, stretch, out); return; }
    bool plus = mode == VoiceShiftEngine::SpeechPlus; auto splice = plus ? SplicePlus : Splice;
    if (pitch == 1) { splice(in, ch, frames, mix, sr, stretch, (long long)out.size() / ch, out); return; }
    double s = pitch * stretch; std::vector<float> y, held;
    if (plus && keepFormants) {
        HoldFormants(in, ch, frames, mix, sr, pitch, held); in = held.data();
        for (int i = 0; i < frames; i++) { mix[i] = 0; for (int c = 0; c < ch; c++) mix[i] += in[(size_t)i * ch + c] / (double)ch; }
    }
    if (s == 1) y.assign(in, in + (size_t)frames * ch); else splice(in, ch, frames, mix, sr, s, llround(frames * s), y);
    (plus ? LongResample : ShortResample)(y, ch, pitch, out);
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
                   params.formantPreserve && params.engine == VoiceShiftEngine::SpeechPlus);
    const int got = std::min(outLen, static_cast<int>(res.size() / ch));
    for (int c = 0; c < ch; ++c) {
        float* d = out.getWritePointer(c);
        for (int i = 0; i < got; ++i) d[i] = res[static_cast<size_t>(i) * ch + c];
    }
    return out;
}

// ================================================================ Realtime form (sampler voices)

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
    } else {                                      // Speech / Speech+: the splice lag of every hop, as Splice / SplicePlus pick it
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

void VoiceShiftRT::reset() { grains = {}; untilGrain = 0; rd = 0; off = 0; f = df = 0; r = 1; started = false; }

void VoiceShiftRT::render(const juce::AudioBuffer<float>& src, const VoiceAnalysis& a, double pos, double vel, double pitch,
                          double srRatio, double lo, double hi, float out[2]) noexcept
{
    out[0] = out[1] = 0.f;
    if (!started) { rd = pos; started = true; }
    const int c1 = src.getNumChannels() > 1 ? 1 : 0;
    pitch = std::max(pitch, 1e-3); srRatio = std::max(srRatio, 1e-6);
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
