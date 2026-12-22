#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Read-only ZIP reader over an in-memory buffer (store + deflate, ZIP64). Throws std::runtime_error.
class ZipArchive {
public:
    struct Entry {
        std::string name;
        uint64_t compSize = 0, size = 0, localOffset = 0;
        uint16_t method = 0;
    };

    ZipArchive(const uint8_t* data, size_t size);
    const std::vector<Entry>& entries() const { return entries_; }
    // Case-insensitive; a leading '/' is ignored.
    const Entry* find(std::string_view name) const;
    std::vector<uint8_t> read(const Entry& e, uint64_t maxSize = 2ull << 30) const;

private:
    const uint8_t* data_;
    size_t size_;
    std::vector<Entry> entries_;
};

// Throws when the output would pass maxSize, whatever size the archive claims (zip bombs).
std::vector<uint8_t> Inflate(const uint8_t* src, size_t n, size_t expectedSize, size_t maxSize);
