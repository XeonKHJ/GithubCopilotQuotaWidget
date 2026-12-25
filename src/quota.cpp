#include "quota.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <string_view>
#include <winrt/Windows.Foundation.Collections.h>

using namespace winrt;
using namespace Windows::Data::Json;

namespace quota {
namespace {
constexpr size_t PageSize = 4;
constexpr double CreditPrice = 0.01;
JsonObject Object(JsonObject const& object, hstring const& name) {
    auto value = object.GetNamedValue(name, nullptr);
    return value && value.ValueType() == JsonValueType::Object ? value.GetObject() : nullptr;
}

std::optional<Clock::time_point> ResetDate(std::wstring_view date) {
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

Reading ParseAccount(JsonObject const& user) {
    try {
        auto snapshots = Object(user, L"quota_snapshots");
        auto snapshot = snapshots ? Object(snapshots, L"premium_interactions") : nullptr;
        if (!snapshot) return {};
        Balance balance{};
        balance.unlimited = snapshot.GetNamedBoolean(L"unlimited", false);
        balance.credits = snapshot.GetNamedBoolean(L"token_based_billing", user.GetNamedBoolean(L"token_based_billing", false));
        balance.entitlement = snapshot.GetNamedNumber(L"entitlement", -1);
        balance.remaining = snapshot.GetNamedNumber(L"percent_remaining", -1);
        balance.used = snapshot.GetNamedNumber(L"credits_used", -1);
        if (!Amount(balance.used) && Amount(balance.entitlement)) {
            const double left = snapshot.GetNamedNumber(L"quota_remaining", -1);
            if (Amount(left)) balance.used = std::max(0.0, balance.entitlement - left);
        }
        balance.overage = snapshot.GetNamedNumber(L"overage_count", 0);
        balance.overageBudget = snapshot.GetNamedNumber(L"overage_entitlement", 0);
        balance.overagePermitted = snapshot.GetNamedBoolean(L"overage_permitted", false);
        if (!Amount(balance.overage)) balance.overage = 0;
        if (!Amount(balance.overageBudget)) balance.overageBudget = 0;
        balance.reset = ResetDate(user.GetNamedString(L"quota_reset_date_utc", L""));
        if (!balance.reset) balance.reset = ResetDate(user.GetNamedString(L"quota_reset_date", L""));
        if (!balance.unlimited && (!Amount(balance.remaining) || balance.remaining > 100 ||
            !Amount(balance.used) || !Amount(balance.entitlement))) return {};
        const auto now = Clock::now();
        if (!balance.unlimited && balance.reset && *balance.reset <= now) return {};
        return {Status::Ready, balance, now};
    } catch (hresult_error const&) {
        return {};
    }
}

Reading FromBilling(Billing const& billing, Clock::time_point now) {
    if (!billing.ok || !Amount(billing.included)) return {};
    Balance balance{};
    balance.partial = true;
    balance.credits = true;
    balance.used = billing.included;
    const std::chrono::year_month_day today{std::chrono::floor<std::chrono::days>(now)};
    const auto next = std::chrono::year_month_day{today.year(), today.month(), std::chrono::day{1}} + std::chrono::months{1};
    balance.reset = Clock::time_point{std::chrono::sys_days{next}};
    return {Status::Ready, balance, now};
}

hstring CardData(Reading const& reading, Billing const& billing, View const& view) {
    JsonObject data;
    auto put = [&](wchar_t const* key, std::wstring_view value) { data.SetNamedValue(key, JsonValue::CreateStringValue(value)); };
    auto number = [&](wchar_t const* key, double value) { data.SetNamedValue(key, JsonValue::CreateNumberValue(value)); };
    auto flag = [&](wchar_t const* key, bool value) { data.SetNamedValue(key, JsonValue::CreateBooleanValue(value)); };
    const bool stale = reading.status != Status::Ready && reading.balance.has_value();
    const bool hasUsed = reading.balance && !reading.balance->unlimited;
    const bool hasMeter = hasUsed && !reading.balance->partial;
    const bool disconnected = reading.status == Status::NotConnected || reading.status == Status::Reconnect ||
        (!billing.connected && !reading.balance && reading.status != Status::Loading);
    flag(L"hasUsed", hasUsed);
    flag(L"hasMeter", hasMeter);
    flag(L"hasAdditional", false);
    flag(L"hasExtraMeter", false);
    flag(L"canConnect", disconnected && !view.signingIn);
    put(L"billing", BillingUrl);
    put(L"title", L"GITHUB COPILOT");
    put(L"value", L"\u2014");
    put(L"label", L"Usage unavailable");
    put(L"used", L"");
    put(L"allowance", L"");
    put(L"refreshed", L"Not refreshed yet");
    put(L"detail", L"Could not read Copilot usage from GitHub.");
    put(L"footer", L"Check your connection, then refresh.");
    put(L"notice", view.signingIn ? L"" : view.notice);
    if (reading.balance) {
        const auto& balance = *reading.balance;
        put(L"title", balance.credits ? L"Included credits" : L"Included requests");
        if (hasMeter) {
            const double percent = balance.remaining;
            number(L"usedWidth", 100 - percent);
            number(L"leftWidth", percent);
            put(L"used", Number(balance.used));
            put(L"allowance", L" / " + Number(balance.entitlement) + (balance.credits ? L" AI credits" : L" requests"));
        } else if (hasUsed) {
            put(L"used", Number(balance.used));
            put(L"allowance", L" AI credits used");
        } else {
            put(L"value", L"Unlimited");
            put(L"label", stale ? L"quota \u00B7 cached" : L"quota");
            put(L"detail", L"No fixed quota reported.");
        }
        const auto reset = balance.reset ? Timestamp(*balance.reset, true) : L"";
        const auto last = Timestamp(reading.fetched, false);
        put(L"refreshed", (stale ? L"Cached " : L"Updated ") + last);
        std::wstring footer = reset.empty() ? L"" : L"Resets " + reset;
        if (balance.partial) footer += footer.empty() ? L"Total allowance unavailable" : L" \u00B7 Total allowance unavailable";
        put(L"footer", footer);

        const double spent = billing.ok ? billing.additionalAmount : balance.overage * CreditPrice;
        const double budget = balance.overageBudget * CreditPrice;
        const bool limited = !balance.partial && budget > 0;
        const double share = limited ? std::clamp(spent / budget * 100, 0.0, 100.0) : 0;
        flag(L"hasAdditional", true);
        flag(L"hasExtraMeter", limited);
        put(L"extraValue", Money(spent));
        put(L"extraBudget", limited ? L" / $" + Number(budget) + L" budget" : L" spent this month");
        put(L"extraStatus", balance.partial ? L"" : balance.overagePermitted ? L"Enabled" : L"Disabled");
        put(L"extraStyle", share >= 90 ? L"attention" : L"accent");
        number(L"extraWidth", share);
        number(L"extraRest", 100 - share);
    } else if (reading.status == Status::Loading) {
        put(L"label", L"Loading usage");
        put(L"detail", L"Checking your Copilot usage\u2026");
        put(L"footer", L"");
    } else if (reading.status == Status::NotConnected) {
        put(L"value", L"Not connected");
        put(L"label", L"Connect GitHub to show Copilot usage");
        put(L"detail", L"Authorize with your GitHub account to read credits and billing.");
        put(L"footer", L"");
    } else if (reading.status == Status::Reconnect) {
        put(L"value", L"Sign-in expired");
        put(L"label", L"Connect GitHub again");
        put(L"detail", L"GitHub authorization was revoked or has expired.");
        put(L"footer", L"");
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
    flag(L"hasPages", pages > 1);
    flag(L"hasPrev", page > 0);
    flag(L"hasNext", page + 1 < pages);
    put(L"pageLabel", std::format(L"{} / {}", page + 1, pages));
    flag(L"signingIn", view.signingIn);
    put(L"signInCode", view.signInCode.empty() ? L"\u2026" : view.signInCode);
    put(L"signInUri", view.signInUri.empty() ? L"https://github.com/login/device" : view.signInUri);
    put(L"modelsPeriod", billing.ok ? billing.period : L"");
    put(L"modelsMessage", billing.message.empty() ? L"Model usage is unavailable." : billing.message);
    return data.Stringify();
}

wchar_t const CardTemplate[] = LR"json({
  "$schema":"http://adaptivecards.io/schemas/adaptive-card.json",
  "type":"AdaptiveCard","version":"1.5",
  "body":[
    {"type":"TextBlock","text":"${title}","size":"default","weight":"bolder","spacing":"none","wrap":true,
     "$when":"${!signingIn && (hasUsed || $host.widgetSize != 'small')}"},
    {"type":"Container","spacing":"none","$when":"${signingIn}","items":[
      {"type":"TextBlock","text":"Connect GitHub","weight":"bolder","spacing":"none"},
      {"type":"TextBlock","text":"Enter this code on GitHub, then authorize. It is copied to your clipboard.","size":"small","isSubtle":true,"wrap":true,"spacing":"small",
       "$when":"${$host.widgetSize != 'small'}"},
      {"type":"TextBlock","text":"${signInCode}","size":"extraLarge","weight":"bolder","fontType":"monospace","spacing":"small"},
      {"type":"RichTextBlock","spacing":"small","inlines":[
        {"type":"TextRun","text":"Open GitHub sign-in","color":"accent","size":"small",
         "selectAction":{"type":"Action.OpenUrl","url":"${signInUri}","title":"Open GitHub sign-in"}},
        {"type":"TextRun","text":"  \u00B7  ","size":"small","isSubtle":true},
        {"type":"TextRun","text":"Cancel","color":"accent","size":"small",
         "selectAction":{"type":"Action.Execute","verb":"cancelConnect","title":"Cancel GitHub sign-in"}}
      ]}
    ]},
    {"type":"TextBlock","text":"${value}","size":"large","weight":"bolder","spacing":"small","wrap":true,"$when":"${!signingIn && !hasUsed}"},
    {"type":"TextBlock","text":"${label}","size":"small","spacing":"none","isSubtle":true,"wrap":true,"$when":"${!signingIn && !hasUsed}"},
    {"type":"RichTextBlock","spacing":"small","$when":"${!signingIn && hasUsed}","inlines":[
      {"type":"TextRun","text":"${used}","size":"large","weight":"bolder"},
      {"type":"TextRun","text":"${allowance}","size":"small","isSubtle":true}
    ]},
    {"type":"ColumnSet","spacing":"small","$when":"${!signingIn && hasMeter}","columns":[
      {"type":"Column","width":"${usedWidth}","spacing":"none","minHeight":"4px","style":"accent","items":[],"$when":"${usedWidth > 0}"},
      {"type":"Column","width":"${leftWidth}","spacing":"none","minHeight":"4px","style":"emphasis","items":[],"$when":"${leftWidth > 0}"}
    ]},
    {"type":"TextBlock","text":"${detail}","size":"small","spacing":"small","wrap":true,
     "$when":"${!signingIn && !hasUsed && $host.widgetSize != 'small'}"},
    {"type":"RichTextBlock","spacing":"small","$when":"${canConnect}","inlines":[
      {"type":"TextRun","text":"Connect GitHub","color":"accent","weight":"bolder",
       "selectAction":{"type":"Action.Execute","verb":"connect","title":"Connect GitHub"}}
    ]},
    {"type":"TextBlock","text":"${notice}","size":"small","color":"attention","spacing":"small","wrap":true,"$when":"${notice != ''}"},
    {"type":"TextBlock","text":"${footer}","size":"small","spacing":"small","isSubtle":true,"wrap":true,
     "$when":"${!signingIn && footer != '' && (hasUsed || $host.widgetSize != 'small')}"},
    {"type":"Container","spacing":"large","$when":"${!signingIn && hasAdditional && $host.widgetSize != 'small'}","items":[
      {"type":"ColumnSet","spacing":"none","columns":[
        {"type":"Column","width":"stretch","items":[
          {"type":"TextBlock","text":"Additional usage","weight":"bolder","spacing":"none"}
        ]},
        {"type":"Column","width":"auto","verticalContentAlignment":"center","items":[
          {"type":"TextBlock","text":"${extraStatus}","size":"small","isSubtle":true,"horizontalAlignment":"right","spacing":"none"}
        ]}
      ]},
      {"type":"RichTextBlock","spacing":"small","inlines":[
        {"type":"TextRun","text":"${extraValue}","size":"large","weight":"bolder"},
        {"type":"TextRun","text":"${extraBudget}","size":"small","isSubtle":true}
      ]},
      {"type":"ColumnSet","spacing":"small","$when":"${hasExtraMeter}","columns":[
        {"type":"Column","width":"${extraWidth}","spacing":"none","minHeight":"4px","style":"${extraStyle}","items":[],"$when":"${extraWidth > 0}"},
        {"type":"Column","width":"${extraRest}","spacing":"none","minHeight":"4px","style":"emphasis","items":[],"$when":"${extraRest > 0}"}
      ]}
    ]},
    {"type":"Container","spacing":"large","$when":"${!signingIn && !canConnect && $host.widgetSize == 'large'}","items":[
      {"type":"ColumnSet","spacing":"none","columns":[
        {"type":"Column","width":"stretch","items":[
          {"type":"TextBlock","text":"Model usage","weight":"bolder","spacing":"none"}
        ]},
        {"type":"Column","width":"auto","verticalContentAlignment":"center","items":[
          {"type":"TextBlock","text":"${modelsPeriod}","size":"small","isSubtle":true,"horizontalAlignment":"right","spacing":"none"}
        ]}
      ]},
      {"type":"Container","spacing":"small","$when":"${hasModels}","items":[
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
      {"type":"TextBlock","text":"${modelsMessage}","size":"small","isSubtle":true,"wrap":true,"spacing":"small","$when":"${!hasModels}"}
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
hstring SettingsData(std::wstring_view login, bool connected, std::wstring_view notice) {
    JsonObject data;
    data.SetNamedValue(L"connected", JsonValue::CreateBooleanValue(connected));
    data.SetNamedValue(L"account", JsonValue::CreateStringValue(
        !connected ? L"Not connected" : login.empty() ? L"Connected" : L"Signed in as " + std::wstring(login)));
    data.SetNamedValue(L"notice", JsonValue::CreateStringValue(notice));
    data.SetNamedValue(L"apps", JsonValue::CreateStringValue(AuthorizedAppsUrl));
    return data.Stringify();
}

wchar_t const SettingsTemplate[] = LR"json({
  "$schema":"http://adaptivecards.io/schemas/adaptive-card.json",
  "type":"AdaptiveCard","version":"1.5",
  "body":[
    {"type":"TextBlock","text":"GitHub account","weight":"bolder","spacing":"none"},
    {"type":"TextBlock","text":"${account}","size":"small","isSubtle":true,"wrap":true,"spacing":"small"},
    {"type":"TextBlock","text":"Signing out removes the saved token from this PC. Revoke the app on GitHub to end access there too.",
     "size":"small","wrap":true,"spacing":"small","$when":"${connected && $host.widgetSize != 'small'}"},
    {"type":"TextBlock","text":"${notice}","size":"small","color":"attention","wrap":true,"spacing":"small","$when":"${notice != ''}"},
    {"type":"ActionSet","spacing":"medium","actions":[
      {"type":"Action.Execute","title":"Sign out","verb":"signOut","$when":"${connected}"},
      {"type":"Action.Execute","title":"Connect GitHub","verb":"connect","$when":"${!connected}"},
      {"type":"Action.Execute","title":"Done","verb":"exitCustomization"}
    ]},
    {"type":"RichTextBlock","spacing":"medium","$when":"${$host.widgetSize != 'small'}","inlines":[
      {"type":"TextRun","text":"Authorized GitHub Apps","underline":true,"color":"accent","size":"small",
       "selectAction":{"type":"Action.OpenUrl","url":"${apps}","title":"Open Authorized GitHub Apps"}}
    ]}
  ]
})json";

}
