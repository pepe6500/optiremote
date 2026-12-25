#pragma once
#include <filesystem>

namespace viewer {

// What the user chose in the menu, for every host and the next start.
struct Settings {
    enum class Video { Auto, H265, H264 };
    bool sound = true;         // here
    bool remoteSpeaker = true; // on the remote PC as well
    bool clipboard = true;
    bool dataSaver = false;
    bool actualSize = false;
    Video codec = Video::Auto;
    bool operator==(const Settings&) const = default;
};

// Whatever the file does not say, or says wrongly, is as in a new Settings.
Settings loadSettings(const std::filesystem::path& file);
bool saveSettings(const std::filesystem::path& file, const Settings& settings);

} // namespace viewer
