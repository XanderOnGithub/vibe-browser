#include "../src/navigation.h"
#include <iostream>

int main() {
    struct Case { const wchar_t* input; const wchar_t* expected; };
    constexpr Case cases[] = {
        {L"  ", L""},
        {L"GitHub.com/user/repo", L"https://github.com/user/repo"},
        {L"http://example.com", L"http://example.com"},
        {L"localhost:3000", L"http://localhost:3000"},
        {L"127.0.0.1:5173", L"http://127.0.0.1:5173"},
        {L"192.168.1.10", L"http://192.168.1.10"},
        {L"[::1]:3000", L"http://[::1]:3000"},
        {L"b\u00fccher.de", L"https://xn--bcher-kva.de"},
        {L"caf\u00e9 & tea", L"https://www.google.com/search?q=caf%C3%A9%20%26%20tea"},
        {L"javascript:alert(1)", L""},
        {L"file:///C:/secret", L""},
        {L"https://example.com@other.test", L""},
        {L"http://localhost:99999", L""},
        {L"https://example.com\\@other.test", L""}
    };
    for (const auto& test : cases) {
        if (const auto actual = ResolveAddress(test.input); actual != test.expected) {
            std::wcerr << L"Input [" << test.input << L"] produced [" << actual << L"]\n";
            return 1;
        }
    }
    constexpr Case origins[] = {
        {L"https://EXAMPLE.test:443/path?x=1#fragment", L"https://example.test"},
        {L"http://example.test:80/", L"http://example.test"},
        {L"https://example.test:8443/path", L"https://example.test:8443"},
        {L"http://[::1]:8080/path", L"http://[::1]:8080"},
        {L"https://example.test@other.test/", L""},
        {L"file:///C:/private/", L""},
        {L"about:blank", L""}
    };
    for (const auto& test : origins) {
        if (const auto actual = WebOrigin(test.input); actual != test.expected) {
            std::wcerr << L"Origin for [" << test.input << L"] was [" << actual << L"]\n";
            return 1;
        }
    }
}
