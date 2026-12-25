#pragma once
#include "Wire.h"
#include <cstdint>
#include <cstring>

namespace viewer {

// While something copied on this PC is on its way to the remote one, a paste would insert what was there before. So
// the paste keys, and no others, wait here until it has arrived.
class PasteGate {
public:
    enum class Verdict { Pass, Kept, Refused };

    // For every key on its way to the remote PC. Pass: send it.
    Verdict key(const char* code, bool down, bool repeat, uint8_t mods) {
        if (const int m = modifier(code); m >= 0) {
            if (down) modifiers_ |= uint8_t(1 << m); else modifiers_ &= uint8_t(~(1 << m));
            return Verdict::Pass;
        }
        if (swallowed_ && !std::strcmp(code, swallowed_)) { // until it is let go
            if (!down) swallowed_ = nullptr;
            if (!down || repeat) return Verdict::Kept;
        }
        if (!down || (!closed_ && !refuse_) || !pastes(code, mods)) return Verdict::Pass;
        swallowed_ = code;
        if (!closed_) { refuse_ = false; return Verdict::Refused; }
        if (count_ < 8) ++count_;
        code_ = code;
        mods_ = mods;
        return Verdict::Kept;
    }

    void close() { closed_ = true; }
    // Lets go of what waited, or forgets it, and says whether there was anything. send takes (code, down, mods).
    template <class Send>
    bool open(bool paste, Send send) {
        closed_ = refuse_ = false;
        const int count = count_;
        count_ = 0;
        if (!count || !paste) return count > 0;
        // The modifiers may have been let go since, or others pressed.
        static constexpr const char* kNames[] = {"ControlLeft", "ControlRight", "ShiftLeft", "ShiftRight", "AltLeft", "AltRight", "MetaLeft", "MetaRight"};
        static constexpr uint8_t kBits[] = {wire::kControl, wire::kShift, wire::kAlt, wire::kMeta};
        const uint8_t before = modifiers_;
        uint8_t during = before;
        for (int kind = 0; kind < 4; ++kind) {
            const uint8_t both = uint8_t(3 << (kind * 2));
            if (!(mods_ & kBits[kind])) during &= uint8_t(~both);
            else if (!(during & both)) during |= uint8_t(1 << (kind * 2));
        }
        auto change = [&](uint8_t from, uint8_t to) {
            for (int m = 0; m < 8; ++m) if ((from ^ to) & (1 << m)) send(kNames[m], (to >> m & 1) != 0, mods_);
        };
        change(before, during);
        for (int i = 0; i < count; ++i) { send(code_, true, mods_); send(code_, false, mods_); }
        change(during, before);
        return true;
    }
    // The next paste would insert something else than what was copied last, and is refused once.
    void refuseNext(bool on) { refuse_ = on; }
    void reset() { *this = {}; }

private:
    static int modifier(const char* code) {
        static constexpr const char* kNames[] = {"ControlLeft", "ControlRight", "ShiftLeft", "ShiftRight", "AltLeft", "AltRight", "MetaLeft", "MetaRight"};
        for (int i = 0; i < 8; ++i) if (!std::strcmp(code, kNames[i])) return i;
        return -1;
    }
    static bool pastes(const char* code, uint8_t mods) {
        if (mods & (wire::kAlt | wire::kMeta)) return false;
        return (mods & wire::kControl) ? !std::strcmp(code, "KeyV") : (mods & wire::kShift) && !std::strcmp(code, "Insert");
    }

    bool closed_ = false, refuse_ = false;
    uint8_t modifiers_ = 0;            // that the remote PC holds, in the order of kNames
    const char* swallowed_ = nullptr;  // the remote PC never saw it go down
    const char* code_ = nullptr;
    uint8_t mods_ = 0;
    int count_ = 0;
};

} // namespace viewer
