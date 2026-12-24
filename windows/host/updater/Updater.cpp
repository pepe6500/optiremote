#include "Updater.h"
#include "UpdaterInternal.h"
#include "I18n.h"
#include "Tailnet.h"
#include "WinFs.h"
#include <windows.h>
#include <algorithm>
#include <condition_variable>
#include <cwchar>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace tv::updater {
namespace detail {

std::wstring selfExecutablePath() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return n ? std::wstring(buf, buf + n) : std::wstring();
}

std::wstring selfExecutableDir() {
    return fs::parentPath(selfExecutablePath());
}

bool pathsEquivalent(const std::wstring& a, const std::wstring& b) {
    if (a.empty() || b.empty()) return false;
    if (fs::equivalent(a, b)) return true;
    auto na = fs::stripTrailingSeparators(fs::normalize(a));
    auto nb = fs::stripTrailingSeparators(fs::normalize(b));
    return _wcsicmp(na.c_str(), nb.c_str()) == 0;
}

} // namespace detail

namespace {

std::wstring regReadString(HKEY root, const wchar_t* subkey, const wchar_t* valueName) {
    DWORD size = 0;
    if (RegGetValueW(root, subkey, valueName, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS || size == 0)
        return {};
    std::wstring out(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(root, subkey, valueName, RRF_RT_REG_SZ, nullptr, out.data(), &size) != ERROR_SUCCESS)
        return {};
    while (!out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}

} // namespace

std::string currentVersion() {
    auto version = update::fileVersion(detail::selfExecutablePath());
    return version.empty() ? "1.0.0" : version;
}

bool isInstalledBuild() {
    auto dir = detail::selfExecutableDir();
    if (dir.empty()) return false;
    if (fs::exists(fs::join(dir, L"Uninstall.exe"))) return true;
    for (HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
        auto loc = regReadString(root, L"Software\\TailRemote", L"InstallLocation");
        if (!loc.empty() && detail::pathsEquivalent(loc, dir)) return true;
        auto uninst = regReadString(root, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\TailRemote", L"InstallLocation");
        if (!uninst.empty() && detail::pathsEquivalent(uninst, dir)) return true;
    }
    return false;
}

std::string detail::describe(update::Failure failure, const std::string& lang) {
    using i18n::Key;
    const Key key = failure == update::Failure::Unreachable ? Key::UpdateErrUnreachable
                  : failure == update::Failure::Untrusted   ? Key::UpdateErrUntrusted
                  : failure == update::Failure::Damaged     ? Key::UpdateErrDamaged
                                                            : Key::UpdateErrInstall;
    return i18n::toUtf8(i18n::tr(lang, key));
}

CheckResult checkForUpdates(const std::string& resolvedLang, bool manual,
                            const std::string& skippedVersion) {
    CheckResult res;
    res.currentVersion = currentVersion();
    const bool setup = isInstalledBuild();
    update::Release release;
    const auto failure = update::fetchRelease(setup ? update::kHostSetup : update::kHostZip, release);
    if (failure != update::Failure::None) {
        res.error = detail::describe(failure, resolvedLang);
        return res;
    }
    res.ok = true;
    if (!update::isNewerVersion(release.version, res.currentVersion)) return res;
    if (!manual && release.version == skippedVersion) return res;
    res.updateAvailable = true;
    res.info = {std::move(release.version), std::move(release.notes), std::move(release.package), setup};
    return res;
}

struct RemoteManager::Impl {
    mutable std::mutex mutex;
    std::condition_variable callbackCv;
    StateCallback onStateChanged;
    int activeCallbacks = 0;
    RemoteSnapshot state;
    std::optional<UpdateInfo> lastAvailable;
    bool checking = false;
    ULONGLONG lastCheckedAtMs = 0;

    Impl() {
        state.current = currentVersion();
    }

    void notify(const RemoteSnapshot& snap) {
        StateCallback cb;
        {
            std::lock_guard lock(mutex);
            if (!onStateChanged) return;
            cb = onStateChanged;
            ++activeCallbacks;
        }
        auto& active = activeNotifyStack();
        active.push_back(this);
        struct Guard {
            Impl* self;
            ~Guard() {
                auto& s = activeNotifyStack();
                for (auto it = s.rbegin(); it != s.rend(); ++it) {
                    if (*it == self) {
                        s.erase(std::next(it).base());
                        break;
                    }
                }
                std::lock_guard lock(self->mutex);
                --self->activeCallbacks;
                self->callbackCv.notify_all();
            }
        } guard{this};
        cb(snap);
    }

    static std::vector<const Impl*>& activeNotifyStack() {
        thread_local std::vector<const Impl*> stack;
        return stack;
    }
};

RemoteManager::RemoteManager() : impl_(std::make_shared<Impl>()) {}
RemoteManager::~RemoteManager() {
    if (impl_) setOnStateChanged(nullptr);
}

void RemoteManager::setOnStateChanged(StateCallback cb) {
    std::unique_lock lock(impl_->mutex);
    impl_->onStateChanged = std::move(cb);
    if (!impl_->onStateChanged) {
        for (const Impl* p : Impl::activeNotifyStack()) {
            if (p == impl_.get()) return;
        }
        impl_->callbackCv.wait(lock, [&] { return impl_->activeCallbacks == 0; });
    }
}

RemoteSnapshot RemoteManager::snapshot() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->state;
}

void RemoteManager::checkIfStale(const std::string& resolvedLang, const std::string& skippedVersion,
                                 uint64_t minIntervalMs) {
    {
        std::lock_guard lock(impl_->mutex);
        const ULONGLONG now = GetTickCount64();
        if (impl_->lastCheckedAtMs != 0 && (now - impl_->lastCheckedAtMs) < minIntervalMs) {
            return;
        }
    }
    checkAsync(resolvedLang, skippedVersion);
}

void RemoteManager::checkAsync(const std::string& resolvedLang, const std::string& skippedVersion) {
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->checking ||
            impl_->state.phase == RemotePhase::Downloading ||
            impl_->state.phase == RemotePhase::Verifying ||
            impl_->state.phase == RemotePhase::Installing) {
            return;
        }
        impl_->checking = true;
        impl_->lastCheckedAtMs = GetTickCount64();
    }
    std::weak_ptr<Impl> weak = impl_;
    std::thread([weak, resolvedLang, skippedVersion] {
        auto res = checkForUpdates(resolvedLang, false, skippedVersion);
        auto impl = weak.lock();
        if (!impl) return;
        RemoteSnapshot snap;
        bool changed = false;
        {
            std::lock_guard lock(impl->mutex);
            impl->checking = false;
            if (impl->state.phase == RemotePhase::Downloading ||
                impl->state.phase == RemotePhase::Verifying ||
                impl->state.phase == RemotePhase::Installing) {
                return;
            }
            if (res.ok && res.updateAvailable) {
                const bool same = impl->state.phase == RemotePhase::Available &&
                                  impl->state.available == res.info.version &&
                                  impl->state.notes == res.info.notes;
                impl->lastAvailable = res.info;
                impl->state.current = res.currentVersion;
                impl->state.available = res.info.version;
                impl->state.notes = res.info.notes;
                impl->state.phase = RemotePhase::Available;
                impl->state.progress = 0.0;
                impl->state.error.clear();
                changed = !same;
            } else if (res.ok && !res.updateAvailable && impl->state.phase != RemotePhase::Idle) {
                impl->lastAvailable.reset();
                impl->state.available.clear();
                impl->state.notes.clear();
                impl->state.phase = RemotePhase::Idle;
                impl->state.progress = 0.0;
                impl->state.error.clear();
                changed = true;
            }
            snap = impl->state;
        }
        if (changed) impl->notify(snap);
    }).detach();
}

