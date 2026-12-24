#pragma once
#include "SignedUpdate.h"
#include <string>

namespace tv::updater::detail {

std::wstring selfExecutablePath();
std::wstring selfExecutableDir();
// What to tell the user, in the language given.
std::string describe(update::Failure failure, const std::string& lang);
bool pathsEquivalent(const std::wstring& a, const std::wstring& b);

} // namespace tv::updater::detail
