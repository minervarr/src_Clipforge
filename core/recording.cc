#include "recording.hh"
#include <sys/stat.h>
#include <filesystem>
#include <fstream>
#include "analysis.hh"
#include "align_take.hh"
#include "naming.hh"
#include "pcm.hh"

namespace fs = std::filesystem;
using nlohmann::json;
namespace cf {
namespace {
bool moveFile(const fs::path& from, const fs::path& to, std::string* err) {
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    if (fs::exists(to)) { if (err) *err = "refusing to overwrite " + to.string(); return false; }
    fs::rename(from, to, ec);
    if (!ec) return true;
    fs::copy_file(from, to, fs::copy_options::none, ec);   // other filesystem: copy, verify size, then remove
    if (ec || fs::file_size(from) != fs::file_size(to)) { if (err) *err = "cannot move " + from.string() + ": " + ec.message(); fs::remove(to); return false; }
    fs::remove(from, ec);
    return true;
}
Profile loadProductionProfile(const std::string& root, const std::string& prod) {
    std::ifstream f(productionDir(root, prod) + "/validation.json");
    json j = json::parse(f, nullptr, false);
    if (!j.is_object()) throw ProfileError("production has no readable validation.json");
    return loadProfile(j);
}
}  // namespace

IngestResult ingestTake(Library& lib, const std::string& prodId, const std::string& clipId, const std::string& perfId,
                        const std::string& engineId, int64_t sessionId, const std::vector<RecordedFile>& files) {
    IngestResult r;
    Store& st = *lib.store;
    auto prod = st.production(prodId);
    if (!prod) { r.error = "no production '" + prodId + "'"; return r; }
    auto clip = st.clipDef(prodId, clipId);
    if (!clip) { r.error = "no clip '" + clipId + "' in " + prodId; return r; }
    if (!clip->aliasOf.empty()) { r.error = "'" + clipId + "' is an alias of '" + clip->aliasOf + "': record that clip instead"; return r; }
    bool havePerf = false; for (auto& p : st.performers(prodId)) havePerf |= p.id == perfId;
    if (!havePerf) { r.error = "no performer '" + perfId + "' in " + prodId; return r; }
    if (!clip->performerId.empty() && clip->performerId != perfId) { r.error = "clip '" + clipId + "' belongs to performer '" + clip->performerId + "', not '" + perfId + "'"; return r; }
    if (files.empty()) { r.error = "the engine returned no files"; return r; }
    Profile profile;
    try { profile = loadProductionProfile(lib.root, prodId); } catch (const std::exception& e) { r.error = e.what(); return r; }

    // Decode and analyse everything before touching the library, so a bad file leaves nothing behind.
    struct Item { RecordedFile rf; Pcm pcm; Analysis an; std::string sha; };
    std::vector<Item> items;
    for (auto& f : files) {
        Item it; it.rf = f; it.pcm = readAudio(f.path);
        if (!it.pcm.ok()) { r.error = "cannot read " + f.path + ": " + (it.pcm.error.empty() ? "empty file" : it.pcm.error); return r; }
        it.an = analyze(it.pcm); it.sha = pcmSha256(it.pcm);
        items.push_back(std::move(it));
    }

    Take t; t.productionId = prodId; t.clipId = clipId; t.performerId = perfId; t.engineId = engineId; t.sessionId = sessionId; t.status = "recorded";
    if (!st.addTake(t)) { r.error = "database refused the take"; return r; }
    r.takeId = t.id; r.takeNo = t.takeNo;

    const bool multi = items.size() > 1;
    std::string pattern = prod->namingPattern;
    if (multi && pattern.find("{device}") == std::string::npos) pattern += "__{device}";
    const fs::path rawDir = fs::path(productionDir(lib.root, prodId)) / "performers" / perfId / "raw";

    r.bitExact = true;
    for (auto& it : items) {
        const std::string ext = audioExtension(it.rf.path);
        std::string name = formatName(pattern, {{"prod", prodId}, {"performer", perfId}, {"category", clip->category}, {"id", clipId},
                                                {"take", std::to_string(t.takeNo)}, {"device", it.rf.deviceId}}) + ext;
        fs::path dest = rawDir / name;
        std::string err;
        if (!moveFile(it.rf.path, dest, &err)) { r.error = err; st.setTakeStatus(t.id, "rejected"); return r; }
        ::chmod(dest.c_str(), 0444);   // masters are read-only
        TakeFile tf; tf.takeId = t.id; tf.deviceId = it.rf.deviceId.empty() ? "default" : it.rf.deviceId; tf.path = dest.string(); tf.sha256Pcm = it.sha;
        tf.sampleRate = it.pcm.rate; tf.bitDepth = it.pcm.bits; tf.channels = it.pcm.channels; tf.durationMs = it.an.durationMs;
        tf.peakDbfs = it.an.peakDbfs; tf.truePeakDbfs = it.an.truePeakDbfs; tf.lufsI = it.an.lufsI; tf.noiseFloorDbfs = it.an.noiseFloorDbfs;
        tf.leadSilenceMs = it.an.leadSilenceMs; tf.trailSilenceMs = it.an.trailSilenceMs; tf.lostBytes = it.rf.lostBytes; tf.badPackets = it.rf.badPackets;
        tf.clippedSamples = it.an.clippedSamples; tf.silent = it.an.silent;
        tf.startNs = it.rf.startNs; tf.endNs = it.rf.endNs; tf.engineDriftPpm = it.rf.driftPpm;
        st.putTakeFile(tf);
        r.bitExact = r.bitExact && it.rf.bitExact();

    }
    r.findings = evaluateTake(lib, t.id);
    r.worst = worst(r.findings);
    r.ok = true;
    return r;
}

std::vector<Finding> evaluateTake(Library& lib, int64_t takeId) {
    Store& st = *lib.store;
    std::vector<Finding> out;
    auto t = st.take(takeId);
    if (!t) return out;
    auto clip = st.clipDef(t->productionId, t->clipId);
    Profile profile;
    try { profile = loadProductionProfile(lib.root, t->productionId); }
    catch (const std::exception& e) { out.push_back({"profile", Severity::Flag, e.what()}); return out; }
    auto files = st.takeFiles(takeId);
    auto aligns = st.alignments(takeId);
    auto noiseRef = st.productionNoiseFloor(t->productionId, takeId);
    const bool multi = files.size() > 1;
    for (auto& f : files) {
        TakeFacts facts;
        Analysis& a = facts.a;
        a.durationMs = f.durationMs; a.peakDbfs = f.peakDbfs; a.truePeakDbfs = f.truePeakDbfs; a.lufsI = f.lufsI; a.noiseFloorDbfs = f.noiseFloorDbfs;
        a.leadSilenceMs = f.leadSilenceMs; a.trailSilenceMs = f.trailSilenceMs; a.clippedSamples = f.clippedSamples; a.silent = f.silent;
        facts.rate = f.sampleRate; facts.channels = f.channels; facts.bits = f.bitDepth; facts.lostBytes = f.lostBytes; facts.badPackets = f.badPackets;
        if (clip) { facts.minDurMs = clip->minDurMs; facts.maxDurMs = clip->maxDurMs; }
        facts.productionNoiseFloorDbfs = noiseRef;
        if (multi) for (auto& al : aligns) if (al.deviceId == f.deviceId) { facts.alignResidualSamples = al.residualSamples; facts.alignDriftPpm = al.driftPpm; }
        for (auto fi : evaluate(profile, facts)) {
            if (fi.rule == "all" && multi) continue;
            if (multi) fi.message = "[" + f.deviceId + "] " + fi.message;
            out.push_back(std::move(fi));
        }
    }
    if (out.empty()) out.push_back({"all", Severity::Ok, "within the profile"});
    std::vector<std::tuple<std::string, std::string, std::string>> rows;
    for (auto& f : out) rows.emplace_back(f.rule, severityName(f.severity), f.message);
    st.setFindings(takeId, rows);
    return out;
}

Plan Recorder::prepare(const std::string& prodId, const std::string& perfId, const Settings& settings) {
    Plan p; prod_ = prodId; perf_ = perfId; settings_ = settings; p.settings = settings;
    auto prod = lib_.store->production(prodId);
    if (!prod) { p.problems.push_back("no production '" + prodId + "'"); plan_ = p; return p; }
    bool havePerf = false; for (auto& x : lib_.store->performers(prodId)) havePerf |= x.id == perfId;
    if (!havePerf) { p.problems.push_back("no performer '" + perfId + "'"); plan_ = p; return p; }
    p.selection = selectEngine(engines_, prod->engineId, prod->fallbackEngineId);
    engine_ = p.selection.engine;
    if (!engine_) { p.problems.push_back("engine unavailable: " + p.selection.reason); plan_ = p; return p; }   // caller asks about the fallback
    plan_ = p;
    // fall through to the settings check with the chosen engine
    Plan q = plan_;
    try {
        Profile profile = loadProductionProfile(lib_.root, prodId);
        q.problems = checkSettings(profile, engine_->capabilities(), settings);
    } catch (const std::exception& e) { q.problems.push_back(e.what()); }
    q.ready = q.problems.empty();
    if (q.ready) engineId_ = engine_->name();
    plan_ = q;
    return q;
}

bool Recorder::useFallback() {
    auto e = acceptFallback(engines_, plan_.selection);
    if (!e) return false;
    engine_ = e;
    plan_.problems.clear();
    try {
        Profile profile = loadProductionProfile(lib_.root, prod_);
        plan_.problems = checkSettings(profile, engine_->capabilities(), settings_);
    } catch (const std::exception& ex) { plan_.problems.push_back(ex.what()); }
    plan_.ready = plan_.problems.empty();
    if (plan_.ready) engineId_ = engine_->name();
    return plan_.ready;
}

std::string Recorder::nextClip() const {
    auto todo = lib_.store->unrecorded(prod_, perf_);
    return todo.empty() ? "" : todo[0];
}

Status Recorder::openSession() {
    if (sessionId_) return {};
    SessionRow s; s.productionId = prod_; s.engineId = engineId_; s.settingsJson = settings_.toJson().dump(); s.gainDb = settings_.gainDb;
    sessionId_ = lib_.store->addSession(s);
    return sessionId_ ? Status{} : Status::fail(EngineErr::IoError, "database refused the session");
}

Status Recorder::begin(const std::string& clipId) {
    if (!plan_.ready || !engine_) return Status::fail(EngineErr::Unavailable, "not ready: " + (plan_.problems.empty() ? std::string("call prepare() first") : plan_.problems[0]));
    if (handle_) return Status::fail(EngineErr::DeviceBusy, "already recording");
    auto clip = lib_.store->clipDef(prod_, clipId);
    if (!clip) return Status::fail(EngineErr::IoError, "no clip '" + clipId + "'");
    Status s = openSession(); if (!s.ok()) return s;
    staging_ = productionDir(lib_.root, prod_) + "/.staging";
    std::error_code ec; fs::create_directories(staging_, ec);
    Handle h = 0;
    s = engine_->start(clipId, perf_, settings_, staging_, &h);
    if (!s.ok()) return s;
    handle_ = h ? h : -1; clip_ = clipId;
    return {};
}

Status Recorder::end(IngestResult* out) {
    if (!handle_) return Status::fail(EngineErr::IoError, "not recording");
    StopResult sr;
    Status s = engine_->stop(handle_, &sr);
    handle_ = 0;
    if (!s.ok()) return s;
    IngestResult r = ingestTake(lib_, prod_, clip_, perf_, engineId_, sessionId_, sr.files);
    if (r.ok && autoAlign && sr.files.size() > 1) {
        AlignTakeResult ar = alignTake(lib_, r.takeId);
        r.aligned = ar.ok; r.alignError = ar.error;
        if (ar.ok) { r.findings = evaluateTake(lib_, r.takeId); r.worst = worst(r.findings); }
    }
    if (out) *out = r;
    return r.ok ? Status{} : Status::fail(EngineErr::IoError, r.error);
}

Status Recorder::cancel() {
    if (!handle_) return {};
    Status s = engine_->cancel(handle_);
    handle_ = 0;
    return s;
}
}  // namespace cf