CheckResult RemoteManager::checkNow(const std::string& resolvedLang, bool manual,
                                    const std::string& skippedVersion) {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->lastCheckedAtMs = GetTickCount64();
    }
    auto res = checkForUpdates(resolvedLang, manual, skippedVersion);
    RemoteSnapshot snap;
    bool changed = false;
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->state.phase != RemotePhase::Downloading &&
            impl_->state.phase != RemotePhase::Verifying &&
            impl_->state.phase != RemotePhase::Installing) {
            if (res.ok && res.updateAvailable) {
                const bool same = impl_->state.phase == RemotePhase::Available &&
                                  impl_->state.available == res.info.version &&
                                  impl_->state.notes == res.info.notes;
                impl_->lastAvailable = res.info;
                impl_->state.current = res.currentVersion;
                impl_->state.available = res.info.version;
                impl_->state.notes = res.info.notes;
                impl_->state.phase = RemotePhase::Available;
                impl_->state.progress = 0.0;
                impl_->state.error.clear();
                changed = !same;
            } else if (res.ok && !res.updateAvailable && impl_->state.phase != RemotePhase::Idle) {
                impl_->lastAvailable.reset();
                impl_->state.available.clear();
                impl_->state.notes.clear();
                impl_->state.phase = RemotePhase::Idle;
                impl_->state.progress = 0.0;
                impl_->state.error.clear();
                changed = true;
            }
        }
        snap = impl_->state;
    }
    if (changed) impl_->notify(snap);
    return res;
}

