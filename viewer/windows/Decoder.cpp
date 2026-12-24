#include "Decoder.h"
#include <dxva.h>
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace viewer {
namespace {

const GUID& profile(Codec codec, bool tenBit) {
    if (codec == Codec::H264) return D3D11_DECODER_PROFILE_H264_VLD_NOFGT;
    return tenBit ? D3D11_DECODER_PROFILE_HEVC_VLD_MAIN10 : D3D11_DECODER_PROFILE_HEVC_VLD_MAIN;
}

template <typename Entry> Entry entry(int index, bool flag = false) {
    Entry e{};
    e.Index7Bits = UCHAR(index);
    e.AssociatedFlag = flag;
    return e;
}

} // namespace

Decoder::Decoder(ID3D11Device* device, Codec codec) : codec_(codec), device_(device) {
    device->GetImmediateContext(&context_);
    device_.As(&video_);
    context_.As(&videoContext_);
}

bool Decoder::fail(const char* what, HRESULT hr) {
    char text[160];
    snprintf(text, sizeof(text), "%s failed (0x%08lx)", what, static_cast<unsigned long>(hr));
    error_ = text;
    return false;
}

bool Decoder::supported(ID3D11Device* device, Codec codec, int width, int height) {
    ComPtr<ID3D11VideoDevice> video;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&video)))) return false;
    BOOL ok = FALSE;
    if (FAILED(video->CheckVideoDecoderFormat(&profile(codec, false), DXGI_FORMAT_NV12, &ok)) || !ok) return false;
    const D3D11_VIDEO_DECODER_DESC desc{profile(codec, false), UINT(width), UINT(height), DXGI_FORMAT_NV12};
    UINT count = 0;
    return SUCCEEDED(video->GetVideoDecoderConfigCount(&desc, &count)) && count > 0;
}

bool Decoder::configure(int width, int height, int references, bool tenBit) {
    if (!video_ || !videoContext_) return fail("ID3D11VideoDevice", E_NOINTERFACE);
    const int surfaces = std::min(references + 4, kSurfaces);
    if (decoder_ && width == width_ && height == height_ && tenBit == tenBit_ && surfaces <= int(views_.size())) return true;
    decoder_.Reset();
    views_.clear();
    texture_.Reset();
    const DXGI_FORMAT format = tenBit ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    const GUID& guid = profile(codec_, tenBit);
    const D3D11_VIDEO_DECODER_DESC desc{guid, UINT(width), UINT(height), format};
    UINT count = 0;
    HRESULT hr = video_->GetVideoDecoderConfigCount(&desc, &count);
    if (FAILED(hr) || count == 0) return fail("GetVideoDecoderConfigCount", FAILED(hr) ? hr : E_FAIL);
    // The short slice format, where the driver parses the slice headers itself.
    const UINT wantedRaw = codec_ == Codec::H264 ? 2 : 1;
    D3D11_VIDEO_DECODER_CONFIG config{};
    bool found = false;
    for (UINT i = 0; i < count && !found; ++i)
        found = SUCCEEDED(video_->GetVideoDecoderConfig(&desc, i, &config)) && config.ConfigBitstreamRaw == wantedRaw;
    if (!found) return fail("GetVideoDecoderConfig", E_NOTIMPL);
    if (FAILED(hr = video_->CreateVideoDecoder(&desc, &config, &decoder_))) return fail("CreateVideoDecoder", hr);
    // Decoders address whole coding blocks, so round the surface up to what every vendor accepts.
    const UINT align = codec_ == Codec::H264 ? 16 : 128;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = (UINT(width) + align - 1) / align * align;
    td.Height = (UINT(height) + align - 1) / align * align;
    td.MipLevels = 1;
    td.ArraySize = UINT(surfaces);
    td.Format = format;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_DECODER;
    if (FAILED(hr = device_->CreateTexture2D(&td, nullptr, &texture_))) return fail("CreateTexture2D", hr);
    for (UINT i = 0; i < td.ArraySize; ++i) {
        D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC vd{};
        vd.DecodeProfile = guid;
        vd.ViewDimension = D3D11_VDOV_DIMENSION_TEXTURE2D;
        vd.Texture2D.ArraySlice = i;
        ComPtr<ID3D11VideoDecoderOutputView> view;
        if (FAILED(hr = video_->CreateVideoDecoderOutputView(texture_.Get(), &vd, &view)))
            return fail("CreateVideoDecoderOutputView", hr);
        views_.push_back(std::move(view));
    }
    width_ = width;
    height_ = height;
    tenBit_ = tenBit;
    return true;
}

