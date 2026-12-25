#pragma once
#include <atomic>
#include <functional>
#include <set>
#include <string>
#include <vector>
#include "recording.hh"

namespace cf {
// What a file name says. Built by inverting the production's naming pattern against its real
// performers and clip ids, so "es24_ana_word_horas__take02.wav" finds production, performer and clip.
struct NameMatch {
    bool ok = false;
    std::string productionId, performerId, clipId, deviceId;
    int takeInName = 0;
    std::string why;   // when !ok: no match, or which productions matched ambiguously
};
NameMatch matchFileName(Library& lib, const std::string& fileName);

struct WatchEvent {
    std::string path;
    bool imported = false;
    int64_t takeId = 0;
    int takeNo = 0;
    std::string message;                 // why it was left alone, or what was imported
    Severity worst = Severity::Ok;
};

// The drop folder (<root>/watch). A file is imported when its name matches a production's pattern and it
// is a readable FLAC or WAV that has stopped growing. Imported files are moved (never converted) into the
// performer's raw/ folder; anything else stays where it is and is reported once.
class Watcher {
public:
    explicit Watcher(Library& lib, std::string dir = "") : lib_(lib), dir_(dir.empty() ? lib.root + "/watch" : std::move(dir)) {}
    // Processes every file now present. Returns what happened to each.
    std::vector<WatchEvent> scanOnce();
    // Blocks, reacting to inotify (IN_CLOSE_WRITE, IN_MOVED_TO), until `stop` is set.
    void run(std::atomic<bool>& stop, const std::function<void(const WatchEvent&)>& onEvent);
private:
    WatchEvent handle(const std::string& path);
    Library& lib_;
    std::string dir_;
    std::set<std::string> reported_;     // path + mtime of files already reported as not importable
};
}  // namespace cf
