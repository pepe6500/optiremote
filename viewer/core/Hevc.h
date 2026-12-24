#pragma once
#include "Bits.h"
#include <array>
#include <map>
#include <string>

namespace viewer {

struct HevcRefPicSet {
    int negatives = 0;
    int positives = 0;
    std::array<int32_t, 16> delta{};
    std::array<bool, 16> used{};
    int count() const { return negatives + positives; }
};

struct HevcSps {
    int chromaFormat = 1, width = 0, height = 0;
    int cropLeft = 0, cropRight = 0, cropTop = 0, cropBottom = 0;
    int bitDepthLuma = 8, bitDepthChroma = 8, log2MaxPocLsb = 4, maxDecPicBufferingMinus1 = 0, reorderPics = 0;
    int log2MinCbMinus3 = 0, log2DiffCb = 0, log2MinTbMinus2 = 0, log2DiffTb = 0, depthInter = 0, depthIntra = 0;
    bool separateColourPlane = false, amp = false, sao = false, pcm = false, pcmLoopFilterDisabled = false;
    int pcmLumaMinus1 = 0, pcmChromaMinus1 = 0, log2MinPcmMinus3 = 0, log2DiffPcm = 0;
    std::vector<HevcRefPicSet> refPicSets;
    bool longTermPresent = false, temporalMvp = false, strongIntra = false;
    std::vector<std::pair<uint32_t, bool>> longTermSps;
    bool fullRange = false;
    int matrix = 2;
};

struct HevcPps {
    int spsId = 0;
    bool dependentSlices = false, outputFlagPresent = false, signDataHiding = false, cabacInitPresent = false;
    int extraSliceHeaderBits = 0, refIdxL0Minus1 = 0, refIdxL1Minus1 = 0, initQpMinus26 = 0;
    bool constrainedIntra = false, transformSkip = false, cuQpDelta = false, sliceChromaQpOffsets = false;
    int diffCuQpDeltaDepth = 0, cbQpOffset = 0, crQpOffset = 0;
    bool weightedPred = false, weightedBipred = false, transquantBypass = false, tiles = false, entropySync = false;
    int tileColumnsMinus1 = 0, tileRowsMinus1 = 0;
    bool uniformSpacing = true, loopFilterAcrossTiles = true, loopFilterAcrossSlices = false;
    std::array<uint16_t, 19> columnWidthMinus1{};
    std::array<uint16_t, 21> rowHeightMinus1{};
    bool deblockingOverride = false, deblockingDisabled = false, listsModification = false, sliceHeaderExtension = false;
    int betaOffsetDiv2 = 0, tcOffsetDiv2 = 0, log2ParallelMergeMinus2 = 0;
};

// What a hardware decoder needs for one picture. Surface numbers are indices into the decoder's surface pool.
struct HevcPicture {
    const HevcSps* sps = nullptr;
    const HevcPps* pps = nullptr;
    std::vector<Nal> slices;
    int surface = -1;
    int32_t poc = 0;
    bool irap = false, idr = false, intra = false;
    int rpsRefDeltaPocs = 0, rpsBits = 0;
    struct Ref {
        int surface = -1;
        int32_t poc = 0;
        bool longTerm = false;
    };
    std::vector<Ref> refs;
    std::vector<int> stBefore, stAfter, ltCurr;
};

enum class ParseResult { Picture, Nothing, NeedKeyframe, Unsupported };

// Tracks parameter sets and reference pictures of a low-delay HEVC stream. Pictures come out in decode order:
// the hosts never reorder, and waiting for a reordered picture would only add delay.
class HevcStream {
public:
    explicit HevcStream(int surfaces) : surfaces_(surfaces) {}
    ParseResult parse(const uint8_t* annexB, size_t size, HevcPicture& out, uint32_t pinnedSurfaces = 0);
    const std::string& error() const { return error_; }

private:
    bool parseSps(const Nal&);
    bool parsePps(const Nal&);
    ParseResult parseFirstSlice(const Nal&, HevcPicture&, uint32_t pinned);
    ParseResult unsupported(const char* what);

    struct Stored {
        int surface;
        int32_t poc;
        bool longTerm;
    };
    int surfaces_;
    std::map<int, HevcSps> sps_;
    std::map<int, HevcPps> pps_;
    std::vector<Stored> dpb_;
    int32_t prevTid0Poc_ = 0;
    bool started_ = false;
    std::string error_;
};

} // namespace viewer
