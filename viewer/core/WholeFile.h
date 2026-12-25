#pragma once
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

namespace viewer {

// Replaces a file with text, creating its folder. A crash or a full disk leaves the old one as it was.
inline bool writeWhole(const std::filesystem::path& file, const std::string& text) {
    if (file.empty()) return false;
    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    std::filesystem::path part = file;
    part += L".tmp";
    FILE* f = nullptr;
    if (_wfopen_s(&f, part.c_str(), L"wbc")) return false; // c: fflush waits for the disk
    bool ok = fwrite(text.data(), 1, text.size(), f) == text.size() && fflush(f) == 0;
    ok = fclose(f) == 0 && ok;
    if (ok) {
        std::filesystem::rename(part, file, error);
        ok = !error;
    }
    if (!ok) std::filesystem::remove(part, error);
    return ok;
}

} // namespace viewer
