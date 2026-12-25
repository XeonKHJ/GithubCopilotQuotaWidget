#pragma once

#include <windows.h>
#include <chrono>
#include <optional>
#include <string>
#include <vector>
#include <winrt/Windows.Data.Json.h>

namespace quota {
using Clock = std::chrono::system_clock;

struct Balance {
    double remaining{};
    double used{};
    double entitlement{};
    double overage{};
    double overageBudget{};
    bool overagePermitted{};
    bool unlimited{};
    bool credits{};
    bool partial{};
    std::optional<Clock::time_point> reset;
};

struct ModelUsage {
    std::wstring name;
    double credits{};
    double amount{};
    double additional{};
    double additionalAmount{};
};

struct Billing {
    bool connected{};
    bool ok{};
    std::wstring message;
    std::wstring period;
    std::vector<ModelUsage> models;
    double included{};
    double additionalAmount{};
};

enum class Status { Ready, Loading, NotConnected, Reconnect, Unavailable };
struct Reading {
    Status status{Status::Unavailable};
    std::optional<Balance> balance;
    Clock::time_point fetched{};
};

Reading ParseAccount(winrt::Windows::Data::Json::JsonObject const& user);
Reading FromBilling(Billing const& billing, Clock::time_point now);
struct View {
    size_t page{};
    bool signingIn{};
    std::wstring signInCode, signInUri, notice;
};
winrt::hstring CardData(Reading const& reading, Billing const& billing = {}, View const& view = {});
std::wstring Number(double value);
std::wstring Money(double value);
extern wchar_t const CardTemplate[];
winrt::hstring SettingsData(std::wstring_view login, bool connected, std::wstring_view notice = {});
extern wchar_t const SettingsTemplate[];
inline constexpr wchar_t AuthorizedAppsUrl[] = L"https://github.com/settings/apps/authorizations";
inline constexpr wchar_t BillingUrl[] = L"https://github.com/settings/billing/ai_usage?period=3&group=7&chart_selection=2&view=models";
inline constexpr GUID ProviderId{0x8185b817, 0xce47, 0x4d81, {0x8b, 0x1d, 0x94, 0xdb, 0xb5, 0xa5, 0x19, 0xf2}};
}
