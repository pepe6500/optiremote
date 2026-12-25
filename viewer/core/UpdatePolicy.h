#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace viewer {

// When to look for a new version, and how to start it.
enum class UpdateMoment {
    Start,     // the program has just started
    Connect,   // the user asked for a session
    Return,    // back at the connect window
    Reconnect, // a lost session is being picked up again
};

inline constexpr uint64_t kUpdateFreshMs = 5 * 60 * 1000; // an answer this young is not asked for again before a session
inline constexpr unsigned kUpdateWaitMs = 1500;           // the longest a session waits for an answer

// checkedAt and now are milliseconds on a steady clock; checkedAt is empty until there has been a look.
inline bool updateCheckDue(UpdateMoment moment, std::optional<uint64_t> checkedAt, uint64_t now) {
    switch (moment) {
    case UpdateMoment::Start:
    case UpdateMoment::Return: return true;
    case UpdateMoment::Connect: return !checkedAt || now - *checkedAt >= kUpdateFreshMs;
    case UpdateMoment::Reconnect: break;
    }
    return false;
}

enum class BeforeConnect { Connect, Ask, Look };

// canUpdate: a newer version is known, and getting it has not failed.
inline BeforeConnect beforeConnect(bool canUpdate, std::optional<uint64_t> checkedAt, uint64_t now) {
    if (canUpdate) return BeforeConnect::Ask;
    return updateCheckDue(UpdateMoment::Connect, checkedAt, now) ? BeforeConnect::Look : BeforeConnect::Connect;
}

// The one argument with which the viewer, started with administrator rights, only updates its own file and ends.
// It takes nothing else: no path, address or version from a process with fewer rights.
inline constexpr wchar_t kApplyArgument[] = L"--apply-update";
inline bool isApplyCommand(int argc, const wchar_t* const* argv) { return argc == 2 && std::wstring_view(argv[1]) == kApplyArgument; }

// That process answers with its exit code alone. The mark tells it from the code of a program that crashed.
inline constexpr uint32_t kApplyMark = 0x55000000;
inline uint32_t applyExitCode(unsigned kind, unsigned long error) { return kApplyMark | (kind & 0xFF) << 16 | (error & 0xFFFF); }
inline bool readApplyExitCode(uint32_t code, unsigned& kind, unsigned long& error) {
    if ((code & 0xFF000000) != kApplyMark) return false;
    kind = (code >> 16) & 0xFF;
    error = code & 0xFFFF;
    return true;
}

// What the connect window offers about a new version.
enum class UpdateOffer {
    None,
    Ask,           // update and connect, or just connect
    Restart,       // the new version is in place
    OpenOther,     // a newer one is in the user's own folder: open it, or keep this one
    ElevateOrMove, // the folder is closed: update there with administrator rights, or move to the user's own
    Elevate,
    Move,
};
inline UpdateOffer updateOffer(bool asking, bool busy, bool fetched, bool elsewhere, bool canElevate, bool canMove) {
    if (asking) return UpdateOffer::Ask;
    if (busy) return UpdateOffer::None;
    if (fetched) return UpdateOffer::Restart;
    if (elsewhere) return UpdateOffer::OpenOther;
    if (canElevate) return canMove ? UpdateOffer::ElevateOrMove : UpdateOffer::Elevate;
    return canMove ? UpdateOffer::Move : UpdateOffer::None;
}

// One argument of a command line, quoted so that CommandLineToArgvW gives it back as it was.
inline std::wstring quoteArgument(std::wstring_view argument) {
    std::wstring out = L"\"";
    size_t slashes = 0; // they count only in front of a quote
    for (const wchar_t c : argument) {
        if (c == L'\\') { ++slashes; continue; }
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L'"';
}

// The command line of the new version. It carries an address at most: never a code, a password or a key.
// quits: closing the session ends the program, as when it was started for that address.
// moved: exe is the copy just put in the user's own folder, which says so.
inline std::wstring restartCommand(std::wstring_view exe, std::wstring_view address, bool quits, bool moved = false) {
    std::wstring command = quoteArgument(exe);
    if (moved) command += L" --moved";
    if (!address.empty()) command += (quits ? L" --address " : L" --resume ") + quoteArgument(address);
    return command;
}

} // namespace viewer
