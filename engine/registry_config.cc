#include "registry_config.hh"
#include <fstream>
#include "process_engine.hh"
#ifdef CF_HAVE_RECORDER
#include "recorder_engine.hh"
#endif

using nlohmann::json;
namespace cf {
std::vector<std::string> loadEngines(const std::string& root, EngineRegistry& reg) {
    std::vector<std::string> warn;
#ifdef CF_HAVE_RECORDER
    reg.add(std::make_shared<RecorderEngine>());
#else
    warn.push_back("this build has no built-in engine (audio_recorder was not found at build time)");
#endif
    std::ifstream f(root + "/engines.json");
    if (!f) return warn;
    json j = json::parse(f, nullptr, false);
    if (!j.is_object()) { warn.push_back("engines.json is not valid JSON"); return warn; }
    if (j.value("schema_version", 0) < 1 || j.value("schema_version", 0) > kEngineSchemaVersion) { warn.push_back("engines.json: unsupported schema_version"); return warn; }
    for (auto& e : j.value("engines", json::array())) {
        std::string id = e.value("id", "");
        auto cmd = e.value("command", std::vector<std::string>{});
        if (id.empty() || cmd.empty()) { warn.push_back("engines.json: an entry needs an id and a command"); continue; }
        if (id == "builtin") { warn.push_back("engines.json: 'builtin' is reserved"); continue; }
        reg.add(std::make_shared<ProcessEngine>(id, cmd));
    }
    return warn;
}
}  // namespace cf