bool Decoder::begin(int surface) {
    if (surface < 0 || surface >= int(views_.size())) return fail("surface index", E_BOUNDS);
    buffers_.clear();
    HRESULT hr;
    for (int i = 0; (hr = videoContext_->DecoderBeginFrame(decoder_.Get(), views_[size_t(surface)].Get(), 0, nullptr)) == E_PENDING && i < 100; ++i)
        Sleep(1);
    return SUCCEEDED(hr) || fail("DecoderBeginFrame", hr);
}

bool Decoder::put(D3D11_VIDEO_DECODER_BUFFER_TYPE type, const void* data, size_t size) {
    void* target = nullptr;
    UINT capacity = 0;
    const HRESULT hr = videoContext_->GetDecoderBuffer(decoder_.Get(), type, &capacity, &target);
    if (FAILED(hr)) return fail("GetDecoderBuffer", hr);
    const bool fits = size <= capacity;
    if (fits) std::memcpy(target, data, size);
    videoContext_->ReleaseDecoderBuffer(decoder_.Get(), type);
    if (!fits) return fail("GetDecoderBuffer size", E_NOT_SUFFICIENT_BUFFER);
    D3D11_VIDEO_DECODER_BUFFER_DESC desc{};
    desc.BufferType = type;
    desc.DataSize = UINT(size);
    buffers_.push_back(desc);
    return true;
}

bool Decoder::putSlices(const std::vector<Nal>& slices) {
    static_assert(sizeof(DXVA_Slice_HEVC_Short) == sizeof(DXVA_Slice_H264_Short));
    void* target = nullptr;
    UINT capacity = 0;
    const HRESULT hr = videoContext_->GetDecoderBuffer(decoder_.Get(), D3D11_VIDEO_DECODER_BUFFER_BITSTREAM, &capacity, &target);
    if (FAILED(hr)) return fail("GetDecoderBuffer", hr);
    auto* out = static_cast<uint8_t*>(target);
    std::vector<DXVA_Slice_HEVC_Short> control;
    size_t used = 0;
    bool fits = true;
    for (const Nal& nal : slices) {
        if (used + 3 + nal.size > capacity) {
            fits = false;
            break;
        }
        const uint8_t startCode[3] = {0, 0, 1};
        std::memcpy(out + used, startCode, 3);
        std::memcpy(out + used + 3, nal.data, nal.size);
        DXVA_Slice_HEVC_Short slice{};
        slice.BSNALunitDataLocation = UINT(used);
        slice.SliceBytesInBuffer = UINT(nal.size + 3);
        control.push_back(slice);
        used += nal.size + 3;
    }
    if (fits && !control.empty()) {
        const size_t padding = std::min<size_t>((128 - used % 128) % 128, capacity - used);
        std::memset(out + used, 0, padding);
        control.back().SliceBytesInBuffer += UINT(padding);
        used += padding;
    }
    videoContext_->ReleaseDecoderBuffer(decoder_.Get(), D3D11_VIDEO_DECODER_BUFFER_BITSTREAM);
    if (!fits || control.empty()) return fail("bitstream buffer", E_NOT_SUFFICIENT_BUFFER);
    D3D11_VIDEO_DECODER_BUFFER_DESC desc{};
    desc.BufferType = D3D11_VIDEO_DECODER_BUFFER_BITSTREAM;
    desc.DataSize = UINT(used);
    buffers_.push_back(desc);
    return put(D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL, control.data(), control.size() * sizeof(control[0]));
}

bool Decoder::finish() {
    HRESULT hr = videoContext_->SubmitDecoderBuffers(decoder_.Get(), UINT(buffers_.size()), buffers_.data());
    const HRESULT end = videoContext_->DecoderEndFrame(decoder_.Get());
    if (SUCCEEDED(hr)) hr = end;
    return SUCCEEDED(hr) || fail("SubmitDecoderBuffers", hr);
}

