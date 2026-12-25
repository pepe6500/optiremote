#include "PasswordCheck.h"
#include <algorithm>
#include <array>
#include <vector>

namespace tv::internet {
namespace {
using Text = std::u32string;
using Slice = std::u32string_view;

// Written down for this program, not taken from a published list. Lower case, letters instead of look-alike digits.
constexpr std::string_view kWords[] = {
    "password", "passwort", "passw", "pass", "letmein", "welcome", "admin", "administrator", "root", "login", "master",
    "secret", "changeme", "default", "guest", "user", "test", "hello", "world", "iloveyou", "love", "monkey", "dragon",
    "sunshine", "princess", "football", "baseball", "basketball", "soccer", "superman", "batman", "shadow", "michael",
    "jordan", "summer", "winter", "spring", "autumn", "freedom", "whatever", "trustno", "computer", "internet", "samsung",
    "google", "naver", "kakao", "apple", "windows", "remote", "desktop", "optiremote", "tailremote", "duckdns", "server",
    "home", "house", "korea", "korean", "seoul", "minecraft", "pokemon", "starwars", "access", "abcd",
    // Korean words as they come out of an English keyboard
    "qlalfqjsgh", "dkssud", "dkssudgktpdy", "tkfkd", "tkfkdgo", "rlaclwlro", "eogksalsrnr", "gksrnr", "wlqwnth",
    // Korean words in letters
    "sarang", "saranghae", "annyeong", "hanguk", "daehan", "minguk",
};
constexpr std::string_view kKoreanWords[] = {"비밀번호", "안녕하세요", "사랑해", "대한민국", "우리집", "안녕", "사랑", "컴퓨터"};
constexpr std::string_view kRows[] = {
    "abcdefghijklmnopqrstuvwxyz", "01234567890", "qwertyuiop[]", "asdfghjkl;'", "zxcvbnm,./", "!@#$%^&*()_+",
    "1q2w3e4r5t6y7u8i9o0p", "1qaz2wsx3edc4rfv5tgb6yhn7ujm", "qazwsxedcrfvtgbyhnujm", "zaq12wsx", "가나다라마바사아자차카타파하",
    "ㄱㄴㄷㄹㅁㅂㅅㅇㅈㅊㅋㅌㅍㅎ",
};

Text decode(std::string_view s) {
    Text out;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const size_t n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        char32_t v = n == 1 ? c : c & (0x7F >> n);
        for (size_t k = 1; k < n && i + k < s.size(); ++k) v = (v << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
        out += v >= U'A' && v <= U'Z' ? v + 32 : v;
        i += n;
    }
    return out;
}
// p@ssw0rd reads as password.
Text plain(Text s) {
    for (auto& c : s) {
        constexpr std::u32string_view from = U"@4301!$57", to = U"aaeoiisst";
        if (const auto at = from.find(c); at != from.npos) c = to[at];
    }
    return s;
}
size_t shared(Slice a, Slice b) {
    size_t n = 0;
    while (n < a.size() && n < b.size() && a[n] == b[n]) ++n;
    return n;
}
// Length of the longest piece of `row`, read in either direction, that `s` starts with.
size_t alongRow(Slice s, const Text& row) {
    size_t best = 0;
    const Text back(row.rbegin(), row.rend());
    for (const Text* r : {&row, &back})
        for (size_t i = 0; i < r->size(); ++i) best = std::max(best, shared(s, Slice(*r).substr(i)));
    return best;
}
} // namespace

size_t passwordChars(std::string_view password) {
    return size_t(std::count_if(password.begin(), password.end(), [](char c) { return (c & 0xC0) != 0x80; }));
}

std::string passwordWeakness(std::string_view password, std::string_view domain) {
    if (passwordChars(password) < kMinPasswordChars) return "password-short";
    const Text typed = decode(password), read = plain(typed);

    // Every part of the name except the last, which many names share. Very short parts turn up by accident.
    for (std::string_view rest = domain; rest.find('.') != rest.npos; rest.remove_prefix(rest.find('.') + 1)) {
        const Text part = decode(rest.substr(0, rest.find('.')));
        if (part.size() >= 4 && (typed.find(part) != typed.npos || read.find(plain(part)) != read.npos)) return "password-domain";
    }

    // Reads the password from left to right and adds up roughly how many bits a guesser has to find. A whole word, a
    // row of keys or a repeated piece counts little, however long it is, because it is tried in one go.
    static const auto words = [] {
        std::vector<Text> all;
        for (auto w : kWords) all.push_back(plain(decode(w)));
        for (auto w : kKoreanWords) all.push_back(decode(w));
        return all;
    }();
    static const auto rows = [] {
        std::vector<Text> all;
        for (auto r : kRows) all.push_back(decode(r));
        return all;
    }();
    size_t bits = 0;
    std::array<size_t, 3> covered{};   // Characters taken up by words, rows and repeats
    for (size_t i = 0; i < typed.size();) {
        const Slice rest = Slice(typed).substr(i), restRead = Slice(read).substr(i);
        std::array<size_t, 3> found{};
        for (const auto& w : words) if (restRead.starts_with(w)) found[0] = std::max(found[0], w.size());
        for (const auto& r : rows) found[1] = std::max(found[1], alongRow(rest, r));
        for (size_t back = 0; back < i; ++back) found[2] = std::max(found[2], shared(Slice(typed).substr(back), rest));
        const auto best = size_t(std::max_element(found.begin(), found.end()) - found.begin());
        if (found[best] >= 3) {
            static constexpr size_t kPiece[] = {10, 8, 6};
            covered[best] += found[best];
            bits += kPiece[best];
            i += found[best];
        } else {
            const char32_t c = rest.front();
            bits += c == U' ' ? 1 : c >= U'0' && c <= U'9' ? 3 : c >= U'a' && c <= U'z' ? 4 : 5;
            ++i;
        }
    }
    // LoginLimit lets strangers try 21600 a day, which is 2^23 a year.
    if (bits >= 36) return {};
    static constexpr const char* why[] = {"password-common", "password-sequence", "password-repeats"};
    return why[std::max_element(covered.begin(), covered.end()) - covered.begin()];
}
} // namespace tv::internet
