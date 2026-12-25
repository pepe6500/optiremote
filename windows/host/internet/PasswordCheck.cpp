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
    // Names
    "john", "james", "robert", "william", "david", "richard", "joseph", "thomas", "charles", "daniel", "matthew", "anthony",
    "mark", "paul", "steven", "andrew", "kevin", "brian", "george", "emily", "emma", "olivia", "sophia", "sarah", "jessica",
    "jennifer", "mary", "linda", "susan", "anna", "laura", "alex", "chris", "peter", "lucas", "maria", "jose", "carlos",
    "juan", "smith", "johnson", "brown", "jones", "garcia", "miller", "davis", "martin", "wilson", "anderson", "taylor",
};
// Korean names in Latin letters are put together from few pieces, so the pieces are listed.
constexpr std::string_view kFamilies[] = {
    "kim", "gim", "lee", "yi", "rhee", "park", "bak", "pak", "choi", "choe", "jung", "jeong", "chung", "kang", "gang", "cho",
    "jo", "yoon", "yun", "jang", "chang", "lim", "im", "rim", "han", "oh", "seo", "suh", "shin", "sin", "kwon", "gwon",
    "hwang", "ahn", "an", "song", "ryu", "yoo", "yu", "hong", "jeon", "jun", "ko", "go", "koh", "moon", "mun", "yang", "son",
    "sohn", "bae", "pae", "baek", "paik", "heo", "hur", "huh", "nam", "sim", "shim", "noh", "roh", "no", "ha", "kwak",
    "sung", "seong", "cha", "joo", "ju", "woo", "koo", "gu", "min", "na", "jin", "ji", "eom", "um", "chae", "won", "bang",
};
constexpr std::string_view kSyllables[] = {
    "ah", "ae", "an", "ari", "bae", "baek", "beom", "bin", "bo", "bok", "bong", "bum", "byeong", "byung", "chae", "chan",
    "chang", "cheol", "cheon", "chul", "chun", "da", "dae", "dam", "dan", "do", "dong", "duk", "eon", "eui", "eul", "eun", "ga", "geon", "geun",
    "gi", "gil", "gon", "guk", "gun", "gwan", "gwang", "gyeong", "gyu", "ha", "hae", "han", "haneul", "he", "hee", "heon",
    "ho", "hong", "hoon", "hui", "hun", "hwa", "hwan", "hye", "hyeok", "hyeon", "hyo", "hyuk", "hyun", "hyung", "il", "in",
    "ja", "jae", "jeong", "ji", "jin", "jo", "jong", "joo", "joon", "ju", "jun", "jung", "ka", "kang", "ki", "kook", "kuk",
    "kun", "kwan", "kwang", "kyeong", "kyoung", "kyu", "kyung", "mi", "min", "mo", "moon", "mun", "myeong", "myung", "na",
    "nam", "ra", "ram", "ran", "ri", "rim", "rin", "ro", "rok", "ryeong", "sang", "se", "seo", "seok", "seon", "seong", "seop", "seul", "seung",
    "shik", "shin", "si", "sik", "sin", "so", "sol", "song", "soo", "sook", "su", "sub", "suk", "sun", "sung", "tae", "taek",
    "ui", "un", "woo", "wook", "won", "woong", "yang", "ye", "yeol", "yeon", "yeong", "yo", "yon", "yong", "yoo", "yoon",
    "you", "young", "yu", "yul", "yun",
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
enum Kind : size_t { Common, Row, Repeat, Single };
struct Step { size_t bits, length; Kind kind; };
// Calls `found` with the length of every Korean name `s` starts with: a given name of two syllables, alone or with the
// family name on either side of it.
template <class Found> void eachName(Slice s, const std::vector<Text>& families, const std::vector<Text>& syllables, Found found) {
    const auto each = [&](const std::vector<Text>& parts, size_t at, auto then) {
        for (const Text& p : parts) if (s.substr(at).starts_with(p)) then(at + p.size());
    };
    const auto gap = [&](size_t at) { return at < s.size() && Slice(U" .-_").find(s[at]) != Slice::npos ? at + 1 : at; };
    const auto given = [&](size_t at, auto then) { each(syllables, at, [&](size_t mid) { each(syllables, gap(mid), then); }); };
    given(0, [&](size_t end) { found(end); each(families, gap(end), found); });
    each(families, 0, [&](size_t end) { given(gap(end), found); });
}
// The same for dates, in any order of day, month and year, and for a year alone. A year or six digits only count where
// no other digit is next to them: among many digits they turn up by accident.
template <class Date, class Year> void eachDate(const Text& t, size_t i, Date date, Year year) {
    const auto digit = [&](size_t at) { return at < t.size() && t[at] >= U'0' && t[at] <= U'9'; };
    const auto number = [&](size_t at, size_t length) {
        int n = 0;
        for (size_t k = at; k < at + length; ++k) n = n * 10 + int(t[k] - U'0');
        return n;
    };
    const auto isYear = [](int y) { return y >= 1900 && y < 2100; };
    const auto isDay = [](int a, int b) { return a >= 1 && b >= 1 && a <= 31 && b <= 31 && (a <= 12 || b <= 12); };
    size_t run = 0;
    while (digit(i + run)) ++run;
    if (run >= 8 && ((isYear(number(i, 4)) && isDay(number(i + 4, 2), number(i + 6, 2))) ||
                     (isYear(number(i + 4, 4)) && isDay(number(i, 2), number(i + 2, 2))))) date(8);
    if (i && digit(i - 1)) return;
    if (run == 6 && (isDay(number(i + 2, 2), number(i + 4, 2)) || isDay(number(i, 2), number(i + 2, 2)))) date(6);
    if (run == 4 && isYear(number(i, 4))) year(4);
    // 1990-1-1, 01/01/1990, 90.01.01
    int part[3]{};
    size_t size[3]{}, at = i;
    for (int k = 0; k < 3; ++k) {
        while (digit(at + size[k])) ++size[k];
        if (!size[k] || size[k] > 4) return;
        part[k] = number(at, size[k]);
        at += size[k];
        if (k < 2 && (at >= t.size() || Slice(U".-/_ 년월").find(t[at++]) == Slice::npos)) return;
    }
    const auto yearLike = [&](int k) { return size[k] == 2 || (size[k] == 4 && isYear(part[k])); };
    if ((yearLike(0) && size[1] < 3 && size[2] < 3 && isDay(part[1], part[2])) ||
        (yearLike(2) && size[0] < 3 && size[1] < 3 && isDay(part[0], part[1]))) date(at - i);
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

    // Roughly how many bits a guesser has to find, with the password cut up in the way that is easiest for him. A whole
    // word, name or date, a row of keys or a repeated piece counts little, however long it is, because it is tried in one go.
    static const auto list = [](const auto& from, bool read) {
        std::vector<Text> all;
        for (auto w : from) all.push_back(read ? plain(decode(w)) : decode(w));
        return all;
    };
    static const auto words = list(kWords, true), korean = list(kKoreanWords, false), rows = list(kRows, false);
    static const auto families = list(kFamilies, true), syllables = list(kSyllables, true);
    std::vector<Step> best(typed.size() + 1);   // The cheapest way through everything from here on
    for (size_t i = typed.size(); i-- > 0;) {
        const Slice rest = Slice(typed).substr(i), restRead = Slice(read).substr(i);
        const char32_t c = rest.front();
        const bool digit = c >= U'0' && c <= U'9', letter = c >= U'a' && c <= U'z', twice = i && typed[i - 1] == c;
        const size_t alone = digit ? 3 : letter ? 4 : c == U' ' || (twice && c < 0x80) ? 1 : 5;
        best[i] = {best[i + 1].bits + alone, 1, Single};
        const auto offer = [&](size_t length, Kind kind, size_t bits) {
            if (length >= 3 && bits + best[i + length].bits < best[i].bits) best[i] = {bits + best[i + length].bits, length, kind};
        };
        for (const auto* some : {&words, &korean})
            for (const auto& w : *some) if (restRead.starts_with(w)) offer(w.size(), Common, 10);
        eachName(restRead, families, syllables, [&](size_t length) { offer(length, Common, 10); });
        eachDate(typed, i, [&](size_t length) { offer(length, Common, 10); }, [&](size_t length) { offer(length, Common, 8); });
        size_t row = 0, again = 0;
        for (const auto& r : rows) row = std::max(row, alongRow(rest, r));
        for (size_t back = 0; back < i; ++back) again = std::max(again, shared(Slice(typed).substr(back), rest));
        for (; row >= 3; --row) offer(row, Row, 8);
        for (; again >= 3; --again) offer(again, Repeat, 6);
    }
    // LoginLimit lets strangers try 21600 a day, which is 2^23 a year.
    if (best[0].bits >= 36) return {};
    std::array<size_t, 4> covered{};   // Characters taken up by each kind
    for (size_t i = 0; i < typed.size(); i += best[i].length) covered[best[i].kind] += best[i].length;
    static constexpr const char* why[] = {"password-common", "password-sequence", "password-repeats"};
    return why[std::max_element(covered.begin(), covered.begin() + Single) - covered.begin()];
}
} // namespace tv::internet
