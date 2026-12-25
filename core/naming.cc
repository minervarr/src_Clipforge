#include "naming.hh"
#include <set>

namespace cf {
static const std::set<std::string> kTokens = {"prod", "performer", "category", "id", "take", "device"};

bool validatePattern(const std::string& p, std::string* err) {
    bool hasId = false, hasTake = false;
    for (size_t i = 0; i < p.size(); ++i) {
        if (p[i] == '}') { if (err) *err = "unbalanced '}'"; return false; }
        if (p[i] != '{') continue;
        size_t e = p.find('}', i);
        if (e == std::string::npos) { if (err) *err = "unclosed '{'"; return false; }
        std::string t = p.substr(i + 1, e - i - 1);
        if (!kTokens.count(t)) { if (err) *err = "unknown token {" + t + "}"; return false; }
        hasId |= t == "id"; hasTake |= t == "take";
        i = e;
    }
    if (!hasId || !hasTake) { if (err) *err = "pattern needs both {id} and {take}"; return false; }
    return true;
}

std::string sanitize(const std::string& s) {
    std::string o;
    for (unsigned char c : s)
        o.push_back((std::isalnum(c) || c == '.' || c == '_' || c == '-') ? (char)c : '_');
    if (o.empty() || o == "." || o == "..") o = "_";
    return o;
}

std::string formatName(const std::string& p, const std::map<std::string, std::string>& tok) {
    std::string out;
    for (size_t i = 0; i < p.size(); ++i) {
        if (p[i] != '{') { out.push_back(p[i]); continue; }
        size_t e = p.find('}', i);
        if (e == std::string::npos) break;
        std::string t = p.substr(i + 1, e - i - 1);
        auto it = tok.find(t);
        std::string v = it == tok.end() ? "" : it->second;
        if (t == "take" && v.size() < 2) v = std::string(2 - v.size(), '0') + v;
        out += sanitize(v);
        i = e;
    }
    return out;
}
}  // namespace cf
