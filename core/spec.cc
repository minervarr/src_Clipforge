#include "spec.hh"
#include "model.hh"
#include <algorithm>

using nlohmann::json;
namespace cf {

Spec loadSpec(const json& j) {
    Spec s;
    int sv = j.value("schema_version", 0);
    if (sv < 1) throw SpecError("spec has no schema_version");
    if (sv > kSchemaVersion) throw SpecError("spec schema_version " + std::to_string(sv) + " is newer than this build supports");
    s.kind = j.value("kind", "list");
    if (s.kind != "list" && s.kind != "template" && s.kind != "sequence") throw SpecError("unknown spec kind '" + s.kind + "'");
    if (j.contains("required")) s.required = j["required"].get<std::vector<std::string>>();
    if (j.contains("optional")) s.optional = j["optional"].get<std::vector<std::string>>();
    if (j.contains("forbidden")) for (auto& f : j["forbidden"]) s.forbidden.insert(f.get<std::string>());
    if (j.contains("tables"))
        for (auto t = j["tables"].begin(); t != j["tables"].end(); ++t)
            for (auto k = t.value().begin(); k != t.value().end(); ++k)
                s.tables[t.key()][k.key()] = k.value().get<std::vector<std::string>>();
    if (j.contains("alternates"))
        for (auto a = j["alternates"].begin(); a != j["alternates"].end(); ++a)
            s.alternates[a.key()] = a.value().get<std::vector<std::string>>();
    if (j.contains("templates"))
        for (auto& t : j["templates"]) {
            SpecTemplate st;
            st.id = t.at("id").get<std::string>();
            st.pattern = t.at("pattern").get<std::vector<std::string>>();
            if (t.contains("slots"))
                for (auto it = t["slots"].begin(); it != t["slots"].end(); ++it) {
                    std::string tbl = it.value().at("from").get<std::string>();
                    if (!s.tables.count(tbl)) throw SpecError("slot " + it.key() + " uses missing table '" + tbl + "'");
                    st.slotTable[it.key()] = tbl;
                }
            for (auto& p : st.pattern)
                if (p.size() > 2 && p.front() == '{' && p.back() == '}' && !st.slotTable.count(p.substr(1, p.size() - 2)))
                    throw SpecError("template " + st.id + " uses undefined slot " + p);
            s.templates.push_back(std::move(st));
        }
    return s;
}

static const SpecTemplate* findTemplate(const Spec& s, const std::string& id) {
    for (auto& t : s.templates) if (t.id == id) return &t;
    return nullptr;
}
static bool isSlot(const std::string& p) { return p.size() > 2 && p.front() == '{' && p.back() == '}'; }

std::vector<std::string> resolve(const Spec& s, const std::string& id, const std::map<std::string, std::string>& keys,
                                 bool alt, std::string* err) {
    const SpecTemplate* t = findTemplate(s, id);
    if (!t) { if (err) *err = "no template '" + id + "'"; return {}; }
    std::vector<std::string> out;
    for (auto& p : t->pattern) {
        if (!isSlot(p)) { out.push_back(p); continue; }
        std::string slot = p.substr(1, p.size() - 2);
        auto k = keys.find(slot);
        if (k == keys.end()) { if (err) *err = "no value for slot " + slot; return {}; }
        const std::string& table = t->slotTable.at(slot);
        const auto& tbl = s.tables.at(table);
        auto row = tbl.find(k->second);
        if (row == tbl.end()) { if (err) *err = "table " + table + " has no key " + k->second; return {}; }
        auto a = s.alternates.find(table + "." + k->second);
        const auto& words = (alt && a != s.alternates.end()) ? a->second : row->second;
        out.insert(out.end(), words.begin(), words.end());
    }
    return out;
}

std::vector<std::map<std::string, std::string>> enumerate(const Spec& s, const std::string& id) {
    std::vector<std::map<std::string, std::string>> all{{}};
    const SpecTemplate* t = findTemplate(s, id);
    if (!t) return {};
    for (auto& [slot, table] : t->slotTable) {
        std::vector<std::map<std::string, std::string>> next;
        for (auto& base : all)
            for (auto& [key, _] : s.tables.at(table)) { auto m = base; m[slot] = key; next.push_back(std::move(m)); }
        all = std::move(next);
    }
    return all;
}

std::set<std::string> referencedClips(const Spec& s) {
    std::set<std::string> r(s.required.begin(), s.required.end());
    r.insert(s.optional.begin(), s.optional.end());
    for (auto& t : s.templates) for (auto& p : t.pattern) if (!isSlot(p)) r.insert(p);
    for (auto& [_, tbl] : s.tables) for (auto& [__, w] : tbl) r.insert(w.begin(), w.end());
    for (auto& [_, w] : s.alternates) r.insert(w.begin(), w.end());
    return r;
}
std::vector<std::string> undefinedClips(const Spec& s, const std::set<std::string>& defined) {
    std::vector<std::string> o;
    for (auto& c : referencedClips(s)) if (!defined.count(c)) o.push_back(c);
    return o;
}
std::vector<std::string> forbiddenUsed(const Spec& s) {
    std::vector<std::string> o;
    for (auto& c : referencedClips(s)) if (s.forbidden.count(c)) o.push_back(c);
    return o;
}
std::vector<std::string> missingClips(const Spec& s, const std::set<std::string>& have, bool alt) {
    std::set<std::string> need(s.required.begin(), s.required.end());
    for (auto& t : s.templates)
        for (auto& keys : enumerate(s, t.id)) {
            std::string err;
            auto ids = resolve(s, t.id, keys, alt, &err);
            need.insert(ids.begin(), ids.end());
        }
    std::vector<std::string> o;
    for (auto& c : need) if (!have.count(c)) o.push_back(c);
    return o;
}
}  // namespace cf
