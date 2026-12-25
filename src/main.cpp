#include <windows.h>
#include <cmath>
#include <format>
#include <combaseapi.h>
#include <shellapi.h>
#include "models.h"
#include "quota.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <map>
#include <winrt/Microsoft.Windows.Widgets.Providers.h>
#include <winrt/Windows.Foundation.h>

using namespace std::chrono_literals;
using namespace winrt;
using namespace Microsoft::Windows::Widgets::Providers;

namespace {
constexpr std::wstring_view Definition = L"CopilotQuota";
HANDLE shutdownEvent{};
void ReleaseServer() noexcept {
    if (CoReleaseServerProcess() == 0) SetEvent(shutdownEvent);
}

WidgetUpdateRequestOptions MakeUpdate(hstring const& id, quota::Reading const& reading,
    quota::Billing const& billing = {}, quota::View const& view = {}) {
    WidgetUpdateRequestOptions update{id};
    update.Template(quota::CardTemplate);
    update.Data(quota::CardData(reading, billing, view));
    update.IsPlaceholderContent(box_value(reading.status == quota::Status::Loading)
        .as<winrt::Windows::Foundation::IReference<bool>>());
    return update;
}

struct State {
    std::mutex mutex;
    std::map<std::wstring, size_t> pages;
    // Widget id -> whether the settings card has been sent to the board's customization dialog.
    std::map<std::wstring, bool> customizing;
    // Widget ids whose customization dialog is opening; the board re-activates them right after.
    std::map<std::wstring, std::chrono::steady_clock::time_point> transitions;
    // Widget ids that just left customization; the board re-activates them once the dialog closes.
    std::map<std::wstring, std::chrono::steady_clock::time_point> closing;
    bool signingIn{};
    std::shared_ptr<std::atomic<bool>> cancelSignIn;
    std::wstring signInCode, signInUri, notice;
    std::atomic<bool> dirty{};
};

State& Shared() {
    static State state;
    return state;
}

quota::View ViewFor(hstring const& id) {
    quota::View view;
    auto& state = Shared();
    std::scoped_lock lock(state.mutex);
    if (auto found = state.pages.find(std::wstring(id)); found != state.pages.end()) view.page = found->second;
    view.signingIn = state.signingIn;
    view.signInCode = state.signInCode;
    view.signInUri = state.signInUri;
    view.notice = state.notice;
    return view;
}

bool Customizing(hstring const& id) {
    auto& state = Shared();
    std::scoped_lock lock(state.mutex);
    return state.customizing.contains(std::wstring(id));
}

std::chrono::steady_clock::time_point BeginCustomization(hstring const& id) {
    auto& state = Shared();
    std::scoped_lock lock(state.mutex);
    const std::wstring key(id);
    state.customizing[key] = false;
    state.closing.erase(key);
    return state.transitions[key] = std::chrono::steady_clock::now();
}

void EndCustomization(hstring const& id) {
    auto& state = Shared();
    std::scoped_lock lock(state.mutex);
    state.customizing.erase(std::wstring(id));
    state.closing[std::wstring(id)] = std::chrono::steady_clock::now();
}

// The activation that follows Done only re-shows content that was just published.
bool JustClosed(hstring const& id) {
    auto& state = Shared();
    std::scoped_lock lock(state.mutex);
    auto found = state.closing.find(std::wstring(id));
    if (found == state.closing.end()) return false;
    const bool recent = std::chrono::steady_clock::now() - found->second < 3s;
    state.closing.erase(found);
    return recent;
}

// Consumes a pending transition. Returns true when the caller should send the one update for it.
bool EndTransition(hstring const& id, std::optional<std::chrono::steady_clock::time_point> started = {}) {
    auto& state = Shared();
    std::scoped_lock lock(state.mutex);
    auto found = state.transitions.find(std::wstring(id));
    if (found == state.transitions.end() || (started && found->second != *started)) return false;
    const bool recent = std::chrono::steady_clock::now() - found->second < 3s;
    state.transitions.erase(found);
    return recent;
}

bool Transitioning(hstring const& id) {
    auto& state = Shared();
    std::scoped_lock lock(state.mutex);
    return state.transitions.contains(std::wstring(id));
}

// An activation after the settings card was shown means the dialog was dismissed without Done.
bool DialogDismissed(hstring const& id) {
    auto& state = Shared();
    std::scoped_lock lock(state.mutex);
    auto found = state.customizing.find(std::wstring(id));
    if (found == state.customizing.end() || !found->second) return false;
    state.customizing.erase(found);
    return true;
}

struct Provider : implements<Provider, IWidgetProvider, IWidgetProvider2, no_module_lock> {
    Provider() { CoAddRefServerProcess(); }
    ~Provider() { ReleaseServer(); }
    void CreateWidget(WidgetContext const& context) { Request(context, false, true); }
    void DeleteWidget(hstring const& id, hstring const&) {
        auto& state = Shared();
        std::scoped_lock lock(state.mutex);
        state.pages.erase(std::wstring(id));
        state.customizing.erase(std::wstring(id));
        state.transitions.erase(std::wstring(id));
        state.closing.erase(std::wstring(id));
    }
    // The board opens a dialog for customization and immediately deactivates and re-activates the widget.
    // Sending more than one update while it rebuilds the dialog can crash WidgetBoard, so each transition
    // publishes once: on that activation, or after a short fallback delay if it never arrives. Done publishes
    // the card immediately (any update closes the dialog) and skips the next activation; Sign out and Connect
    // likewise leave customization before they update the card.
    void OnCustomizationRequested(WidgetCustomizationRequestedArgs const& args) {
        const auto context = args.WidgetContext();
        if (context.DefinitionId() != Definition) return;
        Settle(context.Id(), BeginCustomization(context.Id()));
    }
    void OnActionInvoked(WidgetActionInvokedArgs const& args) {
        const auto context = args.WidgetContext();
        if (context.DefinitionId() != Definition) return;
        const auto verb = args.Verb();
        if (verb == L"refresh") Request(context, true);
        else if (verb == L"prevModels" || verb == L"nextModels") {
            const size_t count = Billing().models.size();
            const size_t pages = std::max<size_t>(1, (count + 3) / 4);
            {
                auto& state = Shared();
                std::scoped_lock lock(state.mutex);
                auto& page = state.pages[std::wstring(context.Id())];
                page = verb == L"prevModels" ? (page ? page - 1 : 0) : std::min(page + 1, pages - 1);
            }
            Repaint(context.Id());
        }
        else if (verb == L"connect") {
            EndCustomization(context.Id());
            Connect(context.Id());
        }
        else if (verb == L"signOut") {
            EndCustomization(context.Id());
            SignOut(context.Id());
        }
        else if (verb == L"exitCustomization") {
            EndCustomization(context.Id());
            Request(context, false);
        }
        else if (verb == L"cancelConnect") {
            auto& state = Shared();
            std::scoped_lock lock(state.mutex);
            if (state.cancelSignIn) *state.cancelSignIn = true;
        }
    }
    void OnWidgetContextChanged(WidgetContextChangedArgs const&) {}
    void Activate(WidgetContext const& context) {
        if (context.DefinitionId() != Definition) return;
        const auto id = context.Id();
        if (EndTransition(id)) {
            ShowSettings(id);
            return;
        }
        if (JustClosed(id)) return;
        DialogDismissed(id);
        if (Customizing(id)) return;
        Request(context, false);
    }
    void Deactivate(hstring const&) {}

private:
    static quota::Billing& Billing() {
        static quota::Billing billing;
        return billing;
    }

