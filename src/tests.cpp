#include "quota.h"
#include "models.h"
#include <combaseapi.h>
#include <psapi.h>
#include <shobjidl_core.h>
#include <tlhelp32.h>
#include <cstdio>
#include <stdexcept>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.ApplicationModel.AppExtensions.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>

using namespace quota;
using namespace winrt::Windows::Data::Json;

namespace {
void Check(bool condition, char const* description) {
    if (!condition) throw std::runtime_error(description);
}

void Test() {
    auto ready = ParseAccount(JsonObject::Parse(LR"({"quota_reset_date":"2099-01-01","quota_reset_date_utc":"2099-01-01T00:00:00.000Z",
      "quota_snapshots":{"chat":{"unlimited":true},
        "premium_interactions":{"unlimited":false,"token_based_billing":true,"percent_remaining":11.9,"credits_used":1321.5,
          "entitlement":1500,"overage_count":0,"overage_entitlement":1000,"overage_permitted":true}}})"));
    Check(ready.status == Status::Ready && ready.balance && ready.balance->credits && ready.balance->reset &&
        ready.balance->overageBudget == 1000 && ready.balance->overagePermitted, "account snapshot with UTC reset and budget");
    auto data = JsonObject::Parse(CardData(ready));
    Check(data.GetNamedString(L"title") == L"Included credits" && data.GetNamedString(L"used") == L"1,321.5" &&
        data.GetNamedString(L"allowance") == L" / 1,500 AI credits", "included credits show used over total");
    Check(data.GetNamedNumber(L"leftWidth") == 11.9 && data.GetNamedNumber(L"usedWidth") == 100 - 11.9,
        "continuous meter uses complementary weights");
    Check(data.GetNamedString(L"footer") == L"Resets Jan 01 UTC" &&
        std::wstring_view(data.GetNamedString(L"refreshed")).starts_with(L"Updated "),
        "formatted reset date");
    Check(data.GetNamedString(L"extraValue") == L"$0" && data.GetNamedString(L"extraBudget") == L" / $10 budget" &&
        data.GetNamedString(L"extraStatus") == L"Enabled" && data.GetNamedBoolean(L"hasExtraMeter") &&
        !data.GetNamedBoolean(L"canConnect"), "additional usage shows the account budget");
    const auto refreshed = std::wstring(data.GetNamedString(L"refreshed"));
    ready.status = Status::Unavailable;
    data = JsonObject::Parse(CardData(ready));
    Check(data.GetNamedString(L"refreshed") == L"Cached " + refreshed.substr(8), "cached reading retains its timestamp");
    Check(JsonObject::Parse(CardData({Status::Loading})).GetNamedString(L"refreshed") == L"Not refreshed yet",
        "loading does not report a false refresh time");

    auto derived = ParseAccount(JsonObject::Parse(LR"({"quota_snapshots":{"premium_interactions":{
      "percent_remaining":0,"quota_remaining":0,"entitlement":300,"overage_count":95,"overage_entitlement":100}}})"));
    data = JsonObject::Parse(CardData(derived));
    Check(data.GetNamedNumber(L"leftWidth") == 0 && data.GetNamedNumber(L"usedWidth") == 100 &&
        data.GetNamedString(L"used") == L"300" && data.GetNamedString(L"allowance") == L" / 300 requests",
        "used is derived from the remaining quota for legacy requests");
    Check(data.GetNamedString(L"extraValue") == L"$0.95" && data.GetNamedString(L"extraStyle") == L"attention" &&
        data.GetNamedString(L"extraStatus") == L"Disabled", "overage near the budget is highlighted");
    Check(!ParseAccount(JsonObject::Parse(LR"({"quota_snapshots":{"premium_interactions":{
      "percent_remaining":90,"entitlement":1500}}})")).balance, "missing amount is not shown as zero");
    Check(!ParseAccount(JsonObject::Parse(LR"({"quota_reset_date":"2000-01-01","quota_snapshots":{"premium_interactions":{
      "percent_remaining":90,"entitlement":1500,"credits_used":150}}})")).balance, "expired snapshot is rejected");
    auto unlimited = ParseAccount(JsonObject::Parse(LR"({"quota_snapshots":{"premium_interactions":{"unlimited":true}}})"));
    data = JsonObject::Parse(CardData(unlimited));
    Check(data.GetNamedString(L"value") == L"Unlimited" && !data.GetNamedBoolean(L"hasMeter"), "unlimited display");

    data = JsonObject::Parse(CardData({Status::NotConnected}));
    Check(data.GetNamedString(L"value") == L"Not connected" && data.GetNamedBoolean(L"canConnect") &&
        !data.GetNamedBoolean(L"hasUsed") && !data.GetNamedBoolean(L"hasAdditional"), "disconnected card invites connection");
    Billing report;
    report.ok = report.connected = true;
    report.included = 13317;
    report.additionalAmount = 1.25;
    const auto now = std::chrono::sys_days{std::chrono::year{2026} / 12 / 15};
    auto fallback = FromBilling(report, now);
    Check(fallback.balance && fallback.balance->partial && fallback.balance->used == 13317 &&
        *fallback.balance->reset == std::chrono::sys_days{std::chrono::year{2027} / 1 / 1}, "billing fallback is partial");
    data = JsonObject::Parse(CardData(fallback, report));
    Check(data.GetNamedBoolean(L"hasUsed") && !data.GetNamedBoolean(L"hasMeter") &&
        data.GetNamedString(L"allowance") == L" AI credits used" && data.GetNamedString(L"extraValue") == L"$1.25" &&
        data.GetNamedString(L"extraBudget") == L" spent this month" && !data.GetNamedBoolean(L"hasExtraMeter") &&
        std::wstring_view(data.GetNamedString(L"footer")).ends_with(L"Total allowance unavailable"),
        "billing fallback shows usage without inventing a total or budget");
    Check(!FromBilling({}, now).balance, "failed billing report has no fallback");
    auto cardBody = JsonObject::Parse(CardTemplate).GetNamedArray(L"body");
    auto bottom = cardBody.GetObjectAt(cardBody.Size() - 1).GetNamedArray(L"items");
    auto linkArea = bottom.GetObjectAt(1);
    auto link = linkArea.GetNamedArray(L"items").GetObjectAt(0);
    Check(bottom.GetObjectAt(0).GetNamedArray(L"inlines").GetObjectAt(0).GetNamedString(L"text") == L"${refreshed}" &&
        linkArea.GetNamedString(L"minHeight") == L"24px" &&
        linkArea.GetNamedString(L"verticalContentAlignment") == L"top" &&
        link.GetNamedString(L"horizontalAlignment") == L"center" &&
        link.GetNamedArray(L"inlines").GetObjectAt(0).GetNamedObject(L"selectAction").GetNamedString(L"url") == L"${billing}" &&
        data.GetNamedString(L"billing") == BillingUrl, "centered GitHub usage link reserves bottom breathing room");

    auto rows = models::Parse(JsonObject::Parse(LR"({"usageItems":[
      {"product":"Copilot AI Credits","unitType":"ai-credits","model":"GPT-5","grossQuantity":12.25,"grossAmount":0.1225,"netQuantity":0},
      {"product":"Copilot AI Credits","unitType":"ai-credits","model":"GPT-5","grossQuantity":0.5,"grossAmount":0.005,"netQuantity":0.5,"netAmount":0.005},
      {"product":"Copilot","sku":"Copilot AI Credits","unitType":"ai-credits","model":"Claude","grossQuantity":2},
      {"product":"Copilot AI Credits","unitType":"ai-credits","grossQuantity":0.5},
      {"product":"Other Credits","unitType":"ai-credits","model":"Ignored","grossQuantity":99}
    ]})"));
    Check(rows.size() == 3 && rows[0].name == L"GPT-5" && rows[0].credits == 12.75 &&
        std::abs(rows[0].amount - 0.1275) < 1e-9 && rows[0].additional == 0.5 && rows[0].additionalAmount == 0.005 &&
        rows[1].name == L"Claude" && rows[2].name == L"Unspecified model",
        "model report groups, sorts and includes free and unattributed credits");

    Billing billing;
    billing.connected = billing.ok = true;
    billing.period = L"Dec 1 - Dec 25, 2026";
    billing.additionalAmount = 9.5;
    billing.models = {{L"A", 200, 2}, {L"B", 50, 0.5}};
    for (int i = 0; i < 4; ++i) billing.models.push_back({L"x", 1, 0.01});
    data = JsonObject::Parse(CardData(ready, billing));
    auto modelRows = data.GetNamedArray(L"models");
    Check(modelRows.Size() == 4 && modelRows.GetObjectAt(0).GetNamedNumber(L"w") == 100 &&
        modelRows.GetObjectAt(1).GetNamedNumber(L"w") == 25 && modelRows.GetObjectAt(1).GetNamedNumber(L"rest") == 75 &&
        modelRows.GetObjectAt(0).GetNamedString(L"value") == L"200 \u00B7 $2.00" && data.GetNamedBoolean(L"hasModels"),
        "top models are scaled against the largest model");
    Check(data.GetNamedString(L"extraValue") == L"$9.50", "additional usage uses billed spend");
    data = JsonObject::Parse(CardData(ready, billing, {5}));
    Check(data.GetNamedArray(L"models").Size() == 2 && data.GetNamedBoolean(L"hasPrev") && !data.GetNamedBoolean(L"hasNext") &&
        data.GetNamedString(L"pageLabel") == L"2 / 2" && data.GetNamedArray(L"models").GetObjectAt(0).GetNamedNumber(L"w") == 0.5,
        "model pages clamp to the last page and keep the global scale");
    data = JsonObject::Parse(CardData(ready, {}, {0, true, L"ABCD-1234", L"https://github.com/login/device"}));
    Check(data.GetNamedBoolean(L"signingIn") && data.GetNamedString(L"signInCode") == L"ABCD-1234" &&
        !data.GetNamedBoolean(L"canConnect"), "sign-in code is shown inside the card");
    data = JsonObject::Parse(SettingsData(L"octocat", true));
    Check(data.GetNamedBoolean(L"connected") && data.GetNamedString(L"account") == L"Signed in as octocat" &&
        data.GetNamedString(L"apps") == AuthorizedAppsUrl, "settings show the signed-in account");
    Check(JsonObject::Parse(SettingsData(L"octocat", false)).GetNamedString(L"account") == L"Not connected",
        "settings after sign-out do not keep the old account");
    std::wstring templateText = CardTemplate;
    Check(templateText.find(L"\"$when\":\"${!signingIn && !canConnect && $host.widgetSize == 'large'}\"") != templateText.npos &&
        templateText.find(L"\"$data\":\"${models}\"") != templateText.npos,
        "model usage is large-only");
}