bool Decoder::submit(const HevcPicture& pic) {
    const HevcSps& s = *pic.sps;
    const HevcPps& p = *pic.pps;
    DXVA_PicParams_HEVC pp{};
    const int minCb = 3 + s.log2MinCbMinus3;
    pp.PicWidthInMinCbsY = USHORT(s.width >> minCb);
    pp.PicHeightInMinCbsY = USHORT(s.height >> minCb);
    pp.chroma_format_idc = USHORT(s.chromaFormat);
    pp.separate_colour_plane_flag = s.separateColourPlane;
    pp.bit_depth_luma_minus8 = USHORT(s.bitDepthLuma - 8);
    pp.bit_depth_chroma_minus8 = USHORT(s.bitDepthChroma - 8);
    pp.log2_max_pic_order_cnt_lsb_minus4 = USHORT(s.log2MaxPocLsb - 4);
    pp.NoPicReorderingFlag = s.reorderPics == 0;
    pp.CurrPic = entry<DXVA_PicEntry_HEVC>(pic.surface);
    pp.sps_max_dec_pic_buffering_minus1 = UCHAR(s.maxDecPicBufferingMinus1);
    pp.log2_min_luma_coding_block_size_minus3 = UCHAR(s.log2MinCbMinus3);
    pp.log2_diff_max_min_luma_coding_block_size = UCHAR(s.log2DiffCb);
    pp.log2_min_transform_block_size_minus2 = UCHAR(s.log2MinTbMinus2);
    pp.log2_diff_max_min_transform_block_size = UCHAR(s.log2DiffTb);
    pp.max_transform_hierarchy_depth_inter = UCHAR(s.depthInter);
    pp.max_transform_hierarchy_depth_intra = UCHAR(s.depthIntra);
    pp.num_short_term_ref_pic_sets = UCHAR(s.refPicSets.size());
    pp.num_long_term_ref_pics_sps = UCHAR(s.longTermSps.size());
    pp.num_ref_idx_l0_default_active_minus1 = UCHAR(p.refIdxL0Minus1);
    pp.num_ref_idx_l1_default_active_minus1 = UCHAR(p.refIdxL1Minus1);
    pp.init_qp_minus26 = CHAR(p.initQpMinus26);
    pp.ucNumDeltaPocsOfRefRpsIdx = UCHAR(pic.rpsRefDeltaPocs);
    pp.wNumBitsForShortTermRPSInSlice = USHORT(pic.rpsBits);
    pp.amp_enabled_flag = s.amp;
    pp.sample_adaptive_offset_enabled_flag = s.sao;
    pp.pcm_enabled_flag = s.pcm;
    pp.pcm_sample_bit_depth_luma_minus1 = UINT32(s.pcmLumaMinus1);
    pp.pcm_sample_bit_depth_chroma_minus1 = UINT32(s.pcmChromaMinus1);
    pp.log2_min_pcm_luma_coding_block_size_minus3 = UINT32(s.log2MinPcmMinus3);
    pp.log2_diff_max_min_pcm_luma_coding_block_size = UINT32(s.log2DiffPcm);
    pp.pcm_loop_filter_disabled_flag = s.pcmLoopFilterDisabled;
    pp.long_term_ref_pics_present_flag = s.longTermPresent;
    pp.sps_temporal_mvp_enabled_flag = s.temporalMvp;
    pp.strong_intra_smoothing_enabled_flag = s.strongIntra;
    pp.dependent_slice_segments_enabled_flag = p.dependentSlices;
    pp.output_flag_present_flag = p.outputFlagPresent;
    pp.num_extra_slice_header_bits = UINT32(p.extraSliceHeaderBits);
    pp.sign_data_hiding_enabled_flag = p.signDataHiding;
    pp.cabac_init_present_flag = p.cabacInitPresent;
    pp.constrained_intra_pred_flag = p.constrainedIntra;
    pp.transform_skip_enabled_flag = p.transformSkip;
    pp.cu_qp_delta_enabled_flag = p.cuQpDelta;
    pp.pps_slice_chroma_qp_offsets_present_flag = p.sliceChromaQpOffsets;
    pp.weighted_pred_flag = p.weightedPred;
    pp.weighted_bipred_flag = p.weightedBipred;
    pp.transquant_bypass_enabled_flag = p.transquantBypass;
    pp.tiles_enabled_flag = p.tiles;
    pp.entropy_coding_sync_enabled_flag = p.entropySync;
    pp.uniform_spacing_flag = p.uniformSpacing;
    pp.loop_filter_across_tiles_enabled_flag = p.loopFilterAcrossTiles;
    pp.pps_loop_filter_across_slices_enabled_flag = p.loopFilterAcrossSlices;
    pp.deblocking_filter_override_enabled_flag = p.deblockingOverride;
    pp.pps_deblocking_filter_disabled_flag = p.deblockingDisabled;
    pp.lists_modification_present_flag = p.listsModification;
    pp.slice_segment_header_extension_present_flag = p.sliceHeaderExtension;
    pp.IrapPicFlag = pic.irap;
    pp.IdrPicFlag = pic.idr;
    pp.IntraPicFlag = pic.irap;
    pp.pps_cb_qp_offset = CHAR(p.cbQpOffset);
    pp.pps_cr_qp_offset = CHAR(p.crQpOffset);
    if (p.tiles) {
        pp.num_tile_columns_minus1 = UCHAR(p.tileColumnsMinus1);
        pp.num_tile_rows_minus1 = UCHAR(p.tileRowsMinus1);
        if (!p.uniformSpacing) {
            std::copy(p.columnWidthMinus1.begin(), p.columnWidthMinus1.end(), pp.column_width_minus1);
            std::copy(p.rowHeightMinus1.begin(), p.rowHeightMinus1.end(), pp.row_height_minus1);
        }
    }
    pp.diff_cu_qp_delta_depth = UCHAR(p.diffCuQpDeltaDepth);
    pp.pps_beta_offset_div2 = CHAR(p.betaOffsetDiv2);
    pp.pps_tc_offset_div2 = CHAR(p.tcOffsetDiv2);
    pp.log2_parallel_merge_level_minus2 = UCHAR(p.log2ParallelMergeMinus2);
    pp.CurrPicOrderCntVal = pic.poc;
    for (size_t i = 0; i < 15; ++i) {
        const bool present = i < pic.refs.size();
        pp.RefPicList[i].bPicEntry = 0xff;
        if (present) pp.RefPicList[i] = entry<DXVA_PicEntry_HEVC>(pic.refs[i].surface, pic.refs[i].longTerm);
        pp.PicOrderCntValList[i] = present ? pic.refs[i].poc : 0;
    }
    auto fill = [](UCHAR (&out)[8], const std::vector<int>& in) {
        for (size_t i = 0; i < 8; ++i) out[i] = i < in.size() ? UCHAR(in[i]) : 0xff;
    };
    fill(pp.RefPicSetStCurrBefore, pic.stBefore);
    fill(pp.RefPicSetStCurrAfter, pic.stAfter);
    fill(pp.RefPicSetLtCurr, pic.ltCurr);
    pp.StatusReportFeedbackNumber = ++statusNumber_;
    return begin(pic.surface) &&
           put(D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, &pp, sizeof(pp)) && putSlices(pic.slices) && finish();
}