    static quota::Reading& Latest() {
        static quota::Reading latest;
        return latest;
    }

    static std::mutex& RefreshMutex() {
        static std::mutex mutex;
        return mutex;
    }

    static void Send(WidgetUpdateRequestOptions const& update) {
        static std::mutex mutex;
        std::scoped_lock lock(mutex);
        WidgetManager::GetDefault().UpdateWidget(update);
    }

    static void Publish(hstring const& id, quota::Reading const& reading) {
        if (Customizing(id) || Transitioning(id)) return;
        Send(MakeUpdate(id, reading, Billing(), ViewFor(id)));
    }

    static void ShowSettings(hstring const& id) {
        {
            auto& state = Shared();
            std::scoped_lock lock(state.mutex);
            auto found = state.customizing.find(std::wstring(id));
            if (found == state.customizing.end()) return;
            found->second = true;
        }
        WidgetUpdateRequestOptions update{id};
        update.Template(quota::SettingsTemplate);
        update.Data(quota::SettingsData(models::Account(), models::Connected()));
        Send(update);
    }

    fire_and_forget Settle(hstring id, std::chrono::steady_clock::time_point started) {
        auto lifetime = get_strong();
        try {
            co_await winrt::resume_after(1s);
            if (EndTransition(id, started)) ShowSettings(id);
        } catch (...) {
            OutputDebugStringW(L"Copilot Quota: customization update failed.\n");
        }
    }

