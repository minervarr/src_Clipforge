#include "process_engine.hh"
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include <chrono>
#include <cstring>

using nlohmann::json;
namespace cf {
ProcessEngine::ProcessEngine(std::string id, std::vector<std::string> argv, int timeoutMs)
    : id_(std::move(id)), argv_(std::move(argv)), timeoutMs_(timeoutMs) {}
ProcessEngine::~ProcessEngine() { kill(); }

void ProcessEngine::kill() {
    if (in_ >= 0) { close(in_); in_ = -1; }
    if (out_ >= 0) { close(out_); out_ = -1; }
    if (pid_ > 0) {
        ::kill((pid_t)pid_, SIGTERM);
        for (int i = 0; i < 50; ++i) { int st; if (waitpid((pid_t)pid_, &st, WNOHANG) != 0) { pid_ = 0; break; } usleep(10000); }
        if (pid_ > 0) { ::kill((pid_t)pid_, SIGKILL); int st; waitpid((pid_t)pid_, &st, 0); pid_ = 0; }
    }
    buf_.clear();
}

static bool readLine(int fd, std::string& buf, std::string* line, int timeoutMs) {
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        auto nl = buf.find('\n');
        if (nl != std::string::npos) { *line = buf.substr(0, nl); buf.erase(0, nl + 1); return true; }
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
        if (left <= 0) return false;
        pollfd p{fd, POLLIN, 0};
        int r = poll(&p, 1, (int)left);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        char tmp[4096]; ssize_t n = read(fd, tmp, sizeof tmp);
        if (n <= 0) return false;
        buf.append(tmp, (size_t)n);
    }
}

Status ProcessEngine::connect() {
    if (pid_ > 0) return {};
    if (argv_.empty()) return Status::fail(EngineErr::Unavailable, "no command configured");
    int toChild[2], fromChild[2], errPipe[2];
    if (pipe(toChild) || pipe(fromChild) || pipe2(errPipe, O_CLOEXEC)) return Status::fail(EngineErr::IoError, "pipe failed");
    pid_t pid = fork();
    if (pid < 0) return Status::fail(EngineErr::IoError, "fork failed");
    if (pid == 0) {
        dup2(toChild[0], 0); dup2(fromChild[1], 1);
        close(toChild[0]); close(toChild[1]); close(fromChild[0]); close(fromChild[1]);
        std::vector<char*> av; for (auto& s : argv_) av.push_back(const_cast<char*>(s.c_str())); av.push_back(nullptr);
        execvp(av[0], av.data());
        int e = errno; (void)!write(errPipe[1], &e, sizeof e); _exit(127);
    }
    close(toChild[0]); close(fromChild[1]); close(errPipe[1]);
    int childErr = 0;
    ssize_t n = read(errPipe[0], &childErr, sizeof childErr); close(errPipe[0]);
    if (n > 0) {   // exec failed
        close(toChild[1]); close(fromChild[0]); int st; waitpid(pid, &st, 0);
        return Status::fail(EngineErr::Unavailable, "cannot start '" + argv_[0] + "': " + std::strerror(childErr));
    }
    pid_ = pid; in_ = toChild[1]; out_ = fromChild[0];
    signal(SIGPIPE, SIG_IGN);

    json reply;
    Status s = call("hello", {{"schema_version", kEngineSchemaVersion}}, &reply, 5000);
    if (!s.ok()) { kill(); return s; }
    int sv = reply.value("schema_version", 0);
    if (sv < 1 || sv > kEngineSchemaVersion) {
        kill();
        return Status::fail(EngineErr::Protocol, "engine speaks schema_version " + std::to_string(sv) + ", this build supports up to " + std::to_string(kEngineSchemaVersion));
    }
    version_ = reply.value("engine_version", "");
    return {};
}

