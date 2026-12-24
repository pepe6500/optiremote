#include "H264.h"
#include <algorithm>

namespace viewer {

ParseResult H264Stream::unsupported(const char* what) {
    error_ = what;
    return ParseResult::Unsupported;
}

bool H264Stream::parseSps(const Nal& nal) {
    BitReader r(nal, 1);
    H264Sps s;
    s.profile = int(r.bits(8));
    r.skip(16);
    const uint32_t id = r.ue();
    const int p = s.profile;
    if (p == 100 || p == 110 || p == 122 || p == 244 || p == 44 || p == 83 || p == 86 || p == 118 || p == 128) {
        s.chromaFormat = int(r.ue());
        if (s.chromaFormat == 3) r.skip(1);
        s.bitDepthLuma = 8 + int(r.ue());
        s.bitDepthChroma = 8 + int(r.ue());
        r.skip(1);
        if (r.flag()) {
            error_ = "H.264 scaling lists are not supported";
            return false;
        }
    }
    s.log2MaxFrameNum = 4 + int(r.ue());
    s.pocType = int(r.ue());
    if (s.pocType == 0) {
        s.log2MaxPocLsb = 4 + int(r.ue());
    } else if (s.pocType == 1) {
        s.deltaPicOrderAlwaysZero = r.flag();
        s.offsetNonRef = r.se();
        s.offsetTopToBottom = r.se();
        const uint32_t count = r.ue();
        for (uint32_t i = 0; i < count && i < 255; ++i) s.offsetsRefFrame.push_back(r.se());
    }
    s.maxRefFrames = int(r.ue());
    r.skip(1);
    s.widthMbs = int(r.ue()) + 1;
    s.heightMbs = int(r.ue()) + 1;
    if (!r.flag()) {
        error_ = "interlaced H.264 is not supported";
        return false;
    }
    s.direct8x8 = r.flag();
    if (r.flag()) {
        s.cropLeft = int(r.ue()) * 2;
        s.cropRight = int(r.ue()) * 2;
        s.cropTop = int(r.ue()) * 2;
        s.cropBottom = int(r.ue()) * 2;
    }
    if (r.flag()) {
        if (r.flag() && r.bits(8) == 255) r.skip(32);
        if (r.flag()) r.skip(1);
        if (r.flag()) {
            r.skip(3);
            s.fullRange = r.flag();
            if (r.flag()) {
                r.skip(16);
                s.matrix = int(r.bits(8));
            }
        }
    }
    if (!r.ok() || id > 31 || s.chromaFormat != 1 || s.bitDepthLuma != 8 || s.bitDepthChroma != 8 || s.pocType > 2 ||
        s.widthMbs > 512 || s.heightMbs > 512 || s.maxRefFrames > 16 || s.log2MaxFrameNum > 16 || s.log2MaxPocLsb > 16 ||
        s.cropLeft + s.cropRight >= s.widthMbs * 16 || s.cropTop + s.cropBottom >= s.heightMbs * 16) {
        error_ = "unsupported H.264 sequence parameters";
        return false;
    }
    sps_[int(id)] = std::move(s);
    return true;
}

bool H264Stream::parsePps(const Nal& nal) {
    BitReader r(nal, 1);
    H264Pps p;
    const uint32_t id = r.ue();
    p.spsId = int(r.ue());
    p.cabac = r.flag();
    p.picOrderPresent = r.flag();
    if (r.ue() != 0) {
        error_ = "H.264 slice groups are not supported";
        return false;
    }
    p.refIdxL0Minus1 = int(r.ue());
    p.refIdxL1Minus1 = int(r.ue());
    p.weightedPred = r.flag();
    p.weightedBipred = int(r.bits(2));
    p.initQpMinus26 = r.se();
    p.initQsMinus26 = r.se();
    p.chromaQpOffset = p.secondChromaQpOffset = r.se();
    p.deblockingControl = r.flag();
    p.constrainedIntra = r.flag();
    p.redundantPicCnt = r.flag();
    if (r.moreData()) {
        p.transform8x8 = r.flag();
        if (r.flag()) {
            error_ = "H.264 scaling lists are not supported";
            return false;
        }
        p.secondChromaQpOffset = r.se();
    }
    if (!r.ok() || id > 255 || p.spsId > 31) {
        error_ = "broken H.264 picture parameters";
        return false;
    }
    pps_[int(id)] = p;
    return true;
}

ParseResult H264Stream::parseFirstSlice(const Nal& nal, H264Picture& out, uint32_t pinned) {
    const int refIdc = (nal.data[0] >> 5) & 3;
    out.idr = (nal.data[0] & 0x1f) == 5;
    out.reference = refIdc != 0;
    if (!started_ && !out.idr) return ParseResult::NeedKeyframe;

    BitReader r(nal, 1);
    r.ue();
    const uint32_t sliceType = r.ue() % 5;
    const auto pps = pps_.find(int(r.ue()));
    if (pps == pps_.end()) return ParseResult::NeedKeyframe;
    const auto spsIt = sps_.find(pps->second.spsId);
    if (spsIt == sps_.end()) return ParseResult::NeedKeyframe;
    const H264Sps& sps = spsIt->second;
    out.sps = &sps;
    out.pps = &pps->second;
    const bool isB = sliceType == 1, isIntra = sliceType == 2 || sliceType == 4;
    out.intra = isIntra;
    out.frameNum = int(r.bits(sps.log2MaxFrameNum));
    if (out.idr) r.ue();

    const int maxFrameNum = 1 << sps.log2MaxFrameNum;
    if (!out.idr) {
        // A skipped frame number means a lost picture, or one the encoder never sent. Either way a reference may be missing.
        const int expected = (prevRefFrameNum_ + 1) % maxFrameNum;
        if (out.frameNum != prevRefFrameNum_ && out.frameNum != expected) return ParseResult::NeedKeyframe;
    }
    int32_t frameNumOffset = 0;
    if (!out.idr && !prevReset_) frameNumOffset = prevFrameNumOffset_ + (prevFrameNum_ > out.frameNum ? maxFrameNum : 0);
    int32_t pocMsb = 0, pocLsb = 0;
    if (sps.pocType == 0) {
        const int32_t maxLsb = 1 << sps.log2MaxPocLsb;
        pocLsb = int32_t(r.bits(sps.log2MaxPocLsb));
        const int32_t deltaBottom = out.pps->picOrderPresent ? r.se() : 0;
        if (!out.idr) {
            pocMsb = pocLsb < prevPocLsb_ && prevPocLsb_ - pocLsb >= maxLsb / 2   ? prevPocMsb_ + maxLsb
                     : pocLsb > prevPocLsb_ && pocLsb - prevPocLsb_ > maxLsb / 2 ? prevPocMsb_ - maxLsb
                                                                                   : prevPocMsb_;
        }
        out.poc[0] = pocMsb + pocLsb;
        out.poc[1] = out.poc[0] + deltaBottom;
    } else if (sps.pocType == 1) {
        int32_t delta[2]{};
        if (!sps.deltaPicOrderAlwaysZero) {
            delta[0] = r.se();
            if (out.pps->picOrderPresent) delta[1] = r.se();
        }
        const int32_t cycle = int32_t(sps.offsetsRefFrame.size());
        int32_t absFrameNum = cycle ? frameNumOffset + out.frameNum : 0;
        if (!out.reference && absFrameNum > 0) --absFrameNum;
        int32_t expected = 0, sum = 0;
        for (int32_t o : sps.offsetsRefFrame) sum += o;
        if (absFrameNum > 0) {
            expected = (absFrameNum - 1) / cycle * sum;
            for (int32_t i = 0; i <= (absFrameNum - 1) % cycle; ++i) expected += sps.offsetsRefFrame[size_t(i)];
        }
        if (!out.reference) expected += sps.offsetNonRef;
        out.poc[0] = expected + delta[0];
        out.poc[1] = out.poc[0] + sps.offsetTopToBottom + delta[1];
    } else {
        out.poc[0] = out.poc[1] = out.idr ? 0 : 2 * (frameNumOffset + out.frameNum) - (out.reference ? 0 : 1);
    }
    if (out.pps->redundantPicCnt && r.ue() != 0) return ParseResult::Nothing;
    if (isB) r.skip(1);
    uint32_t active[2] = {uint32_t(out.pps->refIdxL0Minus1) + 1, uint32_t(out.pps->refIdxL1Minus1) + 1};
    if (!isIntra && r.flag()) {
        active[0] = r.ue() + 1;
        if (isB) active[1] = r.ue() + 1;
    }
    for (int list = 0; list < (isIntra ? 0 : isB ? 2 : 1); ++list) {
        if (!r.flag()) continue;
        for (int i = 0; i < 66 && r.ok(); ++i) {
            if (r.ue() == 3) break;
            r.ue();
        }
    }
    if ((out.pps->weightedPred && sliceType % 3 == 0) || (out.pps->weightedBipred == 1 && isB)) {
        r.ue();
        r.ue();
        for (int list = 0; list < (isB ? 2 : 1); ++list)
            for (uint32_t i = 0; i < active[list] && i < 32; ++i)
                for (int values : {2, 4})
                    if (r.flag())
                        for (int v = 0; v < values; ++v) r.se();
    }
    std::vector<Marking> marking;
    bool adaptive = false, longTermIdr = false;
    if (out.reference) {
        if (out.idr) {
            r.skip(1);
            longTermIdr = r.flag();
        } else if ((adaptive = r.flag())) {
            for (int i = 0; i < 66 && r.ok(); ++i) {
                Marking m{r.ue()};
                if (m.op == 0) break;
                if (m.op != 5) m.a = r.ue();
                if (m.op == 3) m.b = r.ue();
                marking.push_back(m);
            }
        }
    }
    if (!r.ok()) return ParseResult::NeedKeyframe;

    if (out.idr) dpb_.clear();
    if (!isIntra && dpb_.empty()) return ParseResult::NeedKeyframe;
    out.refs = dpb_;
    uint32_t busy = pinned;
    for (auto& ref : dpb_) busy |= 1u << ref.surface;
    for (int i = 0; i < surfaces_ && out.surface < 0; ++i)
        if (!(busy & (1u << i))) out.surface = i;
    if (out.surface < 0) return ParseResult::NeedKeyframe;

    const bool reset = std::any_of(marking.begin(), marking.end(), [](auto& m) { return m.op == 5; });
    prevReset_ = reset;
    prevFrameNum_ = reset ? 0 : out.frameNum;
    prevFrameNumOffset_ = reset ? 0 : frameNumOffset;
    if (out.reference) {
        mark(out, marking, adaptive, longTermIdr);
        prevRefFrameNum_ = reset ? 0 : out.frameNum;
        prevPocMsb_ = reset ? 0 : pocMsb;
        prevPocLsb_ = reset ? out.poc[0] - std::min(out.poc[0], out.poc[1]) : pocLsb;
    }
    started_ = true;
    return ParseResult::Picture;
}

void H264Stream::mark(const H264Picture& pic, const std::vector<Marking>& marking, bool adaptive, bool longTermIdr) {
    const int maxFrameNum = 1 << pic.sps->log2MaxFrameNum;
    auto picNum = [&](const H264Picture::Ref& ref) {
        return ref.frameNum > pic.frameNum ? ref.frameNum - maxFrameNum : ref.frameNum;
    };
    H264Picture::Ref current{pic.surface, pic.frameNum, {pic.poc[0], pic.poc[1]}, longTermIdr};
    if (longTermIdr) current.frameNum = 0;
    if (adaptive) {
        for (const Marking& m : marking) {
            auto drop = [&](auto match) { dpb_.erase(std::remove_if(dpb_.begin(), dpb_.end(), match), dpb_.end()); };
            const int target = pic.frameNum - int(m.a) - 1;
            switch (m.op) {
            case 1: drop([&](auto& ref) { return !ref.longTerm && picNum(ref) == target; }); break;
            case 2: drop([&](auto& ref) { return ref.longTerm && ref.frameNum == int(m.a); }); break;
            case 3:
                drop([&](auto& ref) { return ref.longTerm && ref.frameNum == int(m.b); });
                for (auto& ref : dpb_)
                    if (!ref.longTerm && picNum(ref) == target) {
                        ref.longTerm = true;
                        ref.frameNum = int(m.b);
                        break;
                    }
                break;
            case 4: drop([&](auto& ref) { return ref.longTerm && ref.frameNum >= int(m.a); }); break;
            case 5:
                dpb_.clear();
                current.frameNum = 0;
                current.poc[0] -= std::min(pic.poc[0], pic.poc[1]);
                current.poc[1] -= std::min(pic.poc[0], pic.poc[1]);
                break;
            case 6:
                drop([&](auto& ref) { return ref.longTerm && ref.frameNum == int(m.a); });
                current.longTerm = true;
                current.frameNum = int(m.a);
                break;
            }
        }
    }
    const size_t limit = size_t(std::max(pic.sps->maxRefFrames, 1));
    while (dpb_.size() >= limit) {
        auto oldest = dpb_.end();
        for (auto it = dpb_.begin(); it != dpb_.end(); ++it)
            if (!it->longTerm && (oldest == dpb_.end() || picNum(*it) < picNum(*oldest))) oldest = it;
        dpb_.erase(oldest == dpb_.end() ? dpb_.begin() : oldest);
    }
    dpb_.push_back(current);
}

ParseResult H264Stream::parse(const uint8_t* annexB, size_t size, H264Picture& out, uint32_t pinned) {
    out = {};
    ParseResult result = ParseResult::Nothing;
    for (const Nal& nal : splitAnnexB(annexB, size)) {
        if (nal.size < 2) continue;
        const int type = nal.data[0] & 0x1f;
        if (type == 7) {
            if (!parseSps(nal)) return ParseResult::Unsupported;
        } else if (type == 8) {
            if (!parsePps(nal)) return ParseResult::Unsupported;
        } else if (type == 1 || type == 5) {
            const bool first = (nal.data[1] & 0x80) != 0; // first_mb_in_slice == 0
            if (first) {
                if (result == ParseResult::Picture) return ParseResult::NeedKeyframe;
                result = parseFirstSlice(nal, out, pinned);
                if (result != ParseResult::Picture) {
                    if (result == ParseResult::NeedKeyframe) started_ = false;
                    return result;
                }
            } else if (result != ParseResult::Picture) {
                started_ = false;
                return ParseResult::NeedKeyframe;
            }
            out.slices.push_back(nal);
        }
    }
    return result;
}

} // namespace viewer
