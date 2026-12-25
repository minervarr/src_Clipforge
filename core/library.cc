#include "library.hh"
#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
namespace cf {
std::unique_ptr<Library> Library::open(const std::string& root, const std::string& dataDir, std::string* err) {
    std::error_code ec;
    for (const char* d : {"", "/productions", "/templates/installed", "/templates/exports", "/exports", "/watch", "/profiles"})
        fs::create_directories(root + d, ec);
    if (ec) { if (err) *err = "cannot create library folders under " + root + ": " + ec.message(); return nullptr; }
    auto lib = std::make_unique<Library>();
    lib->root = root; lib->dataDir = dataDir;
    lib->store = Store::open(root + "/clipforge.db", err);
    if (!lib->store) return nullptr;
    return lib;
}
Installed Library::installed(const std::set<std::string>& engines) const {
    Installed in; in.engines = engines;
    for (const std::string& d : {dataDir + "/profiles", root + "/profiles"}) {
        std::error_code ec;
        for (auto& e : fs::directory_iterator(d, ec))
            if (e.path().extension() == ".json") {
                std::ifstream f(e.path());
                std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                auto j = nlohmann::json::parse(text, nullptr, false);
                if (j.is_object() && j.contains("id")) { in.profiles.insert(j["id"].get<std::string>()); in.profileJson[j["id"].get<std::string>()] = text; }
            }
    }
    return in;
}
}  // namespace cf
