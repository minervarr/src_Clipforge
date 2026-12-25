#pragma once
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <string>
#include <vector>
#include "validation.hh"

// The audio engine contract, version 1. See docs/audio-engine.tex: an engine can be written from that
// document alone, in any language, as a JSON-lines process (engine/process_engine.hh).
namespace cf {
constexpr int kEngineSchemaVersion = 1;

enum class EngineErr { None, Unavailable, DeviceBusy, UnsupportedSettings, IoError, Cancelled, Protocol };
const char* engineErrName(EngineErr e);

struct Status {
    EngineErr err = EngineErr::None;
    std::string message;
    bool ok() const { return err == EngineErr::None; }
    static Status fail(EngineErr e, std::string m) { return {e, std::move(m)}; }
};

struct Capabilities {
    std::vector<int> sampleRates, bitDepths;
    int channelsMin = 1, channelsMax = 2;
    std::vector<std::string> formats;     // "flac", "wav"
    bool monitoring = false, multiDevice = false, lossReporting = false;
    std::string latencyClass;             // "low" | "normal" | "high"
    std::string hardwareHint;
    EngineCaps forValidation() const;
    nlohmann::json toJson() const;
    static Capabilities fromJson(const nlohmann::json& j);
};

struct DeviceInfo { std::string id, label; int channels = 0; std::string clockId; };
struct Probe {
    bool available = false;
    std::vector<DeviceInfo> devices;
    nlohmann::json settings = nlohmann::json::object();   // current/default settings, engine-defined
};

enum class HealthState { Ok, Degraded, Unavailable };
struct Health { HealthState state = HealthState::Unavailable; std::string reason; };

struct Settings {
    int sampleRate = 0, bitDepth = 0, channels = 0;   // 0 = the engine's best
    std::vector<std::string> devices;                 // empty = every device
    double gainDb = 0;
    bool monitoring = false;
    std::string dither = "none";
    nlohmann::json toJson() const;
    static Settings fromJson(const nlohmann::json& j);
};

struct RecordedFile {
    std::string deviceId, path;
    std::vector<std::string> channelLabels;
    int sampleRate = 0, bitDepth = 0, channels = 0;
    int64_t startNs = -1, endNs = -1;     // shared monotonic clock; -1 unknown
    double driftPpm = 0;
    int64_t lostBytes = -1, badPackets = -1;   // -1 = the engine did not report: never called bit-exact
    bool bitExact() const { return lostBytes == 0 && badPackets == 0; }
};
struct StopResult {
    std::vector<RecordedFile> files;
    std::string engineId, engineVersion;
    nlohmann::json metadata = nlohmann::json::object();
};

using Handle = int64_t;

class AudioEngine {
public:
    virtual ~AudioEngine() = default;
    virtual std::string name() const = 0;               // the engine id stored on every take
    virtual std::string version() const { return ""; }
    virtual Capabilities capabilities() = 0;
    virtual Probe probe() = 0;
    // `outDir` receives the files. Nothing is adjusted: unsupported settings are refused.
    virtual Status start(const std::string& clipId, const std::string& performerId, const Settings& s,
                         const std::string& outDir, Handle* out) = 0;
    virtual Status stop(Handle h, StopResult* out) = 0;
    virtual Status cancel(Handle h) = 0;
    virtual Health health() = 0;
};

// Checks settings against both the engine and the profile BEFORE start. A mismatch is reported, never adjusted.
std::vector<std::string> checkSettings(const Profile& p, const Capabilities& c, const Settings& s);

class EngineRegistry {
public:
    void add(std::shared_ptr<AudioEngine> e);
    std::shared_ptr<AudioEngine> get(const std::string& id) const;
    std::set<std::string> ids() const;
private:
    std::map<std::string, std::shared_ptr<AudioEngine>> engines_;
};

// Choosing the engine for a session. The production's engine is used when it is healthy. When it is not,
// the result says so and names the configured fallback; the caller must ask the user, then call
// acceptFallback(). There is no code path that switches engines without that explicit step.
struct Selection {
    std::shared_ptr<AudioEngine> engine;      // ready to use, or null
    bool primaryUnavailable = false;
    std::string reason;                       // why the primary cannot be used
    std::string fallbackId;                   // configured fallback, may be empty
    bool fallbackHealthy = false;
};
Selection selectEngine(const EngineRegistry& r, const std::string& primaryId, const std::string& fallbackId);
std::shared_ptr<AudioEngine> acceptFallback(const EngineRegistry& r, const Selection& s);   // null if not usable
}  // namespace cf
