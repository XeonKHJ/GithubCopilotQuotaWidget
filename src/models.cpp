#include "models.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <thread>
#include <wincred.h>
#include <winhttp.h>
#include <shellapi.h>
#include <winrt/Windows.Foundation.Collections.h>

using namespace winrt;
using namespace Windows::Data::Json;

namespace models {
namespace {
constexpr wchar_t CredentialTarget[] = L"CopilotQuotaWidget.GitHubBilling";
constexpr char ClientId[] = "Iv23liMP4cA89oXogYqq";
constexpr wchar_t FormHeaders[] = L"Accept: application/json\r\nContent-Type: application/x-www-form-urlencoded\r\n";
constexpr wchar_t ApiHeaders[] = L"\r\nAccept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2026-03-10\r\n";

bool ValidLogin(std::wstring_view login) {
    return !login.empty() && login.size() <= 39 && std::all_of(login.begin(), login.end(), [](wchar_t c) {
        return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'-';
    });
}

bool Alnum(wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9'); }

bool ValidToken(std::wstring_view token, std::wstring_view prefix) {
    return token.starts_with(prefix) && token.size() > prefix.size() && token.size() <= 512 &&
        std::all_of(token.begin() + prefix.size(), token.end(), [](wchar_t c) { return Alnum(c) || c == L'_'; });
}

template <typename T>
struct Secret {
    T value;
    Secret() = default;
    explicit Secret(T text) : value(std::move(text)) {}
    Secret(Secret const&) = delete;
    Secret& operator=(Secret const&) = delete;
    ~Secret() { clear(); }
    void clear() {
        if (!value.empty()) SecureZeroMemory(value.data(), value.size() * sizeof(value[0]));
        value.clear();
    }
};

struct Http {
    HINTERNET value;
    ~Http() { if (value) WinHttpCloseHandle(value); }
};

struct Response {
    DWORD status{};
    Secret<std::string> body;
};

thread_local DWORD lastHttpError{};

std::unique_ptr<Response> SendOnce(wchar_t const* host, wchar_t const* verb, std::wstring const& path,
    std::wstring const& headers, std::string const& body);

std::unique_ptr<Response> Send(wchar_t const* host, wchar_t const* verb, std::wstring const& path,
    std::wstring const& headers, std::string const& body) {
    lastHttpError = 0;
    return SendOnce(host, verb, path, headers, body);
}

std::unique_ptr<Response> SendOnce(wchar_t const* host, wchar_t const* verb, std::wstring const& path,
    std::wstring const& headers, std::string const& body) {
    auto fail = [] { if (!lastHttpError) lastHttpError = GetLastError(); return std::unique_ptr<Response>{}; };
    Http session{WinHttpOpen(L"CopilotQuotaWidget/1.4", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.value) return fail();
    WinHttpSetTimeouts(session.value, 8000, 8000, 8000, 8000);
    Http connection{WinHttpConnect(session.value, host, INTERNET_DEFAULT_HTTPS_PORT, 0)};
    if (!connection.value) return fail();
    Http request{WinHttpOpenRequest(connection.value, verb, path.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)};
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS;
    if (!request.value || !WinHttpSetOption(request.value, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled))) return fail();
    const auto length = static_cast<DWORD>(body.size());
    if (!WinHttpSendRequest(request.value, headers.c_str(), static_cast<DWORD>(headers.size()),
        length ? const_cast<char*>(body.data()) : WINHTTP_NO_REQUEST_DATA, length, length, 0) ||
        !WinHttpReceiveResponse(request.value, nullptr)) return fail();
    auto response = std::make_unique<Response>();
    DWORD size = sizeof(response->status);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &response->status, &size, WINHTTP_NO_HEADER_INDEX)) return fail();
    char chunk[8192];
    DWORD count{};
    do {
        if (!WinHttpReadData(request.value, chunk, sizeof(chunk), &count) ||
            response->body.value.size() + count > 8 * 1024 * 1024) return fail();
        response->body.value.append(chunk, count);
    } while (count != 0);
    SecureZeroMemory(chunk, sizeof(chunk));
    return response;
}

JsonObject ParseObject(Response const& response) {
    JsonObject object{nullptr};
    if (!JsonObject::TryParse(to_hstring(response.body.value), object)) return nullptr;
    return object;
}

int64_t Now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

struct Stored {
    std::wstring login;
    Secret<std::wstring> access, refresh;
    int64_t expires{};
    bool classic{};
};

std::unique_ptr<Stored> ReadStored() {
    PCREDENTIALW credential{};
    if (!CredReadW(CredentialTarget, CRED_TYPE_GENERIC, 0, &credential)) return {};
    auto stored = std::make_unique<Stored>();
    stored->login = credential->UserName ? credential->UserName : L"";
    const auto bytes = credential->CredentialBlobSize;
    if (bytes && bytes % sizeof(wchar_t) == 0) {
        const std::wstring_view blob(reinterpret_cast<wchar_t const*>(credential->CredentialBlob), bytes / sizeof(wchar_t));
        if (ValidToken(blob, L"ghp_")) {
            stored->access.value = blob;
            stored->classic = true;
        } else {
            JsonObject object{nullptr};
            Secret<std::wstring> text{std::wstring(blob)};
            try {
                if (JsonObject::TryParse(text.value, object)) {
                    stored->access.value = object.GetNamedString(L"access", L"");
                    stored->refresh.value = object.GetNamedString(L"refresh", L"");
                    stored->expires = static_cast<int64_t>(object.GetNamedNumber(L"expires", 0));
                }
            } catch (hresult_error const&) {}
        }
        SecureZeroMemory(credential->CredentialBlob, bytes);
    }
    CredFree(credential);
    return stored;
}

bool Save(Stored const& token) {
    Secret<std::wstring> blob{std::format(LR"({{"access":"{}","refresh":"{}","expires":{}}})",
        token.access.value, token.refresh.value, token.expires)};
    std::wstring login = token.login;
    CREDENTIALW credential{};
    credential.Type = CRED_TYPE_GENERIC;
    credential.TargetName = const_cast<LPWSTR>(CredentialTarget);
    credential.CredentialBlobSize = static_cast<DWORD>(blob.value.size() * sizeof(wchar_t));
    credential.CredentialBlob = reinterpret_cast<LPBYTE>(blob.value.data());
    credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
    credential.UserName = login.data();
    return CredWriteW(&credential, 0);
}

struct TokenLock {
    HANDLE handle{CreateMutexW(nullptr, FALSE, L"Local\\CopilotQuotaWidget.Token")};
    bool owned{handle && WaitForSingleObject(handle, 30000) != WAIT_TIMEOUT};
    ~TokenLock() {
        if (owned) ReleaseMutex(handle);
        if (handle) CloseHandle(handle);
    }
};

enum class Grant { Ok, Pending, SlowDown, Denied, Expired, Failed };

Grant Exchange(std::string const& form, Stored& out) {
    auto response = Send(L"github.com", L"POST", L"/login/oauth/access_token", FormHeaders, form);
    if (!response || response->status != 200) return Grant::Failed;
    try {
        auto object = ParseObject(*response);
        if (!object) return Grant::Failed;
        const auto error = object.GetNamedString(L"error", L"");
        if (error == L"authorization_pending") return Grant::Pending;
        if (error == L"slow_down") return Grant::SlowDown;
        if (error == L"expired_token") return Grant::Expired;
        if (error == L"access_denied" || error == L"bad_refresh_token") return Grant::Denied;
        if (!error.empty()) return Grant::Failed;
        out.access.value = object.GetNamedString(L"access_token", L"");
        out.refresh.value = object.GetNamedString(L"refresh_token", L"");
        if (!ValidToken(out.access.value, L"ghu_")) return Grant::Failed;
        if (!out.refresh.value.empty() && !ValidToken(out.refresh.value, L"ghr_")) out.refresh.clear();
        const double lifetime = object.GetNamedNumber(L"expires_in", 0);
        out.expires = std::isfinite(lifetime) && lifetime > 0 ? Now() + static_cast<int64_t>(lifetime) : 0;
        return Grant::Ok;
    } catch (hresult_error const&) {
        return Grant::Failed;
    }
}

enum class Auth { Ok, Missing, Reconnect, Offline };

Auth Authorize(std::wstring& login, Secret<std::wstring>& token) {
    TokenLock lock;
    auto stored = ReadStored();
    if (!stored) return Auth::Missing;
    login = stored->login;
    auto reconnect = [] {
        CredDeleteW(CredentialTarget, CRED_TYPE_GENERIC, 0);
        return Auth::Reconnect;
    };
    if (!ValidLogin(login)) return reconnect();
    if (stored->classic || (ValidToken(stored->access.value, L"ghu_") &&
        (stored->expires == 0 || Now() < stored->expires - 300))) {
        token.value = stored->access.value;
        return Auth::Ok;
    }
    if (!ValidToken(stored->refresh.value, L"ghr_")) return reconnect();
    Stored fresh;
    fresh.login = login;
    Secret<std::string> form{std::string("client_id=") + ClientId + "&grant_type=refresh_token&refresh_token=" +
        to_string(stored->refresh.value)};
    const auto grant = Exchange(form.value, fresh);
    if (grant == Grant::Failed) return Auth::Offline;
    if (grant != Grant::Ok) return reconnect();
    if (fresh.refresh.value.empty()) fresh.refresh.value = stored->refresh.value;
    Save(fresh);
    token.value = fresh.access.value;
    return Auth::Ok;
}

quota::Billing Fail(std::wstring message, bool connected = true) {
    quota::Billing billing;
    billing.connected = connected;
    billing.message = std::move(message);
    return billing;
}

}

