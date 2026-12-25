#include "template.hh"
#include <zip.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include "naming.hh"
#include "sha256.hh"
#include "spec.hh"
#include "validation.hh"

namespace fs = std::filesystem;
using nlohmann::json;
namespace cf {
namespace {
std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) throw TemplateError("cannot read " + p.string());
    std::ostringstream o; o << f.rdbuf(); return o.str();
}
void spit(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << s;
    if (!f) throw TemplateError("cannot write " + p.string());
}
bool safeName(const std::string& n) {
    return !n.empty() && n[0] != '/' && n.find("..") == std::string::npos && n.find('\\') == std::string::npos;
}
}  // namespace

std::string productionDir(const std::string& root, const std::string& prod) { return root + "/productions/" + prod; }

FileSet readBundle(const std::string& path) {
    FileSet out;
    if (fs::is_directory(path)) {
        for (auto& e : fs::recursive_directory_iterator(path))
            if (e.is_regular_file()) out[fs::relative(e.path(), path).generic_string()] = slurp(e.path());
        return out;
    }
    int err = 0;
    zip_t* z = zip_open(path.c_str(), ZIP_RDONLY, &err);
    if (!z) throw TemplateError("cannot open template '" + path + "' (not a zip or folder)");
    zip_int64_t n = zip_get_num_entries(z, 0);
    for (zip_int64_t i = 0; i < n; ++i) {
        const char* name = zip_get_name(z, (zip_uint64_t)i, 0);
        if (!name) continue;
        std::string nm = name;
        if (nm.empty() || nm.back() == '/') continue;
        if (!safeName(nm)) { zip_close(z); throw TemplateError("unsafe path in template zip: " + nm); }
        zip_stat_t st; zip_stat_init(&st);
        zip_stat_index(z, (zip_uint64_t)i, 0, &st);
        zip_file_t* f = zip_fopen_index(z, (zip_uint64_t)i, 0);
        if (!f) { zip_close(z); throw TemplateError("cannot read " + nm); }
        std::string data(st.size, '\0');
        zip_int64_t got = st.size ? zip_fread(f, data.data(), st.size) : 0;
        zip_fclose(f);
        if ((zip_uint64_t)got != st.size) { zip_close(z); throw TemplateError("short read of " + nm); }
        out[nm] = std::move(data);
    }
    zip_close(z);
    return out;
}

void writeZip(const std::string& zipPath, const FileSet& files) {
    fs::remove(zipPath);
    fs::create_directories(fs::path(zipPath).parent_path());
    int err = 0;
    zip_t* z = zip_open(zipPath.c_str(), ZIP_CREATE | ZIP_TRUNCATE, &err);
    if (!z) throw TemplateError("cannot create " + zipPath);
    for (auto& [name, data] : files) {   // std::map: sorted
        char* copy = (char*)std::malloc(data.size() ? data.size() : 1);
        std::memcpy(copy, data.data(), data.size());
        zip_source_t* src = zip_source_buffer(z, copy, data.size(), 1);
        zip_int64_t idx = zip_file_add(z, name.c_str(), src, ZIP_FL_ENC_UTF_8);
        if (idx < 0) { zip_source_free(src); zip_discard(z); throw TemplateError("cannot add " + name); }
        zip_file_set_mtime(z, (zip_uint64_t)idx, 315532800, 0);   // 1980-01-01: reproducible archives
        zip_set_file_compression(z, (zip_uint64_t)idx, ZIP_CM_DEFLATE, 9);
    }
    if (zip_close(z) != 0) throw TemplateError("cannot finish " + zipPath);
}

