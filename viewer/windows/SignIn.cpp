#include "SignIn.h"
#include <wincrypt.h>

namespace viewer {
namespace {

std::string purpose(const Address& address) { return "OptiRemoteViewer code for " + address.full(); }

DATA_BLOB blob(const void* data, size_t size) { return {DWORD(size), static_cast<BYTE*>(const_cast<void*>(data))}; }

void wipe(std::wstring& s) { SecureZeroMemory(s.data(), s.size() * sizeof(wchar_t)); s.clear(); }

} // namespace

std::string protectSecret(const Address& address, std::wstring_view secret) {
    const std::string bound = purpose(address);
    DATA_BLOB in = blob(secret.data(), secret.size() * sizeof(wchar_t)), entropy = blob(bound.data(), bound.size()), sealed{};
    if (secret.empty() || !CryptProtectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &sealed)) return {};
    std::string text;
    DWORD n = 0;
    constexpr DWORD format = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    if (CryptBinaryToStringA(sealed.pbData, sealed.cbData, format, nullptr, &n)) {
        text.resize(n);
        text.resize(CryptBinaryToStringA(sealed.pbData, sealed.cbData, format, text.data(), &n) ? n : 0);
    }
    LocalFree(sealed.pbData);
    return text;
}

bool openSecret(const Address& address, const std::string& protectedSecret, std::wstring& secret) {
    DWORD n = 0;
    if (protectedSecret.empty() || !CryptStringToBinaryA(protectedSecret.data(), DWORD(protectedSecret.size()), CRYPT_STRING_BASE64, nullptr, &n, nullptr, nullptr))
        return false;
    std::vector<BYTE> raw(n);
    if (!CryptStringToBinaryA(protectedSecret.data(), DWORD(protectedSecret.size()), CRYPT_STRING_BASE64, raw.data(), &n, nullptr, nullptr)) return false;
    const std::string bound = purpose(address);
    DATA_BLOB in = blob(raw.data(), n), entropy = blob(bound.data(), bound.size()), out{};
    if (!CryptUnprotectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    secret.assign(reinterpret_cast<const wchar_t*>(out.pbData), out.cbData / sizeof(wchar_t));
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return !secret.empty();
}

HostClient::Result signIn(HostClient& client, std::wstring& typed, const Saved& saved, SignIn& out) {
    using R = HostClient::Result;
    std::wstring opened;
    if (client.key().empty() && openSecret(client.address(), saved.protectedKey, opened)) {
        client.setKey(narrow(opened));
        wipe(opened);
    }
    const std::string before = client.key();
    const auto keepKey = [&] {
        if (client.key().empty() || client.key() == before) return;
        std::wstring key = widen(client.key());
        out.protectedKey = protectSecret(client.address(), key);
        wipe(key);
    };
    const R needed = client.status(out.status, out.detail);
    if (needed == R::NeedCode && !before.empty()) {
        out.keyRejected = true;
        client.setKey({});
    }
    const bool useSaved = needed == R::NeedCode && typed.empty() && openSecret(client.address(), saved.protectedCode, opened);
    if ((needed != R::NeedCode && needed != R::NeedPassword) || (typed.empty() && !useSaved)) {
        wipe(typed);
        keepKey();
        return needed;
    }
    const R result = client.login(needed, useSaved ? opened : typed, out.detail); // wipes what it is given
    wipe(typed);
    if (useSaved && result == R::Wrong) out.rejectedCode = saved.protectedCode;
    if (result != R::Ok) return result;
    keepKey(); // the code is used up, so this counts even if the next request fails
    return client.status(out.status, out.detail);
}

} // namespace viewer
