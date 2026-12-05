// g++ -O2 -std=c++17 tests/test_dsp.cpp -o test_dsp && ./test_dsp
#include "../Source/KingTuneDSP.h"
#include <chrono>
#include <cstdio>
#include <random>

using namespace kt;
static const float SR = 48000.0f;

static std::vector<float> run (const std::vector<float>& in, int mask, float retuneMs = 0.0f, float amount = 1.0f)
{
    KingTune t; t.prepare (SR); t.setParams (retuneMs, amount, mask);
    std::vector<float> out (in.size());
    for (size_t i = 0; i < in.size(); ++i) { float l, r; t.process (in[i], in[i], l, r); out[i] = l; }
    return out;
}

// full-rate normalised autocorrelation f0 (independent from the plugin's YIN)
static float f0Of (const float* x, int n)
{
    const int lo = (int) (SR / 1000), hi = (int) (SR / 70);
    std::vector<double> r (hi + 2, 0.0);
    double best = 0;
    for (int lag = lo; lag <= hi; ++lag)
    {
        double a = 0, b = 0, c = 0;
        for (int i = 0; i + lag < n; ++i) { a += x[i] * x[i + lag]; b += x[i] * x[i]; c += x[i + lag] * x[i + lag]; }
        r[lag] = a / std::sqrt (b * c + 1e-12);
        best = std::max (best, r[lag]);
    }
    for (int lag = lo + 1; lag < hi; ++lag)
        if (r[lag] >= 0.95 * best && r[lag] >= r[lag - 1] && r[lag] >= r[lag + 1])
        {
            const double s0 = r[lag - 1], s1 = r[lag], s2 = r[lag + 1];
            const double den = s0 - 2 * s1 + s2;
            return SR / (float) (lag + (den != 0 ? 0.5 * (s0 - s2) / den : 0));
        }
    return 0;
}

static float midiOf (float hz) { return 69.0f + 12.0f * std::log2 (hz / 440.0f); }
static bool inMask (int n, int mask) { return (mask >> (((n % 12) + 12) % 12)) & 1; }
static float centsToNearest (float m, int mask)
{
    float best = 1e9;
    for (int n = (int) m - 8; n <= (int) m + 8; ++n)
        if (inMask (n, mask)) best = std::min (best, std::fabs (m - n));
    return best * 100.0f;
}

int main()
{
    int fails = 0;
    auto check = [&] (bool ok, const char* what) { std::printf ("[%s] %s\n", ok ? "PASS" : "FAIL", what); fails += ! ok; };

    // 1. sine 228 Hz, chromatic, hard tune -> should land on A3 = 220 Hz
    {
        std::vector<float> in ((size_t) (SR * 1.5f));
        for (size_t i = 0; i < in.size(); ++i) in[i] = 0.5f * std::sin (2 * kPi * 228.0f * (float) i / SR);
        auto out = run (in, 0xFFF);
        const float f = f0Of (out.data() + (int) (SR * 1.0f), 8192);
        const float want = 440.0f * std::exp2 ((std::floor (midiOf (228.0f) + 0.5f) - 69.0f) / 12.0f);
        std::printf ("    228 Hz in -> %.2f Hz out (nearest note %.2f)\n", f, want);
        check (std::fabs (f - want) < 0.5f, "hard snap lands on the right note");
    }

    // 2. harmonic "voice" with vibrato, C minor only: output must sit on scale notes
    {
        const int cMinor = (1 << 0) | (1 << 2) | (1 << 3) | (1 << 5) | (1 << 7) | (1 << 8) | (1 << 10);
        std::vector<float> in ((size_t) (SR * 4.0f));
        float ph = 0;
        for (size_t i = 0; i < in.size(); ++i)
        {
            const float t = (float) i / SR;
            const float semis = 0.5f * std::sin (2 * kPi * 5.5f * t) + 0.9f * std::sin (2 * kPi * 0.4f * t); // vibrato + drift
            ph += 2 * kPi * 160.0f * std::exp2 (semis / 12.0f) / SR;
            float s = 0; for (int k = 1; k <= 12; ++k) s += std::sin (k * ph) / (float) k;
            in[i] = 0.25f * s;
        }
        auto out = run (in, cMinor);
        double sumIn = 0, sumOut = 0; int cnt = 0, onScale = 0;
        for (int start = (int) (SR * 0.5f); start + 2048 < (int) in.size(); start += 1024)
        {
            const float mi = midiOf (f0Of (in.data() + start, 2048));
            const float mo = midiOf (f0Of (out.data() + start, 2048));
            sumIn += centsToNearest (mi, cMinor); sumOut += centsToNearest (mo, cMinor);
            onScale += centsToNearest (mo, cMinor) < 35.0f; ++cnt;
        }
        std::printf ("    avg cents off scale: input %.1f  ->  output %.1f   (%d/%d windows within 35 cents)\n",
                     sumIn / cnt, sumOut / cnt, onScale, cnt);
        check (sumOut / cnt < 0.4 * sumIn / cnt && onScale > 0.85 * cnt, "vibrato/drift is flattened onto the scale");
    }

    // 3. silence + noise must stay finite and roughly level-matched
    {
        std::mt19937 g (1); std::uniform_real_distribution<float> d (-0.3f, 0.3f);
        std::vector<float> in ((size_t) (SR * 2)); for (auto& v : in) v = d (g);
        auto out = run (in, 0xFFF);
        double ei = 0, eo = 0; bool finite = true;
        for (size_t i = 0; i < in.size(); ++i) { ei += in[i] * in[i]; eo += out[i] * out[i]; finite &= std::isfinite (out[i]); }
        std::printf ("    noise level out/in: %.2f\n", std::sqrt (eo / ei));
        check (finite && std::sqrt (eo / ei) > 0.5 && std::sqrt (eo / ei) < 1.5, "unvoiced material passes through cleanly");
        std::vector<float> zero ((size_t) SR, 0.0f);
        auto z = run (zero, 0xFFF); bool allZero = true; for (float v : z) allZero &= (v == 0.0f);
        check (allZero, "silence in = silence out");
    }

    // 4. CPU cost: 60 s of stereo audio
    {
        std::vector<float> in ((size_t) (SR * 60));
        float ph = 0; for (size_t i = 0; i < in.size(); ++i) { ph += 2 * kPi * 200.0f / SR; float s = 0; for (int k = 1; k <= 8; ++k) s += std::sin (k * ph) / (float) k; in[i] = 0.2f * s; }
        KingTune t; t.prepare (SR); t.setParams (0, 1, 0xFFF);
        const auto t0 = std::chrono::steady_clock::now();
        float l = 0, r = 0, sink = 0;
        for (float v : in) { t.process (v, v, l, r); sink += l; }
        const double sec = std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count();
        std::printf ("    60 s of audio in %.3f s  ->  %.2f%% of one core  (%g)\n", sec, 100.0 * sec / 60.0, sink * 0);
        check (sec / 60.0 < 0.05, "CPU load under 5% of one core (unoptimised build flags)");
    }

    std::printf (fails ? "\n%d FAILED\n" : "\nall good\n", fails);
    return fails;
}
