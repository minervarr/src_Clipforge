#include "analysis.hh"
#include <algorithm>
#include <cmath>

namespace cf {
double toDbfs(double v) { return v <= 1e-10 ? -200.0 : 20.0 * std::log10(v); }

namespace {
struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    double run(double x) {
        double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

// K-weighting per BS.1770-4, coefficients derived for any sample rate.
void kWeight(double fs, Biquad& shelf, Biquad& hp) {
    const double pi = 3.14159265358979323846;
    {
        double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
        double K = std::tan(pi * f0 / fs), Vh = std::pow(10.0, G / 20.0);
        double Vb = std::pow(Vh, 0.4996667741545416);
        double a0 = 1.0 + K / Q + K * K;
        shelf.b0 = (Vh + Vb * K / Q + K * K) / a0;
        shelf.b1 = 2.0 * (K * K - Vh) / a0;
        shelf.b2 = (Vh - Vb * K / Q + K * K) / a0;
        shelf.a1 = 2.0 * (K * K - 1.0) / a0;
        shelf.a2 = (1.0 - K / Q + K * K) / a0;
    }
    {
        double f0 = 38.13547087602444, Q = 0.5003270373238773;
        double K = std::tan(pi * f0 / fs);
        double a0 = 1.0 + K / Q + K * K;
        hp.b0 = 1; hp.b1 = -2; hp.b2 = 1;
        hp.a1 = 2.0 * (K * K - 1.0) / a0;
        hp.a2 = (1.0 - K / Q + K * K) / a0;
    }
}

// 4x polyphase oversampler: 48-tap Kaiser-windowed sinc (12 taps per phase).
struct TruePeak {
    static constexpr int PH = 4, TAPS = 12;
    double h[PH][TAPS];
    TruePeak() {
        const double pi = 3.14159265358979323846;
        const int N = PH * TAPS;
        auto i0 = [](double x) { double s = 1, t = 1; for (int k = 1; k < 30; ++k) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; } return s; };
        double beta = 8.0;
        double sum[PH] = {0};
        for (int p = 0; p < PH; ++p)
            for (int t = 0; t < TAPS; ++t) {
                int n = t * PH + p;
                double x = n - (N - 1) / 2.0;
                double sinc = std::fabs(x) < 1e-12 ? 1.0 : std::sin(pi * x / PH) / (pi * x / PH);
                double r = 2.0 * n / (N - 1) - 1.0;
                double w = i0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / i0(beta);
                h[p][t] = sinc * w;
                sum[p] += h[p][t];
            }
        for (int p = 0; p < PH; ++p) for (int t = 0; t < TAPS; ++t) h[p][t] /= sum[p];
    }
    double peak(const std::vector<double>& x) const {
        double pk = 0;
        const long n = (long)x.size();
        for (long i = 0; i < n; ++i)
            for (int p = 0; p < PH; ++p) {
                double acc = 0;
                for (int t = 0; t < TAPS; ++t) {
                    long j = i - t + TAPS / 2;
                    if (j >= 0 && j < n) acc += h[p][t] * x[(size_t)j];
                }
                pk = std::max(pk, std::fabs(acc));
            }
        return pk;
    }
};
}  // namespace

Analysis analyze(const Pcm& pcm, const AnalysisOptions& opt) {
    Analysis a;
    if (!pcm.ok()) return a;
    const int C = pcm.channels, R = pcm.rate;
    const int64_t N = pcm.frames;
    const double scale = pcm.scale();
    a.durationMs = 1000.0 * (double)N / R;

    std::vector<std::vector<double>> ch((size_t)C, std::vector<double>((size_t)N));
    for (int64_t i = 0; i < N; ++i)
        for (int k = 0; k < C; ++k) ch[(size_t)k][(size_t)i] = (double)pcm.samples[(size_t)(i * C + k)] / scale;

    // Sample peak, clipping, DC.
    const int32_t fsPos = (int32_t)(scale - 1), fsNeg = (int32_t)(-scale);
    double pk = 0;
    for (int k = 0; k < C; ++k) {
        double cp = 0, sum = 0;
        for (double v : ch[(size_t)k]) { cp = std::max(cp, std::fabs(v)); sum += v; }
        a.channelPeakDbfs.push_back(toDbfs(cp));
        a.dcOffset = std::max(a.dcOffset, std::fabs(sum / (double)N));
        pk = std::max(pk, cp);
    }
    for (int32_t s : pcm.samples) if (s >= fsPos || s <= fsNeg) ++a.clippedSamples;
    a.peakDbfs = toDbfs(pk);

    // True peak.
    TruePeak tp;
    double tpk = 0;
    for (int k = 0; k < C; ++k) tpk = std::max(tpk, tp.peak(ch[(size_t)k]));
    a.truePeakDbfs = toDbfs(std::max(tpk, pk));

    // Integrated loudness (400 ms blocks, 75 % overlap, absolute -70 / relative -10 LU gates).
    {
        std::vector<std::vector<double>> w = ch;
        for (int k = 0; k < C; ++k) {
            Biquad s, h; kWeight(R, s, h);
            for (double& v : w[(size_t)k]) v = h.run(s.run(v));
        }
        const int64_t blk = (int64_t)std::llround(0.400 * R), step = (int64_t)std::llround(0.100 * R);
        std::vector<double> z;
        if (N >= blk) {
            for (int64_t s0 = 0; s0 + blk <= N; s0 += step) {
                double zs = 0;
                for (int k = 0; k < C; ++k) {
                    double sum = 0;
                    for (int64_t i = s0; i < s0 + blk; ++i) sum += w[(size_t)k][(size_t)i] * w[(size_t)k][(size_t)i];
                    zs += sum / (double)blk;   // all channels weight 1.0 (no surround layout assumed)
                }
                z.push_back(zs);
            }
        }
        auto lk = [](double v) { return -0.691 + 10.0 * std::log10(v); };
        double sum = 0; int cnt = 0;
        for (double v : z) if (v > 0 && lk(v) > -70.0) { sum += v; ++cnt; }
        if (cnt) {
            double rel = lk(sum / cnt) - 10.0, s2 = 0; int c2 = 0;
            for (double v : z) if (v > 0 && lk(v) > -70.0 && lk(v) > rel) { s2 += v; ++c2; }
            if (c2) a.lufsI = lk(s2 / c2);
        }
    }

    // Noise floor: 10th percentile of 50 ms RMS blocks, per channel; reported value is the loudest channel's floor.
    {
        const int64_t blk = std::max<int64_t>(1, (int64_t)std::llround(0.050 * R));
        double worst = -200;
        for (int k = 0; k < C; ++k) {
            std::vector<double> r;
            for (int64_t s0 = 0; s0 + blk <= N; s0 += blk) {
                double sum = 0;
                for (int64_t i = s0; i < s0 + blk; ++i) sum += ch[(size_t)k][(size_t)i] * ch[(size_t)k][(size_t)i];
                r.push_back(toDbfs(std::sqrt(sum / (double)blk)));
            }
            double nf = -200;
            if (!r.empty()) { std::sort(r.begin(), r.end()); nf = r[r.size() / 10]; }
            a.channelNoiseDbfs.push_back(nf);
            worst = std::max(worst, nf);
        }
        a.noiseFloorDbfs = worst;
    }

    // Lead / trail silence on the loudest sample across channels.
    {
        const double th = std::pow(10.0, opt.silenceThresholdDbfs / 20.0);
        int64_t first = -1, last = -1;
        for (int64_t i = 0; i < N && first < 0; ++i)
            for (int k = 0; k < C; ++k) if (std::fabs(ch[(size_t)k][(size_t)i]) > th) { first = i; break; }
        for (int64_t i = N - 1; i >= 0 && last < 0; --i)
            for (int k = 0; k < C; ++k) if (std::fabs(ch[(size_t)k][(size_t)i]) > th) { last = i; break; }
        if (first < 0) { a.silent = true; a.leadSilenceMs = a.durationMs; a.trailSilenceMs = a.durationMs; }
        else {
            a.leadSilenceMs = 1000.0 * (double)first / R;
            a.trailSilenceMs = 1000.0 * (double)(N - 1 - last) / R;
        }
    }
    return a;
}
}  // namespace cf
