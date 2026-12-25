#pragma once
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace cf {
struct SpecError : std::runtime_error { using std::runtime_error::runtime_error; };

struct SpecTemplate {
    std::string id;
    std::vector<std::string> pattern;                  // clip ids and "{SLOT}" references
    std::map<std::string, std::string> slotTable;      // slot -> table name
};

struct Spec {
    std::string kind;                                  // list | template | sequence
    std::vector<std::string> required;
    std::vector<std::string> optional;                 // referenced, recorded if wanted (e.g. whole-phrase alternates)
    std::vector<SpecTemplate> templates;
    std::map<std::string, std::map<std::string, std::vector<std::string>>> tables;
    std::map<std::string, std::vector<std::string>> alternates;   // "table.key" -> replacement clip ids
    std::set<std::string> forbidden;
};

// Throws SpecError on a bad kind, a newer schema_version, or a slot naming a missing table.
Spec loadSpec(const nlohmann::json& j);

// Resolves one template with a key per slot into the clip ids to play, in order.
// With preferAlternates, a "table.key" entry in `alternates` replaces that slot's words.
std::vector<std::string> resolve(const Spec& s, const std::string& templateId,
                                 const std::map<std::string, std::string>& slotKeys,
                                 bool preferAlternates, std::string* err = nullptr);

// Every key combination of a template's slots (cross product), in sorted key order.
std::vector<std::map<std::string, std::string>> enumerate(const Spec& s, const std::string& templateId);

// Clip ids the spec refers to anywhere (required, patterns, tables, alternates).
std::set<std::string> referencedClips(const Spec& s);
// Referenced ids that do not exist in `defined`.
std::vector<std::string> undefinedClips(const Spec& s, const std::set<std::string>& defined);
// Referenced ids that are forbidden.
std::vector<std::string> forbiddenUsed(const Spec& s);
// Clip ids still to record: `required`, plus whatever the enumerated templates need, minus `have`.
std::vector<std::string> missingClips(const Spec& s, const std::set<std::string>& have, bool preferAlternates);
}  // namespace cf
