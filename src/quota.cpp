#include "quota.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <format>
#include <memory>
#include <shlobj.h>
#include <string_view>
#include <winrt/Windows.Foundation.Collections.h>

using namespace std::chrono_literals;
using namespace winrt;
using namespace Windows::Data::Json;

namespace quota {
namespace {
constexpr size_t MaxBody = 256 * 1024;
constexpr size_t MaxHeader = 1024;
constexpr size_t PageSize = 4;
constexpr double CreditPrice = 0.01;

struct Handle {
    HANDLE value{};
    Handle() = default;
    explicit Handle(HANDLE handle) : value(handle) {}
    Handle(Handle const&) = delete;
    Handle& operator=(Handle const&) = delete;
    ~Handle() { close(); }
    void close() {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
        value = nullptr;
    }
};

struct HandleList {
    LPPROC_THREAD_ATTRIBUTE_LIST value{};
    bool initialized{};
    ~HandleList() {
        if (initialized) DeleteProcThreadAttributeList(value);
        if (value) HeapFree(GetProcessHeap(), 0, value);
    }
    bool set(HANDLE (&handles)[3]) {
        SIZE_T bytes{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        value = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(HeapAlloc(GetProcessHeap(), 0, bytes));
        initialized = value && InitializeProcThreadAttributeList(value, 1, 0, &bytes);
        return initialized && UpdateProcThreadAttribute(value, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            handles, sizeof(handles), nullptr, nullptr);
    }
};

std::wstring CliPath() {
    PWSTR known{};
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &known))) {
        std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> folder(known, CoTaskMemFree);
        auto path = std::filesystem::path(folder.get()) / L"GitHubCopilotCLI" / L"copilot.exe";
        auto attributes = GetFileAttributesW(path.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return path.native();
    }
    auto size = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (!size) return {};
    std::wstring path(size, L'\0');
    auto written = GetEnvironmentVariableW(L"PATH", path.data(), size);
    if (!written || written >= size) return {};
    path.resize(written);
    std::wstring_view dirs(path);
    while (!dirs.empty()) {
        auto sep = dirs.find(L';');
        auto dir = dirs.substr(0, sep);
        if (dir.size() >= 2 && dir.front() == L'"' && dir.back() == L'"') dir = dir.substr(1, dir.size() - 2);
        auto candidate = std::filesystem::path(dir) / L"copilot.exe";
        if (candidate.is_absolute()) {
            auto attributes = GetFileAttributesW(candidate.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return candidate.native();
        }
        if (sep == std::wstring_view::npos) break;
        dirs.remove_prefix(sep + 1);
    }
    return {};
}

JsonObject Object(JsonObject const& object, hstring const& name) {
    auto value = object.GetNamedValue(name, nullptr);
    return value && value.ValueType() == JsonValueType::Object ? value.GetObject() : nullptr;
}

std::optional<Clock::time_point> ResetDate(JsonObject const& snapshot) {
    const double epoch = snapshot.GetNamedNumber(L"resetDateEpochMs", 0);
    if (epoch > 0 && epoch < 253402300800000.0) {
        return Clock::time_point{std::chrono::milliseconds{static_cast<int64_t>(epoch)}};
    }
    auto rawDate = snapshot.GetNamedString(L"resetDate", L"");
    std::wstring_view date(rawDate);
    if (date.size() < 10 || date[4] != L'-' || date[7] != L'-') return {};
    auto digits = [&](size_t start, size_t length) {
        int number{};
        for (size_t i = start; i < start + length; ++i) {
            if (i >= date.size() || date[i] < L'0' || date[i] > L'9') return -1;
            number = number * 10 + date[i] - L'0';
        }
        return number;
    };
    const auto year = digits(0, 4), month = digits(5, 2), day = digits(8, 2);
    if (year < 1970 || month < 1 || day < 1) return {};
    const std::chrono::year_month_day calendar{std::chrono::year{year},
        std::chrono::month{static_cast<unsigned>(month)}, std::chrono::day{static_cast<unsigned>(day)}};
    if (!calendar.ok()) return {};
    auto result = Clock::time_point{std::chrono::sys_days{calendar}};
    if (date.size() == 10) return result;
    if (date.size() < 20 || date[10] != L'T' || date[13] != L':' || date[16] != L':' || date.back() != L'Z') return {};
    const auto hours = digits(11, 2), minutes = digits(14, 2), seconds = digits(17, 2);
    if (hours < 0 || hours > 23 || minutes < 0 || minutes > 59 || seconds < 0 || seconds > 59) return {};
    if (date.size() > 20) {
        if (date.size() == 21 || date[19] != L'.') return {};
        for (size_t i = 20; i + 1 < date.size(); ++i) if (date[i] < L'0' || date[i] > L'9') return {};
    }
    return result + std::chrono::hours{hours} + std::chrono::minutes{minutes} + std::chrono::seconds{seconds};
}

bool Amount(double value) { return std::isfinite(value) && value >= 0; }

std::wstring Timestamp(Clock::time_point time, bool date) {
    auto raw = Clock::to_time_t(time);
    tm fields{};
    if ((date ? gmtime_s(&fields, &raw) : localtime_s(&fields, &raw)) != 0) return {};
    wchar_t buffer[32]{};
    wcsftime(buffer, std::size(buffer), date ? L"%b %d UTC" : L"%H:%M:%S", &fields);
    return buffer;
}
}

std::wstring Number(double value) {
    if (value > 0 && value < .01) return L"<0.01";
    auto text = std::format(L"{:.2f}", value);
    const auto decimal = text.find(L'.');
    while (text.back() == L'0') text.pop_back();
    if (text.back() == L'.') text.pop_back();
    for (auto pos = decimal; pos > 3;) {
        pos -= 3;
        text.insert(pos, 1, L',');
    }
    return text;
}

std::wstring Money(double value) {
    if (!std::isfinite(value) || value <= 0) return L"$0";
    if (value < .01) return L"<$0.01";
    auto text = std::format(L"{:.2f}", value);
    for (auto pos = text.find(L'.'); pos > 3;) {
        pos -= 3;
        text.insert(pos, 1, L',');
    }
    return L"$" + text;
}

Frame TakeFrame(std::string& buffer, std::string& body) {
    const auto end = buffer.find("\r\n\r\n");
    if (end == std::string::npos) return buffer.size() >= MaxHeader ? Frame::Invalid : Frame::Incomplete;
    if (end >= MaxHeader) return Frame::Invalid;
    std::string_view headers(buffer.data(), end);
    size_t length{};
    bool found{};
    while (!headers.empty()) {
        const auto eol = headers.find("\r\n");
        const auto line = headers.substr(0, eol);
        const auto colon = line.find(':');
        if (colon == std::string_view::npos) return Frame::Invalid;
        const auto key = line.substr(0, colon);
        constexpr std::string_view expected = "content-length";
        if (key.size() == expected.size() && _strnicmp(key.data(), expected.data(), key.size()) == 0) {
            auto value = line.substr(colon + 1);
            while (!value.empty() && value.front() == ' ') value.remove_prefix(1);
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), length);
            if (found || parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() ||
                length == 0 || length > MaxBody) return Frame::Invalid;
            found = true;
        }
        if (eol == std::string_view::npos) break;
        headers.remove_prefix(eol + 2);
    }
    if (!found) return Frame::Invalid;
    const auto start = end + 4;
    if (buffer.size() < start + length) return Frame::Incomplete;
    body.assign(buffer, start, length);
    buffer.erase(0, start + length);
    return Frame::Complete;
}