bool Decoder::submit(const H264Picture& pic) {
    const H264Sps& s = *pic.sps;
    const H264Pps& p = *pic.pps;
    DXVA_PicParams_H264 pp{};
    pp.wFrameWidthInMbsMinus1 = USHORT(s.widthMbs - 1);
    pp.wFrameHeightInMbsMinus1 = USHORT(s.heightMbs - 1);
    pp.CurrPic = entry<DXVA_PicEntry_H264>(pic.surface);
    pp.num_ref_frames = UCHAR(s.maxRefFrames);
    pp.chroma_format_idc = USHORT(s.chromaFormat);
    pp.RefPicFlag = pic.reference;
    pp.constrained_intra_pred_flag = p.constrainedIntra;
    pp.weighted_pred_flag = p.weightedPred;
    pp.weighted_bipred_idc = USHORT(p.weightedBipred);
    pp.MbsConsecutiveFlag = 1;
    pp.frame_mbs_only_flag = 1;
    pp.transform_8x8_mode_flag = p.transform8x8;
    pp.MinLumaBipredSize8x8Flag = 1;
    pp.IntraPicFlag = pic.intra;
    pp.Reserved16Bits = 3; // the value the DXVA specification asks for
    pp.StatusReportFeedbackNumber = ++statusNumber_;
    pp.CurrFieldOrderCnt[0] = pic.poc[0];
    pp.CurrFieldOrderCnt[1] = pic.poc[1];
    for (size_t i = 0; i < 16; ++i) {
        pp.RefFrameList[i].bPicEntry = 0xff;
        if (i >= pic.refs.size()) continue;
        const auto& ref = pic.refs[i];
        pp.RefFrameList[i] = entry<DXVA_PicEntry_H264>(ref.surface, ref.longTerm);
        pp.FieldOrderCntList[i][0] = ref.poc[0];
        pp.FieldOrderCntList[i][1] = ref.poc[1];
        pp.FrameNumList[i] = USHORT(ref.frameNum);
        pp.UsedForReferenceFlags |= 3u << (2 * i);
    }
    pp.pic_init_qs_minus26 = CHAR(p.initQsMinus26);
    pp.chroma_qp_index_offset = CHAR(p.chromaQpOffset);
    pp.second_chroma_qp_index_offset = CHAR(p.secondChromaQpOffset);
    pp.ContinuationFlag = 1;
    pp.pic_init_qp_minus26 = CHAR(p.initQpMinus26);
    pp.num_ref_idx_l0_active_minus1 = UCHAR(p.refIdxL0Minus1);
    pp.num_ref_idx_l1_active_minus1 = UCHAR(p.refIdxL1Minus1);
    pp.frame_num = USHORT(pic.frameNum);
    pp.log2_max_frame_num_minus4 = UCHAR(s.log2MaxFrameNum - 4);
    pp.pic_order_cnt_type = UCHAR(s.pocType);
    pp.log2_max_pic_order_cnt_lsb_minus4 = UCHAR(s.log2MaxPocLsb - 4);
    pp.delta_pic_order_always_zero_flag = s.deltaPicOrderAlwaysZero;
    pp.direct_8x8_inference_flag = s.direct8x8;
    pp.entropy_coding_mode_flag = p.cabac;
    pp.pic_order_present_flag = p.picOrderPresent;
    pp.deblocking_filter_control_present_flag = p.deblockingControl;
    pp.redundant_pic_cnt_present_flag = p.redundantPicCnt;
    DXVA_Qmatrix_H264 matrix;
    std::memset(&matrix, 16, sizeof(matrix));
    return begin(pic.surface) &&
           put(D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, &pp, sizeof(pp)) &&
           put(D3D11_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX, &matrix, sizeof(matrix)) &&
           putSlices(pic.slices) && finish();
}

