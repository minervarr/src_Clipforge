#include "align.hh"
#include <soxr.h>
#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>

namespace cf {
namespace {
using cd = std::complex<double>;

void fft(std::vector<cd>& a, bool inverse) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double ang = 2 * 3.14159265358979323846 / (double)len * (inverse ? -1 : 1);
        const cd wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            cd w(1);
            for (size_t k = 0; k < len / 2; ++k) {
                cd u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v; a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
    if (inverse) for (auto& x : a) x /= (double)n;
}
size_t pow2(size_t n) { size_t p = 1; while (p < n) p <<= 1; return p; }

// Pre-emphasis (first difference): room signals are low-frequency heavy, which smears the correlation peak.
std::vector<double> whiten(const std::vector<double>& x) {
    std::vector<double> y(x.size());
    double prev = 0;
    for (size_t i = 0; i < x.size(); ++i) { y[i] = x[i] - 0.95 * prev; prev = x[i]; }
    return y;
}
std::vector<double> decimate(const std::vector<double>& x, int f) {
    if (f <= 1) return x;
    std::vector<double> y(x.size() / (size_t)f);
    for (size_t i = 0; i < y.size(); ++i) { double s = 0; for (int k = 0; k < f; ++k) s += x[i * (size_t)f + (size_t)k]; y[i] = s / f; }
    return y;
}

struct Peak { bool ok = false; double k = 0, conf = 0; };

// Finds k near kExp (within +-L) maximizing the normalized correlation of ref[a, a+W) with dev, where
// dev[m] = ref[m + k]  (the device started k samples after the reference).
Peak xcorrWindow(const std::vector<double>& r, const std::vector<double>& d, int64_t a, int64_t W, int64_t kExp, int64_t L) {
    Peak pk;
    if (W < 64 || L < 0) return pk;
    const int64_t s0 = a - kExp - L, Ld = W + 2 * L;
    const size_t N = pow2((size_t)Ld);
    std::vector<cd> A(N), B(N);
    auto rv = [&](int64_t i) { return i >= 0 && i < (int64_t)r.size() ? r[(size_t)i] : 0.0; };
    auto dv = [&](int64_t i) { return i >= 0 && i < (int64_t)d.size() ? d[(size_t)i] : 0.0; };
    double er = 0;
    for (int64_t n = 0; n < W; ++n) { double v = rv(a + n); A[(size_t)n] = v; er += v * v; }
    std::vector<double> prefix((size_t)Ld + 1, 0.0);
    for (int64_t i = 0; i < Ld; ++i) { double v = dv(s0 + i); B[(size_t)i] = v; prefix[(size_t)i + 1] = prefix[(size_t)i] + v * v; }
    if (er <= 1e-12) return pk;
    fft(A, false); fft(B, false);
    for (size_t i = 0; i < N; ++i) B[i] = B[i] * std::conj(A[i]);
    fft(B, true);
    std::vector<double> coef((size_t)(2 * L + 1), 0.0);
    int64_t best = -1; double bv = -2;
    for (int64_t j = 0; j <= 2 * L; ++j) {
        double ed = prefix[(size_t)(j + W)] - prefix[(size_t)j];
        double c = ed > 1e-12 ? B[(size_t)j].real() / std::sqrt(er * ed) : 0.0;
        coef[(size_t)j] = c;
        if (c > bv) { bv = c; best = j; }
    }
    if (best < 0) return pk;
    double delta = 0;
    if (best > 0 && best < 2 * L) {
        double y0 = coef[(size_t)best - 1], y1 = coef[(size_t)best], y2 = coef[(size_t)best + 1], den = y0 - 2 * y1 + y2;
        if (std::fabs(den) > 1e-12) delta = std::max(-0.5, std::min(0.5, 0.5 * (y0 - y2) / den));
    }
    pk.ok = true; pk.conf = bv; pk.k = (double)(kExp + L) - ((double)best + delta);
    return pk;
}

// Start of the loudest length-W stretch of r inside [lo, hi).
int64_t loudest(const std::vector<double>& r, int64_t lo, int64_t hi, int64_t W) {
    if (hi - lo <= W) return lo;
    const int64_t step = std::max<int64_t>(1, W / 4);
    int64_t bestA = lo; double bestE = -1;
    for (int64_t a = lo; a + W <= hi; a += step) {
        double e = 0;
        for (int64_t i = a; i < a + W; i += 4) e += r[(size_t)i] * r[(size_t)i];
        if (e > bestE) { bestE = e; bestA = a; }
    }
    return bestA;
}
}  // namespace

std::vector<double> monoMix(const Pcm& p) {
    std::vector<double> m((size_t)p.frames, 0.0);
    const double sc = p.scale();
    for (int64_t i = 0; i < p.frames; ++i) {
        double s = 0;
        for (int k = 0; k < p.channels; ++k) s += (double)p.samples[(size_t)(i * p.channels + k)];
        m[(size_t)i] = s / sc;
    }
    return m;
}

AlignReport alignTracks(const std::vector<Track>& tracks, const AlignOptions& o) {
    AlignReport rep;
    if (tracks.size() < 2) { rep.error = "alignment needs at least two devices"; return rep; }
    for (auto& t : tracks) if (!t.pcm || !t.pcm->ok()) { rep.error = "device '" + t.id + "' has no audio"; return rep; }

    // Reference: the device whose stamp is earliest (unknown stamps count as latest, so the first listed wins if none are known).
    size_t ref = 0;
    for (size_t i = 1; i < tracks.size(); ++i) {
        bool better = tracks[i].startNs >= 0 && (tracks[ref].startNs < 0 || tracks[i].startNs < tracks[ref].startNs);
        if (better) ref = i;
    }
    rep.reference = tracks[ref].id;
    const Pcm& rp = *tracks[ref].pcm;
    const int Rr = rp.rate;
    std::vector<double> rmono = monoMix(rp);

    struct Meas { double tauSec = 0; bool xcorr = false; bool drift = false; double driftPpm = 0, conf = 0; double kw1 = 0, kw2 = 0; int nw = 0; std::string note; std::vector<double> kSec; };
    std::vector<Meas> M(tracks.size());

    for (size_t i = 0; i < tracks.size(); ++i) {
        if (i == ref) continue;
        const Track& tr = tracks[i];
        Meas& m = M[i];
        const Pcm& dp = *tr.pcm;
        const bool haveStamps = tr.startNs >= 0 && tracks[ref].startNs >= 0;
        const double stampSec = haveStamps ? (double)(tr.startNs - tracks[ref].startNs) * 1e-9 : 0.0;
        m.tauSec = stampSec;
        if (!haveStamps) m.note = "no start stamps; searched around zero. ";

        // Common correlation rate: the lower one, when the other is an integer multiple of it.
        const int lo = std::min(Rr, dp.rate), hi = std::max(Rr, dp.rate);
        if (hi % lo != 0) { m.note += "sample rates are not integer multiples: stamps only (about 1 ms)."; continue; }
        const int fr = Rr / lo, fd = dp.rate / lo, Rc = lo;
        std::vector<double> r = whiten(decimate(rmono, fr));
        std::vector<double> d = whiten(decimate(monoMix(dp), fd));
        const double bias = 0.5 / dp.rate - 0.5 / Rr;   // block-centre shift of the two decimators
        const int64_t L = (int64_t)(o.maxLagMs * 1e-3 * Rc);
        const int64_t kExp = (int64_t)std::llround((stampSec - bias) * Rc);
        const double durSec = (double)std::min<int64_t>((int64_t)r.size(), (int64_t)d.size() + kExp) / Rc;
        const int64_t validLo = std::max<int64_t>(0, kExp + L), validHi = std::min<int64_t>((int64_t)r.size(), kExp + (int64_t)d.size() - L);
        if (validHi - validLo < Rc / 2) { m.note += "no overlap long enough to correlate: stamps only."; continue; }
        const int64_t W = std::min<int64_t>((int64_t)(o.windowSec * Rc), validHi - validLo);
        std::vector<std::pair<int64_t, Peak>> win;
        if (durSec >= o.minDriftTakeSec && validHi - validLo >= 3 * W) {
            const int64_t span = validHi - validLo;
            int64_t a1 = loudest(r, validLo, validLo + (int64_t)(span * 0.4), W);
            int64_t a2 = loudest(r, validHi - (int64_t)(span * 0.4), validHi, W);
            win.push_back({a1, xcorrWindow(r, d, a1, W, kExp, L)});
            win.push_back({a2, xcorrWindow(r, d, a2, W, kExp, L)});
        } else {
            int64_t a1 = loudest(r, validLo, validHi, W);
            win.push_back({a1, xcorrWindow(r, d, a1, W, kExp, L)});
        }
        std::vector<std::pair<double, double>> good;   // (window centre in ref samples at Rc, k)
        double minConf = 1;
        for (auto& [a, pk] : win) {
            if (pk.ok && pk.conf >= o.minConfidence) { good.push_back({(double)a + (double)W / 2.0, pk.k}); minConf = std::min(minConf, pk.conf); }
            else m.note += "a window had no usable correlation. ";
        }
        if (good.empty()) { m.note += "stamps only (about 1 ms)."; continue; }
        m.xcorr = true; m.conf = minConf; m.nw = (int)good.size();
        for (auto& g : good) m.kSec.push_back(g.second / Rc + 0.5 / dp.rate - 0.5 / Rr);
        if (good.size() == 2 && good[1].first - good[0].first > Rc) {
            double slope = (good[1].second - good[0].second) / (good[1].first - good[0].first);   // k = k0 + slope * n
            m.driftPpm = -slope * 1e6; m.drift = true;
            double k0 = good[0].second - slope * good[0].first;
            m.tauSec = k0 / Rc + (0.5 / dp.rate - 0.5 / Rr);
        } else {
            m.tauSec = good[0].second / Rc + (0.5 / dp.rate - 0.5 / Rr);
            if (good.size() == 1 && win.size() == 2) m.note += "drift not measured (one window usable). ";
        }
    }

    // The earliest device (possibly not the stamp reference if correlation disagrees with the stamps) gets pad 0.
    double minTau = 0;
    for (size_t i = 0; i < tracks.size(); ++i) if (i != ref) minTau = std::min(minTau, M[i].tauSec);
    rep.devices.resize(tracks.size());
    for (size_t i = 0; i < tracks.size(); ++i) {
        DeviceAlignment& da = rep.devices[i];
        const Track& tr = tracks[i];
        da.id = tr.id; da.reference = i == ref;
        const double tau = (i == ref ? 0.0 : M[i].tauSec) - minTau;
        const double exact = tau * tr.pcm->rate;
        da.offsetSamples = (int64_t)std::llround(exact);
        da.offsetFraction = exact - (double)da.offsetSamples;
        if (i == ref) { da.method = "reference"; da.confidence = 1; da.note = minTau < 0 ? "correlation says another device started first; the aligned copy pads this one" : ""; continue; }
        const Meas& m = M[i];
        da.method = m.xcorr ? "xcorr" : "stamps"; da.confidence = m.xcorr ? m.conf : 0; da.driftPpm = m.drift ? m.driftPpm : 0; da.driftMeasured = m.drift; da.note = m.note;
        // Misalignment left in the uncorrected copy: how far each measured window sits from the integer shift we apply.
        double res = std::fabs(da.offsetFraction);
        if (m.xcorr) { res = 0; for (double ks : m.kSec) res = std::max(res, std::fabs((ks - minTau) * tr.pcm->rate - (double)da.offsetSamples)); }
        da.residualSamples = res;
        da.residualCorrected = std::fabs(da.offsetFraction);
        if (!m.xcorr) da.residualSamples = da.residualCorrected = 1000.0 * 1e-3 * tr.pcm->rate;   // stamp-only: about 1 ms of uncertainty, in samples
    }
    // The reference's own drift against the others is 0 by definition; per-device drift is relative to it.
    rep.ok = true;
    return rep;
}

Pcm shiftedCopy(const Pcm& p, int64_t pad) {
    Pcm o; o.rate = p.rate; o.channels = p.channels; o.bits = p.bits; o.frames = p.frames + pad;
    o.samples.assign((size_t)pad * (size_t)p.channels, 0);
    o.samples.insert(o.samples.end(), p.samples.begin(), p.samples.end());
    return o;
}

Pcm driftCorrectedCopy(const Pcm& p, double ppm, int64_t pad, std::string* err) {
    Pcm o; o.rate = p.rate; o.channels = p.channels; o.bits = p.bits;
    const double scale = p.scale();
    std::vector<double> in(p.samples.size());
    for (size_t i = 0; i < in.size(); ++i) in[i] = (double)p.samples[i] / scale;
    // A device whose clock runs fast by ppm delivered its samples too densely: treat its true input rate as rate*(1+ppm) and write at the nominal rate.
    const double irate = (double)p.rate * (1.0 + ppm * 1e-6), orate = (double)p.rate;
    size_t olenFrames = (size_t)std::ceil((double)p.frames * orate / irate) + 16, odone = 0, idone = 0;
    std::vector<double> out(olenFrames * (size_t)p.channels);
    soxr_io_spec_t io = soxr_io_spec(SOXR_FLOAT64_I, SOXR_FLOAT64_I);
    soxr_quality_spec_t q = soxr_quality_spec(SOXR_VHQ, 0);
    soxr_error_t e = soxr_oneshot(irate, orate, (unsigned)p.channels, in.data(), (size_t)p.frames, &idone, out.data(), olenFrames, &odone, &io, &q, nullptr);
    if (e) { if (err) *err = std::string("soxr: ") + e; return Pcm{}; }
    const double hi = scale - 1, lo = -scale;
    o.frames = (int64_t)odone + pad;
    o.samples.assign((size_t)pad * (size_t)p.channels, 0);
    o.samples.reserve((size_t)o.frames * (size_t)p.channels);
    for (size_t i = 0; i < odone * (size_t)p.channels; ++i) o.samples.push_back((int32_t)std::lrint(std::max(lo, std::min(hi, out[i] * scale))));
    return o;
}
}  // namespace cf