Reading ParseReply(JsonObject const& reply) {
    try {
        if (auto error = Object(reply, L"error")) {
            if (error.GetNamedNumber(L"code", 0) == -32601) return {Status::UpdateCli};
            auto message = std::wstring(error.GetNamedString(L"message", L""));
            for (auto& c : message) if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
            auto has = [&](std::wstring_view text) { return message.find(text) != message.npos; };
            if (has(L"not authenticated") || has(L"not logged in") || has(L"sign in") ||
                has(L"login required") || has(L"no authentication")) return {Status::SignIn};
            return {};
        }
        auto result = Object(reply, L"result");
        if (!result) return {};
        JsonObject snapshot{nullptr};
        if (auto details = Object(result, L"details"); details && details.GetNamedString(L"provider", L"") == L"copilot") {
            if (auto snapshots = Object(details, L"snapshots")) snapshot = Object(snapshots, L"premium_interactions");
        }
        if (!snapshot) {
            if (auto snapshots = Object(result, L"quotaSnapshots")) snapshot = Object(snapshots, L"premium_interactions");
        }
        if (!snapshot) return {};
        Balance balance{};
        balance.credits = snapshot.GetNamedBoolean(L"tokenBasedBilling", false);
        balance.unlimited = snapshot.GetNamedBoolean(L"isUnlimitedEntitlement", false);
        balance.remaining = snapshot.GetNamedNumber(L"remainingPercentage", -1);
        balance.used = snapshot.GetNamedNumber(L"usedRequests", -1);
        balance.entitlement = snapshot.GetNamedNumber(L"entitlementRequests", -1);
        balance.overage = snapshot.GetNamedNumber(L"overage", 0);
        if (!Amount(balance.overage)) balance.overage = 0;
        balance.reset = ResetDate(snapshot);
        if (!balance.unlimited && (!Amount(balance.remaining) || balance.remaining > 100 ||
            !Amount(balance.used) || !Amount(balance.entitlement))) return {};
        const auto now = Clock::now();
        if (!balance.unlimited && balance.reset && *balance.reset <= now) return {};
        return {Status::Ready, balance, now};
    } catch (hresult_error const&) {
        return {};
    }
}