// ---------- CSV ----------
static std::vector<std::vector<std::string>> parseCsv(const std::string& t) {
    std::vector<std::vector<std::string>> rows;
    std::vector<std::string> row; std::string cell; bool q = false, any = false;
    for (size_t i = 0; i < t.size(); ++i) {
        char c = t[i];
        if (q) {
            if (c == '"' && i + 1 < t.size() && t[i + 1] == '"') { cell += '"'; ++i; }
            else if (c == '"') q = false;
            else cell += c;
        } else if (c == '"') { q = true; any = true; }
        else if (c == ',') { row.push_back(cell); cell.clear(); any = true; }
        else if (c == '\r') {}
        else if (c == '\n') { if (any || !cell.empty()) { row.push_back(cell); rows.push_back(row); } row.clear(); cell.clear(); any = false; }
        else { cell += c; any = true; }
    }
    if (any || !cell.empty()) { row.push_back(cell); rows.push_back(row); }
    return rows;
}
static std::string csvCell(const std::string& s) {
    if (s.find_first_of(",\"\n\r") == std::string::npos) return s;
    std::string o = "\"";
    for (char c : s) { if (c == '"') o += '"'; o += c; }
    return o + "\"";
}
static const char* kClipCols[] = {"id", "category", "prompt", "phonetic_hint", "min_dur_ms", "max_dur_ms", "alias_of",
                                  "performer", "author", "composer", "lyricist", "translator", "source_work", "license", "notes"};

std::vector<ClipDef> parseClipCsv(const std::string& text) {
    auto rows = parseCsv(text);
    if (rows.empty()) throw TemplateError("clipdefs.csv is empty");
    std::map<std::string, size_t> col;
    for (size_t i = 0; i < rows[0].size(); ++i) col[rows[0][i]] = i;
    if (!col.count("id")) throw TemplateError("clipdefs.csv has no 'id' column");
    std::set<std::string> known(std::begin(kClipCols), std::end(kClipCols));
    for (auto& [k, _] : col) if (!known.count(k)) throw TemplateError("clipdefs.csv has unknown column '" + k + "'");
    std::vector<ClipDef> out;
    for (size_t r = 1; r < rows.size(); ++r) {
        auto get = [&](const char* k) -> std::string { auto it = col.find(k); return it != col.end() && it->second < rows[r].size() ? rows[r][it->second] : ""; };
        ClipDef c; c.id = get("id");
        if (c.id.empty()) throw TemplateError("clipdefs.csv row " + std::to_string(r + 1) + " has no id");
        c.category = get("category").empty() ? "word" : get("category");
        c.prompt = get("prompt"); c.phoneticHint = get("phonetic_hint"); c.aliasOf = get("alias_of"); c.performerId = get("performer");
        c.notes = get("notes");
        try { if (!get("min_dur_ms").empty()) c.minDurMs = std::stoi(get("min_dur_ms")); if (!get("max_dur_ms").empty()) c.maxDurMs = std::stoi(get("max_dur_ms")); }
        catch (...) { throw TemplateError("clipdefs.csv row " + std::to_string(r + 1) + ": duration is not a number"); }
        json cr = json::object();
        for (const char* k : {"author", "composer", "lyricist", "translator", "source_work", "license"})
            if (!get(k).empty()) cr[k] = get(k);
        if (!cr.empty()) c.credits = cr.dump();
        out.push_back(std::move(c));
    }
    return out;
}

std::string writeClipCsv(const std::vector<ClipDef>& defs) {
    std::string o;
    for (size_t i = 0; i < std::size(kClipCols); ++i) o += (i ? "," : "") + std::string(kClipCols[i]);
    o += "\n";
    for (auto& c : defs) {
        json cr = c.credits.empty() ? json::object() : json::parse(c.credits, nullptr, false);
        if (!cr.is_object()) cr = json::object();
        std::vector<std::string> cells = {c.id, c.category, c.prompt, c.phoneticHint,
            c.minDurMs ? std::to_string(c.minDurMs) : "", c.maxDurMs ? std::to_string(c.maxDurMs) : "", c.aliasOf, c.performerId,
            cr.value("author", ""), cr.value("composer", ""), cr.value("lyricist", ""), cr.value("translator", ""),
            cr.value("source_work", ""), cr.value("license", ""), c.notes};
        for (size_t i = 0; i < cells.size(); ++i) o += (i ? "," : "") + csvCell(cells[i]);
        o += "\n";
    }
    return o;
}