    fire_and_forget SignOut(hstring id) {
        auto lifetime = get_strong();
        try {
            co_await resume_background();
            auto& state = Shared();
            {
                std::scoped_lock lock(state.mutex);
                if (state.cancelSignIn) *state.cancelSignIn = true;
            }
            std::scoped_lock lock(RefreshMutex());
            const bool removed = models::SignOut();
            Billing() = {};
            Latest() = {quota::Status::NotConnected};
            {
                std::scoped_lock stateLock(state.mutex);
                state.pages.clear();
                state.notice = removed ? L"" : L"Could not remove the saved GitHub token.";
            }
            state.dirty = true;
            Publish(id, Latest());
        } catch (...) {
            OutputDebugStringW(L"Copilot Quota: sign-out failed.\n");
        }
    }

    fire_and_forget Repaint(hstring id) {
        auto lifetime = get_strong();
        try {
            co_await resume_background();
            std::unique_lock lock(RefreshMutex(), std::try_to_lock);
            if (lock) Publish(id, Latest());
        } catch (...) {
            OutputDebugStringW(L"Copilot Quota: repaint failed.\n");
        }
    }

    fire_and_forget Connect(hstring id) {
        auto lifetime = get_strong();
        auto& state = Shared();
        std::shared_ptr<std::atomic<bool>> cancel;
        {
            std::scoped_lock lock(state.mutex);
            if (state.signingIn) co_return;
            state.signingIn = true;
            state.signInCode.clear();
            state.signInUri.clear();
            state.notice.clear();
            cancel = state.cancelSignIn = std::make_shared<std::atomic<bool>>(false);
        }
        CoAddRefServerProcess();
        std::wstring error;
        try {
            co_await resume_background();
            Repaint(id);
            error = models::SignIn([&](std::wstring const& code, std::wstring const& uri) {
                {
                    std::scoped_lock lock(state.mutex);
                    state.signInCode = code;
                    state.signInUri = uri;
                }
                Repaint(id);
            }, *cancel);
        } catch (...) {
            error = L"GitHub sign-in failed. Choose Connect to try again.";
        }
        {
            std::scoped_lock lock(state.mutex);
            state.signingIn = false;
            state.cancelSignIn.reset();
            state.notice = error;
        }
        state.dirty = true;
        Refresh(id, true, false);
        ReleaseServer();
    }

    void Request(WidgetContext const& context, bool force, bool firstPin = false) {
        if (context.DefinitionId() == Definition) Refresh(context.Id(), force, firstPin);
    }

