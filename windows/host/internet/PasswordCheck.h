#pragma once
#include <string>
#include <string_view>

// Tells passwords that a guesser tries early from the rest. Only for internet access; elsewhere the length is enough.
namespace tv::internet {

inline constexpr size_t kMinPasswordChars = 12;
size_t passwordChars(std::string_view password);

// Why this password will not do, or an empty text:
//   password-short, password-domain (contains the name of the address), password-common (words everyone uses, names, dates),
//   password-sequence (abc, 123, qwerty) or password-repeats.
std::string passwordWeakness(std::string_view password, std::string_view domain);

} // namespace tv::internet
