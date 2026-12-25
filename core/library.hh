#pragma once
#include <memory>
#include <string>
#include "store.hh"
#include "template.hh"

namespace cf {
struct Library {
    std::string root, dataDir;
    std::unique_ptr<Store> store;
    // Opens (creating if needed) <root>/clipforge.db and the standard folders.
    static std::unique_ptr<Library> open(const std::string& root, const std::string& dataDir, std::string* err);
    // Profiles shipped in <dataDir>/profiles plus any the user placed in <root>/profiles; engines the build offers.
    Installed installed(const std::set<std::string>& engines) const;
};
}  // namespace cf
