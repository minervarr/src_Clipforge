#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace cf {
class Sha256 {
public:
    Sha256();
    void update(const void* data, size_t len);
    std::string hex();   // finalizes; do not update afterwards
private:
    void block(const uint8_t* p);
    uint32_t h_[8];
    uint8_t buf_[64];
    size_t fill_ = 0;
    uint64_t total_ = 0;
};
std::string sha256Hex(const void* data, size_t len);
std::string sha256File(const std::string& path);   // empty on read error
}  // namespace cf
