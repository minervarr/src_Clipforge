#pragma once
#include <mutex>
#include "engine.hh"

namespace cf {
// An engine that is an executable speaking JSON lines on stdin/stdout (docs/audio-engine.tex, "External process form").
// One request object per line {"v":1,"id":N,"op":...}, one reply per line {"v":1,"id":N,"ok":true,...} or
// {"ok":false,"error":{"code":...,"message":...}}. The first request is "hello"; its reply must carry a
// schema_version no newer than this build's, otherwise the engine is refused.
class ProcessEngine : public AudioEngine {
public:
    ProcessEngine(std::string id, std::vector<std::string> argv, int timeoutMs = 10000);
    ~ProcessEngine() override;
    std::string name() const override { return id_; }
    std::string version() const override { return version_; }
    Capabilities capabilities() override;
    Probe probe() override;
    Status start(const std::string& clipId, const std::string& performerId, const Settings& s, const std::string& outDir, Handle* out) override;
    Status stop(Handle h, StopResult* out) override;
    Status cancel(Handle h) override;
    Health health() override;
private:
    Status connect();                                              // spawns and says hello; idempotent
    Status call(const char* op, nlohmann::json params, nlohmann::json* reply, int timeoutMs = -1);
    void kill();
    std::string id_, version_;
    std::vector<std::string> argv_;
    int timeoutMs_, in_ = -1, out_ = -1;
    long pid_ = 0;
    int64_t seq_ = 0;
    std::string buf_;
    std::string lastError_;
    std::mutex mu_;
};
}  // namespace cf