bool RemoteManager::installAvailable(bool relaunchPanel,
                                     unsigned long panelPid,
                                     const std::string& manualRefreshLang) {
    bool needsManualRefresh = false;
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->state.phase == RemotePhase::Downloading ||
            impl_->state.phase == RemotePhase::Verifying ||
            impl_->state.phase == RemotePhase::Installing) {
            return true;
        }
        if (!impl_->lastAvailable && !manualRefreshLang.empty()) {
            needsManualRefresh = true;
        }
    }
    if (needsManualRefresh) {
        auto check = checkForUpdates(manualRefreshLang, true, "");
        if (check.ok && check.updateAvailable) {
            std::lock_guard lock(impl_->mutex);
            if (impl_->state.phase == RemotePhase::Idle || impl_->state.phase == RemotePhase::Error) {
                impl_->lastAvailable = check.info;
                impl_->state.current = check.currentVersion;
                impl_->state.available = check.info.version;
                impl_->state.notes = check.info.notes;
                impl_->state.phase = RemotePhase::Available;
                impl_->state.progress = 0.0;
                impl_->state.error.clear();
            }
        }
    }

    UpdateInfo release;
    RemoteSnapshot snap;
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->state.phase == RemotePhase::Downloading ||
            impl_->state.phase == RemotePhase::Verifying ||
            impl_->state.phase == RemotePhase::Installing) {
            return true;
        }
        if ((impl_->state.phase != RemotePhase::Available && impl_->state.phase != RemotePhase::Error) ||
            !impl_->lastAvailable) {
            return false;
        }
        release = *impl_->lastAvailable;
        impl_->state.available = release.version;
        impl_->state.notes = release.notes;
        impl_->state.phase = RemotePhase::Downloading;
        impl_->state.progress = 0.0;
        impl_->state.error.clear();
        snap = impl_->state;
    }
    impl_->notify(snap);

    std::weak_ptr<Impl> weak = impl_;
    std::thread([weak, release, relaunchPanel, panelPid] {
        auto emitPhase = [&](RemotePhase phase, double progress, const std::string& err) {
            auto impl = weak.lock();
            if (!impl) return;
            RemoteSnapshot s;
            {
                std::lock_guard lock(impl->mutex);
                impl->state.phase = phase;
                impl->state.progress = progress;
                impl->state.error = err;
                s = impl->state;
            }
            impl->notify(s);
        };

        auto res = downloadAndApplyUpdate(
            release,
            resolvedLanguage(),
            relaunchPanel,
            panelPid,
            [&](ApplyStage stage) {
                if (stage == ApplyStage::Downloading) {
                    emitPhase(RemotePhase::Downloading, 0.0, {});
                } else if (stage == ApplyStage::Verifying) {
                    emitPhase(RemotePhase::Verifying, 1.0, {});
                } else if (stage == ApplyStage::Installing) {
                    emitPhase(RemotePhase::Installing, 1.0, {});
                    // Flush state before restart.
                    Sleep(150);
                }
            },
            [&](double progress) {
                auto impl = weak.lock();
                if (!impl) return;
                RemoteSnapshot s;
                {
                    std::lock_guard lock(impl->mutex);
                    if (impl->state.phase != RemotePhase::Downloading) return;
                    impl->state.progress = std::clamp(progress, 0.0, 1.0);
                    s = impl->state;
                }
                impl->notify(s);
            });

        if (!res.ok) {
            emitPhase(RemotePhase::Error, 0.0, res.error);
        }
    }).detach();
    return true;
}

} // namespace tv::updater
