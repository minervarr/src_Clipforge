#include "recorder_engine.hh"
#include <unistd.h>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include "multi.hh"
#include "usb_audio.h"

using nlohmann::json;
namespace fs = std::filesystem;
namespace cf {
namespace {
std::string deviceId(const UsbAudioDeviceInfo& d) {
    // The physical port survives replugging into the same socket; two identical interfaces differ by port.
    if (!d.port.empty()) return "usb-" + d.port;
    return "usb-" + std::to_string(d.bus) + "-" + std::to_string(d.address);
}
std::string nodePath(const UsbAudioDeviceInfo& d) {
    char b[64]; std::snprintf(b, sizeof b, "/dev/bus/usb/%03d/%03d", d.bus, d.address); return b;
}
struct Formats { std::vector<int> rates, bits; int chMax = 0; };
Formats readFormats(const UsbAudioDeviceInfo& d) {
    Formats f;
    UsbAudioDriver u;
    if (!u.open(d.bus, d.address) || !u.parseDescriptors()) return f;   // no kernel driver is detached until capture starts
    auto t = u.getCaptureFormatTuples();
    std::set<int> r, b;
    for (size_t i = 0; i + 2 < t.size(); i += 3) { r.insert(t[i]); f.chMax = std::max(f.chMax, t[i + 1]); b.insert(t[i + 2]); }
    f.rates.assign(r.begin(), r.end()); f.bits.assign(b.begin(), b.end());
    u.close();
    return f;
}
}  // namespace

struct RecorderEngine::Impl {
    std::mutex mu;
    std::unique_ptr<rec::MultiSession> session;
    std::vector<std::pair<std::string, UsbAudioDeviceInfo>> devices;   // id -> info, of the running session
    std::string outDir, name;
    Handle handle = 0, nextHandle = 1;
};

RecorderEngine::RecorderEngine() : impl_(new Impl) {}
RecorderEngine::~RecorderEngine() { if (impl_->session && impl_->session->running()) impl_->session->stop(); }
std::string RecorderEngine::version() const { return "audio_recorder-multi-1"; }

Probe RecorderEngine::probe() {
    Probe p;
    for (auto& d : UsbAudioDriver::enumerateUsbAudioDevices(true)) {
        DeviceInfo i; i.id = deviceId(d); i.label = d.name; i.clockId = d.serial.empty() ? i.id : d.serial;
        Formats f = readFormats(d); i.channels = f.chMax;
        p.devices.push_back(i);
    }
    p.available = !p.devices.empty();
    return p;
}

Capabilities RecorderEngine::capabilities() {
    Capabilities c; std::set<int> rates, bits;
    c.channelsMin = 1; c.channelsMax = 0;
    for (auto& d : UsbAudioDriver::enumerateUsbAudioDevices(true)) {
        Formats f = readFormats(d);
        rates.insert(f.rates.begin(), f.rates.end()); bits.insert(f.bits.begin(), f.bits.end());
        c.channelsMax = std::max(c.channelsMax, f.chMax);
    }
    c.sampleRates.assign(rates.begin(), rates.end()); c.bitDepths.assign(bits.begin(), bits.end());
    c.formats = {"flac"}; c.monitoring = false; c.multiDevice = true; c.lossReporting = true; c.latencyClass = "low";
    c.hardwareHint = "USB direct (libusb), no sound server";
    return c;
}

Health RecorderEngine::health() {
    auto devs = UsbAudioDriver::enumerateUsbAudioDevices(true);
    if (devs.empty()) return {HealthState::Unavailable, "no USB audio capture interface found"};
    std::string denied; int ok = 0;
    for (auto& d : devs) {
        if (access(nodePath(d).c_str(), R_OK | W_OK) == 0) ++ok;
        else denied += (denied.empty() ? "" : ", ") + d.name;
    }
    if (ok == 0) return {HealthState::Unavailable, "no permission to open " + denied + ": install scripts/linux/70-audio-recorder-usb.rules (udev), then replug"};
    if (!denied.empty()) return {HealthState::Degraded, "no permission to open " + denied + " (udev rule missing for it)"};
    return {HealthState::Ok, ""};
}

Status RecorderEngine::start(const std::string& clipId, const std::string&, const Settings& s, const std::string& outDir, Handle* out) {
    std::lock_guard<std::mutex> l(impl_->mu);
    if (impl_->session && impl_->session->running()) return Status::fail(EngineErr::DeviceBusy, "already recording");
    auto all = UsbAudioDriver::enumerateUsbAudioDevices(true);
    std::vector<rec::MultiDevice> req;
    impl_->devices.clear();
    for (auto& d : all) {
        std::string id = deviceId(d);
        if (!s.devices.empty() && std::find(s.devices.begin(), s.devices.end(), id) == s.devices.end()) continue;
        rec::MultiDevice m; m.bus = d.bus; m.address = d.address; m.label = d.name; m.serial = d.serial; m.port = d.port;
        m.rate = s.sampleRate; m.channels = s.channels; m.bits = s.bitDepth;   // zeros = this interface's best
        if (s.sampleRate && (!s.bitDepth || !s.channels)) { m.rate = 0; }       // a partial request is not guessed: take the device's best
        req.push_back(m); impl_->devices.emplace_back(id, d);
    }
    for (auto& want : s.devices) {
        bool found = false; for (auto& [id, _] : impl_->devices) found |= id == want;
        if (!found) return Status::fail(EngineErr::Unavailable, "device " + want + " is not connected");
    }
    if (req.empty()) return Status::fail(EngineErr::Unavailable, "no USB audio capture interface found");
    impl_->session.reset(new rec::MultiSession());
    // unique per take: the clip id plus the clock, so two takes in one second cannot collide
    char ts[32]; std::snprintf(ts, sizeof ts, "%lld", (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    impl_->name = clipId + "_" + ts;
    std::error_code ec; fs::create_directories(outDir, ec);
    impl_->outDir = outDir;
    bool started = impl_->session->start(outDir, req, impl_->name);
    // Every requested interface must be recording. A take that silently lacks two of four microphones is
    // worse than no take, so a partial start is abandoned and reported.
    std::string problems;
    for (auto& st : impl_->session->status()) if (!st.error.empty()) problems += (problems.empty() ? "" : "; ") + st.label + ": " + st.error;
    if (!started || !problems.empty()) {
        if (started) impl_->session->stop();
        for (auto& e : fs::directory_iterator(outDir, ec)) if (e.path().filename().string().rfind(impl_->session->sessionId(), 0) == 0) fs::remove(e.path(), ec);
        impl_->session.reset();
        bool perm = problems.find("could not open") != std::string::npos;
        return Status::fail(perm ? EngineErr::DeviceBusy : EngineErr::UnsupportedSettings, problems.empty() ? "no device could start" : problems);
    }
    impl_->handle = impl_->nextHandle++;
    if (out) *out = impl_->handle;
    return {};
}

Status RecorderEngine::stop(Handle h, StopResult* out) {
    std::lock_guard<std::mutex> l(impl_->mu);
    if (!impl_->session || h != impl_->handle) return Status::fail(EngineErr::IoError, "unknown handle");
    auto files = impl_->session->stop();
    std::string sidecar = impl_->session->sidecarPath();
    impl_->handle = 0;
    std::ifstream sf(sidecar);
    json j = json::parse(sf, nullptr, false);
    sf.close();
    if (!j.is_object()) return Status::fail(EngineErr::IoError, "the recorder wrote no session sidecar");
    if (out) { out->engineId = name(); out->engineVersion = version(); out->metadata = {{"session", j.value("session", "")}, {"clock", j.value("clock", "")}}; }
    std::string errs;
    int devIdx = 0;
    for (auto& d : j.value("devices", json::array())) {
        std::string id = devIdx < (int)impl_->devices.size() ? impl_->devices[(size_t)devIdx].first : "device" + std::to_string(devIdx);
        ++devIdx;
        std::string de = d.value("error", "");
        if (!de.empty()) { errs += (errs.empty() ? "" : "; ") + d.value("label", id) + ": " + de; continue; }
        auto fl = d.value("files", json::array());
        for (auto& f : fl) {
            RecordedFile r; r.deviceId = id; r.path = f.value("path", "");
            int first = f.value("first_channel", 1), n = f.value("channels", 1), total = d.value("channels", n);
            if (fl.size() > 1) r.deviceId += "_ch" + std::to_string(first) + "-" + std::to_string(first + n - 1);
            for (int k = 0; k < n; ++k) r.channelLabels.push_back(rec::MultiSession::channelLabel(first + k, total));
            r.sampleRate = d.value("rate", 0); r.bitDepth = d.value("bits", 0); r.channels = n;
            r.startNs = d.value("start_ns", (int64_t)-1); r.endNs = d.value("end_ns", (int64_t)-1); r.driftPpm = d.value("drift_ppm", 0.0);
            r.lostBytes = d.value("lost_bytes", (int64_t)-1); r.badPackets = d.value("bad_packets", (int64_t)-1);
            if (out) out->files.push_back(std::move(r));
        }
    }
    std::error_code ec; fs::remove(sidecar, ec);
    impl_->session.reset();
    if (!errs.empty()) return Status::fail(EngineErr::IoError, errs);
    return {};
}

Status RecorderEngine::cancel(Handle h) {
    std::lock_guard<std::mutex> l(impl_->mu);
    if (!impl_->session || h != impl_->handle) return {};
    auto files = impl_->session->stop();
    std::error_code ec;
    for (auto& f : files) fs::remove(f, ec);
    impl_->handle = 0; impl_->session.reset();
    return {};
}

std::vector<RecorderEngine::Live> RecorderEngine::live() {
    std::lock_guard<std::mutex> l(impl_->mu);
    std::vector<Live> out;
    if (!impl_->session) return out;
    auto st = impl_->session->status();
    for (size_t i = 0; i < st.size(); ++i) {
        Live v; v.deviceId = i < impl_->devices.size() ? impl_->devices[i].first : ""; v.label = st[i].label; v.rate = st[i].rate; v.channels = st[i].channels;
        v.bits = st[i].bits; v.frames = st[i].frames; v.lostBytes = st[i].lostBytes; v.badPackets = st[i].badPackets; v.peak = st[i].peak; v.error = st[i].error;
        out.push_back(v);
    }
    return out;
}
}  // namespace cf