    fire_and_forget Refresh(hstring id, bool force, bool firstPin) {
        auto lifetime = get_strong();
        try {
            co_await resume_background();
            auto& latest = Latest();
            static auto lastAttempt = std::chrono::steady_clock::time_point::min();
            std::scoped_lock lock(RefreshMutex());
            const bool dirty = Shared().dirty.exchange(false);

            const auto now = quota::Clock::now();
            const bool expired = latest.balance && latest.balance->reset && *latest.balance->reset <= now;
            const auto tick = std::chrono::steady_clock::now();
            if (!expired && !dirty && lastAttempt != std::chrono::steady_clock::time_point::min() &&
                tick - lastAttempt < (force ? 3s : 60s)) {
                Publish(id, latest);
                co_return;
            }
            if (expired) latest = {};
            if (firstPin || expired) {
                try {
                    Publish(id, {quota::Status::Loading});
                } catch (hresult_error const&) {
                    OutputDebugStringW(L"Copilot Quota: could not publish loading state.\n");
                }
            }
            static auto lastBilling = std::chrono::steady_clock::time_point::min();
            if (force || dirty || lastBilling == std::chrono::steady_clock::time_point::min() ||
                std::chrono::steady_clock::now() - lastBilling >= 5min || Billing().connected != models::Connected()) {
                auto billing = models::ReadBilling();
                if (billing.ok || !Billing().ok || !billing.connected) Billing() = std::move(billing);
                lastBilling = std::chrono::steady_clock::now();
            }
            auto fresh = models::ReadQuota();
            if (!fresh.balance && fresh.status == quota::Status::Unavailable && Billing().ok) {
                fresh = quota::FromBilling(Billing(), quota::Clock::now());
            }
            if (fresh.balance || fresh.status == quota::Status::NotConnected ||
                fresh.status == quota::Status::Reconnect || !latest.balance ||
                (latest.balance->reset && *latest.balance->reset <= quota::Clock::now())) {
                latest = std::move(fresh);
            } else {
                latest.status = fresh.status;
            }
            lastAttempt = std::chrono::steady_clock::now();
            Publish(id, latest);
        } catch (...) {
            OutputDebugStringW(L"Copilot Quota: widget update failed.\n");
        }
    }
};

struct Factory : implements<Factory, IClassFactory, no_module_lock> {
    HRESULT __stdcall CreateInstance(IUnknown* outer, REFIID iid, void** result) noexcept override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        try {
            return make<Provider>().as(iid, result);
        } catch (...) {
            return to_hresult();
        }
    }
    HRESULT __stdcall LockServer(BOOL lock) noexcept override {
        if (lock) CoAddRefServerProcess();
        else ReleaseServer();
        return S_OK;
    }
};

int RunServer() {
    init_apartment();
    shutdownEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!shutdownEvent) {
        uninit_apartment();
        return 1;
    }
    DWORD registration{};
    int result = 1;
    {
        auto factory = make<Factory>();
        if (SUCCEEDED(CoRegisterClassObject(quota::ProviderId, factory.get(), CLSCTX_LOCAL_SERVER,
            REGCLS_MULTIPLEUSE, &registration))) {
            result = WaitForSingleObject(shutdownEvent, INFINITE) == WAIT_OBJECT_0 ? 0 : 1;
            CoRevokeClassObject(registration);
        }
    }
    uninit_apartment();
    CloseHandle(shutdownEvent);
    return result;
}

int CheckPlatform() {
    init_apartment();
    auto result = []() -> int {
        try {
            auto provider = create_instance<IWidgetProvider>(quota::ProviderId, CLSCTX_LOCAL_SERVER);
            auto manager = WidgetManager::GetDefault();
            if (!manager) return 1;
            manager.GetWidgetInfos();
            const auto reading = models::ReadQuota();
            if (!reading.balance) return 2;
            auto update = MakeUpdate(L"00000000-0000-0000-0000-000000000000", reading);
            return update.Template().empty() || update.Data().empty() ? 3 : 0;
        } catch (hresult_error const& error) {
            return error.code();
        }
    }();
    uninit_apartment();
    return result;
}
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR command, int) {
    try {
        std::wstring_view args(command);
        while (!args.empty() && (args.back() == L' ' || args.back() == L'\t')) args.remove_suffix(1);
        if (args.find(L"--widget-server") != args.npos || args.find(L"-Embedding") != args.npos) return RunServer();
        if (args == L"--check-platform") return CheckPlatform();
        return 0;
    } catch (...) {
        return 1;
    }
}
