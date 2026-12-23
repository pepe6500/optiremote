#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace viewer {

// One NAL unit inside an Annex B buffer, without its start code.
struct Nal {
    const uint8_t* data = nullptr;
    size_t size = 0;
};

std::vector<Nal> splitAnnexB(const uint8_t* data, size_t size);

// Reads a NAL payload with its emulation prevention bytes removed. Reading past the end returns zeros and
// clears ok(), so parsers check once at the end instead of after every field.
class BitReader {
public:
    BitReader(const Nal& nal, size_t headerBytes, size_t maxBytes = 4096);
    uint32_t bits(int count);
    bool flag() { return bits(1) != 0; }
    uint32_t ue();
    int32_t se();
    void skip(size_t count) { pos_ += count; }
    size_t position() const { return pos_; }
    bool ok() const { return ok_ && pos_ <= rbsp_.size() * 8; }
    // True while there is payload left before the closing stop bit.
    bool moreData() const;

private:
    std::vector<uint8_t> rbsp_;
    size_t pos_ = 0;
    bool ok_ = true;
    bool truncated_ = false;
};

} // namespace viewer
