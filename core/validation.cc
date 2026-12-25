#include "validation.hh"
#include "model.hh"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

using nlohmann::json;
namespace cf {
namespace {
void only(const json& o, const char* where, std::initializer_list<const char*> allowed) {
    if (!o.is_object()) throw ProfileError(std::string(where) + " must be an object");
    std::set<std::string> ok(allowed.begin(), allowed.end());
    for (auto it = o.begin(); it != o.end(); ++it)
        if (!ok.count(it.key())) throw ProfileError(std::string("unknown key '") + it.key() + "' in " + where);
}
std::string fmt(const char* f, double a = 0, double b = 0, double c = 0) {
    char buf[256]; std::snprintf(buf, sizeof buf, f, a, b, c); return buf;
}
}  // namespace

Profile loadProfile(const json& j) {
    only(j, "profile", {"schema_version", "id", "name", "format", "levels", "loudness", "noise",
                        "silence", "duration", "loss", "alignment"});
    Profile p; p.raw = j;
    int sv = j.value("schema_version", 0);
    if (sv < 1) throw ProfileError("profile has no schema_version");
    if (sv > kSchemaVersion) throw ProfileError("profile schema_version " + std::to_string(sv) +
                                                " is newer than this build supports (" + std::to_string(kSchemaVersion) + ")");
    p.id = j.value("id", "");
    if (p.id.empty()) throw ProfileError("profile has no id");
    if (j.contains("format")) {
        const json& f = j["format"];
        only(f, "format", {"bit_depth", "channels", "sample_rate"});
        if (f.contains("bit_depth")) p.bitDepths = f["bit_depth"].get<std::vector<int>>();
        if (f.contains("channels")) {
            only(f["channels"], "format.channels", {"min", "max"});
            p.chMin = f["channels"].value("min", 1); p.chMax = f["channels"].value("max", 64);
        }
        if (f.contains("sample_rate")) {
            only(f["sample_rate"], "format.sample_rate", {"accept", "prefer"});
            if (f["sample_rate"].contains("accept")) p.rateAccept = f["sample_rate"]["accept"].get<std::vector<int>>();
            p.ratePrefer = f["sample_rate"].value("prefer", 0);
        }
    }
    if (j.contains("levels")) {
        const json& l = j["levels"];
        only(l, "levels", {"true_peak_warn_db", "true_peak_flag_db", "too_quiet_peak_db"});
        p.tpWarnDb = l.value("true_peak_warn_db", p.tpWarnDb);
        p.tpFlagDb = l.value("true_peak_flag_db", p.tpFlagDb);
        p.tooQuietPeakDb = l.value("too_quiet_peak_db", p.tooQuietPeakDb);
    }
    if (j.contains("loudness") && !j["loudness"].is_null()) {
        only(j["loudness"], "loudness", {"lufs_i", "tolerance"});
        p.hasLoudness = true;
        p.lufsTarget = j["loudness"].at("lufs_i").get<double>();
        p.lufsTol = j["loudness"].value("tolerance", 1.0);
    }
    if (j.contains("noise") && !j["noise"].is_null()) {
        only(j["noise"], "noise", {"rule", "margin_db", "max_dbfs"});
        p.hasNoise = true;
        p.noiseRule = j["noise"].value("rule", "relative_to_production");
        if (p.noiseRule != "relative_to_production" && p.noiseRule != "absolute")
            throw ProfileError("noise.rule must be relative_to_production or absolute");
        p.noiseMarginDb = j["noise"].value("margin_db", 6.0);
        p.noiseAbsMaxDb = j["noise"].value("max_dbfs", -60.0);
    }
    if (j.contains("silence") && !j["silence"].is_null()) {
        only(j["silence"], "silence", {"lead_warn_ms", "trail_warn_ms", "offer_trim"});
        p.hasSilence = true;
        p.leadWarnMs = j["silence"].value("lead_warn_ms", 0.0);
        p.trailWarnMs = j["silence"].value("trail_warn_ms", 0.0);
        p.offerTrim = j["silence"].value("offer_trim", false);
    }
    if (j.contains("duration") && !j["duration"].is_null()) {
        if (j["duration"] != "from_clipdef") throw ProfileError("duration must be \"from_clipdef\" or null");
        p.durationFromClipdef = true;
    }
    if (j.contains("loss")) {
        only(j["loss"], "loss", {"max_lost_bytes", "max_bad_packets"});
        p.maxLostBytes = j["loss"].value("max_lost_bytes", 0);
        p.maxBadPackets = j["loss"].value("max_bad_packets", 0);
    }
    if (j.contains("alignment") && !j["alignment"].is_null()) {
        only(j["alignment"], "alignment", {"max_residual_samples", "max_drift_ppm_warn"});
        p.hasAlignment = true;
        p.maxResidualSamples = j["alignment"].value("max_residual_samples", 1.0);
        p.maxDriftPpmWarn = j["alignment"].value("max_drift_ppm_warn", 50.0);
    }
    return p;
}

const char* severityName(Severity s) { return s == Severity::Ok ? "ok" : s == Severity::Warn ? "warn" : "flag"; }

Severity worst(const std::vector<Finding>& f) {
    Severity w = Severity::Ok;
    for (auto& x : f) if (x.severity > w) w = x.severity;
    return w;
}

std::vector<Finding> evaluate(const Profile& p, const TakeFacts& t) {
    std::vector<Finding> out;
    auto add = [&](const char* r, Severity s, std::string m) { out.push_back({r, s, std::move(m)}); };
    const Analysis& a = t.a;

    // format
    if (!p.bitDepths.empty() && std::find(p.bitDepths.begin(), p.bitDepths.end(), t.bits) == p.bitDepths.end())
        add("format.bit_depth", Severity::Flag, fmt("%.0f-bit recorded; profile wants a different depth", t.bits));
    if (t.channels < p.chMin || t.channels > p.chMax)
        add("format.channels", Severity::Flag, fmt("%.0f channels recorded; profile allows %.0f..%.0f", t.channels, p.chMin, p.chMax));
    if (!p.rateAccept.empty() && std::find(p.rateAccept.begin(), p.rateAccept.end(), t.rate) == p.rateAccept.end())
        add("format.sample_rate", Severity::Flag, fmt("%.0f Hz is not an accepted sample rate", t.rate));
    else if (p.ratePrefer && t.rate != p.ratePrefer)
        add("format.sample_rate", Severity::Warn, fmt("%.0f Hz accepted but %.0f Hz is preferred", t.rate, p.ratePrefer));

    // capture loss: the take is bit-exact only when both counters are zero
    if (t.lostBytes > p.maxLostBytes || t.badPackets > p.maxBadPackets)
        add("loss", Severity::Flag, fmt("capture lost data (%.0f bytes, %.0f bad packets): not bit-exact", (double)t.lostBytes, (double)t.badPackets));

    if (t.lostBytes < 0 || t.badPackets < 0)
        add("loss.unknown", Severity::Warn, "the engine did not report capture loss: this take cannot be called bit-exact");

    // levels
    if (a.silent) add("levels.silent", Severity::Flag, "nothing above the silence threshold");
    else {
        if (a.truePeakDbfs > p.tpFlagDb) add("levels.true_peak", Severity::Flag, fmt("true peak %.1f dBTP is above %.1f", a.truePeakDbfs, p.tpFlagDb));
        else if (a.truePeakDbfs > p.tpWarnDb) add("levels.true_peak", Severity::Warn, fmt("true peak %.1f dBTP is above %.1f", a.truePeakDbfs, p.tpWarnDb));
        if (a.peakDbfs < p.tooQuietPeakDb) add("levels.too_quiet", Severity::Warn, fmt("peak %.1f dBFS is below %.1f: too quiet", a.peakDbfs, p.tooQuietPeakDb));
    }
    if (a.clippedSamples > 0) add("levels.clipping", Severity::Flag, fmt("%.0f samples at digital full scale", a.clippedSamples));

    // loudness
    if (p.hasLoudness && !a.silent && std::fabs(a.lufsI - p.lufsTarget) > p.lufsTol)
        add("loudness", Severity::Warn, fmt("%.1f LUFS is %.1f LU from the %.1f target", a.lufsI, std::fabs(a.lufsI - p.lufsTarget), p.lufsTarget));

    // noise
    if (p.hasNoise) {
        if (p.noiseRule == "absolute") {
            if (a.noiseFloorDbfs > p.noiseAbsMaxDb)
                add("noise", Severity::Warn, fmt("noise floor %.1f dBFS is above %.1f", a.noiseFloorDbfs, p.noiseAbsMaxDb));
        } else if (t.productionNoiseFloorDbfs && a.noiseFloorDbfs > *t.productionNoiseFloorDbfs + p.noiseMarginDb) {
            add("noise", Severity::Warn, fmt("noise floor %.1f dBFS is %.1f dB above the production's %.1f", a.noiseFloorDbfs,
                a.noiseFloorDbfs - *t.productionNoiseFloorDbfs, *t.productionNoiseFloorDbfs));
        }
    }

    // silence
    if (p.hasSilence && !a.silent) {
        if (p.leadWarnMs > 0 && a.leadSilenceMs > p.leadWarnMs)
            add("silence.lead", Severity::Warn, fmt("%.0f ms of lead silence", a.leadSilenceMs) + (p.offerTrim ? " (trim available)" : ""));
        if (p.trailWarnMs > 0 && a.trailSilenceMs > p.trailWarnMs)
            add("silence.trail", Severity::Warn, fmt("%.0f ms of trailing silence", a.trailSilenceMs) + (p.offerTrim ? " (trim available)" : ""));
    }

    // duration from the clip definition
    if (p.durationFromClipdef) {
        if (t.maxDurMs > 0 && a.durationMs > t.maxDurMs) add("duration", Severity::Warn, fmt("%.0f ms is longer than %.0f ms", a.durationMs, (double)t.maxDurMs));
        if (t.minDurMs > 0 && a.durationMs < t.minDurMs) add("duration", Severity::Warn, fmt("%.0f ms is shorter than %.0f ms", a.durationMs, (double)t.minDurMs));
    }

    // inter-device alignment
    if (p.hasAlignment) {
        if (!t.alignResidualSamples) add("alignment", Severity::Warn, "no alignment recorded for this multi-device take");
        else {
            if (*t.alignResidualSamples > p.maxResidualSamples)
                add("alignment.residual", Severity::Flag, fmt("alignment residual %.1f samples exceeds %.1f", *t.alignResidualSamples, p.maxResidualSamples));
            if (t.alignDriftPpm && std::fabs(*t.alignDriftPpm) > p.maxDriftPpmWarn)
                add("alignment.drift", Severity::Warn, fmt("clock drift %.1f ppm exceeds %.1f", *t.alignDriftPpm, p.maxDriftPpmWarn));
        }
    }
    if (out.empty()) add("all", Severity::Ok, "within the profile");
    return out;
}

std::vector<std::string> checkCapabilities(const Profile& p, const EngineCaps& c) {
    std::vector<std::string> bad;
    if (!p.bitDepths.empty()) {
        bool any = false;
        for (int b : p.bitDepths) any |= std::find(c.bits.begin(), c.bits.end(), b) != c.bits.end();
        if (!any) bad.push_back("engine offers no bit depth the profile accepts");
    }
    if (!p.rateAccept.empty()) {
        bool any = false;
        for (int r : p.rateAccept) any |= std::find(c.rates.begin(), c.rates.end(), r) != c.rates.end();
        if (!any) bad.push_back("engine offers no sample rate the profile accepts");
    }
    if (c.maxChannels > 0 && c.maxChannels < p.chMin) bad.push_back("engine has fewer channels than the profile needs");
    if (!c.lossReporting && p.maxLostBytes == 0) bad.push_back("engine cannot report capture loss, so a take cannot be called bit-exact");
    return bad;
}
}  // namespace cf
