#include "manifest.hh"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include "pcm.hh"
#include "spec.hh"

namespace fs = std::filesystem;
using nlohmann::json;
namespace cf {
namespace {
json readJsonFile(const std::string& p) { std::ifstream f(p); return json::parse(f, nullptr, false); }
std::string rel(const std::string& root, const std::string& p) {
    std::error_code ec; auto r = fs::relative(p, root, ec);
    return ec ? p : r.generic_string();
}
double round3(double v) { return std::round(v * 1000.0) / 1000.0; }
json numOrNull(double v) { return v <= -199.0 ? json(nullptr) : json(round3(v)); }
// true only when both counters were reported and are zero; null when the engine never said.
json bitExact(int64_t lost, int64_t bad) { return (lost < 0 || bad < 0) ? json(nullptr) : json(lost == 0 && bad == 0); }

json takeJson(Library& lib, const Take& t) {
    Store& st = *lib.store;
    json files = json::array();
    auto aligns = st.alignments(t.id);
    auto ops = st.operations(t.id);
    bool allExact = true, anyUnknown = false;
    for (auto& f : st.takeFiles(t.id)) {
        json derived = json::array();
        for (auto& o : ops) {
            json pj = json::parse(o.paramsJson, nullptr, false);
            if (pj.is_object() && pj.value("device", f.deviceId) != f.deviceId) continue;
            derived.push_back({{"kind", o.kind}, {"lossless", o.lossless}, {"path", rel(lib.root, o.outputPath)}, {"altered", !o.lossless}});
        }
        json al = nullptr;
        for (auto& a : aligns) if (a.deviceId == f.deviceId)
            al = {{"reference_device", a.referenceDevice}, {"method", a.method}, {"offset_samples", a.offsetSamples}, {"drift_ppm", round3(a.driftPpm)},
                  {"residual_samples", round3(a.residualSamples)}, {"confidence", round3(a.confidence)}};
        json be = bitExact(f.lostBytes, f.badPackets);
        if (be.is_null()) anyUnknown = true; else if (!be.get<bool>()) allExact = false;
        files.push_back({{"device_id", f.deviceId}, {"path", rel(lib.root, f.path)}, {"format", fs::path(f.path).extension().string().substr(1)},
            {"sample_rate", f.sampleRate}, {"bit_depth", f.bitDepth}, {"channels", f.channels}, {"duration_ms", round3(f.durationMs)},
            {"sha256_pcm", f.sha256Pcm}, {"peak_dbfs", numOrNull(f.peakDbfs)}, {"true_peak_dbfs", numOrNull(f.truePeakDbfs)}, {"lufs_i", numOrNull(f.lufsI)},
            {"noise_floor_dbfs", numOrNull(f.noiseFloorDbfs)}, {"lead_silence_ms", round3(f.leadSilenceMs)}, {"trail_silence_ms", round3(f.trailSilenceMs)},
            {"lost_bytes", f.lostBytes < 0 ? json(nullptr) : json(f.lostBytes)}, {"bad_packets", f.badPackets < 0 ? json(nullptr) : json(f.badPackets)},
            {"bit_exact", be}, {"alignment", al}, {"derived", derived}});
    }
    json fin = json::array(); std::string worst = "ok";
    for (auto& [rule, sev, msg] : st.findings(t.id)) { fin.push_back({{"rule", rule}, {"severity", sev}, {"message", msg}}); if (sev == "flag" || (sev == "warn" && worst == "ok")) worst = sev; }
    return {{"take_no", t.takeNo}, {"take_id", t.id}, {"status", t.status}, {"engine_id", t.engineId}, {"session_id", t.sessionId == 0 ? json(nullptr) : json(t.sessionId)},
            {"notes", t.notes}, {"bit_exact", anyUnknown ? json(nullptr) : json(allExact)}, {"validation", worst}, {"findings", fin}, {"files", files}};
}
}  // namespace

json buildManifest(Library& lib, const std::string& prodId) {
    Store& st = *lib.store;
    auto prod = st.production(prodId);
    json m = {{"manifest_version", kManifestVersion}, {"app", "clipforge"}};
    if (!prod) { m["error"] = "no production"; return m; }
    json pj = readJsonFile(productionDir(lib.root, prodId) + "/production.json");
    m["production"] = {{"id", prod->id}, {"name", prod->name}, {"language", prod->language}, {"locale", prod->locale.empty() ? json(nullptr) : json(prod->locale)},
                       {"naming_pattern", prod->namingPattern}, {"validation_profile", prod->validationProfile}, {"engine", prod->engineId},
                       {"fallback_engine", prod->fallbackEngineId}, {"template", pj.is_object() && pj.contains("template") ? pj["template"] : json(nullptr)},
                       {"credits", prod->credits.empty() ? json(nullptr) : json::parse(prod->credits, nullptr, false)}};
    json spec = readJsonFile(productionDir(lib.root, prodId) + "/spec.json");
    if (spec.is_object()) m["profile"] = readJsonFile(productionDir(lib.root, prodId) + "/validation.json");

    auto defs = st.clipDefs(prodId);
    auto takes = st.takes(prodId);
    std::map<std::string, std::vector<Take>> byClip;   // key: clip + '\x1f' + performer
    for (auto& t : takes) byClip[t.clipId + '\x1f' + t.performerId].push_back(t);
    auto performers = st.performers(prodId);
    json perfArr = json::array();
    for (auto& p : performers) perfArr.push_back({{"id", p.id}, {"display_name", p.displayName}, {"role", p.role}, {"voice_type", p.voiceType}, {"accent", p.accent}, {"languages", p.languages}});
    m["performers"] = perfArr;

    std::map<std::string, std::string> chosenOf;   // clip -> "performer" of its chosen take, for alias resolution
    json clips = json::array();
    int withTake = 0, missing = 0, noChosen = 0;
    std::map<std::string, json> chosenTake;
    for (auto& d : defs) {
        std::vector<std::string> who;
        if (!d.performerId.empty()) who.push_back(d.performerId); else for (auto& p : performers) who.push_back(p.id);
        for (auto& pid : who) {
            auto it = byClip.find(d.id + '\x1f' + pid);
            if (it == byClip.end()) continue;
            for (auto& t : it->second) if (t.chosen && t.status != "rejected") chosenTake[d.id + '\x1f' + pid] = takeJson(lib, t);
        }
    }
    for (auto& d : defs) {
        std::vector<std::string> who;
        if (!d.performerId.empty()) who.push_back(d.performerId);
        else if (performers.empty()) who.push_back(""); else for (auto& p : performers) who.push_back(p.id);
        for (auto& pid : who) {
            json c = {{"clip_id", d.id}, {"category", d.category}, {"prompt", d.prompt}, {"performer", pid.empty() ? json(nullptr) : json(pid)}, {"shared", d.performerId.empty()},
                      {"optional", d.optional}, {"alias_of", d.aliasOf.empty() ? json(nullptr) : json(d.aliasOf)},
                      {"expected_duration_ms", {{"min", d.minDurMs}, {"max", d.maxDurMs}}}, {"credits", d.credits.empty() ? json(nullptr) : json::parse(d.credits, nullptr, false)},
                      {"phonetic_hint", d.phoneticHint}, {"notes", d.notes}};
            const std::string target = d.aliasOf.empty() ? d.id : d.aliasOf;
            auto ct = chosenTake.find(target + '\x1f' + pid);
            auto all = byClip.find(target + '\x1f' + pid);
            int n = 0, rej = 0;   // n counts takes that are still in play; a rejected take does not make a clip "recorded"
            if (all != byClip.end()) for (auto& t : all->second) (t.status == "rejected" ? rej : n)++;
            c["take_count"] = n; c["rejected_count"] = rej;
            if (ct != chosenTake.end()) { c["status"] = "ready"; c["take"] = ct->second; ++withTake; }
            else if (n > 0) { c["status"] = "no_chosen_take"; c["take"] = nullptr; ++noChosen; }
            else { c["status"] = d.optional ? "not_recorded_optional" : "missing"; c["take"] = nullptr; if (!d.optional) ++missing; }
            clips.push_back(c);
        }
    }
    m["clips"] = clips;
    m["summary"] = {{"clips", (int)clips.size()}, {"ready", withTake}, {"no_chosen_take", noChosen}, {"missing_required", missing}, {"takes", (int)takes.size()}};

    // How the spec assembles the clips: every template combination, using the whole-phrase alternates only
    // where all of their clips are ready (otherwise the single words).
    if (spec.is_object()) {
        try {
            Spec sp = loadSpec(spec);
            json seqs = json::array();
            std::set<std::string> ready;
            for (auto& c : clips) if (c["status"] == "ready") ready.insert(c["clip_id"].get<std::string>());
            for (auto& t : sp.templates)
                for (auto& keys : enumerate(sp, t.id)) {
                    std::string err;
                    auto alt = resolve(sp, t.id, keys, true, &err);
                    bool altReady = !alt.empty() && std::all_of(alt.begin(), alt.end(), [&](const std::string& x) { return ready.count(x) > 0; });
                    auto ids = altReady ? alt : resolve(sp, t.id, keys, false, &err);
                    json k = json::object(); for (auto& [a, b] : keys) k[a] = b;
                    seqs.push_back({{"template", t.id}, {"keys", k}, {"clips", ids}, {"uses_alternates", altReady && alt != resolve(sp, t.id, keys, false, &err)}});
                }
            m["spec"] = {{"kind", sp.kind}, {"sequences", seqs}};
        } catch (const std::exception&) { m["spec"] = {{"kind", spec.value("kind", "")}, {"sequences", json::array()}}; }
    }
    return m;
}

static std::string csvCell(const std::string& s) {
    if (s.find_first_of(",\"\n\r") == std::string::npos) return s;
    std::string o = "\""; for (char c : s) { if (c == '"') o += '"'; o += c; } return o + "\"";
}
static std::string numStr(const json& j) {
    if (j.is_null()) return "";
    if (j.is_boolean()) return j.get<bool>() ? "true" : "false";
    if (j.is_string()) return j.get<std::string>();
    if (j.is_number_integer()) return std::to_string(j.get<int64_t>());
    char b[48]; std::snprintf(b, sizeof b, "%.3f", j.get<double>()); return b;
}
std::string manifestCsv(const json& m) {
    const char* cols[] = {"clip_id", "category", "prompt", "performer", "alias_of", "status", "take_no", "take_status", "engine_id", "validation", "device_id", "path", "format",
                          "sample_rate", "bit_depth", "channels", "duration_ms", "sha256_pcm", "peak_dbfs", "true_peak_dbfs", "lufs_i", "lost_bytes", "bad_packets", "bit_exact", "derived"};
    std::string o; for (size_t i = 0; i < std::size(cols); ++i) o += (i ? "," : "") + std::string(cols[i]); o += "\n";
    for (auto& c : m.value("clips", json::array())) {
        auto row = [&](const json& take, const json& f) {
            std::vector<std::string> v = {c["clip_id"], c["category"], c["prompt"], numStr(c["performer"]), numStr(c["alias_of"]), c["status"],
                take.is_null() ? "" : numStr(take["take_no"]), take.is_null() ? "" : numStr(take["status"]), take.is_null() ? "" : numStr(take["engine_id"]), take.is_null() ? "" : numStr(take["validation"])};
            for (const char* k : {"device_id", "path", "format", "sample_rate", "bit_depth", "channels", "duration_ms", "sha256_pcm", "peak_dbfs", "true_peak_dbfs", "lufs_i", "lost_bytes", "bad_packets", "bit_exact"})
                v.push_back(f.is_null() ? "" : numStr(f[k]));
            std::string d; if (!f.is_null()) for (auto& x : f["derived"]) d += (d.empty() ? "" : ";") + x["path"].get<std::string>() + (x["altered"].get<bool>() ? " (ALTERED)" : "");
            v.push_back(d);
            for (size_t i = 0; i < v.size(); ++i) o += (i ? "," : "") + csvCell(v[i]);
            o += "\n";
        };
        if (c["take"].is_null()) row(nullptr, nullptr);
        else for (auto& f : c["take"]["files"]) row(c["take"], f);
    }
    return o;
}

VerifyReport verifyProduction(Library& lib, const std::string& prodId, const VerifyOptions& o) {
    VerifyReport r; r.productionId = prodId;
    Store& st = *lib.store;
    auto prod = st.production(prodId);
    auto add = [&](const char* kind, const char* sev, std::string subject, std::string detail) {
        r.issues.push_back({kind, sev, std::move(subject), std::move(detail)});
        (std::string(sev) == "error" ? r.errors : std::string(sev) == "warning" ? r.warnings : r.errors) += std::string(sev) == "info" ? 0 : 1;
    };
    if (!prod) { add("production", "error", prodId, "no such production"); return r; }
    auto defs = st.clipDefs(prodId);
    std::map<std::string, ClipDef> byId; std::set<std::string> ids;
    for (auto& d : defs) { byId[d.id] = d; ids.insert(d.id); }
    auto performers = st.performers(prodId);

    json specJ = readJsonFile(productionDir(lib.root, prodId) + "/spec.json");
    std::set<std::string> referenced;
    if (specJ.is_object()) {
        try {
            Spec sp = loadSpec(specJ);
            referenced = referencedClips(sp);
            for (auto& id : undefinedClips(sp, ids)) add("spec_missing_from_inventory", "error", id, "the spec refers to this clip, but it is not in the inventory");
            for (auto& id : forbiddenUsed(sp)) add("forbidden_clip", "error", id, "the spec uses a clip it lists as forbidden");
            for (auto& d : defs) if (!referenced.count(d.id) && d.aliasOf.empty() && sp.kind != "list")
                add("unused_by_spec", "warning", d.id, "the clip is in the inventory but the spec never uses it");
        } catch (const std::exception& e) { add("spec", "error", "spec.json", e.what()); }
    } else add("spec", "error", "spec.json", "missing or not valid JSON");

    auto takes = st.takes(prodId);
    std::map<std::string, std::vector<Take>> byClip;
    std::set<std::string> dupKeys;
    for (auto& t : takes) {
        byClip[t.clipId + '\x1f' + t.performerId].push_back(t);
        if (!dupKeys.insert(t.clipId + '\x1f' + t.performerId + '\x1f' + std::to_string(t.takeNo)).second)
            add("duplicate_take_number", "error", t.clipId, "take number " + std::to_string(t.takeNo) + " appears twice for " + t.performerId);
    }
    // per-clip coverage
    for (auto& d : defs) {
        if (!d.aliasOf.empty()) continue;
        std::vector<std::string> who;
        if (!d.performerId.empty()) who.push_back(d.performerId); else for (auto& p : performers) who.push_back(p.id);
        for (auto& pid : who) {
            auto it = byClip.find(d.id + '\x1f' + pid);
            std::string subj = d.id + (performers.size() > 1 ? " (" + pid + ")" : "");
            bool kept = false, chosen = false;
            if (it != byClip.end()) for (auto& t : it->second) { if (t.status != "rejected") kept = true; if (t.chosen && t.status != "rejected") chosen = true; }
            if (!kept) { if (!d.optional) add("missing_clip", "error", subj, "no kept take"); }
            else if (!chosen) add("no_chosen_take", "warning", subj, "has takes but none is chosen: the manifest will not include it");
        }
    }
    // per-take checks
    for (auto& t : takes) {
        std::string subj = t.clipId + " take " + std::to_string(t.takeNo);
        if (t.status != "rejected" && !prod->engineId.empty() && t.engineId != prod->engineId)
            add("engine_differs", "info", subj, "recorded with '" + t.engineId + "', the production's engine is '" + prod->engineId + "'");
        if (t.status == "rejected") continue;
        for (auto& f : st.takeFiles(t.id)) {
            if (!fs::exists(f.path)) { add("master_missing", "error", subj, f.path + " is not on disk"); continue; }
            if (o.deep) {
                Pcm p = readAudio(f.path);
                if (!p.ok()) add("master_changed", "error", subj, f.path + " cannot be decoded: " + p.error);
                else if (!f.sha256Pcm.empty() && pcmSha256(p) != f.sha256Pcm) add("master_changed", "error", subj, f.path + " no longer matches the hash recorded at import");
            }
            if (f.lostBytes < 0 || f.badPackets < 0) add("not_bit_exact", "info", subj + " [" + f.deviceId + "]", "capture loss was not reported: cannot be called bit-exact");
            else if (f.lostBytes > 0 || f.badPackets > 0) add("not_bit_exact", "warning", subj + " [" + f.deviceId + "]", std::to_string(f.lostBytes) + " lost bytes, " + std::to_string(f.badPackets) + " bad packets");
        }
        for (auto& [rule, sev, msg] : st.findings(t.id))
            if (sev == "flag") add("failing_validation", "error", subj, rule + ": " + msg);
            else if (sev == "warn" && t.chosen) add("failing_validation", "warning", subj, rule + ": " + msg);
        for (auto& op : st.operations(t.id)) if (!op.lossless) add("altered_derived", "info", subj, op.kind + " wrote " + op.outputPath + " (ALTERED: samples differ from the master)");
    }
    std::stable_sort(r.issues.begin(), r.issues.end(), [](const Issue& a, const Issue& b) {
        auto rank = [](const std::string& s) { return s == "error" ? 0 : s == "warning" ? 1 : 2; };
        return rank(a.severity) < rank(b.severity);
    });
    return r;
}

std::string reportMarkdown(const VerifyReport& r, const json& m) {
    std::ostringstream o;
    o << "# Verification report: " << r.productionId << "\n\n";
    if (m.contains("summary")) {
        auto& s = m["summary"];
        o << "- clips: " << s["clips"] << ", ready: " << s["ready"] << ", no chosen take: " << s["no_chosen_take"] << ", missing (required): " << s["missing_required"] << ", takes: " << s["takes"] << "\n";
    }
    o << "- errors: " << r.errors << ", warnings: " << r.warnings << "\n\n";
    static const std::vector<std::pair<std::string, std::string>> titles = {
        {"missing_clip", "Missing clips"}, {"no_chosen_take", "Clips with no chosen take"}, {"failing_validation", "Clips failing validation"},
        {"spec_missing_from_inventory", "Referenced by the spec but absent from the inventory"}, {"unused_by_spec", "In the inventory but unused by the spec"},
        {"forbidden_clip", "Forbidden clips in use"}, {"engine_differs", "Takes recorded with a different engine than the production's"},
        {"duplicate_take_number", "Duplicate take numbers"}, {"master_missing", "Missing master files"}, {"master_changed", "Masters that changed"},
        {"not_bit_exact", "Takes that cannot be called bit-exact"}, {"altered_derived", "ALTERED derived files"}, {"spec", "Spec problems"}, {"production", "Production"}};
    for (auto& [kind, title] : titles) {
        std::vector<const Issue*> v; for (auto& i : r.issues) if (i.kind == kind) v.push_back(&i);
        o << "## " << title << " (" << v.size() << ")\n\n";
        if (v.empty()) { o << "None.\n\n"; continue; }
        for (auto* i : v) o << "- [" << i->severity << "] " << i->subject << ": " << i->detail << "\n";
        o << "\n";
    }
    return o.str();
}

std::string exportProduction(Library& lib, const std::string& prodId, VerifyReport* reportOut, const VerifyOptions& vo) {
    json m = buildManifest(lib, prodId);
    VerifyReport rep = verifyProduction(lib, prodId, vo);
    std::string dir = lib.root + "/exports/" + prodId;
    std::error_code ec; fs::create_directories(dir, ec);
    { std::ofstream f(dir + "/manifest.json", std::ios::binary | std::ios::trunc); f << m.dump(2) << "\n"; }
    { std::ofstream f(dir + "/manifest.csv", std::ios::binary | std::ios::trunc); f << manifestCsv(m); }
    { std::ofstream f(dir + "/report.md", std::ios::binary | std::ios::trunc); f << reportMarkdown(rep, m); }
    if (reportOut) *reportOut = rep;
    return dir;
}
}  // namespace cf
