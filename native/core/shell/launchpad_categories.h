// Functional preset categories and high-precision app classifier for Launchpad.
#pragma once

#include "shell/app_catalog.h"
#include "shell/launchpad_order.h"

#include <string>
#include <string_view>
#include <vector>

namespace atrium {

std::vector<LaunchpadCategory> DefaultLaunchpadCategories();
const wchar_t* PresetCategoryTitleKey(std::wstring_view preset);
std::wstring ClassifyLaunchpadPreset(const CatalogApp& app, std::wstring_view startFolder = {});
bool AppInLaunchpadCategory(const CatalogApp& app, std::wstring_view startFolder, const LaunchpadCategory& cat);

} // namespace atrium
