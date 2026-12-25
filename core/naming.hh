#pragma once
#include <map>
#include <string>
#include <vector>

namespace cf {
// Tokens: {prod} {performer} {category} {id} {take} {device}. {take} is
// zero-padded to two digits. Returns false and fills `err` for an unknown token,
// an unbalanced brace, or a pattern with no {id} and no {take} (names would collide).
bool validatePattern(const std::string& pattern, std::string* err);
std::string formatName(const std::string& pattern, const std::map<std::string, std::string>& tokens);
// Keeps [A-Za-z0-9._-]; everything else becomes '_'. Never returns an empty string or a path separator.
std::string sanitize(const std::string& s);
}  // namespace cf