DWORD ProviderProcess() {
    auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W process{sizeof(process)};
    DWORD pid{};
    for (auto next = Process32FirstW(snapshot, &process); next; next = Process32NextW(snapshot, &process)) {
        if (_wcsicmp(process.szExeFile, L"CopilotQuota.exe") == 0) {
            pid = process.th32ProcessID;
            break;
        }
    }
    CloseHandle(snapshot);
    return pid;
}

std::wstring InstalledApp() {
    using namespace winrt::Windows::ApplicationModel::AppExtensions;
    const auto extensions = AppExtensionCatalog::Open(L"com.microsoft.windows.widgets").FindAllAsync().get();
    for (const auto& extension : extensions) {
        if (extension.Id() == L"QuotaWidget" && extension.Package().Id().Name() == L"CopilotQuotaWidget") {
            std::puts("Windows Widgets extension discovered by AppExtensionCatalog.");
            return std::wstring(extension.Package().Id().FamilyName()) + L"!Quota";
        }
    }
    throw std::runtime_error("Windows Widgets extension not found");
}

void TestRegistration() {
    InstalledApp();
    auto provider = winrt::create_instance<IUnknown>(ProviderId, CLSCTX_LOCAL_SERVER);
    auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, ProviderProcess());
    Check(process != nullptr, "could not open the packaged COM provider process");
    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof(memory);
    const auto measured = GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
    provider = nullptr;
    const auto exit = WaitForSingleObject(process, 10000);
    CloseHandle(process);
    Check(measured != FALSE, "provider memory query");
    std::printf("Packaged COM provider: %.1f MiB working set, %.1f MiB private commit.\n",
        static_cast<double>(memory.WorkingSetSize) / (1024 * 1024), static_cast<double>(memory.PrivateUsage) / (1024 * 1024));
    Check(exit == WAIT_OBJECT_0, "provider still in use or did not exit after release");
    std::puts("Packaged COM provider exited after last reference was released.");
}

