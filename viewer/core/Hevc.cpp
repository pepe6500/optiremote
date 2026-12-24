#include "Hevc.h"
#include <algorithm>

namespace viewer {
namespace {

int ceilLog2(uint32_t v) {
    int n = 0;
    while ((1u << n) < v) ++n;
    return n;
}

void skipProfileTierLevel(BitReader& r, int subLayersMinus1) {
    r.skip(88 + 8);
    bool profile[8]{}, level[8]{};
    for (int i = 0; i < subLayersMinus1; ++i) {
        profile[i] = r.flag();
        level[i] = r.flag();
    }
    if (subLayersMinus1 > 0) r.skip(size_t(8 - subLayersMinus1) * 2);
    for (int i = 0; i < subLayersMinus1; ++i) {
        if (profile[i]) r.skip(88);
        if (level[i]) r.skip(8);
    }
}

// 7.3.7. Returns the number of pictures in the set this one was predicted from, or -1 if the syntax is invalid.
int parseRefPicSet(BitReader& r, const std::vector<HevcRefPicSet>& sets, size_t index, bool inSlice, HevcRefPicSet& out) {
    out = {};
    if (index != 0 && r.flag()) {
        const uint32_t deltaIdx = inSlice ? r.ue() + 1 : 1;
        if (deltaIdx > index) return -1;
        const HevcRefPicSet& ref = sets[index - deltaIdx];
        const int sign = r.flag() ? -1 : 1;
        const int deltaRps = sign * int(r.ue() + 1);
        const int refCount = ref.count();
        bool used[17]{}, useDelta[17]{};
        for (int j = 0; j <= refCount; ++j) {
            used[j] = r.flag();
            useDelta[j] = used[j] ? true : r.flag();
        }
        std::vector<std::pair<int32_t, bool>> neg, pos;
        auto add = [&](int32_t delta, int j) {
            if (!useDelta[j]) return;
            if (delta < 0) neg.push_back({delta, used[j]});
            else if (delta > 0) pos.push_back({delta, used[j]});
        };
        for (int j = 0; j < refCount; ++j) add(ref.delta[size_t(j)] + deltaRps, j);
        add(deltaRps, refCount);
        std::sort(neg.begin(), neg.end(), [](auto& a, auto& b) { return a.first > b.first; });
        std::sort(pos.begin(), pos.end(), [](auto& a, auto& b) { return a.first < b.first; });
        if (neg.size() + pos.size() > 16) return -1;
        out.negatives = int(neg.size());
        out.positives = int(pos.size());
        size_t n = 0;
        for (auto& list : {neg, pos})
            for (auto& [delta, use] : list) {
                out.delta[n] = delta;
                out.used[n++] = use;
            }
        return refCount;
    }
    const uint32_t negatives = r.ue(), positives = r.ue();
    if (negatives > 16 || positives > 16 || negatives + positives > 16) return -1;
    out.negatives = int(negatives);
    out.positives = int(positives);
    int32_t poc = 0;
    for (uint32_t i = 0; i < negatives; ++i) {
        poc -= int32_t(r.ue() + 1);
        out.delta[i] = poc;
        out.used[i] = r.flag();
    }
    poc = 0;
    for (uint32_t i = negatives; i < negatives + positives; ++i) {
        poc += int32_t(r.ue() + 1);
        out.delta[i] = poc;
        out.used[i] = r.flag();
    }
    return 0;
}

} // namespace

ParseResult HevcStream::unsupported(const char* what) {
    error_ = what;
    return ParseResult::Unsupported;
}

bool HevcStream::parseSps(const Nal& nal) {
    BitReader r(nal, 2);
    HevcSps s;
    r.skip(4);
    const int subLayers = int(r.bits(3));
    r.skip(1);
    skipProfileTierLevel(r, subLayers);
    const uint32_t id = r.ue();
    s.chromaFormat = int(r.ue());
    if (s.chromaFormat == 3) s.separateColourPlane = r.flag();
    s.width = int(r.ue());
    s.height = int(r.ue());
    if (r.flag()) {
        const int unitX = s.chromaFormat == 1 || s.chromaFormat == 2 ? 2 : 1, unitY = s.chromaFormat == 1 ? 2 : 1;
        s.cropLeft = int(r.ue()) * unitX;
        s.cropRight = int(r.ue()) * unitX;
        s.cropTop = int(r.ue()) * unitY;
        s.cropBottom = int(r.ue()) * unitY;
    }
    s.bitDepthLuma = 8 + int(r.ue());
    s.bitDepthChroma = 8 + int(r.ue());
    s.log2MaxPocLsb = 4 + int(r.ue());
    const bool ordering = r.flag();
    for (int i = ordering ? 0 : subLayers; i <= subLayers; ++i) {
        s.maxDecPicBufferingMinus1 = int(r.ue());
        s.reorderPics = int(r.ue());
        r.ue();
    }
    s.log2MinCbMinus3 = int(r.ue());
    s.log2DiffCb = int(r.ue());
    s.log2MinTbMinus2 = int(r.ue());
    s.log2DiffTb = int(r.ue());
    s.depthInter = int(r.ue());
    s.depthIntra = int(r.ue());
    if (r.flag()) {
        error_ = "HEVC scaling lists are not supported";
        return false;
    }
    s.amp = r.flag();
    s.sao = r.flag();
    s.pcm = r.flag();
    if (s.pcm) {
        s.pcmLumaMinus1 = int(r.bits(4));
        s.pcmChromaMinus1 = int(r.bits(4));
        s.log2MinPcmMinus3 = int(r.ue());
        s.log2DiffPcm = int(r.ue());
        s.pcmLoopFilterDisabled = r.flag();
    }
    const uint32_t sets = r.ue();
    if (!r.ok() || sets > 64) {
        error_ = "broken HEVC sequence parameters";
        return false;
    }
    for (uint32_t i = 0; i < sets; ++i) {
        HevcRefPicSet set;
        if (parseRefPicSet(r, s.refPicSets, i, false, set) < 0) {
            error_ = "broken HEVC reference sets";
            return false;
        }
        s.refPicSets.push_back(set);
    }
    s.longTermPresent = r.flag();
    if (s.longTermPresent) {
        const uint32_t count = r.ue();
        for (uint32_t i = 0; i < count && i < 33; ++i) {
            const uint32_t lsb = r.bits(s.log2MaxPocLsb);
            s.longTermSps.push_back({lsb, r.flag()});
        }
    }
    s.temporalMvp = r.flag();
    s.strongIntra = r.flag();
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
    if (!r.ok() || id > 15 || s.width <= 0 || s.height <= 0 || s.width > 8192 || s.height > 8192 ||
        s.log2MaxPocLsb > 16 || s.cropLeft + s.cropRight >= s.width || s.cropTop + s.cropBottom >= s.height) {
        error_ = "broken HEVC sequence parameters";
        return false;
    }
    sps_[int(id)] = std::move(s);
    return true;
}

bool HevcStream::parsePps(const Nal& nal) {
    BitReader r(nal, 2);
    HevcPps p;
    const uint32_t id = r.ue();
    p.spsId = int(r.ue());
    p.dependentSlices = r.flag();
    p.outputFlagPresent = r.flag();
    p.extraSliceHeaderBits = int(r.bits(3));
    p.signDataHiding = r.flag();
    p.cabacInitPresent = r.flag();
    p.refIdxL0Minus1 = int(r.ue());
    p.refIdxL1Minus1 = int(r.ue());
    p.initQpMinus26 = r.se();
    p.constrainedIntra = r.flag();
    p.transformSkip = r.flag();
    p.cuQpDelta = r.flag();
    if (p.cuQpDelta) p.diffCuQpDeltaDepth = int(r.ue());
    p.cbQpOffset = r.se();
    p.crQpOffset = r.se();
    p.sliceChromaQpOffsets = r.flag();
    p.weightedPred = r.flag();
    p.weightedBipred = r.flag();
    p.transquantBypass = r.flag();
    p.tiles = r.flag();
    p.entropySync = r.flag();
    if (p.tiles) {
        p.tileColumnsMinus1 = int(r.ue());
        p.tileRowsMinus1 = int(r.ue());
        p.uniformSpacing = r.flag();
        if (p.tileColumnsMinus1 > 19 || p.tileRowsMinus1 > 21) {
            error_ = "broken HEVC tile layout";
            return false;
        }
        if (!p.uniformSpacing) {
            for (int i = 0; i < p.tileColumnsMinus1; ++i) p.columnWidthMinus1[size_t(i)] = uint16_t(r.ue());
            for (int i = 0; i < p.tileRowsMinus1; ++i) p.rowHeightMinus1[size_t(i)] = uint16_t(r.ue());
        }
        p.loopFilterAcrossTiles = r.flag();
    }
    p.loopFilterAcrossSlices = r.flag();
    if (r.flag()) {
        p.deblockingOverride = r.flag();
        p.deblockingDisabled = r.flag();
        if (!p.deblockingDisabled) {
            p.betaOffsetDiv2 = r.se();
            p.tcOffsetDiv2 = r.se();
        }
    }
    if (r.flag()) {
        error_ = "HEVC scaling lists are not supported";
        return false;
    }
    p.listsModification = r.flag();
    p.log2ParallelMergeMinus2 = int(r.ue());
    p.sliceHeaderExtension = r.flag();
    if (!r.ok() || id > 63) {
        error_ = "broken HEVC picture parameters";
        return false;
    }
    pps_[int(id)] = p;
    return true;
}

ParseResult HevcStream::parseFirstSlice(const Nal& nal, HevcPicture& out, uint32_t pinned) {
    const int type = (nal.data[0] >> 1) & 0x3f;
    const int temporalId = (nal.data[1] & 7) - 1;
    out.irap = type >= 16 && type <= 23;
    out.idr = type == 19 || type == 20;
    // Every IRAP picture after a gap restarts the stream, so RASL pictures that depend on earlier ones never matter.
    if (!started_ && !out.irap) return ParseResult::NeedKeyframe;

    BitReader r(nal, 2);
    r.skip(1);
    if (out.irap) r.skip(1);
    const auto pps = pps_.find(int(r.ue()));
    if (pps == pps_.end()) return ParseResult::NeedKeyframe;
    const auto spsIt = sps_.find(pps->second.spsId);
    if (spsIt == sps_.end()) return ParseResult::NeedKeyframe;
    const HevcSps& sps = spsIt->second;
    out.sps = &sps;
    out.pps = &pps->second;
    r.skip(size_t(out.pps->extraSliceHeaderBits));
    out.intra = r.ue() == 2;
    if (out.pps->outputFlagPresent) r.skip(1);
    if (sps.separateColourPlane) r.skip(2);

    struct LongTerm {
        int32_t poc;
        bool msb, used;
    };
    std::vector<LongTerm> longTerm;
    HevcRefPicSet set;
    const int32_t maxLsb = 1 << sps.log2MaxPocLsb;
    if (out.idr) {
        out.poc = 0;
    } else {
        const int32_t lsb = int32_t(r.bits(sps.log2MaxPocLsb));
        int32_t msb = 0;
        if (started_ && !(type >= 16 && type <= 18)) {
            const int32_t prevLsb = prevTid0Poc_ & (maxLsb - 1), prevMsb = prevTid0Poc_ - prevLsb;
            msb = lsb < prevLsb && prevLsb - lsb >= maxLsb / 2   ? prevMsb + maxLsb
                  : lsb > prevLsb && lsb - prevLsb > maxLsb / 2 ? prevMsb - maxLsb
                                                                 : prevMsb;
        }
        out.poc = msb + lsb;
        if (!r.flag()) {
            const size_t before = r.position();
            const int refDeltas = parseRefPicSet(r, sps.refPicSets, sps.refPicSets.size(), true, set);
            if (refDeltas < 0) return ParseResult::NeedKeyframe;
            out.rpsRefDeltaPocs = refDeltas;
            out.rpsBits = int(r.position() - before);
        } else {
            const size_t index = sps.refPicSets.size() > 1 ? r.bits(ceilLog2(uint32_t(sps.refPicSets.size()))) : 0;
            if (index >= sps.refPicSets.size()) return ParseResult::NeedKeyframe;
            set = sps.refPicSets[index];
        }
        if (sps.longTermPresent) {
            const uint32_t fromSps = sps.longTermSps.empty() ? 0 : r.ue();
            const uint32_t total = fromSps + r.ue();
            uint32_t cycle = 0;
            for (uint32_t i = 0; i < total && i < 32 && r.ok(); ++i) {
                LongTerm lt{};
                if (i < fromSps) {
                    const size_t index = sps.longTermSps.size() > 1 ? r.bits(ceilLog2(uint32_t(sps.longTermSps.size()))) : 0;
                    if (index >= sps.longTermSps.size()) return ParseResult::NeedKeyframe;
                    lt = {int32_t(sps.longTermSps[index].first), false, sps.longTermSps[index].second};
                } else {
                    lt.poc = int32_t(r.bits(sps.log2MaxPocLsb));
                    lt.used = r.flag();
                }
                if (i == 0 || i == fromSps) cycle = 0;
                lt.msb = r.flag();
                if (lt.msb) {
                    cycle += r.ue();
                    lt.poc += out.poc - int32_t(cycle) * maxLsb - lsb;
                }
                longTerm.push_back(lt);
            }
        }
    }
    if (!r.ok()) return ParseResult::NeedKeyframe;
    if (sps.chromaFormat != 1 || sps.bitDepthLuma != sps.bitDepthChroma || sps.bitDepthLuma > 10)
        return unsupported("HEVC format is not 4:2:0 8 or 10 bit");

    std::vector<Stored> kept;
    if (!out.irap || (started_ && type == 21)) {
        auto take = [&](auto match, bool isLong) {
            const auto it = std::find_if(dpb_.begin(), dpb_.end(), match);
            if (it == dpb_.end()) return -1;
            it->longTerm = isLong;
            kept.push_back(*it);
            return int(kept.size()) - 1;
        };
        for (auto& lt : longTerm) {
            const int32_t mask = lt.msb ? -1 : maxLsb - 1;
            const int index = take([&](const Stored& s) { return (s.poc & mask) == (lt.poc & mask); }, true);
            if (lt.used) {
                if (index < 0) return ParseResult::NeedKeyframe;
                out.ltCurr.push_back(index);
            }
        }
        for (int i = 0; i < set.count(); ++i) {
            const int32_t poc = out.poc + set.delta[size_t(i)];
            const int index = take([&](const Stored& s) { return !s.longTerm && s.poc == poc; }, false);
            if (!set.used[size_t(i)]) continue;
            if (index < 0) return ParseResult::NeedKeyframe;
            (i < set.negatives ? out.stBefore : out.stAfter).push_back(index);
        }
    }
    if (kept.size() > 15 || out.stBefore.size() > 8 || out.stAfter.size() > 8 || out.ltCurr.size() > 8)
        return ParseResult::NeedKeyframe;
    uint32_t busy = pinned;
    for (auto& s : kept) {
        busy |= 1u << s.surface;
        out.refs.push_back({s.surface, s.poc, s.longTerm});
    }
    for (int i = 0; i < surfaces_ && out.surface < 0; ++i)
        if (!(busy & (1u << i))) out.surface = i;
    if (out.surface < 0) return ParseResult::NeedKeyframe;
    dpb_ = std::move(kept);
    dpb_.push_back({out.surface, out.poc, false});
    // Leading pictures and sub-layer non-reference pictures (even types below 15) do not anchor later picture numbers.
    if (temporalId == 0 && !(type >= 6 && type <= 9) && !(type < 15 && type % 2 == 0)) prevTid0Poc_ = out.poc;
    started_ = true;
    return ParseResult::Picture;
}

ParseResult HevcStream::parse(const uint8_t* annexB, size_t size, HevcPicture& out, uint32_t pinned) {
    out = {};
    ParseResult result = ParseResult::Nothing;
    for (const Nal& nal : splitAnnexB(annexB, size)) {
        if (nal.size < 3) continue;
        const int type = (nal.data[0] >> 1) & 0x3f;
        if (type == 33) {
            if (!parseSps(nal)) return ParseResult::Unsupported;
        } else if (type == 34) {
            if (!parsePps(nal)) return ParseResult::Unsupported;
        } else if (type <= 21) {
            const bool first = (nal.data[2] & 0x80) != 0;
            if (first) {
                // Two pictures in one access unit would mean the packets were put together wrongly.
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
