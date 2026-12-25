#pragma once
#include <memory>
#include <mutex>
#include "engine.hh"

namespace cf {
// The built-in engine: audio_recorder's USB-direct capture (libusb, no sound server). One FLAC per
// interface, written bit-exact at the format the interface actually offers; nothing is mixed or
// resampled; loss counters are the recorder's own. Several interfaces record together.
class RecorderEngine : public AudioEngine {
public:
    RecorderEngine();
    ~RecorderEngine() override;
    std::string name() const override { return "builtin"; }
    std::string version() const override;
    Capabilities capabilities() override;
    Probe probe() override;
    Status start(const std::string& clipId, const std::string& performerId, const Settings& s, const std::string& outDir, Handle* out) override;
    Status stop(Handle h, StopResult* out) override;
    Status cancel(Handle h) override;
    Health health() override;
    // Live per-device numbers while recording (peak 0..1, frames, loss), for meters.
    struct Live { std::string deviceId, label; int rate = 0, channels = 0, bits = 0; int64_t frames = 0, lostBytes = 0, badPackets = 0; float peak = 0; std::string error; };
    std::vector<Live> live();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace cf
