#include "app_model.hh"
#include <algorithm>
#include <filesystem>
#include <fstream>
#ifdef CF_HAVE_RECORDER
#include "recorder_engine.hh"
#endif

namespace fs = std::filesystem;
using nlohmann::json;
namespace cf {
const char* screenName(Screen s) {
    switch (s) {
        case Screen::Productions: return "Productions";
        case Screen::Record: return "Record";
        case Screen::Inventory: return "Inventory";
        case Screen::Progress: return "Progress";
        case Screen::Report: return "Report";
        case Screen::Guidance: return "Guidance";
        case Screen::Settings: return "Settings";
    }
    return "";
}

void ImportDraft::refresh(const Installed& in) {
    unmet.clear();
    if (!open) return;
    json valJ = json::parse(bundle.files.at("validation.json"), nullptr, false);
    const std::string profile = profiles.empty() ? "" : profiles[(size_t)profileIdx];
    const std::string engine = engines.empty() ? "" : engines[(size_t)engineIdx];
    if (!in.engines.count(engine)) unmet.push_back("audio engine '" + engine + "' is not installed");
    if (profile != valJ.value("id", "") && !in.profiles.count(profile)) unmet.push_back("validation profile '" + profile + "' is not installed");
}

AppModel::AppModel(std::string root, std::string dataDir, std::function<void()> wake)
    : root_(std::move(root)), dataDir_(std::move(dataDir)), wake_(std::move(wake)) {}
AppModel::~AppModel() {
    setWatching(false);
    if (recording_.load() && recorder_) recorder_->cancel();
    if (worker_.joinable()) worker_.join();
}

bool AppModel::init(std::string* err) {
    lib_ = Library::open(root_, dataDir_, err);
    if (!lib_) return false;
    for (auto& w : loadEngines(root_, engines_)) say(w, Severity::Warn);
    recorder_ = std::make_unique<Recorder>(*lib_, engines_);
    recorder_->autoAlign = autoAlign;
    auto ps = productions();
    if (!ps.empty()) { selectProduction(ps[0].id); screen = Screen::Record; }
    return true;
}

std::vector<Production> AppModel::productions() { return lib_->store->productions(); }
std::vector<Performer> AppModel::performers() { return productionId.empty() ? std::vector<Performer>{} : lib_->store->performers(productionId); }

bool AppModel::selectProduction(const std::string& id) {
    if (recording_.load()) { say("Stop recording first", Severity::Warn); return false; }
    auto p = lib_->store->production(id);
    if (!p) return false;
    productionId = id; categoryFilter.clear(); haveReport = false;
    auto ps = performers();
    performerId = ps.empty() ? "" : ps[0].id;
    selectedClip.clear();
    prepare();
    selectNextClip();
    return true;
}
void AppModel::selectPerformer(const std::string& id) { if (recording_.load()) return; performerId = id; prepare(); selectNextClip(); }

std::vector<TemplateEntry> AppModel::templates() {
    std::vector<TemplateEntry> out;
    std::set<std::string> seen;
    auto add = [&](const fs::path& p, const char* source) {
        try {
            FileSet f = readBundle(p.string());
            if (!f.count("template.json")) return;
            json m = json::parse(f.at("template.json"), nullptr, false);
            if (!m.is_object() || !m.contains("id")) return;
            TemplateEntry e; e.id = m["id"].get<std::string>(); e.name = m.value("name", e.id); e.path = p.string(); e.source = source;
            if (f.count("clipdefs.csv")) e.clips = (int)std::count(f["clipdefs.csv"].begin(), f["clipdefs.csv"].end(), '\n') - 1;
            if (seen.insert(e.id).second) out.push_back(e);
        } catch (const std::exception&) {}
    };
    std::error_code ec;
    for (const std::string& d : {dataDir_ + "/templates", root_ + "/templates/installed", root_ + "/templates"})
        for (auto& e : fs::directory_iterator(d, ec)) {
            if (e.is_directory(ec)) add(e.path(), d == dataDir_ + "/templates" ? "built in" : "installed");
            else if (e.path().extension() == ".zip") add(e.path(), "installed");
        }
    std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return a.name < b.name; });
    return out;
}

void AppModel::beginImport(const std::string& path) {
    draft = ImportDraft{};
    draft.path = path;
    try { draft.bundle = loadBundle(readBundle(path)); }
    catch (const std::exception& e) { draft.error = e.what(); draft.open = true; return; }
    draft.open = true;
    Installed in = lib_->installed(engines_.ids());
    json defaults = draft.bundle.meta.value("defaults", json::object());
    for (auto& ph : draft.bundle.meta.value("performer_placeholders", json::array())) { draft.placeholderKeys.push_back(ph.at("key").get<std::string>()); draft.names.push_back(""); }
    draft.engines.assign(in.engines.begin(), in.engines.end());
    draft.profiles.assign(in.profiles.begin(), in.profiles.end());
    std::string wantEngine = defaults.value("engine", "builtin"), wantProfile = defaults.value("validation_profile", "voice");
    // The template's own engine/profile come first even when not installed, so the user sees what it asked for and is told it is missing.
    if (std::find(draft.engines.begin(), draft.engines.end(), wantEngine) == draft.engines.end()) draft.engines.insert(draft.engines.begin(), wantEngine);
    if (std::find(draft.profiles.begin(), draft.profiles.end(), wantProfile) == draft.profiles.end()) draft.profiles.insert(draft.profiles.begin(), wantProfile);
    draft.engineIdx = (int)(std::find(draft.engines.begin(), draft.engines.end(), wantEngine) - draft.engines.begin());
    draft.profileIdx = (int)(std::find(draft.profiles.begin(), draft.profiles.end(), wantProfile) - draft.profiles.begin());
    draft.productionId = draft.bundle.id();
    draft.refresh(in);
}

