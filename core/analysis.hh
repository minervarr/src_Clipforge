#pragma once
#include "pcm.hh"

namespace cf {
struct Analysis {
    double durationMs = 0;
    double peakDbfs = -200;        // sample peak, all channels
    double truePeakDbfs = -200;    // 4x oversampled, ITU-R BS.1770-4 Annex 2
    double lufsI = -200;           // integrated loudness, BS.1770-4 with gating
    double noiseFloorDbfs = -200;  // 10th percentile of 50 ms RMS blocks
    double leadSilenceMs = 0, trailSilenceMs = 0;
    bool silent = false;           // nothing above the silence threshold
    double dcOffset = 0;           // worst per-channel mean, fraction of full scale
    int clippedSamples = 0;        // samples at digital full scale
    std::vector<double> channelPeakDbfs;
    std::vector<double> channelNoiseDbfs;
};

struct AnalysisOptions {
    double silenceThresholdDbfs = -50;
};

Analysis analyze(const Pcm& pcm, const AnalysisOptions& o = {});
double toDbfs(double linear);
}  // namespace cf
