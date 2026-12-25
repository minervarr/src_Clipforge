#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "align_take.hh"
#include "manifest.hh"
#include "recording.hh"
#include "registry_config.hh"
#include "watcher.hh"

namespace cf {
// Everything the window does, with no drawing and no Vulkan, so it can be tested and driven from a terminal.
// The view asks this for state and tells it what the user did.
enum class Screen { Productions, Record, Inventory, Progress, Report, Guidance, Settings };
const char* screenName(Screen s);

struct TemplateEntry { std::string id, name, path, source; int clips = 0; };

// A template being imported: what it needs from the user, and what stops it. Nothing is written until commit().
struct ImportDraft {
    bool open = false;
    Bundle bundle;
    std::string path, error;
    std::vector<std::string> placeholderKeys;
    std::vector<std::string> names;      // one per placeholder, typed by the user
    std::vector<std::string> engines, profiles;   // what this installation offers
    int engineIdx = 0, profileIdx = 0;
    std::string productionId;
    std::vector<std::string> unmet;      // refreshed whenever a choice changes
    int focus = 0;                       // which name field is being typed in
    void refresh(const Installed& in);
};

struct DeviceMeter { std::string id, label; float peakDb = -90; int rate = 0, channels = 0, bits = 0; int64_t lostBytes = 0, badPackets = 0; std::string error; };

class AppModel {
public:
    AppModel(std::string root, std::string dataDir, std::function<void()> wake);
    ~AppModel();
    bool init(std::string* err);

    Library& lib() { return *lib_; }
    EngineRegistry& engines() { return engines_; }
    const std::string& root() const { return root_; }
    const std::string& dataDir() const { return dataDir_; }

    // ---- what is on screen
    Screen screen = Screen::Productions;
    std::string productionId, performerId, selectedClip, categoryFilter;
    std::string message; Severity messageSev = Severity::Ok;
    void say(std::string m, Severity s = Severity::Ok) { message = std::move(m); messageSev = s; }

    std::vector<Production> productions();
    bool selectProduction(const std::string& id);
    void selectPerformer(const std::string& id);
    std::vector<Performer> performers();

    // ---- templates
    std::vector<TemplateEntry> templates();
    ImportDraft draft;
    void beginImport(const std::string& path);
    void commitImport();
    void cancelImport() { draft = ImportDraft{}; }

    // ---- recording
    Plan plan;
    bool prepare();                          // checks engine and settings; never records
    bool acceptFallback();                   // the user said yes to the configured fallback
    std::string engineInUse() const { return engineId_; }
    Settings settings;                       // devices empty = all
    bool startRecording();
    void stopRecording();                    // returns at once; the take appears when ingest finishes
    bool recording() const { return recording_.load(); }
    bool finishing() const { return finishing_.load(); }
    double elapsedSec() const;
    std::vector<DeviceMeter> meters();
    bool poll();                             // call from the UI thread; true when something changed
    std::string nextClip();
    void selectNextClip();
    IngestResult lastTake; std::string lastTakeClip;
    bool autoAlign = true;

    // ---- takes
    std::vector<Take> takesOf(const std::string& clipId);
    std::vector<TakeFile> filesOf(int64_t takeId) { return lib_->store->takeFiles(takeId); }
    std::vector<std::tuple<std::string, std::string, std::string>> findingsOf(int64_t id) { return lib_->store->findings(id); }
    void choose(int64_t takeId);
    void setStatus(int64_t takeId, const std::string& st);
    void alignSelected(int64_t takeId, bool correctDrift);

    // ---- inventory & progress
    struct Card { ClipDef def; std::string column; int takes = 0; std::string worst; };   // column: missing | recorded | approved | flagged
    std::vector<Card> cards();
    Progress overall();
    std::vector<std::pair<std::string, Progress>> byPerformer(), byCategory();

    // ---- verification & export
    VerifyReport report; nlohmann::json manifest; bool haveReport = false;
    void runVerify(bool deep = true);
    void exportNow();
    std::string guidance();

    // ---- drop folder
    void setWatching(bool on);
    bool watching() const { return watching_.load(); }
    std::vector<std::string> watchLog();

private:
    void finishWorker();
    std::string root_, dataDir_;
    std::function<void()> wake_;
    std::unique_ptr<Library> lib_;
    EngineRegistry engines_;
    std::unique_ptr<Recorder> recorder_;
    std::string engineId_;
    std::atomic<bool> recording_{false}, finishing_{false}, done_{false}, watching_{false}, watchStop_{false};
    std::chrono::steady_clock::time_point recStart_;
    std::thread worker_, watchThread_;
    std::mutex mu_;
    IngestResult pending_; Status pendingStatus_; std::string pendingClip_;
    std::vector<std::string> watchLog_;
    int watchImports_ = 0;
};
}  // namespace cf
