#include "engine.hh"
#include <algorithm>

using nlohmann::json;
namespace cf {
const char* engineErrName(EngineErr e) {
    switch (e) {
        case EngineErr::None: return "none";
        case EngineErr::Unavailable: return "unavailable";
        case EngineErr::DeviceBusy: return "device_busy";
        case EngineErr::UnsupportedSettings: return "unsupported_settings";
        case EngineErr::IoError: return "io_error";
        case EngineErr::Cancelled: return "cancelled";
        case EngineErr::Protocol: return "protocol";
    }
    return "?";
}

EngineCaps Capabilities::forValidation() const {
    EngineCaps c; c.rates = sampleRates; c.bits = bitDepths; c.maxChannels = channelsMax; c.lossReporting = lossReporting; return c;
}
json Capabilities::toJson() const {
    return {{"sample_rates", sampleRates}, {"bit_depths", bitDepths}, {"channels", {{"min", channelsMin}, {"max", channelsMax}}},
            {"formats", formats}, {"monitoring", monitoring}, {"multi_device", multiDevice}, {"loss_reporting", lossReporting},
            {"latency_class", latencyClass}, {"hardware_hint", hardwareHint}};
}
Capabilities Capabilities::fromJson(const json& j) {
    Capabilities c;
    c.sampleRates = j.value("sample_rates", std::vector<int>{}); c.bitDepths = j.value("bit_depths", std::vector<int>{});
    if (j.contains("channels")) { c.channelsMin = j["channels"].value("min", 1); c.channelsMax = j["channels"].value("max", 2); }
    c.formats = j.value("formats", std::vector<std::string>{});
    c.monitoring = j.value("monitoring", false); c.multiDevice = j.value("multi_device", false); c.lossReporting = j.value("loss_reporting", false);
    c.latencyClass = j.value("latency_class", ""); c.hardwareHint = j.value("hardware_hint", "");
    return c;
}
json Settings::toJson() const {
    return {{"sample_rate", sampleRate}, {"bit_depth", bitDepth}, {"channels", channels}, {"devices", devices},
            {"gain_db", gainDb}, {"monitoring", monitoring}, {"dither", dither}};
}
Settings Settings::fromJson(const json& j) {
    Settings s;
    s.sampleRate = j.value("sample_rate", 0); s.bitDepth = j.value("bit_depth", 0); s.channels = j.value("channels", 0);
    s.devices = j.value("devices", std::vector<std::string>{}); s.gainDb = j.value("gain_db", 0.0);
    s.monitoring = j.value("monitoring", false); s.dither = j.value("dither", "none");
    return s;
}

std::vector<std::string> checkSettings(const Profile& p, const Capabilities& c, const Settings& s) {
    std::vector<std::string> bad = checkCapabilities(p, c.forValidation());
    auto in = [](const std::vector<int>& v, int x) { return std::find(v.begin(), v.end(), x) != v.end(); };
    // 0 means "the engine's best": the engine will pick from what it offers, then the take is validated as recorded.
    if (s.sampleRate && !c.sampleRates.empty() && !in(c.sampleRates, s.sampleRate)) bad.push_back("engine does not offer " + std::to_string(s.sampleRate) + " Hz");
    if (s.bitDepth && !c.bitDepths.empty() && !in(c.bitDepths, s.bitDepth)) bad.push_back("engine does not offer " + std::to_string(s.bitDepth) + "-bit");
    if (s.channels && (s.channels < c.channelsMin || s.channels > c.channelsMax)) bad.push_back("engine does not offer " + std::to_string(s.channels) + " channels");
    if (s.sampleRate && !p.rateAccept.empty() && !in(p.rateAccept, s.sampleRate)) bad.push_back("profile does not accept " + std::to_string(s.sampleRate) + " Hz");
    if (s.bitDepth && !p.bitDepths.empty() && !in(p.bitDepths, s.bitDepth)) bad.push_back("profile does not accept " + std::to_string(s.bitDepth) + "-bit");
    if (s.channels && (s.channels < p.chMin || s.channels > p.chMax)) bad.push_back("profile does not accept " + std::to_string(s.channels) + " channels");
    if (s.devices.size() > 1 && !c.multiDevice) bad.push_back("engine records one device at a time");
    if (s.monitoring && !c.monitoring) bad.push_back("engine has no monitoring");
    if (s.dither != "none" && !s.dither.empty()) bad.push_back("dither '" + s.dither + "' would alter the masters; masters are recorded without dither");
    return bad;
}

void EngineRegistry::add(std::shared_ptr<AudioEngine> e) { engines_[e->name()] = std::move(e); }
std::shared_ptr<AudioEngine> EngineRegistry::get(const std::string& id) const { auto it = engines_.find(id); return it == engines_.end() ? nullptr : it->second; }
std::set<std::string> EngineRegistry::ids() const { std::set<std::string> o; for (auto& [k, _] : engines_) o.insert(k); return o; }

Selection selectEngine(const EngineRegistry& r, const std::string& primary, const std::string& fallback) {
    Selection s; s.fallbackId = fallback;
    auto e = r.get(primary);
    if (!e) { s.primaryUnavailable = true; s.reason = "engine '" + primary + "' is not installed"; }
    else {
        Health h = e->health();
        if (h.state == HealthState::Unavailable) { s.primaryUnavailable = true; s.reason = h.reason.empty() ? "engine reports it is unavailable" : h.reason; }
        else s.engine = e;   // degraded engines are usable; the caller shows the reason
        if (h.state == HealthState::Degraded) s.reason = h.reason;
    }
    if (s.primaryUnavailable && !fallback.empty()) {
        auto f = r.get(fallback);
        s.fallbackHealthy = f && f->health().state != HealthState::Unavailable;
    }
    return s;
}
std::shared_ptr<AudioEngine> acceptFallback(const EngineRegistry& r, const Selection& s) {
    if (!s.primaryUnavailable || s.fallbackId.empty() || !s.fallbackHealthy) return nullptr;
    return r.get(s.fallbackId);
}
}  // namespace cf
