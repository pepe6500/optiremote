#pragma once
#include <windows.h>
#include <mfobjects.h>
#include <mftransform.h>
#include <wrl/client.h>
#include <cstddef>
#include <cstdint>

namespace viewer {

// The Opus decoder that comes with Windows. Not every edition has it, so nothing of it is linked: open() fails there.
// Use from one thread, on which COM is initialized.
class OpusDecoder {
public:
    bool open();
    // Writes interleaved 48 kHz stereo and returns the number of frames, 0 if the packet could not be decoded.
    int decode(const uint8_t* packet, size_t size, float* out, int maxFrames);

private:
    template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    ComPtr<IMFTransform> transform_;
    ComPtr<IMFSample> input_, output_;
    ComPtr<IMFMediaBuffer> inputBuffer_, outputBuffer_;
    LONGLONG time_ = 0;
};

} // namespace viewer