Status ProcessEngine::call(const char* op, json params, json* reply, int timeoutMs) {
    if (in_ < 0) return Status::fail(EngineErr::Unavailable, "engine is not running");
    json req = params.is_object() ? params : json::object();
    req["v"] = kEngineSchemaVersion; req["id"] = ++seq_; req["op"] = op;
    std::string line = req.dump() + "\n";
    if (write(in_, line.data(), line.size()) != (ssize_t)line.size()) { kill(); return Status::fail(EngineErr::IoError, "engine closed its input"); }
    std::string resp;
    for (;;) {
        if (!readLine(out_, buf_, &resp, timeoutMs < 0 ? timeoutMs_ : timeoutMs)) { kill(); return Status::fail(EngineErr::Unavailable, std::string("no reply to ") + op + " (engine exited or timed out)"); }
        json j = json::parse(resp, nullptr, false);
        if (!j.is_object()) { kill(); return Status::fail(EngineErr::Protocol, "engine sent a line that is not a JSON object"); }
        if (j.value("id", (int64_t)-1) != seq_) continue;   // stale reply from an earlier timed-out call
        if (!j.value("ok", false)) {
            std::string code = j.contains("error") ? j["error"].value("code", "io_error") : "io_error";
            std::string msg = j.contains("error") ? j["error"].value("message", "") : "";
            EngineErr e = code == "unavailable" ? EngineErr::Unavailable : code == "device_busy" ? EngineErr::DeviceBusy :
                          code == "unsupported_settings" ? EngineErr::UnsupportedSettings : code == "cancelled" ? EngineErr::Cancelled : EngineErr::IoError;
            return Status::fail(e, msg);
        }
        if (reply) *reply = std::move(j);
        return {};
    }
}

Capabilities ProcessEngine::capabilities() {
    std::lock_guard<std::mutex> l(mu_);
    json r;
    if (!connect().ok() || !call("capabilities", {}, &r).ok()) return {};
    return Capabilities::fromJson(r.value("capabilities", json::object()));
}
Probe ProcessEngine::probe() {
    std::lock_guard<std::mutex> l(mu_);
    Probe p; json r;
    if (!connect().ok() || !call("probe", {}, &r).ok()) return p;
    p.available = r.value("available", false);
    for (auto& d : r.value("devices", json::array())) {
        DeviceInfo i; i.id = d.value("id", ""); i.label = d.value("label", ""); i.channels = d.value("channels", 0); i.clockId = d.value("clock_id", "");
        p.devices.push_back(i);
    }
    p.settings = r.value("settings", json::object());
    return p;
}
Status ProcessEngine::start(const std::string& clip, const std::string& perf, const Settings& s, const std::string& outDir, Handle* out) {
    std::lock_guard<std::mutex> l(mu_);
    Status c = connect(); if (!c.ok()) return c;
    json r; Status st = call("start", {{"clip_id", clip}, {"performer_id", perf}, {"settings", s.toJson()}, {"out_dir", outDir}}, &r);
    if (st.ok() && out) *out = r.value("handle", (int64_t)0);
    return st;
}
Status ProcessEngine::stop(Handle h, StopResult* out) {
    std::lock_guard<std::mutex> l(mu_);
    json r; Status st = call("stop", {{"handle", h}}, &r, 60000);
    if (!st.ok() || !out) return st;
    out->engineId = id_; out->engineVersion = r.value("engine_version", version_); out->metadata = r.value("metadata", json::object());
    for (auto& f : r.value("files", json::array())) {
        RecordedFile x; x.deviceId = f.value("device_id", ""); x.path = f.value("path", "");
        x.channelLabels = f.value("channel_labels", std::vector<std::string>{});
        x.sampleRate = f.value("sample_rate", 0); x.bitDepth = f.value("bit_depth", 0); x.channels = f.value("channels", 0);
        x.startNs = f.value("start_ns", (int64_t)-1); x.endNs = f.value("end_ns", (int64_t)-1); x.driftPpm = f.value("drift_ppm", 0.0);
        // Absent counters stay -1 ("unknown"); an engine that omits them never gets a bit-exact take.
        x.lostBytes = f.value("lost_bytes", (int64_t)-1); x.badPackets = f.value("bad_packets", (int64_t)-1);
        out->files.push_back(std::move(x));
    }
    return st;
}
Status ProcessEngine::cancel(Handle h) { std::lock_guard<std::mutex> l(mu_); json r; return call("cancel", {{"handle", h}}, &r); }
Health ProcessEngine::health() {
    std::lock_guard<std::mutex> l(mu_);
    Status c = connect();
    if (!c.ok()) return {HealthState::Unavailable, c.message};
    json r;
    Status s = call("health", {}, &r);
    if (!s.ok()) return {HealthState::Unavailable, s.message};
    std::string st = r.value("state", "unavailable");
    return {st == "ok" ? HealthState::Ok : st == "degraded" ? HealthState::Degraded : HealthState::Unavailable, r.value("reason", "")};
}
}  // namespace cf