Reading ReadBalance() try {
    const auto exe = CliPath();
    if (exe.empty()) return {Status::MissingCli};
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    Handle input, childInput, output, childOutput;
    if (!CreatePipe(&childInput.value, &input.value, &inherit, 0) ||
        !CreatePipe(&output.value, &childOutput.value, &inherit, 0)) return {};
    Handle nullFile{CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        &inherit, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (nullFile.value == INVALID_HANDLE_VALUE) return {};
    HANDLE inherited[]{childInput.value, childOutput.value, nullFile.value};
    HandleList attributes;
    if (!attributes.set(inherited)) return {};
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = childInput.value;
    startup.StartupInfo.hStdOutput = childOutput.value;
    startup.StartupInfo.hStdError = nullFile.value;
    startup.lpAttributeList = attributes.value;

    Handle job{CreateJobObjectW(nullptr, nullptr)};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) return {};
    auto command = L"\"" + exe + L"\" --headless --no-auto-update --stdio --log-level error";
    auto working = std::filesystem::path(exe).parent_path();
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr,
        working.c_str(), &startup.StartupInfo, &process)) return {};
    Handle child{process.hProcess}, thread{process.hThread};
    childInput.close();
    childOutput.close();
    if (!AssignProcessToJobObject(job.value, child.value)) {
        TerminateProcess(child.value, 1);
        return {};
    }
    if (ResumeThread(thread.value) == static_cast<DWORD>(-1)) return {};

    constexpr std::string_view request = R"({"jsonrpc":"2.0","id":1,"method":"account.getQuota","params":{"cachePolicy":"refresh"}})";
    const auto packet = std::format("Content-Length: {}\r\n\r\n{}", request.size(), request);
    DWORD written{};
    if (!WriteFile(input.value, packet.data(), static_cast<DWORD>(packet.size()), &written, nullptr) ||
        written != packet.size()) return {};

    const auto deadline = std::chrono::steady_clock::now() + 15s;
    std::string buffer, body;
    while (std::chrono::steady_clock::now() < deadline) {
        DWORD available{};
        if (!PeekNamedPipe(output.value, nullptr, 0, nullptr, &available, nullptr)) break;
        if (!available) {
            if (WaitForSingleObject(child.value, 50) != WAIT_TIMEOUT) break;
            continue;
        }
        char chunk[4096];
        DWORD read{};
        if (!ReadFile(output.value, chunk, std::min<DWORD>(available, sizeof(chunk)), &read, nullptr) || !read) break;
        buffer.append(chunk, read);
        for (;;) {
            auto frame = TakeFrame(buffer, body);
            if (frame == Frame::Incomplete) break;
            if (frame == Frame::Invalid) return {};
            JsonObject reply{nullptr};
            if (!JsonObject::TryParse(to_hstring(body), reply)) continue;
            auto id = reply.GetNamedValue(L"id", nullptr);
            if (id && id.ValueType() == JsonValueType::Number && id.GetNumber() == 1) {
                auto result = ParseReply(reply);
                input.close();
                WaitForSingleObject(child.value, 250);
                return result;
            }
        }
    }
    return {};
} catch (hresult_error const&) {
    return {};
} catch (std::filesystem::filesystem_error const&) {
    return {};
}

