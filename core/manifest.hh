#pragma once
#include <nlohmann/json.hpp>
#include <string>
#include <vector>
#include "library.hh"

// The contract with downstream consumers (docs/manifest.tex). Deterministic: the same library state gives the
// same bytes. No timestamps, sorted keys, paths relative to the library root, stable clip order (inventory order).
namespace cf {
constexpr int kManifestVersion = 1;

nlohmann::json buildManifest(Library& lib, const std::string& productionId);
std::string manifestCsv(const nlohmann::json& manifest);

struct Issue {
    std::string kind;       // missing_clip | no_chosen_take | failing_validation | spec_missing_from_inventory | unused_by_spec |
                            // engine_differs | duplicate_take_number | master_missing | master_changed | not_bit_exact | altered_derived | forbidden_clip
    std::string severity;   // error | warning | info
    std::string subject;    // clip id, or clip id + take
    std::string detail;
};
struct VerifyOptions { bool deep = true; };   // deep: re-read every master and compare its decoded-sample hash
struct VerifyReport {
    std::vector<Issue> issues;
    int errors = 0, warnings = 0;
    std::string productionId;
};
VerifyReport verifyProduction(Library& lib, const std::string& productionId, const VerifyOptions& o = {});
std::string reportMarkdown(const VerifyReport& r, const nlohmann::json& manifest);

// Writes manifest.json, manifest.csv and report.md into <root>/exports/<production>/. Returns that folder.
std::string exportProduction(Library& lib, const std::string& productionId, VerifyReport* reportOut = nullptr, const VerifyOptions& o = {});
}  // namespace cf
