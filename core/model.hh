#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace cf {
constexpr int kSchemaVersion = 1;   // templates, profiles, spec, engine contract

struct Production {
    std::string id, name, language, locale, description;
    std::string namingPattern = "{prod}_{performer}_{category}_{id}__take{take}";
    std::string validationProfile = "voice";
    std::string engineId = "builtin", fallbackEngineId;
    std::string status = "active";
    std::string credits;   // JSON object text, see Credits in data-model
};
struct Performer {
    std::string id, productionId, displayName, role = "speaker";
    std::string voiceType, accent, languages, micNotes, notes;
    double defaultGainDb = 0;
};
struct ClipDef {
    std::string id, productionId;
    std::string performerId;   // empty = any performer of the production
    std::string category = "word", prompt, phoneticHint, aliasOf, notes, credits;
    int minDurMs = 0, maxDurMs = 0;   // 0 = unbounded
    bool optional = false;            // listed under the spec's "optional": recorded if wanted, never counted as missing
};
struct Take {
    int64_t id = 0;
    std::string productionId, clipId, performerId;
    int takeNo = 0;
    std::string status = "recorded";   // pending recorded approved rejected
    std::string engineId, notes;
    int64_t sessionId = 0;
    bool chosen = false;
    std::string createdAt;
};
struct TakeFile {
    int64_t takeId = 0;
    std::string deviceId, path, sha256Pcm;
    int sampleRate = 0, bitDepth = 0, channels = 0;
    double durationMs = 0, peakDbfs = -200, truePeakDbfs = -200, lufsI = -200, noiseFloorDbfs = -200;
    double leadSilenceMs = 0, trailSilenceMs = 0;
    int64_t lostBytes = 0, badPackets = 0;   // -1 = the engine did not report
    int64_t startNs = -1, endNs = -1;        // shared monotonic clock, -1 unknown
    double engineDriftPpm = 0;               // the engine's measurement against the host clock
    int clippedSamples = 0;
    bool silent = false;
};
struct Alignment {
    int64_t takeId = 0;
    std::string referenceDevice, deviceId, method;   // stamps | xcorr | marker
    int64_t offsetSamples = 0;
    double driftPpm = 0;
    double residualSamples = 0;   // worst remaining misalignment of the derived copy that was written
    double confidence = 0;        // normalized correlation of the weakest window, 0..1; 0 for method 'stamps'
    std::string derivedPath;      // the aligned (or drift-corrected) copy
};
struct Operation {
    int64_t id = 0, takeId = 0;
    std::string kind, paramsJson, outputPath;
    bool lossless = true;   // false = ALTERED
};
}  // namespace cf