void TestPlatform() {
    auto app = InstalledApp();
    auto activator = winrt::create_instance<IApplicationActivationManager>(__uuidof(ApplicationActivationManager));
    DWORD pid{};
    winrt::check_hresult(activator->ActivateApplication(app.c_str(), L"--check-platform", AO_NOERRORUI, &pid));
    auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    Check(process != nullptr, "could not open the packaged diagnostic process");
    const auto wait = WaitForSingleObject(process, 30000);
    DWORD exit{};
    const auto gotExit = GetExitCodeProcess(process, &exit);
    CloseHandle(process);
    Check(wait == WAIT_OBJECT_0 && gotExit, "packaged diagnostic did not finish");
    if (exit == 2) throw std::runtime_error("packaged process could not read live Copilot quota");
    if (exit) winrt::throw_hresult(static_cast<HRESULT>(exit));
    std::puts("Packaged app accessed the IWidgetProvider proxy and Widgets API and prepared a live quota update.");
}
}

int wmain(int argc, wchar_t** argv) {
    try {
        winrt::init_apartment();
        if (argc > 1 && std::wstring_view(argv[1]) == L"--live") {
            const auto start = std::chrono::steady_clock::now();
            const auto result = models::ReadQuota();
            if (!result.balance) {
                std::fprintf(stderr, "Live quota unavailable (status %d).\n", static_cast<int>(result.status));
                return 2;
            }
            PROCESS_MEMORY_COUNTERS memory{sizeof(memory)};
            Check(GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory)) != FALSE, "memory query");
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
            std::printf("Live %s quota received in %lld ms; native diagnostic peak working set %.1f MiB.\n",
                result.balance->credits ? "AI-credit" : "premium-request", static_cast<long long>(ms.count()),
                static_cast<double>(memory.PeakWorkingSetSize) / (1024 * 1024));
        } else if (argc > 1 && std::wstring_view(argv[1]) == L"--registration") {
            TestRegistration();
        } else if (argc > 1 && std::wstring_view(argv[1]) == L"--platform") {
            TestPlatform();
        } else {
            Test();
            std::puts("Account parser, billing fallback and card data tests passed.");
        }
        winrt::uninit_apartment();
        return 0;
    } catch (std::exception const& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    } catch (winrt::hresult_error const& error) {
        std::fwprintf(stderr, L"Windows error 0x%08X: %ls\n", static_cast<unsigned>(error.code()), error.message().c_str());
        return 1;
    }
}
