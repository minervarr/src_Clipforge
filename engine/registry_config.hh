#pragma once
#include <string>
#include "engine.hh"

namespace cf {
// Fills a registry: the built-in engine when this build has it, plus every external process engine listed in
// <root>/engines.json: {"schema_version":1,"engines":[{"id":"mine","command":["/path/to/engine","--flag"]}]}.
// Returns warnings (a bad entry never stops the others).
std::vector<std::string> loadEngines(const std::string& root, EngineRegistry& reg);
}  // namespace cf
