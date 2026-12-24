// Alone in this file, so that a test can link its own trust() instead. A program has no other way to get one.
#include "SignedUpdate.h"

namespace tv::update {

const Trust& trust() {
    static constexpr Trust kTrust{
        L"https://github.com/pepe6500/optiremote/releases/latest/download/update.json",
        "https://github.com/pepe6500/optiremote/releases/download/",
        {
#include "UpdatePublicKey.inc"
        },
        false,
    };
    return kTrust;
}

} // namespace tv::update