// ---------- load ----------
Bundle loadBundle(const FileSet& files) {
    Bundle b; b.files = files;
    auto need = [&](const char* n) -> const std::string& {
        auto it = files.find(n);
        if (it == files.end()) throw TemplateError(std::string("template is missing ") + n);
        return it->second;
    };
    try { b.meta = json::parse(need("template.json")); }
    catch (const json::exception& e) { throw TemplateError(std::string("template.json is not valid JSON: ") + e.what()); }
    int sv = b.meta.value("schema_version", 0);
    if (sv < 1) throw TemplateError("template.json has no schema_version");
    if (sv > kSchemaVersion) throw TemplateError("template needs schema_version " + std::to_string(sv) + "; this build understands up to " + std::to_string(kSchemaVersion) + ". Update Clipforge.");
    if (b.id().empty()) throw TemplateError("template.json has no id");
    if (sanitize(b.id()) != b.id()) throw TemplateError("template id '" + b.id() + "' has characters not allowed in a folder name");

    if (b.meta.contains("sha256"))
        for (auto it = b.meta["sha256"].begin(); it != b.meta["sha256"].end(); ++it) {
            auto f = files.find(it.key());
            if (f == files.end()) throw TemplateError("template lists a hash for missing file " + it.key());
            if (sha256Hex(f->second.data(), f->second.size()) != it.value().get<std::string>())
                throw TemplateError("hash mismatch for " + it.key() + ": the template was modified or damaged");
        }

    json specJ, valJ;
    try { specJ = json::parse(need("spec.json")); valJ = json::parse(need("validation.json")); }
    catch (const json::exception& e) { throw TemplateError(std::string("spec/validation is not valid JSON: ") + e.what()); }
    Spec spec; Profile prof;
    try { spec = loadSpec(specJ); } catch (const SpecError& e) { throw TemplateError(std::string("spec.json: ") + e.what()); }
    try { prof = loadProfile(valJ); } catch (const ProfileError& e) { throw TemplateError(std::string("validation.json: ") + e.what()); }

    if (files.count("clipdefs.csv")) b.clipDefs = parseClipCsv(files.at("clipdefs.csv"));
    else if (files.count("clipdefs.json")) {
        for (auto& c : json::parse(files.at("clipdefs.json"))) {
            ClipDef d; d.id = c.at("id"); d.category = c.value("category", "word"); d.prompt = c.value("prompt", "");
            d.phoneticHint = c.value("phonetic_hint", ""); d.aliasOf = c.value("alias_of", ""); d.performerId = c.value("performer", "");
            d.minDurMs = c.value("min_dur_ms", 0); d.maxDurMs = c.value("max_dur_ms", 0); d.notes = c.value("notes", "");
            if (c.contains("credits")) d.credits = c["credits"].dump();
            b.clipDefs.push_back(d);
        }
    } else throw TemplateError("template needs clipdefs.csv or clipdefs.json");

    std::set<std::string> ids;
    for (auto& c : b.clipDefs) {
        if (!ids.insert(c.id).second) throw TemplateError("duplicate clip id '" + c.id + "'");
        if (sanitize(c.id) != c.id) throw TemplateError("clip id '" + c.id + "' has characters not allowed in a file name");
    }
    for (auto& c : b.clipDefs) {
        if (!c.aliasOf.empty() && !ids.count(c.aliasOf)) throw TemplateError("clip '" + c.id + "' is an alias of unknown clip '" + c.aliasOf + "'");
        if (c.aliasOf == c.id) throw TemplateError("clip '" + c.id + "' is an alias of itself");
    }
    auto und = undefinedClips(spec, ids);
    if (!und.empty()) { std::string m; for (auto& u : und) m += (m.empty() ? "" : ", ") + u; throw TemplateError("spec refers to clips missing from the inventory: " + m); }
    auto forb = forbiddenUsed(spec);
    if (!forb.empty()) throw TemplateError("spec uses forbidden clip '" + forb[0] + "'");

    std::string perr, pat = b.meta.value("defaults", json::object()).value("naming_pattern", "{prod}_{performer}_{category}_{id}__take{take}");
    if (!validatePattern(pat, &perr)) throw TemplateError("naming_pattern: " + perr);
    return b;
}

