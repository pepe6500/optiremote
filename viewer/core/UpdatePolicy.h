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
inline std::wstring restartCommand(std::wstring_view exe, std::wstring_view address, bool quits) {
    std::wstring command = quoteArgument(exe);
    if (!address.empty()) command += (quits ? L" --address " : L" --resume ") + quoteArgument(address);
    return command;
}

} // namespace viewer
