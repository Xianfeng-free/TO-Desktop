// TO's Installed apps registry entry and Start menu shortcut.
#pragma once

#include <string>

namespace to {

inline constexpr wchar_t kAppId[] = L"TO.Desktop";

bool IsRegisteredApplication(const std::wstring& directory);
// Development builds never register, including complete development packages.
void RegisterApplication(const std::wstring& directory);

} // namespace to
