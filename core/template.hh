#pragma once
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
#include "model.hh"
#include "store.hh"

namespace cf {
struct TemplateError : std::runtime_error { using std::runtime_error::runtime_error; };

// The files of a bundle, whether it came from a zip or a folder. Name -> bytes.
using FileSet = std::map<std::string, std::string>;
FileSet readBundle(const std::string& zipOrDir);                       // throws TemplateError
void writeZip(const std::string& zipPath, const FileSet& files);       // deterministic: sorted, fixed mtime

struct Bundle {
    nlohmann::json meta;                    // template.json
    FileSet files;
    std::vector<ClipDef> clipDefs;          // parsed from clipdefs.csv/json; performerId holds a placeholder key or ""
    std::string id() const { return meta.value("id", ""); }
};
// Parses and checks one bundle: schema_version, required files, sha256 of every listed file,
// spec against the clip list, profile loads, naming pattern, alias_of targets.
Bundle loadBundle(const FileSet& files);

// What the installation offers. A `requires` entry outside these sets stops the import.
struct Installed {
    std::set<std::string> profiles, engines;
    std::map<std::string, std::string> profileJson;   // id -> file text, so an override carries the real profile
};

struct ImportOptions {
    std::string productionId;                              // default: the template id
    std::map<std::string, std::string> performerNames;     // placeholder key -> display name (the "prompt")
    std::string validationProfile, engine, namingPattern;  // overrides of the template defaults; empty = keep
    Installed installed;
};
struct ImportResult {
    bool ok = false;
    std::string productionId, error;
    std::vector<std::string> unresolvedPlaceholders;       // required placeholders with no name given
    std::vector<std::string> unmet;                        // `requires` that this installation cannot satisfy
    std::string nextClip, nextPerformer;                   // where the user lands
};
ImportResult importTemplate(Store& store, const std::string& root, const Bundle& b, const ImportOptions& o);

// Exports a production. Performers become placeholders; takes are never included.
FileSet exportTemplate(Store& store, const std::string& root, const std::string& productionId, const std::string& newId = "");

// clipdefs.csv
std::vector<ClipDef> parseClipCsv(const std::string& text);
std::string writeClipCsv(const std::vector<ClipDef>& defs);
std::string productionDir(const std::string& root, const std::string& prod);
}  // namespace cf
