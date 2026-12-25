#include "Settings.h"
#include "Json.h"
#include "WholeFile.h"

namespace viewer {

Settings loadSettings(const std::filesystem::path& file) {
    Settings s;
    FILE* f = nullptr;
    if (file.empty() || _wfopen_s(&f, file.c_str(), L"rb")) return s;
    std::string text(16 * 1024, '\0');
    text.resize(fread(text.data(), 1, text.size(), f));
    fclose(f);
    const auto doc = tv::JsonDoc::parse(text);
    if (!doc.isObject()) return s;
    const auto root = doc.root();
    s.sound = root.boolean("sound", s.sound);
    s.remoteSpeaker = root.boolean("remoteSpeaker", s.remoteSpeaker);
    s.clipboard = root.boolean("clipboard", s.clipboard);
    s.dataSaver = root.boolean("dataSaver", s.dataSaver);
    s.actualSize = root.boolean("actualSize", s.actualSize);
    const std::string codec = root.str("codec");
    s.codec = codec == "H265" ? Settings::Video::H265 : codec == "H264" ? Settings::Video::H264 : Settings::Video::Auto;
    return s;
}

bool saveSettings(const std::filesystem::path& file, const Settings& s) {
    auto doc = tv::MutJsonDoc::object();
    doc.root().set("sound", s.sound).set("remoteSpeaker", s.remoteSpeaker).set("clipboard", s.clipboard)
              .set("dataSaver", s.dataSaver).set("actualSize", s.actualSize)
              .set("codec", s.codec == Settings::Video::H265 ? "H265" : s.codec == Settings::Video::H264 ? "H264" : "auto");
    return writeWhole(file, doc.dump(true));
}

} // namespace viewer
