#include "navigation.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <algorithm>
#include <cwctype>

static std::wstring Trim(std::wstring_view text) {
    while (!text.empty() && iswspace(text.front())) text.remove_prefix(1);
    while (!text.empty() && iswspace(text.back())) text.remove_suffix(1);
    return std::wstring(text);
}

std::wstring GoogleQuery(std::wstring_view input) {
    if (input.empty() || input.size() > 32768) return {};
    int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.data(),
        static_cast<int>(input.size()), nullptr, 0, nullptr, nullptr);
    if (!size) return {};
    std::string bytes(size, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.data(),
        static_cast<int>(input.size()), bytes.data(), size, nullptr, nullptr);
    std::wstring result = L"https://www.google.com/search?q=";
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    for (unsigned char byte : bytes) {
        if ((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
            (byte >= '0' && byte <= '9') || byte == '-' || byte == '.' ||
            byte == '_' || byte == '~') {
            result += static_cast<wchar_t>(byte);
        } else {
            result += L'%';
            result += hex[byte >> 4];
            result += hex[byte & 15];
        }
    }
    return result;
}

std::wstring WebAddress(std::wstring_view text) {
    if (text.empty() || text.size() > 32768 ||
        std::ranges::any_of(text, [](wchar_t c) { return c <= 32 || c == 127 || c == L'\\'; }))
        return {};
    const auto delimiter = text.find(L"://");
    if (delimiter == text.npos) return {};
    std::wstring scheme(text.substr(0, delimiter));
    std::ranges::transform(scheme, scheme.begin(), towlower);
    if (scheme != L"http" && scheme != L"https") return {};
    auto hostStart = delimiter + 3;
    auto suffix = text.find_first_of(L"/?#", hostStart);
    if (suffix == text.npos) suffix = text.size();
    auto authority = text.substr(hostStart, suffix - hostStart);
    if (authority.empty() || authority.find(L'@') != text.npos) return {};
    auto boundary = authority.front() == L'[' ? authority.find(L']') : authority.find(L':');
    if (authority.front() == L'[' && boundary == text.npos) return {};
    if (authority.front() == L'[') ++boundary;
    auto host = authority.substr(0, boundary);
    auto port = boundary == text.npos ? std::wstring_view{} : authority.substr(boundary);
    if (!port.empty()) {
        if (port.front() != L':' || port.size() < 2 || port.size() > 6) return {};
        unsigned number = 0;
        for (wchar_t c : port.substr(1)) {
            if (c < L'0' || c > L'9') return {};
            number = number * 10 + (c - L'0');
        }
        if (!number || number > 65535) return {};
    }
    std::wstring ascii;
    if (!host.empty() && host.front() == L'[') {
        IN6_ADDR address{};
        std::wstring literal(host.substr(1, host.size() - 2));
        if (InetPtonW(AF_INET6, literal.c_str(), &address) != 1) return {};
        ascii = host;
    } else {
        if (host.empty() || host.size() > 253) return {};
        wchar_t buffer[256];
        int length = IdnToAscii(IDN_USE_STD3_ASCII_RULES, host.data(),
            static_cast<int>(host.size()), buffer, 256);
        if (!length) return {};
        ascii.assign(buffer, length);
    }
    std::ranges::transform(ascii, ascii.begin(), towlower);
    return scheme + L"://" + ascii + std::wstring(port) + std::wstring(text.substr(suffix));
}

std::wstring WebOrigin(std::wstring_view address) {
    const auto canonical = WebAddress(address);
    if (canonical.empty()) return {};
    auto origin = canonical.substr(0, canonical.find_first_of(L"/?#", canonical.find(L"://") + 3));
    if (origin.starts_with(L"https://") && origin.ends_with(L":443")) origin.resize(origin.size() - 4);
    if (origin.starts_with(L"http://") && origin.ends_with(L":80")) origin.resize(origin.size() - 3);
    return origin;
}

std::wstring ResolveAddress(std::wstring_view input) {
    const auto text = Trim(input);
    if (text.empty()) return {};
    if (auto web = WebAddress(text); !web.empty()) return web;
    const auto separator = text.find_first_of(L"/?#");
    const std::wstring authority = text.substr(0, separator);
    const auto colon = authority.find(L':');
    const auto host = authority.substr(0, colon);
    std::wstring lower = host;
    std::ranges::transform(lower, lower.begin(), towlower);
    const bool loopback = lower == L"localhost" || lower.starts_with(L"127.") ||
        authority.starts_with(L"[::1]");
    const bool ipv6 = authority.starts_with(L"[");
    const bool domain = host.find(L'.') != host.npos || host.find(L'\u3002') != host.npos;
    IN_ADDR ipv4{};
    const bool local = loopback || ipv6 || InetPtonW(AF_INET, host.c_str(), &ipv4) == 1;
    if (local || domain) {
        if (auto web = WebAddress((local ? L"http://" : L"https://") + text); !web.empty())
            return web;
    }
    if (colon != std::wstring::npos && !ipv6 &&
        std::ranges::none_of(authority.substr(0, colon), [](wchar_t c) { return iswspace(c); }))
        return {};
    return GoogleQuery(text);
}
