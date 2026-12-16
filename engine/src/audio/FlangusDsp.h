// Stacked-flanger DSP, modelled from black-box recordings (Flangus+; measured vs guessed is in its README.md).
// Ported verbatim from flangus_dsp.h except that the seven continuous sliders are double instead of int, so
// XLETH's automatable 0..100 % parameters move smoothly (the integer values still give the original arithmetic).
// Only the eight original sliders are driven by UniFlangeEffect; every extra below sits at its original-sound default.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

struct FlangusDSP {
    // Raw slider values, same integer ranges the original stores in the .flp
    int order = 4;
    double depth = 512, speed = 768, delay = 8, spread = 128, cross = -32, dry = 96, wet = 96;

    // Advanced controls. Every default is the original's fixed behaviour, and at the defaults the arithmetic
    // below is the same as before they existed (dsp_selftest.cpp checks that against stored hashes).
    int autoLvl = 100;                                               // % of the automatic wet turn-down
    int sprDelay = 100, sprPhase = 100, sprRate = 100, detune = 100; // % of SPRD reaching each thing it drives
    int stPhase = 180;                                               // right channel's lag, degrees
    int rateMode = 0;                                                // 0 = SPD is pitch bend (original), 1 = Hz, 2 = tempo sync
    int feedback = 0;                                                // -100..100 %
    int shape = 0;                                                   // 0 parabolic (original), 1 sine, 2 triangle
    int minWidth = 20;                                               // narrowest voice's sweep, samples at 44.1 kHz
    int widCurve = 0;                                                // -100..100: bends the even spacing of voice widths
    int crossTilt = 100;                                             // 100 = cross ramps up the voices (original), 0 = same for all
    int unpin = 0;                                                   // 1 = the two near-zero detune entries become 1
    int minDelay = 8;                                                // samples at 44.1 kHz
    int interp = 0;                                                  // 0 linear (original), 1 cubic
    int startPh = 0;                                                 // degrees
    int freeRun = 0;                                                 // read by the plugin wrapper: 1 = no sweep restart on play
    int smooth = 0;                                                  // ms glide on delay/width changes
    int vLevel[9] = {100, 100, 100, 100, 100, 100, 100, 100, 100}, vMute[9] = {}, vPan[9] = {};
    double bpm = 120; // host tempo, for rateMode 2

    // Wet EQ: four bands on the voice stack only. A band is skipped while it cannot change anything (gain 0 on a
    // peak or shelf), so the defaults leave the signal untouched.
    int eqType[4] = {1, 0, 0, 2};         // 0 peak, 1 low shelf, 2 high shelf, 3 low cut, 4 high cut
    int eqTarget[4] = {};                 // 0 stereo (both channels), 1 mid, 2 side
    int eqFreq[4] = {40, 87, 140, 173};   // 0..200 -> 20 Hz .. 20 kHz (about 80, 400, 2500, 8000)
    int eqGain[4] = {};                   // tenths of a dB
    int eqQ[4] = {32, 32, 32, 32};        // 0..100 -> 0.2 .. 10 (about 0.7)
    // Compressor: stereo-linked peak detector, soft knee. 0 off, 1 on the wet stack (after the EQ), 2 on dry + wet.
    int compMode = 0, cThresh = -18, cRatio = 40, cKnee = 6, cAttack = 59, cRelease = 42, cMakeup = 0, cAuto = 0, cMix = 100;
    std::atomic<float> grDb{0}; // current gain reduction, for the editor's meter

    struct Biquad { double b0, b1, b2, a1, a2; };
    Biquad eqC[4];
    bool eqOn[4] = {}, eqAny = false;
    double eqZ[4][2][2] = {};
    double cAtk = 1, cRel = 1, cEnv = 0, cMk = 1;