// ---------- import ----------
ImportResult importTemplate(Store& store, const std::string& root, const Bundle& b, const ImportOptions& o) {
    ImportResult r;
    json defaults = b.meta.value("defaults", json::object());
    const std::string profileId = !o.validationProfile.empty() ? o.validationProfile : defaults.value("validation_profile", "voice");
    const std::string engineId = !o.engine.empty() ? o.engine : defaults.value("engine", "builtin");
    const std::string pattern = !o.namingPattern.empty() ? o.namingPattern : defaults.value("naming_pattern", "{prod}_{performer}_{category}_{id}__take{take}");
    std::string perr;
    if (!validatePattern(pattern, &perr)) { r.error = "naming pattern: " + perr; return r; }

    // An overridden profile must be installed; the template's own profile travels in the bundle.
    json valJ = json::parse(b.files.at("validation.json"));
    const bool bundledProfile = profileId == valJ.value("id", "");
    if (!bundledProfile && !o.installed.profiles.count(profileId)) r.unmet.push_back("validation profile '" + profileId + "'");
    if (!o.installed.engines.count(engineId)) r.unmet.push_back("audio engine '" + engineId + "'");
    if (b.meta.contains("requires")) {
        for (auto& p : b.meta["requires"].value("validation_profiles", json::array())) {
            std::string id = p.get<std::string>();
            if (id != valJ.value("id", "") && !o.installed.profiles.count(id) && profileId != id) r.unmet.push_back("validation profile '" + id + "'");
        }
        // a template's required engine is only unmet when the user did not choose a different engine
        if (o.engine.empty())
            for (auto& e : b.meta["requires"].value("engines", json::array()))
                if (!o.installed.engines.count(e.get<std::string>())) r.unmet.push_back("audio engine '" + e.get<std::string>() + "'");
    }
    std::sort(r.unmet.begin(), r.unmet.end()); r.unmet.erase(std::unique(r.unmet.begin(), r.unmet.end()), r.unmet.end());
    if (!r.unmet.empty()) { r.error = "this installation lacks what the template requires; nothing was imported"; return r; }

    // Performers: every required placeholder needs a name.
    std::vector<Performer> perfs;
    std::map<std::string, std::string> keyToId;
    for (auto& ph : b.meta.value("performer_placeholders", json::array())) {
        std::string key = ph.at("key").get<std::string>();
        auto nm = o.performerNames.find(key);
        if (nm == o.performerNames.end() || nm->second.empty()) {
            if (ph.value("required", true)) r.unresolvedPlaceholders.push_back(key);
            continue;
        }
        Performer p; p.id = sanitize(nm->second); p.displayName = nm->second; p.role = ph.value("role", "speaker");
        p.voiceType = ph.value("voice_type", ""); p.languages = b.meta.value("language", "");
        keyToId[key] = p.id; perfs.push_back(p);
    }
    if (!r.unresolvedPlaceholders.empty()) { r.error = "performer names needed for: "; for (auto& k : r.unresolvedPlaceholders) r.error += k + " "; return r; }

    r.productionId = o.productionId.empty() ? b.id() : o.productionId;
    if (sanitize(r.productionId) != r.productionId) { r.error = "production id has characters not allowed in a folder name"; return r; }
    if (store.production(r.productionId)) { r.error = "production '" + r.productionId + "' already exists"; r.productionId.clear(); return r; }

    Production p; p.id = r.productionId; p.name = b.meta.value("name", p.id); p.language = b.meta.value("language", "");
    p.locale = b.meta["locale"].is_null() ? "" : b.meta.value("locale", ""); p.description = b.meta.value("description", "");
    p.namingPattern = pattern; p.validationProfile = profileId; p.engineId = engineId;
    p.fallbackEngineId = defaults.value("fallback_engine", "");
    if (b.meta.contains("credits")) p.credits = b.meta["credits"].dump();

    const std::string dir = productionDir(root, p.id);
    try {
        spit(dir + "/production.json", json{{"schema_version", kSchemaVersion}, {"id", p.id}, {"name", p.name}, {"language", p.language},
            {"locale", p.locale.empty() ? json(nullptr) : json(p.locale)}, {"naming_pattern", pattern}, {"validation_profile", profileId},
            {"engine", engineId}, {"fallback_engine", p.fallbackEngineId}, {"template", {{"id", b.id()}, {"version", b.meta.value("version", 1)}}}}.dump(2) + "\n");
        spit(dir + "/spec.json", b.files.at("spec.json"));
        // A profile chosen at import replaces the template's own: the production runs on exactly the profile it names.
        const bool overridden = !bundledProfile && o.installed.profileJson.count(profileId);
        spit(dir + "/validation.json", overridden ? o.installed.profileJson.at(profileId) : b.files.at("validation.json"));
        spit(dir + "/guidance.md", b.files.count("guidance.md") ? b.files.at("guidance.md") : "");
        for (auto& pf : perfs) { fs::create_directories(dir + "/performers/" + pf.id + "/raw"); fs::create_directories(dir + "/performers/" + pf.id + "/derived"); }
    } catch (const TemplateError& e) { r.error = e.what(); r.productionId.clear(); return r; }

    bool ok = store.putProduction(p);
    for (auto& pf : perfs) { pf.productionId = p.id; ok = store.putPerformer(pf) && ok; }
    std::set<std::string> optionalIds;
    for (auto& o2 : json::parse(b.files.at("spec.json")).value("optional", json::array())) optionalIds.insert(o2.get<std::string>());
    for (ClipDef c : b.clipDefs) {
        c.productionId = p.id;
        c.optional = optionalIds.count(c.id) > 0;
        if (!c.performerId.empty()) {
            auto k = keyToId.find(c.performerId);
            c.performerId = k == keyToId.end() ? "" : k->second;   // an unfilled optional placeholder makes the clip shared
        }
        ok = store.putClipDef(c) && ok;
    }
    if (!ok) { r.error = "database write failed"; r.productionId.clear(); return r; }
    r.ok = true;
    if (!perfs.empty()) {
        r.nextPerformer = perfs[0].id;
        auto todo = store.unrecorded(p.id, r.nextPerformer);
        if (!todo.empty()) r.nextClip = todo[0];
    }
    return r;
}

