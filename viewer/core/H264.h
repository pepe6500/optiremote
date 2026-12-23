#pragma once
#include "Bits.h"
#include "Hevc.h"
#include <array>
#include <map>
#include <string>

namespace viewer {

struct H264Sps {
    int profile = 0, bitDepthLuma = 8, bitDepthChroma = 8, chromaFormat = 1;
    int log2MaxFrameNum = 4, pocType = 0, log2MaxPocLsb = 4;
    bool deltaPicOrderAlwaysZero = false;
    int offsetNonRef = 0, offsetTopToBottom = 0;
    std::vector<int32_t> offsetsRefFrame;
    int maxRefFrames = 0, widthMbs = 0, heightMbs = 0;
    bool direct8x8 = false, fullRange = false;
    int cropLeft = 0, cropRight = 0, cropTop = 0, cropBottom = 0, matrix = 2;
};

struct H264Pps {
    int spsId = 0;
    bool cabac = false, picOrderPresent = false, weightedPred = false;
    int refIdxL0Minus1 = 0, refIdxL1Minus1 = 0, weightedBipred = 0;
    int initQpMinus26 = 0, initQsMinus26 = 0, chromaQpOffset = 0, secondChromaQpOffset = 0;
    bool deblockingControl = false, constrainedIntra = false, redundantPicCnt = false, transform8x8 = false;
};

struct H264Picture {
    const H264Sps* sps = nullptr;
    const H264Pps* pps = nullptr;
    std::vector<Nal> slices;
    int surface = -1;
    int frameNum = 0;
    int32_t poc[2]{};
    bool idr = false, intra = false, reference = false;
    struct Ref {
        int surface = -1;
        int frameNum = 0; // long-term frame index when longTerm
        int32_t poc[2]{};
        bool longTerm = false;
    };
    std::vector<Ref> refs;
};

// Tracks parameter sets and reference frames of a progressive H.264 stream without reordering.
class H264Stream {
public:
    explicit H264Stream(int surfaces) : surfaces_(surfaces) {}
    ParseResult parse(const uint8_t* annexB, size_t size, H264Picture& out, uint32_t pinnedSurfaces = 0);
    const std::string& error() const { return error_; }

private:
    struct Marking {
        uint32_t op = 0, a = 0, b = 0;
    };
    bool parseSps(const Nal&);
    bool parsePps(const Nal&);
    ParseResult parseFirstSlice(const Nal&, H264Picture&, uint32_t pinned);
    void mark(const H264Picture&, const std::vector<Marking>&, bool adaptive, bool longTermIdr);
    ParseResult unsupported(const char* what);

    int surfaces_;
    std::map<int, H264Sps> sps_;
    std::map<int, H264Pps> pps_;
    std::vector<H264Picture::Ref> dpb_;
    int prevFrameNum_ = 0, prevRefFrameNum_ = 0;
    int32_t prevPocMsb_ = 0, prevPocLsb_ = 0, prevFrameNumOffset_ = 0;
    bool prevReset_ = false, started_ = false;
    std::string error_;
};

} // namespace viewer