hstring CardData(Reading const& reading, Billing const& billing, View const& view) {
    JsonObject data;
    auto put = [&](wchar_t const* key, std::wstring_view value) { data.SetNamedValue(key, JsonValue::CreateStringValue(value)); };
    auto number = [&](wchar_t const* key, double value) { data.SetNamedValue(key, JsonValue::CreateNumberValue(value)); };
    auto flag = [&](wchar_t const* key, bool value) { data.SetNamedValue(key, JsonValue::CreateBooleanValue(value)); };
    const bool stale = reading.status != Status::Ready && reading.balance.has_value();
    const bool hasMeter = reading.balance && !reading.balance->unlimited;
    flag(L"hasMeter", hasMeter);
    put(L"billing", BillingUrl);
    put(L"title", L"GITHUB COPILOT");
    put(L"value", L"\u2014");
    put(L"label", L"Quota unavailable");
    put(L"used", L"");
    put(L"allowance", L"");

    put(L"refreshed", L"Not refreshed yet");
    put(L"detail", L"Could not read Copilot quota.");
    put(L"footer", L"Check your CLI login and connection.");
    if (reading.balance) {
        const auto& balance = *reading.balance;
        put(L"title", balance.credits ? L"Included credits" : L"Included requests");
        if (hasMeter) {
            const double percent = balance.remaining;
            data.SetNamedValue(L"usedWidth", JsonValue::CreateNumberValue(100 - percent));
            data.SetNamedValue(L"leftWidth", JsonValue::CreateNumberValue(percent));
            put(L"used", Number(balance.used));
            put(L"allowance", L" / " + Number(balance.entitlement) + (balance.credits ? L" AI credits" : L" requests"));
        } else {
            put(L"value", L"Unlimited");
            put(L"label", stale ? L"quota \u00B7 cached" : L"quota");
            put(L"detail", L"No fixed quota reported.");
        }
        const auto reset = balance.reset ? Timestamp(*balance.reset, true) : L"";
        const auto last = Timestamp(reading.fetched, false);
        put(L"refreshed", (stale ? L"Cached " : L"Updated ") + last);
        put(L"footer", reset.empty() ? L"" : L"Resets " + reset);

        const double spent = billing.ok ? billing.additionalAmount : balance.overage * CreditPrice;

        flag(L"hasAdditional", true);
        put(L"extraValue", Money(spent));
    } else if (reading.status == Status::Loading) {
        put(L"label", L"Loading quota");
        put(L"detail", L"Checking your Copilot balance\u2026");
        put(L"footer", L"");
    } else if (reading.status == Status::MissingCli) {
        put(L"label", L"CLI required");
        put(L"detail", L"Install GitHub Copilot CLI, then sign in.");
        put(L"footer", L"Refresh after setup.");
    } else if (reading.status == Status::SignIn) {
        put(L"label", L"Sign in required");
        put(L"detail", L"Run copilot in Terminal and use /login.");
        put(L"footer", L"Refresh after signing in.");
    } else if (reading.status == Status::UpdateCli) {
        put(L"label", L"Update CLI");
        put(L"detail", L"This Copilot CLI does not support quota lookup.");
        put(L"footer", L"Run copilot update, then refresh.");
    }

    JsonArray models;
    const double top = billing.models.empty() ? 0 : billing.models.front().credits;
    const size_t pages = std::max<size_t>(1, (billing.models.size() + PageSize - 1) / PageSize);
    const size_t page = std::min(view.page, pages - 1);
    for (size_t i = page * PageSize; i < billing.models.size() && i < (page + 1) * PageSize; ++i) {
        const auto& model = billing.models[i];
        const double width = top > 0 ? std::clamp(model.credits / top * 100, 0.0, 100.0) : 0;
        JsonObject row;
        row.SetNamedValue(L"name", JsonValue::CreateStringValue(model.name));
        row.SetNamedValue(L"value", JsonValue::CreateStringValue(Number(model.credits) + L" \u00B7 " + Money(model.amount)));
        row.SetNamedValue(L"w", JsonValue::CreateNumberValue(width));
        row.SetNamedValue(L"rest", JsonValue::CreateNumberValue(100 - width));
        models.Append(row);
    }
    data.SetNamedValue(L"models", models);
    flag(L"hasModels", models.Size() > 0);
    flag(L"canConnect", !billing.connected && !view.signingIn);
    flag(L"hasPages", pages > 1);
    flag(L"hasPrev", page > 0);
    flag(L"hasNext", page + 1 < pages);
    put(L"pageLabel", std::format(L"{} / {}", page + 1, pages));
    flag(L"signingIn", view.signingIn);
    put(L"signInCode", view.signInCode.empty() ? L"\u2026" : view.signInCode);
    put(L"signInUri", view.signInUri.empty() ? L"https://github.com/login/device" : view.signInUri);
    put(L"modelsPeriod", billing.ok ? billing.period : L"");
    put(L"modelsMessage", !view.notice.empty() ? view.notice :
        billing.message.empty() ? L"Per-model usage needs GitHub billing access." : billing.message);
    if (!data.HasKey(L"hasAdditional")) flag(L"hasAdditional", false);
    return data.Stringify();
}

