#pragma once
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#include "analysis.hh"

namespace cf {
struct ProfileError : std::runtime_error { using std::runtime_error::runtime_error; };

struct Profile {
    std::string id;
    std::vector<int> bitDepths;                 // empty = any
    int chMin = 1, chMax = 64;
    std::vector<int> rateAccept; int ratePrefer = 0;
    double tpWarnDb = -3, tpFlagDb = -1, tooQuietPeakDb = -20;
    bool hasLoudness = false; double lufsTarget = 0, lufsTol = 1;
    bool hasNoise = false; std::string noiseRule; double noiseMarginDb = 6, noiseAbsMaxDb = -60;
    bool hasSilence = false; double leadWarnMs = 0, trailWarnMs = 0; bool offerTrim = false;
    bool durationFromClipdef = false;
    int64_t maxLostBytes = 0, maxBadPackets = 0;
    bool hasAlignment = false; double maxResidualSamples = 1, maxDriftPpmWarn = 50;
    nlohmann::json raw;
};

// Throws ProfileError on a newer major schema_version, a missing id, or any unknown key.
Profile loadProfile(const nlohmann::json& j);

enum class Severity { Ok, Warn, Flag };
const char* severityName(Severity s);

struct Finding { std::string rule; Severity severity; std::string message; };

struct TakeFacts {
    Analysis a;
    int rate = 0, channels = 0, bits = 0;
    int64_t lostBytes = 0, badPackets = 0;
    int minDurMs = 0, maxDurMs = 0;
    std::optional<double> productionNoiseFloorDbfs;   // quietest accepted take so far
    std::optional<double> alignResidualSamples, alignDriftPpm;
};
std::vector<Finding> evaluate(const Profile& p, const TakeFacts& t);
Severity worst(const std::vector<Finding>& f);

// What an engine can do, checked BEFORE recording starts. Each string is a problem.
struct EngineCaps { std::vector<int> rates, bits; int maxChannels = 0; bool lossReporting = true; };
std::vector<std::string> checkCapabilities(const Profile& p, const EngineCaps& c);
}  // namespace cf