// ---------- export ----------
FileSet exportTemplate(Store& store, const std::string& root, const std::string& prodId, const std::string& newId) {
    auto prod = store.production(prodId);
    if (!prod) throw TemplateError("no production '" + prodId + "'");
    const std::string dir = productionDir(root, prodId);
    FileSet f;
    f["spec.json"] = slurp(dir + "/spec.json");
    f["validation.json"] = slurp(dir + "/validation.json");
    f["guidance.md"] = fs::exists(dir + "/guidance.md") ? slurp(dir + "/guidance.md") : "";

    // Performer identities become placeholders; clips keep which placeholder they belong to.
    auto perfs = store.performers(prodId);
    json phs = json::array();
    std::map<std::string, std::string> idToKey;
    for (auto& p : perfs) { std::string key = p.role == "speaker" && perfs.size() == 1 ? "lead" : p.id; idToKey[p.id] = key;
        phs.push_back({{"key", key}, {"role", p.role}, {"voice_type", p.voiceType}, {"required", true}}); }
    auto defs = store.clipDefs(prodId);
    for (auto& c : defs) { c.productionId.clear(); if (!c.performerId.empty()) c.performerId = idToKey.count(c.performerId) ? idToKey[c.performerId] : ""; }
    f["clipdefs.csv"] = writeClipCsv(defs);

    json valJ = json::parse(f["validation.json"]);
    json meta = {{"schema_version", kSchemaVersion}, {"id", newId.empty() ? prodId : newId}, {"name", prod->name}, {"version", 1},
        {"language", prod->language}, {"locale", prod->locale.empty() ? json(nullptr) : json(prod->locale)},
        {"defaults", {{"validation_profile", prod->validationProfile}, {"engine", prod->engineId}, {"naming_pattern", prod->namingPattern}}},
        {"performer_placeholders", phs},
        {"requires", {{"validation_profiles", json::array({prod->validationProfile})}, {"engines", json::array({prod->engineId})}}}};
    if (!prod->fallbackEngineId.empty()) meta["defaults"]["fallback_engine"] = prod->fallbackEngineId;
    if (!prod->description.empty()) meta["description"] = prod->description;
    if (!prod->credits.empty()) { auto c = json::parse(prod->credits, nullptr, false); if (c.is_object() && !c.empty()) meta["credits"] = c; }
    json hashes = json::object();
    for (auto& [name, data] : f) hashes[name] = sha256Hex(data.data(), data.size());
    meta["sha256"] = hashes;
    f["template.json"] = meta.dump(2) + "\n";
    return f;
}
}  // namespace cf