void AppModel::commitImport() {
    if (!draft.open || !draft.error.empty()) return;
    Installed in = lib_->installed(engines_.ids());
    draft.refresh(in);
    if (!draft.unmet.empty()) { say("Cannot import: " + draft.unmet[0], Severity::Flag); return; }
    ImportOptions o; o.installed = in; o.productionId = draft.productionId;
    for (size_t i = 0; i < draft.placeholderKeys.size(); ++i) o.performerNames[draft.placeholderKeys[i]] = draft.names[i];
    o.engine = draft.engines[(size_t)draft.engineIdx]; o.validationProfile = draft.profiles[(size_t)draft.profileIdx];
    ImportResult r = importTemplate(*lib_->store, root_, draft.bundle, o);
    if (!r.ok) { std::string m = r.error; for (auto& k : r.unresolvedPlaceholders) m += " " + k; say("Import stopped: " + m, Severity::Flag); return; }
    draft = ImportDraft{};
    selectProduction(r.productionId);
    screen = Screen::Record;
    if (!r.nextClip.empty()) selectedClip = r.nextClip;
    say("Imported " + r.productionId + ". Next clip: " + selectedClip);
}

bool AppModel::prepare() {
    if (productionId.empty() || performerId.empty()) { plan = Plan{}; return false; }
    plan = recorder_->prepare(productionId, performerId, settings);
    engineId_ = plan.ready ? recorder_->engineId() : "";
    return plan.ready;
}
bool AppModel::acceptFallback() {
    if (!recorder_->useFallback()) { say("The fallback cannot meet this production's profile", Severity::Flag); return false; }
    plan.ready = true; plan.problems.clear(); engineId_ = recorder_->engineId();
    say("Recording with the fallback engine '" + engineId_ + "' because you chose it");
    return true;
}
std::string AppModel::nextClip() { return recorder_ ? recorder_->nextClip() : ""; }
void AppModel::selectNextClip() { auto n = nextClip(); if (!n.empty()) selectedClip = n; }

bool AppModel::startRecording() {
    if (recording_.load() || finishing_.load()) return false;
    if (selectedClip.empty()) { say("No clip selected", Severity::Warn); return false; }
    if (!plan.ready && !prepare()) { say(plan.problems.empty() ? "Not ready to record" : plan.problems[0], Severity::Flag); return false; }
    recorder_->autoAlign = autoAlign;
    Status s = recorder_->begin(selectedClip);
    if (!s.ok()) { say("Cannot start: " + s.message, Severity::Flag); return false; }
    recStart_ = std::chrono::steady_clock::now(); recording_ = true; message.clear();
    return true;
}
void AppModel::stopRecording() {
    if (!recording_.exchange(false)) return;
    finishing_ = true; done_ = false;
    pendingClip_ = selectedClip;
    if (worker_.joinable()) worker_.join();
    worker_ = std::thread([this] {
        IngestResult r; Status s = recorder_->end(&r);
        { std::lock_guard<std::mutex> l(mu_); pending_ = r; pendingStatus_ = s; }
        done_ = true; finishing_ = false;
        if (wake_) wake_();
    });
}
bool AppModel::poll() {
    if (!done_.exchange(false)) return false;
    if (worker_.joinable()) worker_.join();
    IngestResult r; Status s; { std::lock_guard<std::mutex> l(mu_); r = pending_; s = pendingStatus_; }
    lastTake = r; lastTakeClip = pendingClip_;
    if (!s.ok()) say("Recording failed: " + s.message, Severity::Flag);
    else {
        std::string t = "Take " + std::to_string(r.takeNo) + " of " + pendingClip_ + ": " + severityName(r.worst) + (r.bitExact ? ", loss counters zero" : ", NOT bit-exact");
        if (r.aligned) t += ", aligned";
        say(t, r.worst);
    }
    return true;
}
double AppModel::elapsedSec() const {
    if (!recording_.load()) return 0;
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - recStart_).count();
}
std::vector<DeviceMeter> AppModel::meters() {
    std::vector<DeviceMeter> out;
#ifdef CF_HAVE_RECORDER
    if (recording_.load() && engineId_ == "builtin")
        if (auto e = std::dynamic_pointer_cast<RecorderEngine>(engines_.get("builtin")))
            for (auto& l : e->live()) {
                DeviceMeter m; m.id = l.deviceId; m.label = l.label; m.peakDb = l.peak <= 0.0000316f ? -90.f : 20.f * std::log10(l.peak);
                m.rate = l.rate; m.channels = l.channels; m.bits = l.bits; m.lostBytes = l.lostBytes; m.badPackets = l.badPackets; m.error = l.error; out.push_back(m);
            }
#endif
    return out;
}

