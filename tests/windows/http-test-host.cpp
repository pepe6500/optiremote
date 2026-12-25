#include "InternetFixture.h"
#include "Host.h"
#include "I18n.h"
#include "SettingsStore.h"
#include <windows.h>
#include <roapi.h>
#include <iostream>
#include <memory>
#include <thread>
// <web> <transfers> [<local key file> [<settings folder> [<remote password>]]]. With a settings folder, which may be
// empty, Direct Network settings are kept there. With a password, internet access can be turned on
// as well, against the pretend Let's Encrypt and DuckDNS of the unit tests and on 127.0.0.1 only.
int wmain(int argc, wchar_t** argv) {
    if (argc < 3 || argc > 6) return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    RoInitialize(RO_INIT_MULTITHREADED);
    std::atomic_bool quitting = false;
    tv::HostTestOptions options;
    options.webDirOverride = argv[1];
    options.transferDirectory = argv[2];
    tv::settings::useFolderForTest(argv[2]);
    if (argc >= 4) options.localKeyPath = argv[3];
    if (argc >= 5 && argv[4][0]) {
        tv::settings::useFolderForTest(argv[4]);
        options.keepSettings = true;
    }
    std::unique_ptr<fixture::World> world;
    fixture::MemoryStore store;
    tv::internet::AccessDeps internet;
    if (argc == 6) {
        world = std::make_unique<fixture::World>();
        internet = fixture::depsFor(*world, store);
        options.internet = &internet;
        options.password = tv::i18n::toUtf8(argv[5]);
    }
    options.listening = [](int port) { std::cout << port << std::endl; };
    std::thread input([&] { std::string line; std::getline(std::cin, line); quitting = true; });
    std::string err;
    const bool served = tv::serve(true, quitting, nullptr, nullptr, &options, &err);
    if (world) fixture::removeKeys();
    if (!served) {
        std::cerr << err << std::endl;
        std::exit(1);
    }
    input.join();
    RoUninitialize();
}
