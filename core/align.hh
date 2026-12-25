#pragma once
#include <string>
#include <vector>
#include "pcm.hh"

// Aligning the files of one take that came from several interfaces (docs/sync.tex).
// Masters are never touched. Every function here either reads, or returns a new Pcm.
//
//   stamps  : the engine's start stamps on the shared monotonic clock give the first estimate (about 1 ms).
//   xcorr   : cross-correlating content the microphones share refines it to well under one sample.
//   derived : an integer-sample shift (zeros in front) is lossless; the aligned copy's samples are the
//             master's samples. Drift correction resamples and is therefore ALTERED.
namespace cf {
struct Track {
    std::string id;
    const Pcm* pcm = nullptr;
    int64_t startNs = -1;     // shared clock; -1 unknown
};

struct AlignOptions {
    double maxLagMs = 200;        // how far from the stamp estimate to look
    double windowSec = 3;         // length of each correlation window
    double minDriftTakeSec = 8;   // shorter takes: one window, no drift estimate (drift over a clip is a fraction of a sample)
    double minConfidence = 0.2;   // below this the correlation is not trusted and the stamps are used
};

struct DeviceAlignment {
    std::string id;
    bool reference = false;
    std::string method;           // "stamps" | "xcorr"
    int64_t offsetSamples = 0;    // device samples by which this device starts after the reference; the pad of its aligned copy
    double offsetFraction = 0;    // measured offset (device samples, at the start) minus offsetSamples
    double driftPpm = 0;          // this device's clock against the reference's; + = this one runs fast
    bool driftMeasured = false;
    double confidence = 0;        // weakest window's normalized correlation
    double residualSamples = 0;   // worst misalignment left in the UNCORRECTED aligned copy, over the measured windows
    double residualCorrected = 0; // the same after drift correction
    std::string note;
};
struct AlignReport {
    bool ok = false;
    std::string error, reference;
    std::vector<DeviceAlignment> devices;
};

AlignReport alignTracks(const std::vector<Track>& tracks, const AlignOptions& o = {});

// A copy with `padFrames` of digital silence in front. Lossless: samples are untouched.
Pcm shiftedCopy(const Pcm& p, int64_t padFrames);
// A copy resampled by soxr to cancel `driftPpm` (this device's clock against the reference), after the shift.
// ALTERED: every sample changes. Rounding to the integer grid adds up to half an LSB, with no dither.
Pcm driftCorrectedCopy(const Pcm& p, double driftPpm, int64_t padFrames, std::string* err = nullptr);
// Mono mixdown of a take file as doubles in -1..1 (the correlation input).
std::vector<double> monoMix(const Pcm& p);
}  // namespace cf