Decoder::Result Decoder::decode(const uint8_t* annexB, size_t size, DecodedFrame& out, const DecodedFrame* pinned) {
    const uint32_t keep = pinned && pinned->texture && pinned->texture == texture_.Get() ? 1u << pinned->slice : 0u;
    auto convert = [](ParseResult r) {
        return r == ParseResult::Nothing ? Result::Nothing : r == ParseResult::NeedKeyframe ? Result::NeedKeyframe : Result::Failed;
    };
    if (codec_ == Codec::Hevc) {
        HevcPicture pic;
        const ParseResult parsed = hevc_.parse(annexB, size, pic, keep);
        if (parsed == ParseResult::Unsupported) error_ = hevc_.error();
        if (parsed != ParseResult::Picture) return convert(parsed);
        const HevcSps& s = *pic.sps;
        if (!configure(s.width, s.height, s.maxDecPicBufferingMinus1 + 1, s.bitDepthLuma > 8) || !submit(pic)) return Result::Failed;
        out = {texture_.Get(), UINT(pic.surface), s.cropLeft, s.cropTop, s.width - s.cropLeft - s.cropRight,
               s.height - s.cropTop - s.cropBottom, s.fullRange, s.bitDepthLuma > 8};
        return Result::Frame;
    }
    H264Picture pic;
    const ParseResult parsed = h264_.parse(annexB, size, pic, keep);
    if (parsed == ParseResult::Unsupported) error_ = h264_.error();
    if (parsed != ParseResult::Picture) return convert(parsed);
    const H264Sps& s = *pic.sps;
    if (!configure(s.widthMbs * 16, s.heightMbs * 16, s.maxRefFrames + 1, false) || !submit(pic)) return Result::Failed;
    out = {texture_.Get(), UINT(pic.surface), s.cropLeft, s.cropTop, s.widthMbs * 16 - s.cropLeft - s.cropRight,
           s.heightMbs * 16 - s.cropTop - s.cropBottom, s.fullRange, false};
    return Result::Frame;
}

} // namespace viewer