    static double eqHz(int v) { return 20 * std::pow(1000.0, v / 200.); }
    static double eqQv(int v) { return .2 * std::pow(50.0, v / 100.); }
    static double compAtkMs(int v) { return .1 * std::pow(2500.0, v / 100.); } // 0.1 .. 250 ms
    static double compRelMs(int v) { return 10 * std::pow(250.0, v / 100.); }  // 10 .. 2500 ms
    static Biquad biquad(int type, double hz, double dB, double q, double sr) { // RBJ cookbook
        const double w = 6.283185307179586 * std::min(hz, .49 * sr) / sr, cs = std::cos(w), al = std::sin(w) / (2 * q);
        const double A = std::pow(10.0, dB / 40), sq = 2 * std::sqrt(A) * al;
        double b0, b1, b2, a0, a1, a2;
        switch (type) {
        case 1: b0 = A * ((A + 1) - (A - 1) * cs + sq), b1 = 2 * A * ((A - 1) - (A + 1) * cs), b2 = A * ((A + 1) - (A - 1) * cs - sq);
                a0 = (A + 1) + (A - 1) * cs + sq, a1 = -2 * ((A - 1) + (A + 1) * cs), a2 = (A + 1) + (A - 1) * cs - sq; break;
        case 2: b0 = A * ((A + 1) + (A - 1) * cs + sq), b1 = -2 * A * ((A - 1) + (A + 1) * cs), b2 = A * ((A + 1) + (A - 1) * cs - sq);
                a0 = (A + 1) - (A - 1) * cs + sq, a1 = 2 * ((A - 1) - (A + 1) * cs), a2 = (A + 1) - (A - 1) * cs - sq; break;
        case 3: b0 = b2 = (1 + cs) / 2, b1 = -(1 + cs), a0 = 1 + al, a1 = -2 * cs, a2 = 1 - al; break;
        case 4: b0 = b2 = (1 - cs) / 2, b1 = 1 - cs, a0 = 1 + al, a1 = -2 * cs, a2 = 1 - al; break;
        default: b0 = 1 + al * A, b1 = -2 * cs, b2 = 1 - al * A, a0 = 1 + al / A, a1 = -2 * cs, a2 = 1 - al / A;
        }
        return {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
    }
    static double biquadDb(const Biquad& c, double hz, double sr) { // gain of one band at one frequency
        const double w = 6.283185307179586 * hz / sr, c1 = std::cos(w), s1 = std::sin(w), c2 = std::cos(2 * w), s2 = std::sin(2 * w);
        const double nr = c.b0 + c.b1 * c1 + c.b2 * c2, ni = c.b1 * s1 + c.b2 * s2, dr = 1 + c.a1 * c1 + c.a2 * c2, di = c.a1 * s1 + c.a2 * s2;
        return 10 * std::log10(std::max(1e-12, (nr * nr + ni * ni) / (dr * dr + di * di)));
    }
    // Compressor's static curve, dB in -> dB out (before make-up).
    static double compCurve(double in, double T, double R, double K) {
        const double over = in - T;
        if (2 * over <= -K) return in;
        if (2 * over >= K) return T + over / R;
        return in + (1 / R - 1) * (over + K / 2) * (over + K / 2) / (2 * K);
    }
    // Auto gain adds back half of what a full-scale signal would lose.
    static double compMakeupDb(double T, double R, double K, int makeup, int autoGain) {
        return makeup / 10. + (autoGain ? -compCurve(0, T, R, K) / 2 : 0);
    }
    void eq(float& l, float& r) {
        for (int b = 0; b < 4; b++) {
            if (!eqOn[b]) continue;
            const Biquad& c = eqC[b];
            auto run = [&](double x, double* z) {
                const double y = c.b0 * x + z[0];
                z[0] = c.b1 * x - c.a1 * y + z[1];
                z[1] = c.b2 * x - c.a2 * y;
                return y;
            };
            if (eqTarget[b] == 0) l = float(run(l, eqZ[b][0])), r = float(run(r, eqZ[b][1]));
            else { // filter only the sum or only the difference of the two channels
                double m = .5 * (l + r), s = .5 * (l - r);
                double& x = eqTarget[b] == 1 ? m : s;
                x = run(x, eqZ[b][0]);
                l = float(m + s), r = float(m - s);
            }
        }
    }
    void comp(float& l, float& r) {
        const double pk = std::max(std::fabs(l), std::fabs(r)), in = pk > 1e-6 ? 20 * std::log10(pk) : -120;
        const double want = in - compCurve(in, cThresh, cRatio / 10., cKnee); // dB of reduction the curve asks for
        cEnv += (want - cEnv) * (want > cEnv ? cAtk : cRel);
        if (cEnv < 1e-9) cEnv = 0;
        const double mix = cMix / 100.;
        const float g = float(1 - mix + mix * std::pow(10.0, -cEnv / 20) * cMk);
        l *= g, r *= g;
    }

    enum { MAXV = 9 };
    // LFO phase is a 32-bit counter, as in the original: its integer step is what makes long nulls line up.
    struct Tap { double D, A, Dt, At; uint32_t inc, off, acc; float cross, g; };
    Tap taps[2][MAXV];
    std::vector<float> buf[2];
    size_t mask = 0, w = 0;
    double sr = 44100, gain = 1, sm = 1;
    float fbG = 0, fbL = 0, fbR = 0;
    int liveN = 0; // voices that already have a current delay/width to glide from

    void setSampleRate(double r) {
        sr = r;
        size_t n = 1;
        while (n < r * 0.3) n <<= 1; // longest tap is ~0.16 s
        buf[0].assign(n, 0.f); buf[1].assign(n, 0.f);
        mask = n - 1;
        reset();
    }
    void reset() {
        for (auto& b : buf) std::fill(b.begin(), b.end(), 0.f);
        w = 0;
        fbL = fbR = 0;
        liveN = 0;
        cEnv = 0;
        for (auto& b : eqZ) for (auto& ch : b) ch[0] = ch[1] = 0;
        for (auto& side : taps) for (auto& t : side) t.acc = 0;
        update();
    }

    // parabolic "sine", 0 at phase 0, 1 at phase 0.5
    static double ps(double q) {
        q -= std::floor(q);
        return q < .25 ? 8 * q * q : q < .75 ? 1 - 8 * (q - .5) * (q - .5) : 8 * (q - 1) * (q - 1);
    }
    static double lfo(int shape, double q) { // q in 0..1
        return shape == 1 ? .5 - .5 * std::cos(6.283185307179586 * q) : shape == 2 ? 1 - std::fabs(2 * q - 1) : ps(q);
    }
    static double lerpTable(const double* xs, const double* ys, int n, double x) {
        int i = 0;
        while (i < n - 2 && x > xs[i + 1]) i++;
        return ys[i] + (ys[i + 1] - ys[i]) * (x - xs[i]) / (xs[i + 1] - xs[i]);
    }
    // Peak delay slope (= peak pitch deviation). Measured at 0/10/25/40/50/60/75/90/100 %.
    // shortcut: log-linear between the 9 measured points, no closed form found; in-between settings can be ~1 % off.
    static double speedSlope(double x) {
        // 10/40/60/90 percent are taken as the nearest slider steps (102, 410, 614, 922 of 1024); the renders' exact steps are unknown.
        static const double xs[] = {0, 102 / 1024., .25, 410 / 1024., .5, 614 / 1024., .75, 922 / 1024., 1},
            ys[] = {std::log(2.6475e-4), std::log(4.2033665e-04), std::log(8.4560e-4), std::log(1.7111169e-03), std::log(2.7444614e-03),
                    std::log(4.4347905e-03), std::log(9.4002760e-03), std::log(2.1328624e-02), std::log(4e-2)};
        return std::exp(lerpTable(xs, ys, 9, x));
    }
    // What SPD means in the two extra rate modes: 0.01 .. 20 Hz, or a cycle length in beats.
    static double speedHz(double x) { return .01 * std::pow(2000.0, x); }
    static double speedBeats(double x) {
        static const double b[9] = {64, 32, 16, 8, 4, 2, 1, .5, .25};
        return b[int(x * 8 + .5)];
    }
    // Dry slider law, measured (50 % -> 0.23166). Wet is assumed to use the same law; only +-100 % was recorded.
    static float level(double v) { return float((v < 0 ? -1 : 1) * (std::pow(11.0, std::fabs(v) / 128.0) - 1) / 10); }

    void update() {
        const double k = sr / 44100.0;
        const int N = order < 1 ? 1 : order > MAXV ? MAXV : order;
        const double A = (20 + 218.5 * (std::pow(11.0, depth / 1024.0) - 1)) * k; // 0.45 ms .. 50 ms sweep
        const double D = 441 * (std::pow(11.0, delay / 128.0) - 1) * k;           // 0 .. 100 ms
        const double S = speedSlope(speed / 1024.0);
        const double se = (std::pow(1001.0, spread / 128.0) - 1) / 1000;
        const double seD = se * (sprDelay / 100.), seP = se * (sprPhase / 100.), seR = se * (sprRate / 100.), seU = se * (detune / 100.);
        const double c = cross / 128.0, tilt = crossTilt / 100.;
        const double minW = minWidth * k;
        // sweep cycles per sample before the per-voice factor; the original ties it to the width (pitch-bend mode)
        const double base = rateMode == 1 ? speedHz(speed / 1024.0) / sr : rateMode == 2 ? bpm / 60 / speedBeats(speed / 1024.0) / sr : S / (4 * A);
        const bool snap = smooth <= 0;
        sm = snap ? 1 : 1 - std::exp(-1 / (smooth * .001 * sr));
        double wsum[2] = {0, 0};
        for (int j = 1; j <= N; j++) {
            const double f = double(j) / N, fw = widCurve ? std::pow(f, std::pow(2.0, widCurve / 50.)) : f;
            const double Aj = minW + (A - minW) * fw;
            const double lv = vMute[j - 1] ? 0 : vLevel[j - 1] / 100., pan = vPan[j - 1] / 100.;
            for (int side = 0; side < 2; side++) {
                // Per-tap delay/speed multiplier at full spread: a fixed table read off click recordings.
                // Left voices take entries N-1 .. 0, right voices N .. 2N-1 (entries 3 and 11 really are ~0.01).
                static const double U[2 * MAXV] = {0.935089052, 1.079521144, 1.042441018, 0.010261645, 0.954529017, 1.067088774, 0.994008808, 0.942841006, 1.125721018, 0.896809041, 1.062960799, 0.010180865, 1.129968688, 0.908209056, 0.982080881, 1.100401006, 0.966288966, 1.104601012};
                double u = U[side ? N + j - 1 : N - j];
                if (unpin && u < .5) u = 1;
                Tap& t = taps[side][j - 1];
                t.At = Aj;
                const double m = 1 + seU * (u - 1); // spread blends each voice from the shared setting towards its own
                t.Dt = std::max(minDelay * k, D * (1 - seD + seD * f * m)); // base delay never goes below 8 samples
                if (snap || j > liveN) t.D = t.Dt, t.A = t.At;
                const double step = base * (1 - seR + seR * A / Aj * m) * 4294967296.0;
                t.inc = uint32_t(std::floor(step + .5));
                t.off = uint32_t(int64_t((.5 * f * seP + (side ? stPhase / 360. : 0) + startPh / 360.) * 4294967296.0));
                t.cross = float(c * (1 - tilt + tilt * f));
                t.g = float(lv * (side ? std::min(1., 1 + pan) : std::min(1., 1 - pan)));
            }
            for (int side = 0; side < 2; side++)
                wsum[side] += std::fabs(taps[side][j - 1].g) + std::fabs(taps[side][j - 1].cross * taps[!side][j - 1].g);
        }
        liveN = N;
        // Feedback is divided by the stack's worst-case gain, so +-100 % stays just short of self-oscillation.
        fbG = float(feedback / 100. * .97 / std::max(1., std::max(wsum[0], wsum[1])));
        // Wet level depends on the summed tap weight W (order 1 at cross 100 and order 2 at cross 0 both measure 0.82304).
        // shortcut: log-log between the 14 measured weights, no closed form found.
        static const double W[] = {1, 1.25, 1.5, 2, 2.375, 3.5, 4.625, 5.75, 6.875, 8, 9, 9.125, 10.25, 14},
            Gm[] = {.96936, .93787, .90093, .82304, .76725, .62789, .52667, .45206, .39532, .35099, .31906, .31547, .28639, .21889};
        double lw[14], lg[14];
        for (int i = 0; i < 14; i++) lw[i] = std::log(W[i]), lg[i] = std::log(Gm[i]);
        gain = std::exp(lerpTable(lw, lg, 14, std::log(N + std::fabs(c) * ((1 - tilt) * N + tilt * (N + 1) / 2))));
        if (autoLvl != 100) gain = std::pow(gain, autoLvl / 100.); // scales the turn-down in dB; 0 = none
        eqAny = false;
        for (int b = 0; b < 4; b++) {
            eqAny |= eqOn[b] = eqType[b] >= 3 || eqGain[b] != 0;
            eqC[b] = biquad(eqType[b], eqHz(eqFreq[b]), eqGain[b] / 10., eqQv(eqQ[b]), sr);
        }
        cAtk = 1 - std::exp(-1 / (compAtkMs(cAttack) * .001 * sr));
        cRel = 1 - std::exp(-1 / (compRelMs(cRelease) * .001 * sr));
        cMk = std::pow(10.0, compMakeupDb(cThresh, cRatio / 10., cKnee, cMakeup, cAuto) / 20);
    }

    void process(const float* inL, const float* inR, float* outL, float* outR, int n) {
        const int N = order < 1 ? 1 : order > MAXV ? MAXV : order;
        const float dryG = level(dry), wetG = float(level(wet) * gain);
        for (int i = 0; i < n; i++) {
            const float xl = inL[i], xr = inR[i];
            // the clamp only matters if feedback ever runs away (cubic interpolation can overshoot a little)
            buf[0][w] = xl + std::max(-4.f, std::min(4.f, fbG * fbL));
            buf[1][w] = xr + std::max(-4.f, std::min(4.f, fbG * fbR));
            float v[2][MAXV];
            for (int side = 0; side < 2; side++)
                for (int j = 0; j < N; j++) {
                    Tap& t = taps[side][j];
                    if (sm < 1) t.D += (t.Dt - t.D) * sm, t.A += (t.At - t.A) * sm;
                    const double d = t.D + t.A * lfo(shape, uint32_t(t.off + t.acc) / 4294967296.0);
                    t.acc += t.inc;
                    const size_t di = size_t(d);
                    const float fr = float(d - di);
                    const float* b = buf[side].data();
                    const float y0 = b[(w - di) & mask], y1 = b[(w - di - 1) & mask];
                    if (interp && di >= 1) { // Catmull-Rom through the two neighbours on each side
                        const float ym = b[(w - di + 1) & mask], y2 = b[(w - di - 2) & mask];
                        v[side][j] = t.g * (y0 + .5f * fr * (y1 - ym + fr * (2 * ym - 5 * y0 + 4 * y1 - y2 + fr * (3 * (y0 - y1) + y2 - ym))));
                    } else
                        v[side][j] = t.g * (y0 * (1 - fr) + y1 * fr);
                }
            float sl = 0, sr_ = 0;
            for (int j = 0; j < N; j++) {
                sl += v[0][j] + taps[0][j].cross * v[1][j];
                sr_ += v[1][j] + taps[1][j].cross * v[0][j];
            }
            fbL = sl; fbR = sr_;
            float wl = wetG * sl, wr = wetG * sr_;
            if (eqAny) eq(wl, wr);
            if (compMode == 1) comp(wl, wr);
            float oL = dryG * xl + wl, oR = dryG * xr + wr;
            if (compMode == 2) comp(oL, oR);
            outL[i] = oL;
            outR[i] = oR;
            w = (w + 1) & mask;
        }
        grDb = compMode ? float(cEnv) : 0.f;
    }
};
