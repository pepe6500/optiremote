#include "Bits.h"

namespace viewer {

std::vector<Nal> splitAnnexB(const uint8_t* data, size_t size) {
    std::vector<Nal> nals;
    size_t start = size;
    size_t i = 0;
    auto close = [&](size_t end) {
        while (end > start && data[end - 1] == 0) --end;
        if (end > start) nals.push_back({data + start, end - start});
    };
    while (i + 3 <= size) {
        if (data[i + 2] > 1) {
            i += 3;
        } else if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            if (start < size) close(i);
            i += 3;
            start = i;
        } else {
            ++i;
        }
    }
    if (start < size) close(size);
    return nals;
}

BitReader::BitReader(const Nal& nal, size_t headerBytes, size_t maxBytes) {
    int zeros = 0;
    for (size_t i = headerBytes; i < nal.size; ++i) {
        if (rbsp_.size() >= maxBytes) {
            truncated_ = true;
            break;
        }
        const uint8_t b = nal.data[i];
        if (zeros >= 2 && b == 3) {
            zeros = 0;
            continue;
        }
        zeros = b == 0 ? zeros + 1 : 0;
        rbsp_.push_back(b);
    }
}

uint32_t BitReader::bits(int count) {
    uint32_t value = 0;
    for (int i = 0; i < count; ++i, ++pos_) {
        const size_t byte = pos_ >> 3;
        value <<= 1;
        if (byte < rbsp_.size()) value |= (rbsp_[byte] >> (7 - (pos_ & 7))) & 1u;
        else ok_ = false;
    }
    return value;
}

uint32_t BitReader::ue() {
    int zeros = 0;
    while (ok_ && zeros < 32 && !flag()) ++zeros;
    if (!ok_ || zeros >= 32) {
        ok_ = false;
        return 0;
    }
    return zeros ? ((1u << zeros) - 1u) + bits(zeros) : 0u;
}

int32_t BitReader::se() {
    const uint32_t v = ue();
    return (v & 1u) ? int32_t((v + 1u) >> 1) : -int32_t(v >> 1);
}

bool BitReader::moreData() const {
    if (truncated_) return true;
    size_t last = rbsp_.size();
    while (last > 0 && rbsp_[last - 1] == 0) --last;
    if (last == 0) return false;
    int low = 0;
    while (!((rbsp_[last - 1] >> low) & 1)) ++low;
    return pos_ < (last - 1) * 8 + size_t(7 - low);
}

} // namespace viewer
