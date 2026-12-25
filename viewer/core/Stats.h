#pragma once
#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace viewer {

// What one connection has counted up to a moment.
struct StatsSample {
    uint64_t atUs = 0;
    uint64_t bytes = 0, recovered = 0, skipped = 0; // totals since it began
    double rttMs = 0;                               // 0 until measured
    bool h265 = false;
    // One per new frame presented since the sample before: from its last packet's arrival to the call of Present.
    std::vector<uint32_t> delaysUs;
};

// What happened between two samples. Empty where it cannot be said.
struct StatsRates {
    bool h265 = false;
    std::optional<double> fps, mbps, rttMs, medianMs, maxMs;
    std::optional<uint64_t> recovered, skipped;
};

inline StatsRates statsRates(const StatsSample& before, StatsSample now) {
    StatsRates r;
    r.h265 = now.h265;
    if (now.rttMs > 0) r.rttMs = now.rttMs;
    if (now.atUs <= before.atUs) return r;
    const double us = double(now.atUs - before.atUs);
    // A count that went down belongs to another connection.
    auto grown = [](uint64_t from, uint64_t to) { return to > from ? to - from : 0; };
    r.fps = double(now.delaysUs.size()) * 1e6 / us;
    r.mbps = double(grown(before.bytes, now.bytes)) * 8 / us;
    r.recovered = grown(before.recovered, now.recovered);
    r.skipped = grown(before.skipped, now.skipped);
    auto& d = now.delaysUs;
    if (d.empty()) return r;
    std::sort(d.begin(), d.end());
    r.medianMs = (double(d[(d.size() - 1) / 2]) + double(d[d.size() / 2])) / 2000;
    r.maxMs = double(d.back()) / 1000;
    return r;
}

// Two lines. tr picks the Korean or the English words. A window too narrow for them gets fewer values: shorter is
// 0 for all of them, 1 or 2 for less.
template <class Tr>
std::wstring statsText(const StatsRates& r, Tr tr, int shorter = 0) {
    auto number = [](const auto& value, int decimals) -> std::wstring {
        if (!value) return L"-";
        wchar_t text[32];
        std::swprintf(text, 32, L"%.*f", decimals, double(*value));
        return text;
    };
    if (shorter >= 2) return number(r.fps, 0) + L" fps\n" + tr(L"왕복 ", L"RTT ") + number(r.rttMs, 1) + L" ms";
    std::wstring t = r.h265 ? L"H.265" : L"H.264";
    if (shorter == 1) {
        t += L" · " + number(r.fps, 0) + L" fps · " + number(r.mbps, 1) + L" Mbps\n";
        t += tr(L"왕복 ", L"RTT ") + std::wstring(number(r.rttMs, 1)) + L" · Present " + number(r.medianMs, 1) + L"/" + number(r.maxMs, 1) + L" ms";
        return t;
    }
    t += L" · " + number(r.fps, 0) + L" fps · " + number(r.mbps, 1) + L" Mbps · ";
    t += tr(L"네트워크 왕복 ", L"network RTT ") + std::wstring(number(r.rttMs, 1)) + L" ms\n";
    t += tr(L"받기 끝→Present 가운데 ", L"Received→Present median ") + std::wstring(number(r.medianMs, 1));
    t += tr(L" / 최대 ", L" / max ") + std::wstring(number(r.maxMs, 1)) + L" ms · ";
    t += tr(L"놓친 화면 ", L"missed frames ") + std::wstring(number(r.skipped, 0)) + L" · ";
    t += tr(L"다시 받은 패킷 ", L"resent packets ") + std::wstring(number(r.recovered, 0));
    return t;
}

} // namespace viewer