std::wstring SignIn(std::function<void(std::wstring const&, std::wstring const&)> const& progress,
    std::atomic<bool> const& cancelled) {
    std::unique_ptr<Response> response;
    for (int attempt = 0; attempt < 3 && !cancelled; ++attempt) {
        if (attempt) Sleep(1000);
        response = Send(L"github.com", L"POST", L"/login/device/code", FormHeaders, std::string("client_id=") + ClientId);
        if (response && response->status < 500) break;
    }
    if (cancelled) return L"GitHub sign-in cancelled.";
    if (!response) return std::format(L"Could not reach GitHub sign-in (error {}).", lastHttpError);
    if (response->status != 200) return std::format(L"GitHub sign-in returned HTTP {}.", response->status);
    std::wstring code, uri;
    Secret<std::wstring> device;
    double interval = 5, lifetime = 900;
    try {
        auto object = ParseObject(*response);
        if (!object) return L"GitHub returned an unexpected sign-in response.";
        device.value = object.GetNamedString(L"device_code", L"");
        code = object.GetNamedString(L"user_code", L"");
        uri = object.GetNamedString(L"verification_uri", L"");
        interval = object.GetNamedNumber(L"interval", 5);
        lifetime = object.GetNamedNumber(L"expires_in", 900);
    } catch (hresult_error const&) {
        return L"GitHub returned an unexpected sign-in response.";
    }
    const bool codeOk = !code.empty() && code.size() <= 16 &&
        std::all_of(code.begin(), code.end(), [](wchar_t c) { return Alnum(c) || c == L'-'; });
    if (!codeOk || device.value.empty() || device.value.size() > 128 ||
        !std::all_of(device.value.begin(), device.value.end(), Alnum) || !uri.starts_with(L"https://github.com/")) {
        return L"GitHub returned an unexpected sign-in response.";
    }
    interval = std::isfinite(interval) ? std::clamp(interval, 1.0, 60.0) : 5;
    lifetime = std::isfinite(lifetime) ? std::clamp(lifetime, 60.0, 1800.0) : 900;

    if (OpenClipboard(nullptr)) {
        EmptyClipboard();
        if (auto memory = GlobalAlloc(GMEM_MOVEABLE, (code.size() + 1) * sizeof(wchar_t))) {
            if (auto target = static_cast<wchar_t*>(GlobalLock(memory))) {
                std::copy(code.begin(), code.end(), target);
                target[code.size()] = L'\0';
                GlobalUnlock(memory);
                if (!SetClipboardData(CF_UNICODETEXT, memory)) GlobalFree(memory);
            } else {
                GlobalFree(memory);
            }
        }
        CloseClipboard();
    }
    ShellExecuteW(nullptr, L"open", uri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    progress(code, uri);

    Secret<std::string> form{std::string("client_id=") + ClientId + "&device_code=" + to_string(device.value) +
        "&grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code"};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(static_cast<int>(lifetime));
    while (std::chrono::steady_clock::now() < deadline) {
        const auto wake = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<int>(interval * 1000));
        while (std::chrono::steady_clock::now() < wake) {
            if (cancelled) return L"GitHub sign-in cancelled.";
            Sleep(200);
        }
        Stored token;
        switch (Exchange(form.value, token)) {
        case Grant::Pending: continue;
        case Grant::SlowDown: interval += 5; continue;
        case Grant::Denied: return L"GitHub sign-in was declined.";
        case Grant::Expired: return L"The sign-in code expired. Choose Connect to try again.";
        case Grant::Failed: return L"GitHub sign-in failed. Choose Connect to try again.";
        case Grant::Ok: break;
        }
        Secret<std::wstring> headers{L"Authorization: Bearer " + token.access.value + ApiHeaders};
        auto user = Send(L"api.github.com", L"GET", L"/user", headers.value, {});
        if (!user || user->status != 200) return L"Signed in, but could not read your GitHub account.";
        try {
            auto object = ParseObject(*user);
            token.login = object ? std::wstring(object.GetNamedString(L"login", L"")) : L"";
        } catch (hresult_error const&) {}
        if (!ValidLogin(token.login)) return L"Signed in, but GitHub returned an unexpected account.";
        TokenLock lock;
        return Save(token) ? L"" : L"Could not save the sign-in to Windows Credential Manager.";
    }
    return L"The sign-in code expired. Choose Connect to try again.";
}