std::vector<Take> AppModel::takesOf(const std::string& clip) {
    std::vector<Take> v; for (auto& t : lib_->store->takes(productionId, clip)) if (performerId.empty() || t.performerId == performerId) v.push_back(t); return v;
}
void AppModel::choose(int64_t id) { if (!lib_->store->chooseTake(id)) say("A rejected take cannot be chosen", Severity::Warn); haveReport = false; }
void AppModel::setStatus(int64_t id, const std::string& st) { lib_->store->setTakeStatus(id, st); haveReport = false; }
void AppModel::alignSelected(int64_t id, bool correct) {
    AlignTakeOptions o; o.correctDrift = correct;
    AlignTakeResult r = alignTake(*lib_, id, o);
    say(r.ok ? std::string(correct ? "Aligned with drift correction (ALTERED copies in derived/)" : "Aligned: lossless shifted copies in derived/") : "Alignment failed: " + r.error, r.ok ? Severity::Ok : Severity::Flag);
    haveReport = false;
}

std::vector<AppModel::Card> AppModel::cards() {
    std::vector<Card> out;
    if (productionId.empty()) return out;
    for (auto& d : lib_->store->clipDefs(productionId)) {
        if (!d.aliasOf.empty()) continue;
        if (!categoryFilter.empty() && d.category != categoryFilter) continue;
        if (!d.performerId.empty() && !performerId.empty() && d.performerId != performerId) continue;
        Card c; c.def = d; c.worst = "ok";
        bool approved = false, kept = false, flagged = false;
        for (auto& t : lib_->store->takes(productionId, d.id)) {
            if (!performerId.empty() && t.performerId != performerId) continue;
            if (t.status == "rejected") continue;
            ++c.takes; kept = true; approved |= t.status == "approved";
            for (auto& [r, sv, m] : lib_->store->findings(t.id)) { if (sv == "flag") flagged = true; else if (sv == "warn" && c.worst == "ok") c.worst = "warn"; }
        }
        if (flagged) c.worst = "flag";
        c.column = !kept ? "missing" : flagged ? "flagged" : approved ? "approved" : "recorded";
        out.push_back(c);
    }
    return out;
}
Progress AppModel::overall() { return productionId.empty() ? Progress{} : lib_->store->progress(productionId); }
std::vector<std::pair<std::string, Progress>> AppModel::byPerformer() {
    std::vector<std::pair<std::string, Progress>> o; for (auto& p : performers()) o.push_back({p.displayName, lib_->store->progress(productionId, p.id)}); return o;
}
std::vector<std::pair<std::string, Progress>> AppModel::byCategory() {
    std::vector<std::pair<std::string, Progress>> o; if (productionId.empty()) return o;
    for (auto& c : lib_->store->categories(productionId)) { Progress p = lib_->store->progress(productionId, performerId, c); if (p.total) o.push_back({c, p}); }
    return o;
}

void AppModel::runVerify(bool deep) {
    if (productionId.empty()) return;
    VerifyOptions vo; vo.deep = deep;
    report = verifyProduction(*lib_, productionId, vo);
    manifest = buildManifest(*lib_, productionId);
    haveReport = true;
}
void AppModel::exportNow() {
    if (productionId.empty()) return;
    VerifyReport rep; std::string dir = exportProduction(*lib_, productionId, &rep);
    report = rep; manifest = buildManifest(*lib_, productionId); haveReport = true;
    say("Exported to " + dir + " (" + std::to_string(rep.errors) + " error(s), " + std::to_string(rep.warnings) + " warning(s))", rep.errors ? Severity::Warn : Severity::Ok);
}
std::string AppModel::guidance() {
    if (productionId.empty()) return "";
    std::ifstream f(productionDir(root_, productionId) + "/guidance.md");
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void AppModel::setWatching(bool on) {
    if (on == watching_.load()) return;
    if (!on) { watchStop_ = true; if (watchThread_.joinable()) watchThread_.join(); watching_ = false; return; }
    watchStop_ = false; watching_ = true;
    watchThread_ = std::thread([this] {
        Watcher w(*lib_);
        w.run(watchStop_, [this](const WatchEvent& e) {
            { std::lock_guard<std::mutex> l(mu_); watchLog_.push_back(std::string(e.imported ? "imported " : "left ") + fs::path(e.path).filename().string() + ": " + e.message); if (watchLog_.size() > 50) watchLog_.erase(watchLog_.begin()); }
            if (e.imported) ++watchImports_;
            if (wake_) wake_();
        });
    });
}
std::vector<std::string> AppModel::watchLog() { std::lock_guard<std::mutex> l(mu_); return watchLog_; }
}  // namespace cf
