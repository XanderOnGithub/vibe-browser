#pragma once
#include <string>
#include <string_view>

inline constexpr wchar_t BROWSER_NAME[] = L"Veylune";
// Keep the existing profile location when upgrading.
inline constexpr wchar_t PROFILE_DIR[] = L"Vibe Browser";
inline constexpr wchar_t Home[] = L"https://www.google.com/";
std::wstring GoogleQuery(std::wstring_view input);
std::wstring ResolveAddress(std::wstring_view input);
std::wstring WebAddress(std::wstring_view input);
std::wstring WebOrigin(std::wstring_view input);
