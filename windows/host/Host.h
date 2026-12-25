#pragma once
#include <atomic>
#include <functional>
#include <string>
namespace tv::internet { struct AccessDeps; }
namespace tv {
// Explicit fixture options are honored only by serve(test=true).
struct HostTestOptions {
    int port = 0;
    std::wstring webDirOverride;
    std::wstring transferDirectory;
    std::wstring localKeyPath;
    const internet::AccessDeps* internet = nullptr;   // Null: no internet access in this test
    std::string password;                             // Remote password to start with
    std::function<void(int)> listening;
};
bool serve(bool test, std::atomic_bool& quitting, void* fixtureWindow = nullptr, const char* testOutput = nullptr,
           const HostTestOptions* options = nullptr, std::string* errOut = nullptr);
}