bool Connected() {
    PCREDENTIALW credential{};
    if (!CredReadW(CredentialTarget, CRED_TYPE_GENERIC, 0, &credential)) return false;
    CredFree(credential);
    return true;
}

std::wstring Account() {
    auto stored = ReadStored();
    return stored ? stored->login : L"";
}

bool SignOut() {
    TokenLock lock;
    return CredDeleteW(CredentialTarget, CRED_TYPE_GENERIC, 0) || GetLastError() == ERROR_NOT_FOUND;
}

quota::Reading ReadQuota() {
    std::wstring login;
    Secret<std::wstring> token;
    switch (Authorize(login, token)) {
    case Auth::Missing: return {quota::Status::NotConnected};
    case Auth::Reconnect: return {quota::Status::Reconnect};
    case Auth::Offline: return {};
    case Auth::Ok: break;
    }
    // Undocumented endpoint used by GitHub's Copilot clients; callers fall back to the billing report.
    Secret<std::wstring> headers{L"Authorization: Bearer " + token.value + ApiHeaders};
    auto response = Send(L"api.github.com", L"GET", L"/copilot_internal/user", headers.value, {});
    if (!response || response->status != 200) return {};
    try {
        auto object = ParseObject(*response);
        return object ? quota::ParseAccount(object) : quota::Reading{};
    } catch (hresult_error const&) {
        return {};
    }
}