wchar_t const CardTemplate[] = LR"json({
  "$schema":"http://adaptivecards.io/schemas/adaptive-card.json",
  "type":"AdaptiveCard","version":"1.5",
  "body":[
    {"type":"TextBlock","text":"${title}","size":"default","weight":"bolder","spacing":"none","wrap":true,
     "$when":"${hasMeter || $host.widgetSize != 'small'}"},
    {"type":"TextBlock","text":"${value}","size":"large","weight":"bolder","spacing":"small","wrap":true,"$when":"${!hasMeter}"},
    {"type":"TextBlock","text":"${label}","size":"small","spacing":"none","isSubtle":true,"wrap":true,"$when":"${!hasMeter}"},
    {"type":"RichTextBlock","spacing":"small","$when":"${hasMeter}","inlines":[
      {"type":"TextRun","text":"${used}","size":"large","weight":"bolder"},
      {"type":"TextRun","text":"${allowance}","size":"small","isSubtle":true}
    ]},
    {"type":"ColumnSet","spacing":"small","$when":"${hasMeter}","columns":[
      {"type":"Column","width":"${usedWidth}","spacing":"none","minHeight":"4px","style":"accent","items":[],"$when":"${usedWidth > 0}"},
      {"type":"Column","width":"${leftWidth}","spacing":"none","minHeight":"4px","style":"emphasis","items":[],"$when":"${leftWidth > 0}"}
    ]},
    {"type":"TextBlock","text":"${detail}","size":"small","spacing":"small","wrap":true,
     "$when":"${$host.widgetSize != 'small' && !hasMeter}"},
    {"type":"TextBlock","text":"${footer}","size":"small","spacing":"small","isSubtle":true,"wrap":true,
     "$when":"${footer != '' && (hasMeter || $host.widgetSize != 'small')}"},
    {"type":"Container","spacing":"large","$when":"${hasAdditional && $host.widgetSize != 'small'}","items":[
      {"type":"TextBlock","text":"Additional usage","weight":"bolder","spacing":"none"},
      {"type":"RichTextBlock","spacing":"small","inlines":[
        {"type":"TextRun","text":"${extraValue}","size":"large","weight":"bolder"},
        {"type":"TextRun","text":" spent this month","size":"small","isSubtle":true}
      ]}
    ]},
    {"type":"Container","spacing":"large","$when":"${$host.widgetSize == 'large'}","items":[
      {"type":"ColumnSet","spacing":"none","columns":[
        {"type":"Column","width":"stretch","items":[
          {"type":"TextBlock","text":"Model usage","weight":"bolder","spacing":"none"}
        ]},
        {"type":"Column","width":"auto","verticalContentAlignment":"center","items":[
          {"type":"TextBlock","text":"${modelsPeriod}","size":"small","isSubtle":true,"horizontalAlignment":"right","spacing":"none"}
        ]}
      ]},
      {"type":"Container","spacing":"small","$when":"${signingIn}","items":[
        {"type":"TextBlock","text":"Enter this code on GitHub, then authorize. It is copied to your clipboard.","size":"small","isSubtle":true,"wrap":true,"spacing":"none"},
        {"type":"TextBlock","text":"${signInCode}","size":"extraLarge","weight":"bolder","fontType":"monospace","spacing":"small"},
        {"type":"RichTextBlock","spacing":"small","inlines":[
          {"type":"TextRun","text":"Open GitHub sign-in","color":"accent","size":"small",
           "selectAction":{"type":"Action.OpenUrl","url":"${signInUri}","title":"Open GitHub sign-in"}},
          {"type":"TextRun","text":"  \u00B7  ","size":"small","isSubtle":true},
          {"type":"TextRun","text":"Cancel","color":"accent","size":"small",
           "selectAction":{"type":"Action.Execute","verb":"cancelConnect","title":"Cancel GitHub sign-in"}}
        ]}
      ]},
      {"type":"Container","spacing":"small","$when":"${hasModels && !signingIn}","items":[
        {"type":"Container","$data":"${models}","spacing":"small","items":[
          {"type":"ColumnSet","spacing":"none","columns":[
            {"type":"Column","width":"stretch","items":[
              {"type":"TextBlock","text":"${name}","size":"small","maxLines":1,"spacing":"none"}
            ]},
            {"type":"Column","width":"auto","items":[
              {"type":"TextBlock","text":"${value}","size":"small","isSubtle":true,"horizontalAlignment":"right","spacing":"none"}
            ]}
          ]},
          {"type":"ColumnSet","spacing":"small","columns":[
            {"type":"Column","width":"${w}","spacing":"none","minHeight":"3px","style":"accent","items":[],"$when":"${w > 0}"},
            {"type":"Column","width":"${rest}","spacing":"none","minHeight":"3px","style":"emphasis","items":[],"$when":"${rest > 0}"}
          ]}
        ]},
        {"type":"RichTextBlock","horizontalAlignment":"right","spacing":"small","$when":"${hasPages}","inlines":[
          {"type":"TextRun","text":"\u2039 Prev","color":"accent","size":"small","$when":"${hasPrev}",
           "selectAction":{"type":"Action.Execute","verb":"prevModels","title":"Previous models"}},
          {"type":"TextRun","text":"\u2039 Prev","size":"small","isSubtle":true,"$when":"${!hasPrev}"},
          {"type":"TextRun","text":"   ${pageLabel}   ","size":"small","isSubtle":true},
          {"type":"TextRun","text":"Next \u203A","color":"accent","size":"small","$when":"${hasNext}",
           "selectAction":{"type":"Action.Execute","verb":"nextModels","title":"Next models"}},
          {"type":"TextRun","text":"Next \u203A","size":"small","isSubtle":true,"$when":"${!hasNext}"}
        ]}
      ]},
      {"type":"RichTextBlock","spacing":"small","$when":"${!hasModels && !signingIn}","inlines":[
        {"type":"TextRun","text":"${modelsMessage}","size":"small","isSubtle":true},
        {"type":"TextRun","text":" Connect","color":"accent","size":"small","$when":"${canConnect}",
         "selectAction":{"type":"Action.Execute","verb":"connect","title":"Connect GitHub billing"}}
      ]}
    ]},
    {"type":"Container","height":"stretch","verticalContentAlignment":"bottom","spacing":"small","items":[
      {"type":"RichTextBlock","horizontalAlignment":"center","spacing":"none","inlines":[
        {"type":"TextRun","text":"${refreshed}","size":"small","isSubtle":true},
        {"type":"TextRun","text":" \u00B7 Refresh","color":"accent","size":"small","$when":"${$host.widgetSize != 'small'}",
         "selectAction":{"type":"Action.Execute","verb":"refresh","title":"Refresh quota"}}
      ]},
      {"type":"Container","minHeight":"24px","verticalContentAlignment":"top","spacing":"none","items":[
        {"type":"RichTextBlock","horizontalAlignment":"center","spacing":"none","inlines":[
          {"type":"TextRun","text":"GitHub token usage","underline":true,"color":"accent","size":"small",
           "selectAction":{"type":"Action.OpenUrl","url":"${billing}","title":"Open GitHub token usage"}}
        ]}
      ]}
    ]}
  ]
})json";

}
