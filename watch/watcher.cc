#include "watcher.hh"
#include <poll.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <filesystem>
#include <cstring>
#include <ctime>
#include <regex>
#include "naming.hh"

namespace fs = std::filesystem;
namespace cf {
namespace {
std::string rxEscape(const std::string& s) {
    std::string o;
    for (char c : s) { if (c && std::strchr("\\^$.|?*+()[]{}", c)) o += '\\'; o += c; }
    return o;
}
}  // namespace

NameMatch matchFileName(Library& lib, const std::string& fileName) {
    NameMatch best; best.why = "the name matches no production's naming pattern";
    std::string stem = fs::path(fileName).stem().string();
    std::vector<NameMatch> hits;
    for (auto& prod : lib.store->productions()) {
        auto perfs = lib.store->performers(prod.id);
        auto clips = lib.store->clipDefs(prod.id);
        if (perfs.empty() || clips.empty()) continue;
        // Longest ids first so "cuarenta_y_cinco_minutos" is tried before "cuarenta".
        std::vector<std::string> ids, pids;
        for (auto& c : clips) if (c.aliasOf.empty()) ids.push_back(sanitize(c.id));
        for (auto& p : perfs) pids.push_back(sanitize(p.id));
        auto byLen = [](const std::string& a, const std::string& b) { return a.size() > b.size(); };
        std::sort(ids.begin(), ids.end(), byLen); std::sort(pids.begin(), pids.end(), byLen);
        auto alt = [&](const std::vector<std::string>& v) { std::string r = "(?:"; for (size_t i = 0; i < v.size(); ++i) r += (i ? "|" : "") + rxEscape(v[i]); return r + ")"; };
        std::string rx = "^"; std::vector<std::string> order;
        const std::string& pat = prod.namingPattern;
        for (size_t i = 0; i < pat.size(); ++i) {
            if (pat[i] != '{') { rx += rxEscape(std::string(1, pat[i])); continue; }
            size_t e = pat.find('}', i); std::string t = pat.substr(i + 1, e - i - 1); i = e; order.push_back(t);
            if (t == "prod") rx += "(" + rxEscape(sanitize(prod.id)) + ")";
            else if (t == "performer") rx += "(" + alt(pids).substr(0) + ")";
            else if (t == "id") rx += "(" + alt(ids) + ")";
            else if (t == "category") rx += "([A-Za-z]+)";
            else if (t == "take") rx += "([0-9]+)";
            else rx += "([A-Za-z0-9_-]+)";   // device
        }
        rx += "(?:__([A-Za-z0-9_-]+))?$";   // a trailing device suffix when the pattern has no {device}
        std::smatch m;
        try { std::regex re(rx); if (!std::regex_match(stem, m, re)) continue; } catch (const std::regex_error&) { continue; }
        NameMatch h; h.ok = true; h.productionId = prod.id;
        for (size_t k = 0; k < order.size(); ++k) {
            std::string v = m[k + 1];
            if (order[k] == "performer") { for (auto& p : perfs) if (sanitize(p.id) == v) h.performerId = p.id; }
            else if (order[k] == "id") { for (auto& c : clips) if (sanitize(c.id) == v) h.clipId = c.id; }
            else if (order[k] == "take") h.takeInName = std::atoi(v.c_str());
            else if (order[k] == "device") h.deviceId = v;
        }
        if (m.size() > order.size() + 1 && m[order.size() + 1].matched) h.deviceId = m[order.size() + 1];
        // The category in the name must agree with the clip's own, otherwise it is a different clip.
        auto cd = lib.store->clipDef(prod.id, h.clipId);
        if (!cd || h.performerId.empty()) continue;
        for (size_t k = 0; k < order.size(); ++k) if (order[k] == "category" && sanitize(cd->category) != std::string(m[k + 1])) { h.ok = false; }
        if (h.ok) hits.push_back(h);
    }
    if (hits.size() == 1) return hits[0];
    if (hits.size() > 1) { best.why = "the name matches several productions (" ; for (auto& h : hits) best.why += h.productionId + " "; best.why += "): put it in the right folder or rename it"; }
    return best;
}

WatchEvent Watcher::handle(const std::string& path) {
    WatchEvent ev; ev.path = path;
    std::error_code ec;
    struct stat sb {};
    if (::stat(path.c_str(), &sb) != 0 || !S_ISREG(sb.st_mode)) { ev.message = "not a regular file"; return ev; }
    const std::string key = path + "@" + std::to_string((long long)sb.st_mtime) + ":" + std::to_string((long long)sb.st_size);
    auto leave = [&](const std::string& msg) { ev.message = msg; ev.imported = false; if (reported_.count(key)) ev.message.clear(); reported_.insert(key); return ev; };

    if (audioExtension(path).empty()) return leave("not a FLAC or WAV file");
    // A file still being written is picked up when its close event arrives; a scan skips one that changed in the last moment.
    if (std::time(nullptr) - sb.st_mtime < 1) { ev.message = "still being written; will retry"; return ev; }
    NameMatch nm = matchFileName(lib_, fs::path(path).filename().string());
    if (!nm.ok) return leave(nm.why);
    Pcm probe = readAudio(path);
    if (!probe.ok()) return leave("cannot read audio: " + (probe.error.empty() ? std::string("empty") : probe.error));

    RecordedFile rf; rf.path = path; rf.deviceId = nm.deviceId.empty() ? "default" : nm.deviceId;
    rf.sampleRate = probe.rate; rf.bitDepth = probe.bits; rf.channels = probe.channels;   // loss counters stay -1: unknown, never bit-exact
    IngestResult r = ingestTake(lib_, nm.productionId, nm.clipId, nm.performerId, "import", 0, {rf});
    if (!r.ok) return leave(r.error);
    ev.imported = true; ev.takeId = r.takeId; ev.takeNo = r.takeNo; ev.worst = r.worst;
    ev.message = nm.productionId + "/" + nm.clipId + " take " + std::to_string(r.takeNo) + " (" + severityName(r.worst) + ")";
    if (nm.takeInName && nm.takeInName != r.takeNo) ev.message += "; the name said take " + std::to_string(nm.takeInName) + ", stored as take " + std::to_string(r.takeNo);
    if (auto t = lib_.store->take(r.takeId)) { auto n = "imported from " + fs::path(path).filename().string(); lib_.store->setTakeNotes(t->id, n); }
    return ev;
}

std::vector<WatchEvent> Watcher::scanOnce() {
    std::vector<WatchEvent> out;
    std::error_code ec;
    std::vector<std::string> paths;
    for (auto& e : fs::recursive_directory_iterator(dir_, ec)) if (e.is_regular_file(ec)) paths.push_back(e.path().string());
    std::sort(paths.begin(), paths.end());
    for (auto& p : paths) { WatchEvent ev = handle(p); if (!ev.message.empty()) out.push_back(ev); }
    return out;
}

void Watcher::run(std::atomic<bool>& stop, const std::function<void(const WatchEvent&)>& onEvent) {
    std::error_code ec; fs::create_directories(dir_, ec);
    int fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (fd < 0) return;
    inotify_add_watch(fd, dir_.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO);
    for (auto& ev : scanOnce()) onEvent(ev);   // whatever was already there
    char buf[8192] __attribute__((aligned(8)));
    while (!stop.load()) {
        pollfd p{fd, POLLIN, 0};
        int r = poll(&p, 1, 250);
        if (r <= 0) continue;
        ssize_t n = read(fd, buf, sizeof buf);
        for (char* q = buf; n > 0 && q < buf + n;) {
            auto* e = (inotify_event*)q; q += sizeof(inotify_event) + e->len;
            if (!e->len) continue;
            std::string path = dir_ + "/" + e->name;
            WatchEvent ev = handle(path);
            if (ev.message == "still being written; will retry") { usleep(1100000); ev = handle(path); }
            if (!ev.message.empty()) onEvent(ev);
        }
    }
    close(fd);
}
}  // namespace cf