quota::Billing ReadBilling() {
    std::wstring login;
    Secret<std::wstring> token;
    switch (Authorize(login, token)) {
    case Auth::Missing: return Fail(L"Connect GitHub to show model usage.", false);
    case Auth::Reconnect: return Fail(L"GitHub sign-in expired. Connect again.", false);
    case Auth::Offline: return Fail(L"Could not reach GitHub. Try Refresh.");
    case Auth::Ok: break;
    }

    SYSTEMTIME now{};
    GetSystemTime(&now);
    const auto path = std::format(L"/users/{}/settings/billing/ai_credit/usage?year={}&month={}",
        login, now.wYear, now.wMonth);
    Secret<std::wstring> headers{L"Authorization: Bearer " + token.value + ApiHeaders};
    auto response = Send(L"api.github.com", L"GET", path, headers.value, {});
    if (!response) return Fail(L"Could not reach the billing API. Try Refresh.");
    if (response->status == 401) {
        CredDeleteW(CredentialTarget, CRED_TYPE_GENERIC, 0);
        return Fail(L"GitHub sign-in expired. Connect again.", false);
    }
    if (response->status == 403 || response->status == 404) return Fail(L"GitHub denied billing access for this account.");
    if (response->status != 200) return Fail(std::format(L"GitHub billing returned HTTP {}. Try Refresh.", response->status));

    quota::Billing billing;
    billing.connected = true;
    billing.ok = true;
    billing.models = Parse(JsonObject::Parse(to_hstring(response->body.value)));
    for (const auto& row : billing.models) {
        billing.additionalAmount += row.additionalAmount;
        billing.included += std::max(0.0, row.credits - row.additional);
    }
    static constexpr wchar_t const* Months[]{L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun",
        L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec"};
    const auto month = Months[(now.wMonth + 11) % 12];
    billing.period = std::format(L"{} 1 - {} {}, {}", month, month, now.wDay, now.wYear);
    billing.message = billing.models.empty() ? L"No model usage reported for this month." :
        std::format(L"{}  |  {} models  |  UTC", billing.period, billing.models.size());
    return billing;
}
std::vector<Row> Parse(JsonObject const& report) {
    std::map<std::wstring, Row> models;
    auto add = [](double& total, JsonObject const& row, wchar_t const* key) {
        const auto value = row.GetNamedNumber(key, 0);
        if (!std::isfinite(value) || value < 0) throw hresult_invalid_argument();
        total += value;
        if (!std::isfinite(total)) throw hresult_invalid_argument();
    };
    for (const auto& item : report.GetNamedArray(L"usageItems")) {
        if (item.ValueType() != JsonValueType::Object) continue;
        auto row = item.GetObject();
        const auto product = row.GetNamedString(L"product", L"");
        const bool credits = product == L"Copilot AI Credits" || row.GetNamedString(L"sku", L"") == L"Copilot AI Credits";
        if (!credits || row.GetNamedString(L"unitType", L"") != L"ai-credits") continue;
        if (!row.HasKey(L"grossQuantity")) throw hresult_invalid_argument();
        const auto name = row.GetNamedString(L"model", L"");
        auto& total = models[name.empty() ? L"Unspecified model" : std::wstring(name)];
        add(total.credits, row, L"grossQuantity");
        add(total.amount, row, L"grossAmount");
        add(total.additional, row, L"netQuantity");
        add(total.additionalAmount, row, L"netAmount");
    }
    std::vector<Row> rows;
    for (auto& [name, row] : models) {
        row.name = name;
        rows.push_back(std::move(row));
    }
    std::stable_sort(rows.begin(), rows.end(), [](auto const& a, auto const& b) { return a.credits > b.credits; });
    return rows;
}
}
