#include "SignIn.h"
#include <wincrypt.h>

namespace viewer {
namespace {

std::string purpose(const Address& address) { return "OptiRemoteViewer code for " + address.full(); }

DATA_BLOB blob(const void* data, size_t size) { return {DWORD(size), static_cast<BYTE*>(const_cast<void*>(data))}; }

void wipe(std::wstring& s) { SecureZeroMemory(s.data(), s.size() * sizeof(wchar_t)); s.clear(); }

} // namespace

std::string protectCode(const Address& address, std::wstring_view code) {
    const std::string bound = purpose(address);
    DATA_BLOB in = blob(code.data(), code.size() * sizeof(wchar_t)), entropy = blob(bound.data(), bound.size()), sealed{};
    if (code.empty() || !CryptProtectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &sealed)) return {};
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

bool openCode(const Address& address, const std::string& protectedCode, std::wstring& code) {
    DWORD n = 0;
    if (protectedCode.empty() || !CryptStringToBinaryA(protectedCode.data(), DWORD(protectedCode.size()), CRYPT_STRING_BASE64, nullptr, &n, nullptr, nullptr))
        return false;
    std::vector<BYTE> raw(n);
    if (!CryptStringToBinaryA(protectedCode.data(), DWORD(protectedCode.size()), CRYPT_STRING_BASE64, raw.data(), &n, nullptr, nullptr)) return false;
    const std::string bound = purpose(address);
    DATA_BLOB in = blob(raw.data(), n), entropy = blob(bound.data(), bound.size()), out{};
    if (!CryptUnprotectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    code.assign(reinterpret_cast<const wchar_t*>(out.pbData), out.cbData / sizeof(wchar_t));
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return !code.empty();
}

HostClient::Result signIn(HostClient& client, std::wstring& typed, const std::string& savedCode, SignIn& out) {
    using R = HostClient::Result;
    const R needed = client.status(out.status, out.detail);
    std::wstring saved;
    const bool useSaved = needed == R::NeedCode && typed.empty() && openCode(client.address(), savedCode, saved);
    if ((needed != R::NeedCode && needed != R::NeedPassword) || (typed.empty() && !useSaved)) {
        wipe(typed);
        return needed;
    }
    std::string typedCode;
    if (needed == R::NeedCode && !useSaved) typedCode = protectCode(client.address(), typed);
    const R result = client.login(needed, useSaved ? saved : typed, out.detail); // wipes what it is given
    if (useSaved && result == R::Wrong) out.rejectedCode = savedCode;
    if (result != R::Ok) return result;
    out.protectedCode = std::move(typedCode);
    return client.status(out.status, out.detail);
}

} // namespace viewer
