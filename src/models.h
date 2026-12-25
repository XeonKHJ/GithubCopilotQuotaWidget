#pragma once

#include "quota.h"
#include <atomic>
#include <functional>
#include <vector>

namespace models {
using Row = quota::ModelUsage;

std::vector<Row> Parse(winrt::Windows::Data::Json::JsonObject const& report);
quota::Reading ReadQuota();
quota::Billing ReadBilling();
bool Connected();
std::wstring Account();
bool SignOut();
std::wstring SignIn(std::function<void(std::wstring const&, std::wstring const&)> const& progress,
    std::atomic<bool> const& cancelled);
}
