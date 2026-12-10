#include "navigation.h"
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <imm.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <d2d1.h>
#include <dwrite.h>
#include <shellapi.h>
#include <shlobj.h>
#include <WebView2.h>
#include <wrl.h>
#include <wincodec.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
using Clock = std::chrono::system_clock;

constexpr UINT CommandMessage = WM_APP + 1;
constexpr UINT CloseTabMessage = WM_APP + 2;
constexpr UINT TabContextMessage = WM_APP + 3;
constexpr UINT TabDropMessage = WM_APP + 4;
constexpr UINT TabWheelMessage = WM_APP + 5;
constexpr UINT StatusMessage = WM_APP + 6;
constexpr UINT DeferredMessage = WM_APP + 7;
constexpr UINT RecoverMessage = WM_APP + 8;
constexpr UINT_PTR SaveTimer = 1;
constexpr UINT_PTR SleepTimer = 2;
constexpr int Strip = 40, Toolbar = 48;
constexpr int MaxTabs = 150;
constexpr DWORD InstanceMagic = 0x56494245;

enum Id {
    Back = 100, Forward, Reload, Address, More, NewTab, NewWindow, Quick,
    CloseTab, Reopen, NextTab, PreviousTab, History, Downloads, Settings,
    About, Exit, Find, FindNext, FindPrevious, Print, SavePage, ZoomIn, ZoomOut,
    ZoomReset, Fullscreen, DevTools, HardReload, Dismiss, FocusAddress,
    ThemeSystem, ThemeLight, ThemeDark, RestoreSession, SleepTabs, SaveAs,
    ClearData, DefaultApps, CloseOther, CloseRight, Duplicate, Mute, Detach,
    ScrollLeft, ScrollRight, RefreshDownloadList, SelectNumber = 200,
    WindowMinimize = 300, WindowMaximize, WindowClose,
    TabButton = 1000, TabCloseButton = 1200, PaletteInput = 1400, PaletteList
};

namespace Glyph {
    constexpr wchar_t Add = L'\uE710', More = L'\uE712', Settings = L'\uE713';
    constexpr wchar_t Stop = L'\uE71A', Search = L'\uE721', Forward = L'\uE72A';
    constexpr wchar_t Back = L'\uE72B', Refresh = L'\uE72C', Print = L'\uE749', Mute = L'\uE74F';
    constexpr wchar_t Volume = L'\uE767', Left = L'\uE76B', Right = L'\uE76C', Globe = L'\uE774';
    constexpr wchar_t NewWindow = L'\uE78B', Exit = L'\uE7E8', History = L'\uE81C';
    constexpr wchar_t Download = L'\uE896', Zoom = L'\uE8A3', Switch = L'\uE8AB';
    constexpr wchar_t Minimize = L'\uE921', Maximize = L'\uE922', Restore = L'\uE923';
    constexpr wchar_t Close = L'\uE8BB', Info = L'\uE946';
}

enum class IconSize { Toolbar, Compact, Caption, TabClose };

struct OverflowItem {
    UINT command;
    const wchar_t* text;
    const wchar_t* shortcut;
    wchar_t icon;
    wchar_t fallback;
};

constexpr OverflowItem OverflowItems[] = {
    {NewTab, L"New tab", L"Ctrl+T", Glyph::Add, L'+'},
    {NewWindow, L"New window", L"Ctrl+N", Glyph::NewWindow, L'↗'},
    {Quick, L"Quick Search", L"Ctrl+K", Glyph::Search, L'⌕'},
    {0, nullptr, nullptr, 0, 0},
    {History, L"History", L"Ctrl+H", Glyph::History, L'◷'},
    {Downloads, L"Downloads", L"Ctrl+J", Glyph::Download, L'↓'},
    {Find, L"Find in page", L"Ctrl+F", Glyph::Search, L'⌕'},
    {Print, L"Print", L"Ctrl+P", Glyph::Print, L'▤'},
    {ZoomReset, L"Zoom", L"", Glyph::Zoom, L'+'},
    {0, nullptr, nullptr, 0, 0},
    {Settings, L"Settings", L"", Glyph::Settings, L'⚙'},
    {About, L"About", L"", Glyph::Info, L'ⓘ'},
    {Exit, L"Exit", L"", Glyph::Exit, L'×'}
};

enum class State { Creating, Loading, Ready, Hidden, Suspended, Failed, Closing, Closed };
enum class PaletteMode { Search, History, Downloads, Find, Address };
enum class RowAction { Navigate, Switch, Download };
struct Row { RowAction action; std::wstring label, value; UINT_PTR id{}; std::wstring detail{}; };
struct Visit { std::wstring url, title; long long time{}; unsigned count{}; };
struct SavedWindow { RECT rect{}; bool maximized{}; size_t selected{}; std::vector<std::wstring> urls; };

static std::wstring ReadText(HWND control) {
    std::wstring value(static_cast<size_t>(GetWindowTextLengthW(control)) + 1, L'\0');
    value.resize(GetWindowTextW(control, value.data(), static_cast<int>(value.size())));
    return value;
}

static std::wstring ComString(wchar_t* value) {
    std::wstring result = value ? value : L"";
    CoTaskMemFree(value);
    return result;
}

static std::wstring Fold(std::wstring text) {
    std::ranges::transform(text, text.begin(), towlower);
    return text;
}

static long long Now() {
    return std::chrono::duration_cast<std::chrono::seconds>(Clock::now().time_since_epoch()).count();
}

static fs::path KnownFolder(REFKNOWNFOLDERID folder) {
    wchar_t* path = nullptr;
    if (FAILED(SHGetKnownFolderPath(folder, KF_FLAG_CREATE, nullptr, &path))) return {};
    return ComString(path);
}

static std::string Utf8(const std::wstring& value) {
    if (value.empty()) return {};
    int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    std::string text(size, '\0');
    if (size) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), text.data(), size, nullptr, nullptr);
    return text;
}

static std::wstring ReadState(const fs::path& path) {
    std::error_code error;
    if (fs::file_size(path, error) > 8 * 1024 * 1024 || error) return {};
    std::ifstream file(path, std::ios::binary);
    std::string bytes(std::istreambuf_iterator<char>(file), {});
    if (bytes.empty()) return {};
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
        static_cast<int>(bytes.size()), nullptr, 0);
    std::wstring value(size, L'\0');
    if (size) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
        static_cast<int>(bytes.size()), value.data(), size);
    return value;
}

class StateWriter {
    std::mutex mutex;
    std::condition_variable wake;
    std::map<fs::path, std::string> files;
    bool stopping{};
    std::thread worker{[this] { Run(); }};
    void Run() {
        std::unique_lock lock(mutex);
        for (;;) {
            wake.wait(lock, [this] { return stopping || !files.empty(); });
            if (files.empty() && stopping) return;
            auto batch = std::move(files);
            files.clear();
            lock.unlock();
            for (const auto& [path, contents] : batch) {
                std::error_code error;
                fs::create_directories(path.parent_path(), error);
                auto temp = path;
                temp += L".tmp";
                std::ofstream stream(temp, std::ios::binary | std::ios::trunc);
                stream.write(contents.data(), static_cast<std::streamsize>(contents.size()));
                stream.close();
                if (stream) MoveFileExW(temp.c_str(), path.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
            }
            lock.lock();
        }
    }
public:
    ~StateWriter() {
        {
            std::lock_guard lock(mutex);
            stopping = true;
        }
        wake.notify_one();
        worker.join();
    }
    void Put(const fs::path& path, const std::wstring& contents) {
        {
            std::lock_guard lock(mutex);
            files[path] = Utf8(contents);
        }
        wake.notify_one();
    }
};

class Window;

struct Tab {
    std::shared_ptr<std::weak_ptr<Window>> route = std::make_shared<std::weak_ptr<Window>>();
    unsigned generation{};
    UINT_PTR id{};
    State state{State::Creating};
    std::wstring url = Home, title = L"New tab";
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> web;
    std::function<void(ICoreWebView2*)> popup;
    std::chrono::steady_clock::time_point hiddenAt{};
    HWND button{}, close{};
    HBITMAP favicon{};
    uint64_t iconRequest{};
    bool creating{}, loading{}, failed{}, browserLost{}, audio{}, muted{}, suspending{}, resumeAfterSuspend{};
    bool focusOnReady{};
    ~Tab() {
        state = State::Closing;
        if (popup) popup(nullptr);
        if (controller) controller->Close();
        if (favicon) DeleteObject(favicon);
        if (button) DestroyWindow(button);
        if (close) DestroyWindow(close);
        state = State::Closed;
    }
};

struct Download {
    ComPtr<ICoreWebView2DownloadOperation> operation;
    std::wstring path;
};

class Window;
class App {
public:
    HINSTANCE module;
    fs::path data;
    StateWriter writer;
    std::map<HWND, std::shared_ptr<Window>> windows;
    ComPtr<ICoreWebView2Environment> environment;
    ComPtr<ID2D1Factory> drawing;
    ComPtr<IDWriteFactory> writing;
    ComPtr<IWICImagingFactory> imaging;
    std::vector<Visit> history;
    std::vector<std::wstring> closed;
    std::vector<Download> downloads;
    std::vector<SavedWindow> saved;
    std::wstring runtimeVersion;
    std::wstring startupTracePath;
    std::chrono::steady_clock::time_point processStarted;
    std::wostringstream startupTrace;
    void StartupMark(const wchar_t* stage);
    std::wstring downloadFolder;
    int theme{};
    bool restore{}, sleeping{true}, askDownload{}, unclean{}, starting{}, runtimeFailed{}, quitting{};
    HRESULT runtimeError{S_OK};
    UINT_PTR nextTab{1};
    unsigned retention{90}, sleepMinutes{5};

    App(HINSTANCE instance, fs::path profile) : module(instance), data(std::move(profile)) {}
    bool Register();
    void Load();
    void Save(bool clean, const std::vector<SavedWindow>* preserved = nullptr);
    void SaveSettings();
    void Record(const std::wstring&, const std::wstring&);
    void PruneHistory();
    void StartRuntime();
    void RecoverRuntime();
    ULONGLONG lastRecovery{};
    unsigned runtimeGeneration{};
    void New(const std::wstring& url = Home, const SavedWindow* previous = nullptr);
    void Quit();
    void Error(HRESULT error);
};

class Window : public std::enable_shared_from_this<Window> {
public:
    explicit Window(App& owner) : app(owner) {}
    App& app;
    HWND hwnd{}, address{}, back{}, forward{}, reload{}, more{}, plus{}, left{}, right{};
    HWND status{}, identity{}, palette{}, query{}, results{}, previousFocus{};
    HWND minimize{}, maximize{}, closeWindow{};
    HFONT font{}, toolbarIcons{}, smallIcons{}, captionIcons{}, tabCloseIcons{};
    HBRUSH background{}, inputBrush{};
    ComPtr<ID2D1DCRenderTarget> target;
    ComPtr<ID2D1DCRenderTarget> badgeTarget;
    ComPtr<IDWriteTextFormat> badgeText;
    std::vector<std::unique_ptr<Tab>> tabs;
    std::vector<Row> rows;
    std::vector<std::function<void()>> deferred;
    PaletteMode mode{PaletteMode::Search};
    size_t active{}, scroll{}, lastVisible{};
    UINT dpi{96};
    bool dark{}, contrast{}, editing{}, filling{}, closing{}, browserFull{}, websiteFull{};
    bool popupFilling{}, glass{};
    int hoverRow{-1}, chosenAddress{-1}, paletteOffset{}, paletteTop{}, paletteMinY{};
    ULONGLONG paletteShown{};
    bool movingPalette{};
    bool PaletteFancy() const { return mode == PaletteMode::Search || mode == PaletteMode::Address; }
    void DrawPaletteRow(const DRAWITEMSTRUCT&);
    void AddressSuggestions();
    void StepResult(int direction);
    WINDOWPLACEMENT normalPlacement{sizeof(WINDOWPLACEMENT)};
    DWORD normalStyle{};
    int chromeHeight{}, captionStart{}, stripHeight{};
    WPARAM sizeMode{SIZE_RESTORED};
    int captionHover{}, captionPressed{};
    RECT addressField{};
    int chromeTextHeight{};
    std::wstring findText;
    uint64_t latestFind{};
    bool menuActive{};

    static LRESULT CALLBACK Procedure(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK PopupProcedure(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK ChromeControl(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    LRESULT Message(UINT, WPARAM, LPARAM);
    bool Create(const SavedWindow*);
    HWND Control(const wchar_t*, const wchar_t*, DWORD, int, HWND = nullptr);
    void Theme();
    void Layout(bool reveal = true);
    void Paint();
    int TopResizeBorder() const;
    int CaptionStart(int clientWidth) const;
    LRESULT HitTest(LPARAM);
    HWND CaptionControl(int hit) const;
    void SetCaptionHover(int hit);
    void CaptionCommand(int hit);
    void DrawConnectionStatus(const DRAWITEMSTRUCT&);
    void DrawChromeIcon(HDC, const RECT&, UINT, COLORREF);
    void DrawGlyph(HDC, RECT, wchar_t, wchar_t, COLORREF, IconSize size = IconSize::Toolbar);
    void DrawOverflowItem(const DRAWITEMSTRUCT&);
    int Scale(int dip) const { return MulDiv(dip, static_cast<int>(dpi), 96); }
    Tab* Current() const { return active < tabs.size() ? tabs[active].get() : nullptr; }
    Tab* Lookup(UINT_PTR id) const;
    size_t Index(UINT_PTR id) const;
    void Add(std::wstring url, bool select = true,
        std::function<void(ICoreWebView2*)> popup = {});
    void Ensure(Tab&);
    void Attach(Tab&);
    void LoadIconForTab(Tab&, ICoreWebView2_15*);
    void Select(size_t, bool focus = false);
    void Close(size_t, bool remember = true);
    void Update(bool updateText = true);
    void Visibility();
    void Sleep();
    void Navigate(const std::wstring&, bool fresh = false);
    void LoadTab(Tab&, const std::wstring&);
    void Menu(HWND);
    void TabMenu(size_t);
    void MoveTab(size_t);
    void Configuration();
    void Clear();
    void Command(int);
    int Shortcut(UINT) const;
    void ConfigurePaletteBackdrop();
    void OpenPalette(PaletteMode);
    void ClosePalette(bool restoreFocus = true);
    void BuildRows();
    void Accept(bool fresh = false);
    void FindInPage(const std::wstring&);
    void Permissions(Tab&, ICoreWebView2PermissionRequestedEventArgs*);
    bool Defer(std::function<void()> action);
    void NewWebWindow(ICoreWebView2NewWindowRequestedEventArgs*);
    void StartDownload(ICoreWebView2DownloadStartingEventArgs*);
    void Full(bool, bool);
    SavedWindow Snapshot() const;
    void Changed();
};

static bool Ctrl() { return GetKeyState(VK_CONTROL) < 0; }
static bool Shift() { return GetKeyState(VK_SHIFT) < 0; }
static bool Alt() { return GetKeyState(VK_MENU) < 0; }
static bool Composing(HWND edit) {
    if (!edit) return false;
    HIMC context = ImmGetContext(edit);
    if (!context) return false;
    const auto length = ImmGetCompositionStringW(context, GCS_COMPSTR, nullptr, 0);
    ImmReleaseContext(edit, context);
    return length > 0;
}
static HWND Button(Window& window, const wchar_t* title, int id) {
    return window.Control(WC_BUTTONW, title, BS_OWNERDRAW | WS_TABSTOP, id);
}

void App::PruneHistory() {
    const auto cutoff = Now() - 86400LL * retention;
    std::erase_if(history, [cutoff](const Visit& item) { return item.time < cutoff; });
    if (history.size() > 2500) history.resize(2500);
}

void App::Load() {
    std::wstring key;
    int version{};
    std::wistringstream config(ReadState(data / L"Config" / L"settings.txt"));
    if (config >> version && version == 1) {
        std::wstring line;
        while (std::getline(config, line)) {
            std::wistringstream field(line);
            int number{};
            if (!(field >> key)) continue;
            if (key == L"folder") {
                field >> std::quoted(downloadFolder);
                if (!fs::path(downloadFolder).is_absolute()) downloadFolder.clear();
            } else if (field >> number) {
                if (key == L"theme") theme = std::clamp(number, 0, 2);
                if (key == L"restore") restore = number == 1;
                if (key == L"sleep") sleeping = number == 1;
                if (key == L"ask") askDownload = number == 1;
                if (key == L"retention") retention = static_cast<unsigned>(std::clamp(number, 1, 90));
                if (key == L"sleepMinutes") sleepMinutes = static_cast<unsigned>(std::clamp(number, 1, 60));
            }
        }
    }
    std::wistringstream visits(ReadState(data / L"History" / L"visits.txt"));
    if (visits >> version && version == 1) {
        Visit visit;
        while (history.size() < 2500 &&
            visits >> visit.time >> visit.count >> std::quoted(visit.url) >> std::quoted(visit.title)) {
            if (!WebAddress(visit.url).empty()) history.push_back(visit);
        }
    }
    PruneHistory();

    std::wistringstream session(ReadState(data / L"Session" / L"windows.txt"));
    int clean{}, count{};
    if (!(session >> version >> clean >> count) || version != 1 || count < 0 || count > 32) return;
    unclean = !clean;
    for (int i = 0; i < count; ++i) {
        SavedWindow window;
        int tabCount{};
        if (!(session >> window.rect.left >> window.rect.top >> window.rect.right >> window.rect.bottom
            >> window.maximized >> window.selected >> tabCount) || tabCount < 1 || tabCount > MaxTabs) break;
        for (int j = 0; j < tabCount; ++j) {
            std::wstring url;
            if (!(session >> std::quoted(url))) break;
            window.urls.push_back(WebAddress(url).empty() ? Home : url);
        }
        if (!window.urls.empty()) saved.push_back(std::move(window));
    }
    std::wstring url;
    while (closed.size() < 30 && session >> std::quoted(url)) {
        if (!WebAddress(url).empty()) closed.push_back(url);
    }
}

void App::SaveSettings() {
    std::wostringstream file;
    file << L"1\ntheme " << theme << L"\nrestore " << restore << L"\nsleep " << sleeping
         << L"\nask " << askDownload << L"\nretention " << retention
         << L"\nsleepMinutes " << sleepMinutes << L"\nfolder " << std::quoted(downloadFolder);
    writer.Put(data / L"Config" / L"settings.txt", file.str());
}

void App::Save(bool clean, const std::vector<SavedWindow>* preserved) {
    std::vector<SavedWindow> snapshot;
    if (preserved) snapshot = *preserved;
    else for (const auto& [handle, window] : windows) {
        if (!window->tabs.empty()) snapshot.push_back(window->Snapshot());
    }
    if (snapshot.size() > 32) snapshot.resize(32);
    std::wostringstream session;
    session << L"1 " << clean << L' ' << snapshot.size() << L'\n';
    for (const auto& window : snapshot) {
        const auto& r = window.rect;
        session << r.left << L' ' << r.top << L' ' << r.right << L' ' << r.bottom << L' '
            << window.maximized << L' ' << window.selected << L' ' << window.urls.size() << L'\n';
        for (const auto& url : window.urls) session << std::quoted(url) << L'\n';
    }
    for (const auto& url : closed) session << std::quoted(url) << L'\n';
    writer.Put(data / L"Session" / L"windows.txt", session.str());
    PruneHistory();
    std::wostringstream visits;
    visits << L"1\n";
    for (const auto& item : history)
        visits << item.time << L' ' << item.count << L' ' << std::quoted(item.url)
               << L' ' << std::quoted(item.title) << L'\n';
    writer.Put(data / L"History" / L"visits.txt", visits.str());
}

void App::Record(const std::wstring& url, const std::wstring& title) {
    if (url.empty()) return;
    const auto found = std::ranges::find(history, url, &Visit::url);
    unsigned count = 1;
    if (found != history.end()) {
        count = std::min(found->count, 999999u) + 1;
        history.erase(found);
    }
    history.insert(history.begin(), {url, title, Now(), count});
    PruneHistory();
}

void App::Error(HRESULT error) {
    runtimeFailed = true;
    runtimeError = error;
    starting = false;
    for (auto& [handle, window] : windows) window->Update();
}

void App::StartupMark(const wchar_t* stage) {
    if (startupTracePath.empty()) return;
    const auto elapsed = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - processStarted);
    startupTrace << stage << L'=' << std::fixed << std::setprecision(2) << elapsed.count() << L'\n';
}

void App::StartRuntime() {
    if (environment || starting || windows.empty()) return;
    runtimeFailed = false;
    starting = true;
    StartupMark(L"environment-request");
    const auto status = CreateCoreWebView2EnvironmentWithOptions(nullptr, (data / L"WebView2").c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
        [this](HRESULT result, ICoreWebView2Environment* created) -> HRESULT {
            starting = false;
            if (windows.empty()) return S_OK;
            if (FAILED(result) || !created) {
                Error(FAILED(result) ? result : E_FAIL);
                return S_OK;
            }
            environment = created;
            StartupMark(L"environment-ready");
            wchar_t* version = nullptr;
            created->get_BrowserVersionString(&version);
            runtimeVersion = ComString(version);
            for (auto& [handle, window] : windows) {
                for (auto& tab : window->tabs) if (tab.get() == window->Current() || tab->popup)
                    window->Ensure(*tab);
            }
            return S_OK;
        }).Get());
    if (FAILED(status)) Error(status);
}

void App::RecoverRuntime() {
    if (!environment || starting || windows.empty()) return;
    lastRecovery = GetTickCount64();
    ++runtimeGeneration;
    for (auto& [handle, window] : windows) {
        window->Full(false, false);
        for (auto& tab : window->tabs) {
            ++tab->generation;
            ++tab->iconRequest;
            tab->creating = tab->loading = tab->failed = tab->suspending = tab->audio = false;
            tab->state = State::Creating;
            tab->browserLost = false;
            if (tab->popup) {
                tab->popup(nullptr);
                tab->popup = {};
            }
            if (tab->controller) tab->controller->Close();
            tab->controller.Reset();
            tab->web.Reset();
        }
        window->Update();
    }
    environment.Reset();
    StartRuntime();
}

void App::New(const std::wstring& url, const SavedWindow* previous) {
    if (windows.size() >= 32) return;
    auto window = std::make_shared<Window>(*this);
    if (!window->Create(previous)) return;
    windows.emplace(window->hwnd, window);
    if (previous && !previous->urls.empty()) {
        for (const auto& address : previous->urls) window->Add(address, false);
        window->Select(std::min(previous->selected, window->tabs.size() - 1));
    } else window->Add(url);
    ShowWindow(window->hwnd, previous && previous->maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
    UpdateWindow(window->hwnd);
    StartupMark(L"native-window");
    if (!environment && !starting) StartRuntime();
    window->Changed();
}


void App::Quit() {
    if (quitting) return;
    quitting = true;
    Save(true);
    while (!windows.empty()) DestroyWindow(windows.begin()->first);
}

bool App::Register() {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.hInstance = module;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(module, MAKEINTRESOURCEW(101));
    wc.hIconSm = wc.hIcon;
    wc.lpfnWndProc = Window::Procedure;
    wc.lpszClassName = L"VibeBrowser.Window";
    if (!RegisterClassExW(&wc)) return false;
    wc.lpfnWndProc = Window::PopupProcedure;
    wc.lpszClassName = L"VibeBrowser.Palette";
    return RegisterClassExW(&wc) != 0;
}

bool Window::Create(const SavedWindow* previous) {
    RECT rect{CW_USEDEFAULT, CW_USEDEFAULT, 1120, 780};
    if (previous) {
        auto savedRect = previous->rect;
        auto width = static_cast<long long>(savedRect.right) - savedRect.left;
        auto height = static_cast<long long>(savedRect.bottom) - savedRect.top;
        if (width >= 360 && width <= 16000 && height >= 220 && height <= 16000 &&
            MonitorFromRect(&savedRect, MONITOR_DEFAULTTONULL)) {
            MONITORINFO monitor{sizeof(monitor)};
            GetMonitorInfoW(MonitorFromRect(&savedRect, MONITOR_DEFAULTTONEAREST), &monitor);
            const auto& work = monitor.rcWork;
            rect.right = std::min(static_cast<LONG>(width), work.right - work.left);
            rect.bottom = std::min(static_cast<LONG>(height), work.bottom - work.top);
            rect.left = std::clamp(savedRect.left, work.left, work.right - rect.right);
            rect.top = std::clamp(savedRect.top, work.top, work.bottom - rect.bottom);
        }
    }
    return CreateWindowExW(0, L"VibeBrowser.Window", BROWSER_NAME,
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, rect.left, rect.top, rect.right, rect.bottom,
        nullptr, nullptr, app.module, this) != nullptr;
}

HWND Window::Control(const wchar_t* type, const wchar_t* label, DWORD style, int id, HWND parent) {
    HWND child = CreateWindowExW(0, type, label, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
        parent ? parent : hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), app.module, nullptr);
    if (child) {
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        SetWindowSubclass(child, ChromeControl, 1, reinterpret_cast<DWORD_PTR>(this));
    }
    return child;
}

static HFONT IconFont(HWND window, int pixels) {
    auto dc = GetDC(window);
    if (!dc) return nullptr;
    HFONT chosen{};
    for (const auto face : {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"}) {
        auto candidate = CreateFontW(-pixels, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_NATURAL_QUALITY,
            DEFAULT_PITCH, face);
        if (!candidate) continue;
        const auto old = SelectObject(dc, candidate);
        wchar_t actual[LF_FACESIZE]{};
        GetTextFaceW(dc, ARRAYSIZE(actual), actual);
        SelectObject(dc, old);
        if (_wcsicmp(actual, face) == 0) {
            chosen = candidate;
            break;
        }
        DeleteObject(candidate);
    }
    ReleaseDC(window, dc);
    return chosen;
}

void Window::Theme() {
    HIGHCONTRASTW high{sizeof(high)};
    SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(high), &high, 0);
    contrast = (high.dwFlags & HCF_HIGHCONTRASTON) != 0;
    DWORD light = 1, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    dark = !contrast && (app.theme == 2 || (app.theme == 0 && !light));
    const BOOL useDark = dark;
    DwmSetWindowAttribute(hwnd, 20, &useDark, sizeof(useDark));
    if (background) DeleteObject(background);
    if (inputBrush) DeleteObject(inputBrush);
    background = CreateSolidBrush(contrast ? GetSysColor(COLOR_WINDOW) :
        dark ? RGB(30, 33, 39) : RGB(246, 248, 252));
    inputBrush = CreateSolidBrush(contrast ? GetSysColor(COLOR_WINDOW) :
        dark ? RGB(40, 44, 53) : RGB(255, 255, 255));

    if (toolbarIcons) DeleteObject(toolbarIcons);
    if (smallIcons) DeleteObject(smallIcons);
    if (captionIcons) DeleteObject(captionIcons);
    if (tabCloseIcons) DeleteObject(tabCloseIcons);
    toolbarIcons = IconFont(hwnd, Scale(17));
    smallIcons = IconFont(hwnd, Scale(15));
    captionIcons = IconFont(hwnd, Scale(13));
    tabCloseIcons = IconFont(hwnd, Scale(10));

    NONCLIENTMETRICSW metric{sizeof(metric)};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metric), &metric, 0, dpi);
    auto nextFont = CreateFontIndirectW(&metric.lfMessageFont);
    if (nextFont) {
        EnumChildWindows(hwnd, [](HWND child, LPARAM handle) -> BOOL {
            SendMessageW(child, WM_SETFONT, static_cast<WPARAM>(handle), TRUE);
            return TRUE;
        }, reinterpret_cast<LPARAM>(nextFont));
        if (font) DeleteObject(font);
        font = nextFont;
        if (auto dc = GetDC(hwnd)) {
            const auto original = SelectObject(dc, font);
            TEXTMETRICW metrics{};
            if (GetTextMetricsW(dc, &metrics)) chromeTextHeight = metrics.tmHeight;
            SelectObject(dc, original);
            ReleaseDC(hwnd, dc);
        }
    }

    for (const auto& tab : tabs) {
        ComPtr<ICoreWebView2_13> supported;
        ComPtr<ICoreWebView2Profile> profile;
        if (tab->web && SUCCEEDED(tab->web.As(&supported)) && SUCCEEDED(supported->get_Profile(&profile))) {
            profile->put_PreferredColorScheme(app.theme == 0 || contrast ?
                COREWEBVIEW2_PREFERRED_COLOR_SCHEME_AUTO : dark ?
                COREWEBVIEW2_PREFERRED_COLOR_SCHEME_DARK : COREWEBVIEW2_PREFERRED_COLOR_SCHEME_LIGHT);
            break;
        }
    }
    badgeText.Reset();
    if (app.writing && SUCCEEDED(app.writing->CreateTextFormat(L"Segoe UI", nullptr,
        DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        static_cast<float>(Scale(12)), L"", &badgeText))) {
        badgeText->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        badgeText->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
    if (palette && mode != PaletteMode::Address)
        SendMessageW(query, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (results) SendMessageW(results, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    ConfigurePaletteBackdrop();
    InvalidateRect(hwnd, nullptr, TRUE);
}

void Window::Layout(bool reveal) {
    RECT client{};
    GetClientRect(hwnd, &client);
    const int width = client.right, height = client.bottom;
    const bool show = !(browserFull || websiteFull);
    stripHeight = Scale(Strip) + (IsZoomed(hwnd) ? 0 : TopResizeBorder());
    chromeHeight = show ? stripHeight + Scale(Toolbar) : 0;
    captionStart = CaptionStart(width);
    auto place = [&](HWND child, int x, int y, int w, int h, bool visible = true) {
        if (child) SetWindowPos(child, nullptr, x, y, std::max(0, w), std::max(0, h),
            SWP_NOACTIVATE | SWP_NOZORDER | (show && visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    };
    const int gap = Scale(6), scrollButton = Scale(30), row = Scale(30);
    const int plusGap = Scale(4), plusWidth = Scale(34);
    const int captionWidth = Scale(46);
    const int captionY = IsZoomed(hwnd) ? 0 : TopResizeBorder();
    const int captionHeight = stripHeight - captionY;
    place(minimize, captionStart, captionY, captionWidth, captionHeight);
    place(maximize, captionStart + captionWidth, captionY, captionWidth, captionHeight);
    place(closeWindow, captionStart + captionWidth * 2, captionY, captionWidth, captionHeight);
    if (maximize) SetWindowTextW(maximize, IsZoomed(hwnd) ? L"Restore window" : L"Maximize window");
    const int stripY = captionY + (captionHeight - row) / 2;
    const int tabWidth = std::max(0, captionStart - Scale(36));
    const int tabSpace = std::max(0, tabWidth - 2 * gap - plusGap - plusWidth);
    const int minTab = Scale(52);
    const int count = static_cast<int>(tabs.size());
    const bool overflow = count > std::max(1, tabSpace / minTab);
    const int usable = overflow ? std::max(0, tabSpace - 2 * scrollButton) : tabSpace;
    const int visible = std::max(1, usable / minTab);
    const auto slots = static_cast<size_t>(overflow ? visible : std::max(count, 1));
    if (!overflow) scroll = 0;
    else if (reveal) {
        if (active < scroll) scroll = active;
        if (active >= scroll + slots) scroll = active + 1 - slots;
    }
    if (count > 0) scroll = std::min(scroll, tabs.size() - std::min(tabs.size(), slots));
    lastVisible = std::min(scroll + slots, tabs.size());
    const int actualWidth = std::clamp(usable / std::max(1, static_cast<int>(lastVisible - scroll)),
        minTab, Scale(210));
    int x = gap;
    place(left, x, stripY, scrollButton, row, overflow);
    if (overflow) x += scrollButton;
    for (size_t i = 0; i < tabs.size(); ++i) {
        auto& tab = *tabs[i];
        const bool shown = i >= scroll && i < lastVisible;
        const int closeWidth = Scale(26);
        place(tab.button, x, stripY, actualWidth - closeWidth, row, shown);
        place(tab.close, x + actualWidth - closeWidth, stripY, closeWidth, row, shown);
        if (shown) x += actualWidth;
    }
    place(right, x, stripY, scrollButton, row, overflow);
    if (overflow) x += scrollButton;
    place(plus, x + plusGap, stripY, plusWidth, row);
    const int navWidth = Scale(42), navGap = Scale(4), side = Scale(10);
    const int navY = stripHeight + Scale(4), navHeight = Scale(40);
    place(back, side, navY, navWidth, navHeight);
    place(forward, side + navWidth + navGap, navY, navWidth, navHeight);
    place(reload, side + 2 * (navWidth + navGap), navY, navWidth, navHeight);
    place(more, width - side - navWidth, navY, navWidth, navHeight);

    const int leftEdge = side + navWidth * 3 + 2 * navGap + Scale(13);
    const int rightEdge = width - side - navWidth - Scale(13);
    const int centeredWidth = std::max(0, 2 * std::min(width / 2 - leftEdge, rightEdge - width / 2));
    const int availableWidth = std::max(0, rightEdge - leftEdge);
    const int fieldWidth = std::min({std::max(Scale(240), centeredWidth), availableWidth, Scale(640)});
    const int fieldX = std::clamp((width - fieldWidth) / 2, leftEdge,
        std::max(leftEdge, rightEdge - fieldWidth));
    const int fieldY = stripHeight + Scale(5);
    const int fieldHeight = Scale(38);
    addressField = {fieldX, fieldY, fieldX + fieldWidth, fieldY + fieldHeight};
    const bool insecure = Current() && Current()->url.starts_with(L"http://");
    const int securityWidth = insecure ? Scale(73) : 0;
    const int textHeight = std::clamp(chromeTextHeight, Scale(16), Scale(30));
    const int textY = fieldY + (fieldHeight - textHeight) / 2;
    place(identity, fieldX + Scale(12), textY, securityWidth, textHeight, insecure);
    place(address, fieldX + securityWidth + Scale(12), textY, fieldWidth - securityWidth - Scale(24), textHeight);

    const bool bad = app.runtimeFailed || (Current() && Current()->failed);
    SetWindowPos(status, HWND_TOP, gap, chromeHeight + gap, std::max(0, width - 2 * gap), Scale(36),
        SWP_NOACTIVATE | (bad ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    for (const auto& tab : tabs) if (tab->controller) {
        RECT bounds{0, chromeHeight, width, std::max(chromeHeight, height)};
        tab->controller->put_Bounds(bounds);
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

void Window::Paint() {
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(hwnd, &paint);
    RECT client{};
    GetClientRect(hwnd, &client);
    FillRect(dc, &paint.rcPaint, background ? background : GetSysColorBrush(COLOR_WINDOW));
    if (!contrast && chromeHeight > 0) {
        const RECT strip{0, 0, client.right, stripHeight};
        SetDCBrushColor(dc, dark ? RGB(25, 28, 34) : RGB(237, 241, 247));
        FillRect(dc, &strip, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        const RECT divider{0, chromeHeight - 1, client.right, chromeHeight};
        SetDCBrushColor(dc, dark ? RGB(63, 72, 88) : RGB(214, 222, 234));
        FillRect(dc, &divider, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        if (app.drawing && addressField.right > addressField.left) {
            if (!target) {
                auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
                app.drawing->CreateDCRenderTarget(&properties, &target);
            }
            RECT fieldBounds = addressField;
            InflateRect(&fieldBounds, 1, 1);
            ComPtr<ID2D1SolidColorBrush> brush;
            if (target && SUCCEEDED(target->BindDC(dc, &fieldBounds)) &&
                SUCCEEDED(target->CreateSolidColorBrush(D2D1::ColorF(dark ? 0x282C35 : 0xFFFFFF), &brush))) {
                const auto field = D2D1::RoundedRect(D2D1::RectF(1, 1,
                    static_cast<float>(addressField.right - addressField.left + 1),
                    static_cast<float>(addressField.bottom - addressField.top + 1)),
                    static_cast<float>(Scale(14)), static_cast<float>(Scale(14)));
                target->BeginDraw();
                target->Clear(D2D1::ColorF(dark ? 0x1E2127 : 0xF6F8FC));
                target->FillRoundedRectangle(field, brush.Get());
                const bool focused = GetFocus() == address;
                brush->SetColor(D2D1::ColorF(static_cast<UINT32>(focused ?
                    (dark ? 0xA7A8F1 : 0x6269AE) : (dark ? 0x3F4858 : 0xD6DEEA))));
                target->DrawRoundedRectangle(field, brush.Get(), focused ? static_cast<float>(Scale(2)) : 1.0f);
                if (FAILED(target->EndDraw())) target.Reset();
            }
        }
    }
    EndPaint(hwnd, &paint);
}

size_t Window::Index(UINT_PTR id) const {
    const auto found = std::ranges::find_if(tabs, [id](const auto& tab) { return tab->id == id; });
    return static_cast<size_t>(found - tabs.begin());
}

Tab* Window::Lookup(UINT_PTR id) const {
    auto index = Index(id);
    return index == tabs.size() ? nullptr : tabs[index].get();
}

void Window::Add(std::wstring url, bool select, std::function<void(ICoreWebView2*)> popup) {
    if (tabs.size() >= MaxTabs) {
        if (popup) popup(nullptr);
        return;
    }
    auto tab = std::make_unique<Tab>();
    tab->id = app.nextTab++;
    tab->url = std::move(url);
    tab->popup = std::move(popup);
    if (tab->url != Home && !tab->url.empty()) tab->title = tab->url;
    tab->button = Button(*this, tab->title.c_str(), TabButton);
    tab->close = Button(*this, L"Close tab", TabCloseButton);
    SetWindowLongPtrW(tab->button, GWLP_USERDATA, static_cast<LONG_PTR>(tab->id));
    SetWindowLongPtrW(tab->close, GWLP_USERDATA, static_cast<LONG_PTR>(tab->id));
    tabs.push_back(std::move(tab));
    if (select) Select(tabs.size() - 1);
    else {
        Layout();
        if (tabs.back()->popup) Ensure(*tabs.back());
    }
    Changed();
}

void Window::Ensure(Tab& tab) {
    if (tab.controller || tab.creating || !app.environment) return;
    tab.creating = true;
    tab.failed = false;
    tab.state = State::Creating;
    const auto id = tab.id;
    const auto generation = tab.generation;
    auto weak = weak_from_this();
    auto complete = [weak, id, generation](HRESULT result, ICoreWebView2Controller* controller) -> HRESULT {
        auto window = weak.lock();
        auto current = window && !window->closing ? window->Lookup(id) : nullptr;
        if (!current || !current->creating || current->generation != generation) {
            if (controller) controller->Close();
            return S_OK;
        }
        current->creating = false;
        auto popup = std::move(current->popup);
        current->popup = {};
        if (FAILED(result) || !controller || FAILED(controller->get_CoreWebView2(&current->web))) {
            current->state = State::Failed;
            current->failed = true;
            if (controller) controller->Close();
            if (popup) popup(nullptr);
            window->Update();
            return S_OK;
        }
        current->controller = controller;
        window->app.StartupMark(L"controller-ready");
        window->Attach(*current);
        window->Update();
        if (popup) popup(current->web.Get());
        else current->web->Navigate(current->url.empty() ? Home : current->url.c_str());
        if (current->focusOnReady && current == window->Current() &&
            GetFocus() == window->hwnd && GetForegroundWindow() == window->hwnd)
            controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        return S_OK;
    };
    const auto result = app.environment->CreateCoreWebView2Controller(hwnd,
        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(complete).Get());
    if (FAILED(result)) complete(result, nullptr);
}

#define TAB_EVENT(Event, Interface, Sender, Args, ...) \
    Event(Callback<Interface>([route = tab.route, id, generation](Sender*, Args* args) -> HRESULT { \
        auto self = route->lock(); auto current = self && !self->closing ? self->Lookup(id) : nullptr; \
        if (current && current->generation == generation) { __VA_ARGS__; } return S_OK; \
    }).Get(), &token)

void Window::Attach(Tab& tab) {
    *tab.route = weak_from_this();
    const auto generation = tab.generation;
    const auto id = tab.id;
    EventRegistrationToken token{};
    ComPtr<ICoreWebView2Settings> settings;
    if (SUCCEEDED(tab.web->get_Settings(&settings))) {
        settings->put_AreHostObjectsAllowed(FALSE);
        settings->put_IsWebMessageEnabled(FALSE);
        settings->put_AreDevToolsEnabled(TRUE);
        ComPtr<ICoreWebView2Settings3> browserKeys;
        if (SUCCEEDED(settings.As(&browserKeys))) browserKeys->put_AreBrowserAcceleratorKeysEnabled(FALSE);
    }
    tab.web->TAB_EVENT(add_NavigationStarting, ICoreWebView2NavigationStartingEventHandler,
        ICoreWebView2, ICoreWebView2NavigationStartingEventArgs,
        wchar_t* raw = nullptr;
        args->get_Uri(&raw);
        const auto url = ComString(raw);
        if (WebAddress(url).empty() && url != L"about:blank") {
            args->put_Cancel(TRUE);
        } else {
            current->failed = false;
            current->loading = true;
            current->state = State::Loading;
            self->Update(false);
        });
    tab.web->TAB_EVENT(add_SourceChanged, ICoreWebView2SourceChangedEventHandler,
        ICoreWebView2, ICoreWebView2SourceChangedEventArgs,
        (void)args;
        wchar_t* raw = nullptr;
        current->web->get_Source(&raw);
        current->url = ComString(raw);
        self->Update();
        self->Changed());
    tab.web->TAB_EVENT(add_HistoryChanged, ICoreWebView2HistoryChangedEventHandler,
        ICoreWebView2, IUnknown, (void)args; self->Update(false));
    tab.web->TAB_EVENT(add_DocumentTitleChanged, ICoreWebView2DocumentTitleChangedEventHandler,
        ICoreWebView2, IUnknown,
        (void)args;
        wchar_t* raw = nullptr;
        current->web->get_DocumentTitle(&raw);
        auto title = ComString(raw);
        if (!title.empty()) current->title = title.substr(0, 512);
        self->Update(false));
    tab.web->TAB_EVENT(add_NavigationCompleted, ICoreWebView2NavigationCompletedEventHandler,
        ICoreWebView2, ICoreWebView2NavigationCompletedEventArgs,
        BOOL succeeded = FALSE;
        COREWEBVIEW2_WEB_ERROR_STATUS error{};
        args->get_IsSuccess(&succeeded);
        args->get_WebErrorStatus(&error);
        current->loading = false;
        current->failed = !succeeded && error != COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED;
        current->state = current->failed ? State::Failed :
            current == self->Current() ? State::Ready : State::Hidden;
        if (succeeded) {
            self->app.Record(WebAddress(current->url), current->title);
            if (!self->app.startupTracePath.empty()) {
                self->app.StartupMark(L"first-navigation-complete");
                self->app.writer.Put(self->app.startupTracePath, self->app.startupTrace.str());
                self->app.startupTracePath.clear();
            }
        }
        self->Update();
        self->Changed());
    tab.web->TAB_EVENT(add_ProcessFailed, ICoreWebView2ProcessFailedEventHandler,
        ICoreWebView2, ICoreWebView2ProcessFailedEventArgs,
        COREWEBVIEW2_PROCESS_FAILED_KIND reason{};
        args->get_ProcessFailedKind(&reason);
        if (reason == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED ||
            reason == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED) {
            current->failed = true;
            current->loading = false;
            current->state = State::Failed;
            current->browserLost = reason == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
            self->Update(false);
            if (reason == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED &&
                (!self->app.lastRecovery || GetTickCount64() - self->app.lastRecovery > 60000))
                PostMessageW(self->hwnd, RecoverMessage, self->app.runtimeGeneration, 0);
        });
    tab.web->TAB_EVENT(add_NewWindowRequested, ICoreWebView2NewWindowRequestedEventHandler,
        ICoreWebView2, ICoreWebView2NewWindowRequestedEventArgs, self->NewWebWindow(args));
    tab.web->TAB_EVENT(add_WindowCloseRequested, ICoreWebView2WindowCloseRequestedEventHandler,
        ICoreWebView2, IUnknown,
        (void)args; PostMessageW(self->hwnd, CloseTabMessage, id, 0));
    tab.web->TAB_EVENT(add_ContainsFullScreenElementChanged,
        ICoreWebView2ContainsFullScreenElementChangedEventHandler, ICoreWebView2, IUnknown,
        (void)args;
        if (current == self->Current()) {
            BOOL full = FALSE;
            current->web->get_ContainsFullScreenElement(&full);
            self->Full(false, full != FALSE);
        });
    tab.web->TAB_EVENT(add_PermissionRequested, ICoreWebView2PermissionRequestedEventHandler,
        ICoreWebView2, ICoreWebView2PermissionRequestedEventArgs, self->Permissions(*current, args));
    ComPtr<ICoreWebView2_4> download;
    if (SUCCEEDED(tab.web.As(&download))) {
        download->TAB_EVENT(add_DownloadStarting, ICoreWebView2DownloadStartingEventHandler,
            ICoreWebView2, ICoreWebView2DownloadStartingEventArgs, self->StartDownload(args));
    }
    ComPtr<ICoreWebView2_15> favicons;
    if (SUCCEEDED(tab.web.As(&favicons))) {
        favicons->TAB_EVENT(add_FaviconChanged, ICoreWebView2FaviconChangedEventHandler,
            ICoreWebView2, IUnknown,
            (void)args;
            ComPtr<ICoreWebView2_15> view;
            if (SUCCEEDED(current->web.As(&view))) self->LoadIconForTab(*current, view.Get()));
    }
    ComPtr<ICoreWebView2_8> audio;
    if (SUCCEEDED(tab.web.As(&audio))) {
        audio->TAB_EVENT(add_IsDocumentPlayingAudioChanged,
            ICoreWebView2IsDocumentPlayingAudioChangedEventHandler, ICoreWebView2, IUnknown,
            (void)args;
            BOOL playing = FALSE;
            ComPtr<ICoreWebView2_8> view;
            if (SUCCEEDED(current->web.As(&view))) view->get_IsDocumentPlayingAudio(&playing);
            current->audio = playing != FALSE;
            self->Update(false));
        audio->put_IsMuted(tab.muted);
    }
    tab.controller->TAB_EVENT(add_AcceleratorKeyPressed, ICoreWebView2AcceleratorKeyPressedEventHandler,
        ICoreWebView2Controller, ICoreWebView2AcceleratorKeyPressedEventArgs,
        COREWEBVIEW2_KEY_EVENT_KIND kind{};
        args->get_KeyEventKind(&kind);
        if (kind == COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN || kind == COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_DOWN) {
            UINT key{};
            args->get_VirtualKey(&key);
            if (int action = self->Shortcut(key); action) {
                args->put_Handled(TRUE);
                COREWEBVIEW2_PHYSICAL_KEY_STATUS physical{};
                args->get_PhysicalKeyStatus(&physical);
                if (!physical.WasKeyDown || action == ZoomIn || action == ZoomOut)
                    PostMessageW(self->hwnd, CommandMessage, action, 0);
            }
        });
    tab.controller->TAB_EVENT(add_MoveFocusRequested, ICoreWebView2MoveFocusRequestedEventHandler,
        ICoreWebView2Controller, ICoreWebView2MoveFocusRequestedEventArgs,
        COREWEBVIEW2_MOVE_FOCUS_REASON reason{};
        args->get_Reason(&reason);
        if (reason != COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC) {
            args->put_Handled(TRUE);
            PostMessageW(self->hwnd, CommandMessage, FocusAddress, 0);
        });
    ComPtr<ICoreWebView2Controller2> color;
    if (SUCCEEDED(tab.controller.As(&color))) {
        const BYTE surface = dark ? 28 : 255;
        color->put_DefaultBackgroundColor({255, surface, surface, surface});
    }
    Theme();
    Visibility();
}
#undef TAB_EVENT

void Window::LoadIconForTab(Tab& tab, ICoreWebView2_15* web) {
    const auto request = ++tab.iconRequest;
    const auto id = tab.id;
    auto weak = weak_from_this();
    web->GetFavicon(COREWEBVIEW2_FAVICON_IMAGE_FORMAT_PNG,
        Callback<ICoreWebView2GetFaviconCompletedHandler>(
        [weak, request, id](HRESULT status, IStream* stream) -> HRESULT {
            auto window = weak.lock();
            auto item = window && !window->closing ? window->Lookup(id) : nullptr;
            if (!item || item->iconRequest != request) return S_OK;
            if (item->favicon) DeleteObject(item->favicon);
            item->favicon = nullptr;
            if (!window->app.imaging) CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&window->app.imaging));
            auto* factory = window->app.imaging.Get();
            ComPtr<IWICBitmapDecoder> decoder;
            ComPtr<IWICBitmapFrameDecode> frame;
            ComPtr<IWICBitmapScaler> scaler;
            ComPtr<IWICFormatConverter> converter;
            constexpr UINT size = 24;
            UINT width{}, height{};
            if (factory && SUCCEEDED(status) && stream &&
                SUCCEEDED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
                SUCCEEDED(decoder->GetFrame(0, &frame)) &&
                SUCCEEDED(frame->GetSize(&width, &height)) && width <= 1024 && height <= 1024 &&
                SUCCEEDED(factory->CreateBitmapScaler(&scaler)) &&
                SUCCEEDED(scaler->Initialize(frame.Get(), size, size, WICBitmapInterpolationModeFant)) &&
                SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
                SUCCEEDED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA,
                    WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
                BITMAPINFO info{};
                info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                info.bmiHeader.biWidth = size;
                info.bmiHeader.biHeight = -static_cast<LONG>(size);
                info.bmiHeader.biPlanes = 1;
                info.bmiHeader.biBitCount = 32;
                void* pixels{};
                HBITMAP icon = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
                if (icon && SUCCEEDED(converter->CopyPixels(nullptr, size * 4, size * size * 4,
                    static_cast<BYTE*>(pixels)))) item->favicon = icon;
                else if (icon) DeleteObject(icon);
            }
            InvalidateRect(item->button, nullptr, FALSE);
            return S_OK;
        }).Get());
}

void Window::Select(size_t index, bool focus) {
    if (index >= tabs.size()) return;
    if (websiteFull && active != index) Full(false, false);
    active = index;
    editing = false;
    auto& tab = *tabs[index];
    tab.focusOnReady = focus;
    Visibility();
    Update();
    Ensure(tab);
    if (focus && tab.controller) tab.controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    else if (focus) SetFocus(hwnd);
    Changed();
}

void Window::Close(size_t index, bool remember) {
    if (index >= tabs.size() || closing) return;
    if (remember && !WebAddress(tabs[index]->url).empty()) {
        app.closed.insert(app.closed.begin(), tabs[index]->url);
        if (app.closed.size() > 30) app.closed.resize(30);
    }
    if (tabs.size() == 1) {
        SendMessageW(hwnd, WM_CLOSE, 0, 0);
        return;
    }
    const bool wasActive = index == active;
    if (wasActive && websiteFull) Full(false, false);
    auto removed = std::move(tabs[index]);
    tabs.erase(tabs.begin() + index);
    removed.reset();
    if (index < active) --active;
    if (wasActive) Select(std::min(active, tabs.size() - 1), true);
    else Update(false);
    Changed();
}

void Window::Visibility() {
    for (const auto& item : tabs) {
        auto& tab = *item;
        if (!tab.controller) continue;
        const bool shown = &tab == Current() && !IsIconic(hwnd);
        if (shown && tab.suspending) tab.resumeAfterSuspend = true;
        if (shown && tab.state == State::Suspended) {
            ComPtr<ICoreWebView2_3> view;
            if (SUCCEEDED(tab.web.As(&view))) view->Resume();
            tab.state = State::Ready;
        }
        tab.controller->put_IsVisible(shown);
        if (!tab.loading && !tab.failed && tab.state != State::Suspended) {
            if (!shown && tab.state != State::Hidden) tab.hiddenAt = std::chrono::steady_clock::now();
            tab.state = shown ? State::Ready : State::Hidden;
        }
    }
}

void Window::Sleep() {
    if (!app.sleeping) return;
    for (const auto& tab : tabs) {
        if (tab->state != State::Hidden || tab.get() == Current() || tab->audio || tab->suspending ||
            std::chrono::steady_clock::now() - tab->hiddenAt < std::chrono::minutes(app.sleepMinutes)) continue;
        const bool downloading = std::ranges::any_of(app.downloads, [](const Download& download) {
            COREWEBVIEW2_DOWNLOAD_STATE status{};
            return SUCCEEDED(download.operation->get_State(&status)) &&
                status == COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS;
        });
        if (downloading) return;
        ComPtr<ICoreWebView2_3> view;
        if (FAILED(tab->web.As(&view))) continue;
        const auto id = tab->id;
        auto weak = weak_from_this();
        const auto generation = tab->generation;
        tab->suspending = true;
        tab->resumeAfterSuspend = false;
        auto result = view->TrySuspend(Callback<ICoreWebView2TrySuspendCompletedHandler>(
            [weak, id, generation](HRESULT resultCode, BOOL successful) -> HRESULT {
                if (auto window = weak.lock(); window && !window->closing)
                    if (auto item = window->Lookup(id); item && item->generation == generation) {
                        item->suspending = false;
                        if (SUCCEEDED(resultCode) && successful) {
                            item->state = State::Suspended;
                            if (item->resumeAfterSuspend) window->Visibility();
                        }
                    }
                return S_OK;
            }).Get());
        if (FAILED(result)) tab->suspending = false;
    }
}

void Window::Update(bool updateText) {
    auto tab = Current();
    if (!tab) return;
    BOOL canBack = FALSE, canForward = FALSE;
    if (tab->web) {
        tab->web->get_CanGoBack(&canBack);
        tab->web->get_CanGoForward(&canForward);
    }
    EnableWindow(back, canBack);
    EnableWindow(forward, canForward);
    SetWindowTextW(reload, tab->loading ? L"Stop loading" : L"Reload");
    SetWindowTextW(identity, tab->url.starts_with(L"http://") ? L"Not secure" : L"");
    if (updateText && !editing) {
        filling = true;
        const auto displayed = WebAddress(tab->url);
        SetWindowTextW(address, displayed.empty() ? tab->url.c_str() : displayed.c_str());
        filling = false;
    }
    for (size_t i = 0; i < tabs.size(); ++i) {
        const auto& item = tabs[i];
        auto title = item->title;
        if (item->loading) title += L", loading";
        if (item->muted) title += L", muted";
        else if (item->audio) title += L", playing audio";
        if (ReadText(item->button) != title) SetWindowTextW(item->button, title.c_str());
        InvalidateRect(item->button, nullptr, FALSE);
        InvalidateRect(item->close, nullptr, FALSE);
    }
    SetWindowTextW(hwnd, tab->title.empty() ? BROWSER_NAME : tab->title.c_str());
    const auto message = app.runtimeFailed ?
        (app.runtimeError == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ?
            L"Install Microsoft Edge WebView2 Runtime" : L"WebView2 could not start. Retry") :
        L"Page unavailable. Retry";
    SetWindowTextW(status, message);
    if (GetParent(results) == palette && palette && mode == PaletteMode::Search) BuildRows();
    Layout();
}

void Window::LoadTab(Tab& tab, const std::wstring& url) {
    tab.failed = false;
    tab.title = url;
    if (tab.web) {
        if (FAILED(tab.web->Navigate(url.c_str()))) tab.failed = true;
    } else {
        tab.url = url;
        Ensure(tab);
    }
    Update();
    Changed();
}

void Window::Navigate(const std::wstring& url, bool fresh) {
    if (url.empty()) return;
    editing = false;
    if (fresh || !Current()) Add(url);
    else LoadTab(*Current(), url);
}

void Window::NewWebWindow(ICoreWebView2NewWindowRequestedEventArgs* args) {
    args->put_Handled(TRUE);
    BOOL user = FALSE;
    args->get_IsUserInitiated(&user);
    if (!user) return;
    wchar_t* raw = nullptr;
    args->get_Uri(&raw);
    auto url = ComString(raw);
    if (WebAddress(url).empty() && url != L"about:blank" && !url.empty()) return;
    ComPtr<ICoreWebView2Deferral> deferral;
    if (FAILED(args->GetDeferral(&deferral))) return;
    ComPtr<ICoreWebView2NewWindowRequestedEventArgs> event = args;
    Add(WebAddress(url), !Ctrl() || Shift(), [deferral, event](ICoreWebView2* web) {
        if (web) event->put_NewWindow(web);
        deferral->Complete();
    });
}

bool Window::Defer(std::function<void()> action) {
    if (closing) return false;
    deferred.push_back(std::move(action));
    if (PostMessageW(hwnd, DeferredMessage, 0, 0)) return true;
    deferred.pop_back();
    return false;
}

void Window::Permissions(Tab& tab, ICoreWebView2PermissionRequestedEventArgs* args) {
    ComPtr<ICoreWebView2PermissionRequestedEventArgs3> supported;
    if (FAILED(args->QueryInterface(IID_PPV_ARGS(&supported)))) {
        args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
        return;
    }
    supported->put_SavesInProfile(FALSE);
    COREWEBVIEW2_PERMISSION_KIND kind{};
    args->get_PermissionKind(&kind);
    const wchar_t* feature = L"a sensitive browser permission";
    switch (kind) {
    case COREWEBVIEW2_PERMISSION_KIND_CAMERA: feature = L"the camera"; break;
    case COREWEBVIEW2_PERMISSION_KIND_MICROPHONE: feature = L"the microphone"; break;
    case COREWEBVIEW2_PERMISSION_KIND_GEOLOCATION: feature = L"your location"; break;
    case COREWEBVIEW2_PERMISSION_KIND_NOTIFICATIONS: feature = L"notifications"; break;
    case COREWEBVIEW2_PERMISSION_KIND_CLIPBOARD_READ: feature = L"the clipboard"; break;
    default: break;
    }
    wchar_t* raw = nullptr;
    args->get_Uri(&raw);
    const auto origin = WebOrigin(ComString(raw));
    if (origin.empty() || &tab != Current() || origin != WebOrigin(tab.url) ||
        !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
        return;
    }
    ComPtr<ICoreWebView2Deferral> deferral;
    if (FAILED(args->GetDeferral(&deferral))) {
        args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
        return;
    }
    args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
    auto title = L"Allow " + origin + L" to use " + feature + L" for this request?";
    ComPtr<ICoreWebView2PermissionRequestedEventArgs> request = args;
    const auto id = tab.id;
    const auto generation = tab.generation;
    if (!Defer([this, deferral, request, title, id, generation, origin] {
        auto stillCurrent = [&] {
            auto current = Current();
            return !closing && current && current->id == id && current->generation == generation &&
                WebOrigin(current->url) == origin && IsWindowVisible(hwnd) && !IsIconic(hwnd);
        };
        if (stillCurrent() && MessageBoxW(hwnd, title.c_str(), BROWSER_NAME,
            MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES && stillCurrent())
            request->put_State(COREWEBVIEW2_PERMISSION_STATE_ALLOW);
        deferral->Complete();
    })) deferral->Complete();
}

void Window::StartDownload(ICoreWebView2DownloadStartingEventArgs* args) {
    ComPtr<ICoreWebView2DownloadOperation> operation;
    if (FAILED(args->get_DownloadOperation(&operation))) return;
    wchar_t* raw = nullptr;
    args->get_ResultFilePath(&raw);
    auto proposed = fs::path(ComString(raw));
    if (!app.askDownload) {
        auto directory = app.downloadFolder.empty() ? KnownFolder(FOLDERID_Downloads) :
            fs::path(app.downloadFolder);
        std::error_code error;
        if (!directory.empty() && fs::is_directory(directory, error)) {
            auto filename = proposed.filename();
            if (!filename.empty() && filename != L"." && filename != L".." &&
                filename.native().find_first_of(L":/\\") == std::wstring::npos) {
                auto path = directory / filename;
                unsigned index = 1;
                auto taken = [&](const fs::path& candidate) {
                    return fs::exists(candidate, error) ||
                        std::ranges::any_of(app.downloads, [&](const Download& item) {
                            return _wcsicmp(item.path.c_str(), candidate.c_str()) == 0;
                        });
                };
                while (index < 1000 && taken(path) && !error)
                    path = directory / (filename.stem().wstring() + L" (" +
                        std::to_wstring(index++) + L")" + filename.extension().wstring());
                if (!error && index < 1000 && SUCCEEDED(args->put_ResultFilePath(path.c_str()))) {
                    proposed = path;
                    args->put_Handled(TRUE);
                }
            }
        }
    }
    if (app.downloads.size() >= 100) {
        auto old = std::ranges::find_if(app.downloads, [](const Download& item) {
            COREWEBVIEW2_DOWNLOAD_STATE state{};
            return SUCCEEDED(item.operation->get_State(&state)) && state != COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS;
        });
        if (old != app.downloads.end()) app.downloads.erase(old);
    }
    app.downloads.push_back({operation, proposed.wstring()});
    if (palette && mode == PaletteMode::Downloads) BuildRows();
}

void Window::ConfigurePaletteBackdrop() {
    if (!palette) return;
    const BOOL darkCaption = dark;
    DwmSetWindowAttribute(palette, 20, &darkCaption, sizeof(darkCaption));
    glass = false;
    if (mode == PaletteMode::Search && dark && !contrast) {
        const int acrylic = 3;
        const MARGINS margins{-1, -1, -1, -1};
        BOOL composition{};
        DWORD transparency = 1, size = sizeof(transparency);
        RegGetValueW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            L"EnableTransparency", RRF_RT_REG_DWORD, nullptr, &transparency, &size);
        glass = transparency && SUCCEEDED(DwmIsCompositionEnabled(&composition)) && composition &&
            SUCCEEDED(DwmSetWindowAttribute(palette, DWMWA_SYSTEMBACKDROP_TYPE, &acrylic, sizeof(acrylic))) &&
            SUCCEEDED(DwmExtendFrameIntoClientArea(palette, &margins));
    }
    if (!glass) {
        const int solid = 1;
        const MARGINS margins{};
        DwmSetWindowAttribute(palette, DWMWA_SYSTEMBACKDROP_TYPE, &solid, sizeof(solid));
        DwmExtendFrameIntoClientArea(palette, &margins);
    }
    RedrawWindow(palette, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

void Window::OpenPalette(PaletteMode selected) {
    if (palette) ClosePalette(false);
    mode = selected;
    hoverRow = chosenAddress = -1;
    movingPalette = false;
    paletteOffset = 0;
    const bool anchored = mode == PaletteMode::Address;
    previousFocus = GetFocus();
    HWND popup = CreateWindowExW(WS_EX_TOOLWINDOW | (anchored ? WS_EX_NOACTIVATE : 0), L"VibeBrowser.Palette",
        mode == PaletteMode::Find ? L"Find in page" : mode == PaletteMode::History ? L"History" :
        mode == PaletteMode::Downloads ? L"Downloads" : anchored ? L"Address suggestions" : L"Quick Search",
        WS_POPUP | WS_BORDER | WS_CLIPCHILDREN, 0, 0, 0, 0, hwnd, nullptr, app.module, this);
    if (!popup) return;
    palette = popup;
    const int rounded = 2;
    DwmSetWindowAttribute(palette, DWMWA_WINDOW_CORNER_PREFERENCE, &rounded, sizeof(rounded));
    ConfigurePaletteBackdrop();
    query = anchored ? address : Control(WC_EDITW, L"", ES_AUTOHSCROLL | WS_TABSTOP, PaletteInput, palette);
    if (!anchored) {
        SetWindowTheme(query, L"", L"");
        SendMessageW(query, EM_SETLIMITTEXT, 32768, 0);
        SendMessageW(query, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(
            selected == PaletteMode::History ? L"Filter history" : selected == PaletteMode::Find ?
            L"Find in page" : selected == PaletteMode::Search ? L"Search or enter a URL…" : L"Filter downloads"));
        SendMessageW(query, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(Scale(9), Scale(9)));
    }
    results = Control(WC_LISTBOXW, L"", LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_TABSTOP |
        (PaletteFancy() ? LBS_OWNERDRAWFIXED | LBS_HASSTRINGS : WS_VSCROLL),
        PaletteList, palette);
    if (selected == PaletteMode::Find) SetWindowTextW(query, findText.c_str());
    BOOL animations{};
    if (mode == PaletteMode::Search && !contrast &&
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0) && animations) {
        movingPalette = true;
        paletteOffset = Scale(6);
        paletteShown = GetTickCount64();
    }
    BuildRows();
    if (anchored && rows.empty()) {
        ClosePalette(false);
        return;
    }
    ShowWindow(palette, anchored ? SW_SHOWNOACTIVATE : SW_SHOW);
    if (!anchored) {
        SetFocus(query);
        SendMessageW(query, EM_SETSEL, 0, -1);
    }
    if (movingPalette && !SetTimer(palette, 2, 15, nullptr)) {
        movingPalette = false;
        paletteOffset = 0;
        BuildRows();
    }
    if (selected == PaletteMode::Downloads) SetTimer(palette, 1, 750, nullptr);
}

void Window::ClosePalette(bool restoreFocus) {
    if (!palette) return;
    const auto popup = palette;
    palette = query = results = nullptr;
    movingPalette = false;
    chosenAddress = hoverRow = -1;
    DestroyWindow(popup);
    rows.clear();
    if (restoreFocus && !closing && GetForegroundWindow() == hwnd) {
        if (previousFocus && IsWindow(previousFocus)) SetFocus(previousFocus);
        else if (auto tab = Current(); tab && tab->controller)
            tab->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    }
}

void Window::BuildRows() {
    if (!palette || !query || !results || popupFilling) return;
    popupFilling = true;
    const auto input = ReadText(query);
    const auto filter = Fold(input);
    const int oldSelection = static_cast<int>(SendMessageW(results, LB_GETCURSEL, 0, 0));
    const bool hasListFocus = GetFocus() == results;
    rows.clear();
    auto matches = [&](const std::wstring& title, const std::wstring& url) {
        return filter.empty() || Fold(title).find(filter) != std::wstring::npos ||
            Fold(url).find(filter) != std::wstring::npos;
    };
    if (PaletteFancy() && !input.empty()) {
        auto addressValue = ResolveAddress(input);
        const auto search = GoogleQuery(input);
        const bool direct = !addressValue.empty() && addressValue != search;
        if (direct) rows.push_back({RowAction::Navigate, L"Open website", addressValue, 0, addressValue});
        if (!filter.empty()) {
            for (const auto& [handle, window] : app.windows)
                for (const auto& tab : window->tabs) {
                    if (rows.size() >= 4) break;
                    if (matches(tab->title, tab->url))
                        rows.push_back({RowAction::Switch, tab->title, tab->url, tab->id, L"Switch to tab  ·  " + tab->url});
                }
        }
        if (!search.empty()) rows.push_back({RowAction::Navigate, L"Search Google", search, 0, input});
    }
    if (mode == PaletteMode::History || (PaletteFancy() && !filter.empty())) {
        const size_t maximum = PaletteFancy() ? 6 : 250;
        for (const auto& visit : app.history) {
            if (rows.size() >= maximum) break;
            if (matches(visit.title, visit.url) && (!PaletteFancy() || std::ranges::none_of(rows,
                [&](const Row& row) { return row.value == visit.url; }))) {
                if (PaletteFancy()) rows.push_back({RowAction::Navigate, visit.title.empty() ?
                    visit.url : visit.title, visit.url, 0, L"History  ·  " + visit.url});
                else rows.push_back({RowAction::Navigate, visit.title + L"  ·  " + visit.url, visit.url});
            }
        }
    }
    if (mode == PaletteMode::Downloads) {
        for (size_t i = app.downloads.size(); i > 0; --i) {
            const auto& download = app.downloads[i - 1];
            COREWEBVIEW2_DOWNLOAD_STATE state{};
            download.operation->get_State(&state);
            wchar_t* path = nullptr;
            download.operation->get_ResultFilePath(&path);
            auto filename = fs::path(ComString(path)).filename().wstring();
            if (filename.empty()) filename = fs::path(download.path).filename().wstring();
            if (!matches(filename, L"")) continue;
            std::wstring description = L"Interrupted";
            if (state == COREWEBVIEW2_DOWNLOAD_STATE_COMPLETED) description = L"Complete";
            if (state == COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS) {
                INT64 received{}, total{};
                download.operation->get_BytesReceived(&received);
                download.operation->get_TotalBytesToReceive(&total);
                description = total > 0 ? std::to_wstring(static_cast<int>(100.0 * received / total)) + L"%" :
                    std::to_wstring(received / 1024) + L" KB";
            }
            rows.push_back({RowAction::Download, filename + L"  ·  " + description, {}, i - 1});
        }
    }
    SendMessageW(results, WM_SETREDRAW, FALSE, 0);
    SendMessageW(results, LB_RESETCONTENT, 0, 0);
    hoverRow = -1;
    for (const auto& row : rows) {
        auto accessible = row.detail.empty() ? row.label : row.label + L" — " + row.detail;
        SendMessageW(results, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(accessible.c_str()));
    }
    if (PaletteFancy()) SendMessageW(results, LB_SETITEMHEIGHT, 0, Scale(46));
    const bool emptyList = rows.empty() && (mode == PaletteMode::History || mode == PaletteMode::Downloads);
    if (emptyList) SendMessageW(results, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(
        mode == PaletteMode::History ? L"No matching pages" : L"No matching downloads"));
    if (!rows.empty()) SendMessageW(results, LB_SETCURSEL,
        mode == PaletteMode::Address ? chosenAddress : hasListFocus || mode == PaletteMode::Downloads ?
            std::clamp(oldSelection, 0, static_cast<int>(rows.size()) - 1) : 0, 0);
    SendMessageW(results, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(results, nullptr, TRUE);
    RECT owner{};
    GetWindowRect(hwnd, &owner);
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
    const auto& work = monitor.rcWork;
    const bool anchored = mode == PaletteMode::Address;
    const bool fancy = PaletteFancy();
    RECT anchor{};
    GetWindowRect(address, &anchor);
    const int idealWidth = anchored ? std::max(Scale(300), static_cast<int>(anchor.right - anchor.left)) : Scale(576);
    const int width = std::min(idealWidth, static_cast<int>(work.right - work.left));
    const int line = std::max(Scale(21), static_cast<int>(SendMessageW(results, LB_GETITEMHEIGHT, 0, 0)));
    const int limit = fancy ? 6 : 12;
    const int lines = emptyList ? 1 : std::min(static_cast<int>(rows.size()), limit);
    const int height = std::min(static_cast<int>(work.bottom - work.top),
        Scale(anchored ? 12 : fancy ? 64 : 43) + line * lines + Scale(fancy && !anchored && lines ? 28 : 0));
    const int x = std::clamp(anchored ? static_cast<int>(anchor.left) :
        static_cast<int>((owner.left + owner.right - width) / 2),
        static_cast<int>(work.left), static_cast<int>(work.right) - width);
    const int desiredY = anchored ? anchor.bottom + Scale(9) :
        owner.top + (owner.bottom - owner.top) / 4 - Scale(24) - paletteOffset;
    paletteMinY = work.top;
    paletteTop = std::clamp(desiredY + (anchored ? 0 : paletteOffset), paletteMinY,
        static_cast<int>(work.bottom) - height);
    const int y = std::max(paletteMinY, paletteTop - paletteOffset);
    SetWindowPos(palette, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    if (!anchored) SetWindowPos(query, nullptr, Scale(fancy ? 37 : 16), Scale(fancy ? 23 : 9),
        width - Scale(fancy ? 58 : 34), Scale(fancy ? 21 : 25), SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(results, nullptr, Scale(6), Scale(anchored ? 4 : fancy ? 59 : 37),
        width - Scale(14), std::max(0, std::min(line * lines, height - Scale(anchored ? 10 : fancy ? 65 : 40))),
        SWP_NOZORDER | SWP_NOACTIVATE | (lines ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    InvalidateRect(palette, nullptr, TRUE);
    popupFilling = false;
}

void Window::AddressSuggestions() {
    if (GetFocus() != address || !editing) return;
    if (ReadText(address).empty()) {
        if (palette && mode == PaletteMode::Address) ClosePalette(false);
        return;
    }
    if (!palette) OpenPalette(PaletteMode::Address);
    else if (mode == PaletteMode::Address) {
        chosenAddress = -1;
        BuildRows();
    }
}

void Window::StepResult(int direction) {
    const auto count = static_cast<int>(rows.size());
    if (!count) return;
    const auto current = static_cast<int>(SendMessageW(results, LB_GETCURSEL, 0, 0));
    const int next = current < 0 ? (direction > 0 ? 0 : count - 1) : (current + count + direction) % count;
    SendMessageW(results, LB_SETCURSEL, next, 0);
    if (mode == PaletteMode::Address) chosenAddress = next;
    InvalidateRect(results, nullptr, FALSE);
}

void Window::DrawPaletteRow(const DRAWITEMSTRUCT& item) {
    if (item.itemID >= rows.size()) return;
    const auto& row = rows[item.itemID];
    auto dc = item.hDC;
    const auto& bounds = item.rcItem;
    const bool selected = (item.itemState & ODS_SELECTED) != 0;
    const bool hovered = hoverRow == static_cast<int>(item.itemID);
    const auto surface = contrast ? GetSysColor(COLOR_WINDOW) : dark ? RGB(33, 35, 38) : RGB(250, 250, 251);
    const auto accent = contrast ? GetSysColor(COLOR_HIGHLIGHT) : dark ? RGB(59, 63, 92) : RGB(234, 235, 249);
    const auto ink = contrast ? GetSysColor(selected ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT) :
        dark ? RGB(248, 249, 251) : RGB(28, 31, 39);
    const auto detail = contrast ? ink : dark ? RGB(178, 190, 207) : RGB(75, 89, 110);
    SetDCBrushColor(dc, surface);
    FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    if (selected || hovered) {
        SetDCBrushColor(dc, selected ? accent : dark ? RGB(42, 46, 52) : RGB(238, 241, 246));
        const auto previousBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
        const auto pen = SelectObject(dc, GetStockObject(NULL_PEN));
        RoundRect(dc, bounds.left + Scale(3), bounds.top + Scale(2), bounds.right - Scale(3),
            bounds.bottom - Scale(2), Scale(10), Scale(10));
        SelectObject(dc, pen);
        SelectObject(dc, previousBrush);
    }
    SetBkMode(dc, TRANSPARENT);
    RECT glyph{bounds.left + Scale(10), bounds.top, bounds.left + Scale(33), bounds.bottom};
    const bool history = row.detail.starts_with(L"History");
    const bool search = row.label == L"Search Google";
    DrawGlyph(dc, glyph, row.action == RowAction::Switch ? Glyph::Switch :
        history ? Glyph::History : search ? Glyph::Search : Glyph::Globe,
        row.action == RowAction::Switch ? L'▣' : history ? L'◷' : search ? L'⌕' : L'↗', detail, IconSize::Compact);
    RECT primary{bounds.left + Scale(40), bounds.top + Scale(5), bounds.right - Scale(14), bounds.top + Scale(25)};
    RECT secondary{primary.left, bounds.top + Scale(24), primary.right, bounds.bottom - Scale(4)};
    const UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX;
    SetTextColor(dc, ink);
    DrawTextW(dc, row.label.c_str(), -1, &primary, flags);
    SetTextColor(dc, detail);
    DrawTextW(dc, row.detail.c_str(), -1, &secondary, flags);
}

void Window::Accept(bool fresh) {
    if (!palette) return;
    if (mode == PaletteMode::Find) {
        auto value = ReadText(query);
        ClosePalette();
        FindInPage(value);
        return;
    }
    const LRESULT item = SendMessageW(results, LB_GETCURSEL, 0, 0);
    if (item < 0 || static_cast<size_t>(item) >= rows.size()) return;
    auto row = rows[static_cast<size_t>(item)];
    if (row.action == RowAction::Download && row.id < app.downloads.size()) {
        auto download = app.downloads[row.id].operation;
        POINT point{};
        GetCursorPos(&point);
        HMENU menu = CreatePopupMenu();
        COREWEBVIEW2_DOWNLOAD_STATE state{};
        download->get_State(&state);
        if (state == COREWEBVIEW2_DOWNLOAD_STATE_COMPLETED) {
            AppendMenuW(menu, MF_STRING, 2, L"Show in folder");
        } else if (state == COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS) {
            AppendMenuW(menu, MF_STRING, 3, L"Cancel");
        } else AppendMenuW(menu, MF_STRING | MF_GRAYED, 4, L"Download interrupted");
        menuActive = true;
        const auto choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
            point.x, point.y, 0, palette, nullptr);
        menuActive = false;
        DestroyMenu(menu);
        if (choice == 3) download->Cancel();
        if (choice == 2) {
            wchar_t* raw = nullptr;
            const auto result = download->get_ResultFilePath(&raw);
            const auto path = fs::path(ComString(raw));
            if (SUCCEEDED(result)) {
                std::error_code error;
                PIDLIST_ABSOLUTE entry{};
                if (path.is_absolute() && fs::is_regular_file(path, error) &&
                    SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &entry, 0, nullptr))) {
                    SHOpenFolderAndSelectItems(entry, 0, nullptr, 0);
                    CoTaskMemFree(entry);
                }
            }
        }
        BuildRows();
        return;
    }
    ClosePalette(false);
    if (row.action == RowAction::Switch) {
        for (auto& [handle, window] : app.windows) {
            const auto index = window->Index(row.id);
            if (index == window->tabs.size()) continue;
            if (IsIconic(handle)) ShowWindow(handle, SW_RESTORE);
            SetForegroundWindow(handle);
            window->Select(index, true);
            return;
        }
    } else {
        const auto url = WebAddress(row.value);
        if (!url.empty()) {
            Navigate(url, fresh);
            if (auto tab = Current(); tab && tab->controller)
                tab->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        }
    }
}

void Window::FindInPage(const std::wstring& text) {
    auto tab = Current();
    if (!tab || !tab->web) return;
    ComPtr<ICoreWebView2_28> supported;
    ComPtr<ICoreWebView2Environment15> env;
    ComPtr<ICoreWebView2Find> find;
    ComPtr<ICoreWebView2FindOptions> options;
    if (FAILED(tab->web.As(&supported)) || FAILED(app.environment.As(&env)) ||
        FAILED(supported->get_Find(&find)) || FAILED(env->CreateFindOptions(&options))) {
        MessageBoxW(hwnd, L"Find in page requires a newer WebView2 Runtime.", BROWSER_NAME, MB_OK);
        return;
    }
    findText = text;
    if (text.empty()) {
        find->Stop();
        return;
    }
    options->put_FindTerm(text.c_str());
    const auto request = ++latestFind;
    const auto id = tab->id;
    auto weak = weak_from_this();
    find->Start(options.Get(), Callback<ICoreWebView2FindStartCompletedHandler>(
        [weak, request, id, find](HRESULT result) -> HRESULT {
            auto self = weak.lock();
            if (!self || self->closing || self->latestFind != request || !self->Current() ||
                self->Current()->id != id || FAILED(result)) return S_OK;
            INT32 matches{};
            if (SUCCEEDED(find->get_MatchCount(&matches)) && matches == 0)
                MessageBeep(MB_ICONASTERISK);
            return S_OK;
        }).Get());
}

static void Item(HMENU menu, UINT id, const wchar_t* label, bool checked = false) {
    AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : 0), id, label);
}

void Window::Menu(HWND anchor) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    HMENU zoom = CreatePopupMenu();
    Item(zoom, ZoomIn, L"Zoom in");
    Item(zoom, ZoomOut, L"Zoom out");
    Item(zoom, ZoomReset, L"Reset zoom");
    auto surface = contrast ? nullptr : CreateSolidBrush(dark ? RGB(35, 39, 48) : RGB(250, 251, 255));
    if (surface) {
        MENUINFO style{sizeof(style)};
        style.fMask = MIM_BACKGROUND;
        style.hbrBack = surface;
        SetMenuInfo(menu, &style);
    }
    UINT position = 0;
    for (const auto& entry : OverflowItems) {
        if (!entry.command) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        else {
            std::wstring accessible = entry.text;
            if (*entry.shortcut) accessible += std::wstring(L"\t") + entry.shortcut;
            if (entry.command == ZoomReset)
                AppendMenuW(menu, MF_POPUP | MF_STRING, reinterpret_cast<UINT_PTR>(zoom), accessible.c_str());
            else Item(menu, entry.command, accessible.c_str());
            if (!contrast) {
                MENUITEMINFOW item{sizeof(item)};
                item.fMask = MIIM_FTYPE | MIIM_DATA;
                item.fType = MFT_OWNERDRAW;
                item.dwItemData = reinterpret_cast<ULONG_PTR>(&entry);
                SetMenuItemInfoW(menu, position, TRUE, &item);
            }
        }
        ++position;
    }
    RECT button{};
    GetWindowRect(anchor, &button);
    TPMPARAMS placement{sizeof(placement), button};
    const auto result = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_VERTICAL,
        button.right, button.bottom + Scale(4), hwnd, &placement);
    DestroyMenu(menu);
    if (surface) DeleteObject(surface);
    if (result) Command(result);
}

void Window::DrawOverflowItem(const DRAWITEMSTRUCT& item) {
    auto entry = reinterpret_cast<const OverflowItem*>(item.itemData);
    if (!entry) return;
    const bool selected = (item.itemState & ODS_SELECTED) != 0;
    const auto canvas = dark ? RGB(35, 39, 48) : RGB(250, 251, 255);
    const auto ink = dark ? RGB(242, 244, 252) : RGB(26, 30, 45);
    const auto secondary = dark ? RGB(183, 191, 218) : RGB(75, 89, 110);
    auto dc = item.hDC;
    const auto old = SaveDC(dc);
    const auto bounds = item.rcItem;
    IntersectClipRect(dc, bounds.left, bounds.top, bounds.right, bounds.bottom);
    SetDCBrushColor(dc, canvas);
    FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    if (selected) {
        SetDCBrushColor(dc, dark ? RGB(59, 63, 92) : RGB(234, 235, 249));
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(NULL_PEN));
        RoundRect(dc, bounds.left + Scale(4), bounds.top + Scale(2), bounds.right - Scale(4),
            bounds.bottom - Scale(2), Scale(10), Scale(10));
    }
    RECT icon{bounds.left + Scale(9), bounds.top, bounds.left + Scale(37), bounds.bottom};
    DrawGlyph(dc, icon, entry->icon, entry->fallback, ink, IconSize::Compact);
    if (font) SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ink);
    RECT label{bounds.left + Scale(43), bounds.top, bounds.right - Scale(83), bounds.bottom};
    DrawTextW(dc, entry->text, -1, &label, DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SetTextColor(dc, secondary);
    RECT shortcut{label.right, bounds.top, bounds.right - Scale(15), bounds.bottom};
    DrawTextW(dc, entry->shortcut, -1, &shortcut, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (old) RestoreDC(dc, old);
}

void Window::Configuration() {
    HMENU menu = CreatePopupMenu();
    HMENU appearance = CreatePopupMenu();
    Item(appearance, ThemeSystem, L"System", app.theme == 0);
    Item(appearance, ThemeLight, L"Light", app.theme == 1);
    Item(appearance, ThemeDark, L"Dark", app.theme == 2);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(appearance), L"Appearance");
    Item(menu, RestoreSession, L"Restore previous session", app.restore);
    Item(menu, SleepTabs, L"Sleep inactive tabs after five minutes", app.sleeping);
    Item(menu, SaveAs, L"Ask where to save downloads", app.askDownload);
    Item(menu, ClearData, L"Clear browsing data…");
    Item(menu, DefaultApps, L"Windows default apps");
    RECT button{};
    GetWindowRect(more, &button);
    const auto result = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTALIGN,
        button.right, button.bottom, 0, hwnd, nullptr);
    DestroyMenu(menu);
    if (result) Command(result);
}

void Window::TabMenu(size_t index) {
    if (index >= tabs.size()) return;
    const auto id = tabs[index]->id;
    HMENU menu = CreatePopupMenu();
    Item(menu, Duplicate, L"Duplicate tab");
    Item(menu, Mute, tabs[index]->muted ? L"Unmute tab" : L"Mute tab");
    Item(menu, Detach, L"Move tab to new window");
    if (tabs[index]->creating || tabs[index]->suspending || tabs[index]->browserLost)
        EnableMenuItem(menu, Detach, MF_BYCOMMAND | MF_GRAYED);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    Item(menu, CloseTab, L"Close tab");
    Item(menu, CloseOther, L"Close other tabs");
    Item(menu, CloseRight, L"Close tabs to the right");
    POINT point{};
    GetCursorPos(&point);
    const auto result = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
    index = Index(id);
    if (index >= tabs.size()) return;
    auto& tab = *tabs[index];
    switch (result) {
    case Duplicate: Add(tab.url); break;
    case Mute: {
        tab.muted = !tab.muted;
        ComPtr<ICoreWebView2_8> audio;
        if (tab.web && SUCCEEDED(tab.web.As(&audio))) audio->put_IsMuted(tab.muted);
        Update(false);
        break;
    }
    case Detach: MoveTab(index); break;
    case CloseTab: Close(index); break;
    case CloseOther:
        Select(index);
        for (size_t i = tabs.size(); i > 0; --i) if (tabs[i - 1]->id != id) Close(i - 1);
        break;
    case CloseRight:
        for (size_t i = tabs.size(); i > index + 1; --i) Close(i - 1);
        break;
    default: break;
    }
}

void Window::MoveTab(size_t index) {
    if (index >= tabs.size() || app.windows.size() >= 32) return;
    auto& tab = *tabs[index];
    if (tab.creating || tab.suspending || tab.browserLost) return;
    auto destination = std::make_shared<Window>(app);
    if (!destination->Create(nullptr)) return;
    app.windows.emplace(destination->hwnd, destination);
    if (tab.controller) {
        tab.controller->put_IsVisible(FALSE);
        if (FAILED(tab.controller->put_ParentWindow(destination->hwnd))) {
            DestroyWindow(destination->hwnd);
            Visibility();
            return;
        }
    }
    const bool selected = index == active;
    if (selected && websiteFull) Full(false, false);
    auto moving = std::move(tabs[index]);
    tabs.erase(tabs.begin() + index);
    *moving->route = destination;
    ++moving->iconRequest;
    DestroyWindow(moving->button);
    DestroyWindow(moving->close);
    moving->button = Button(*destination, moving->title.c_str(), TabButton);
    moving->close = Button(*destination, L"Close tab", TabCloseButton);
    for (auto control : {moving->button, moving->close})
        SetWindowLongPtrW(control, GWLP_USERDATA, static_cast<LONG_PTR>(moving->id));
    destination->tabs.push_back(std::move(moving));
    ShowWindow(destination->hwnd, SW_SHOWNORMAL);
    destination->Select(0, true);
    if (auto controller = destination->Current()->controller)
        controller->NotifyParentWindowPositionChanged();
    if (tabs.empty()) DestroyWindow(hwnd);
    else {
        if (index < active) --active;
        if (selected) Select(std::min(active, tabs.size() - 1));
        else Update();
        Changed();
    }
}

void Window::Clear() {
    if (MessageBoxW(hwnd, L"Clear local history, recently closed tabs, cookies, cache, site data and site permissions? You may be signed out of websites.",
        BROWSER_NAME, MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES) return;
    app.history.clear();
    app.closed.clear();
    app.Save(false);
    ComPtr<ICoreWebView2_13> view;
    ComPtr<ICoreWebView2Profile> profile;
    ComPtr<ICoreWebView2Profile2> cleaner;
    auto tab = Current();
    auto weak = weak_from_this();
    if (!tab || !tab->web || FAILED(tab->web.As(&view)) || FAILED(view->get_Profile(&profile)) ||
        FAILED(profile.As(&cleaner)) || FAILED(cleaner->ClearBrowsingDataAll(
            Callback<ICoreWebView2ClearBrowsingDataCompletedHandler>([weak](HRESULT status) -> HRESULT {
                if (auto self = weak.lock(); self && !self->closing) {
                    self->Defer([weak, status] {
                        if (auto window = weak.lock(); window && !window->closing)
                            MessageBoxW(window->hwnd, SUCCEEDED(status) ? L"Browsing data cleared." :
                                L"WebView2 could not clear all website data.", BROWSER_NAME, MB_OK);
                    });
                }
                return S_OK;
            }).Get()))) {
        MessageBoxW(hwnd, L"Local history was cleared. WebView2 website data could not be cleared.",
            BROWSER_NAME, MB_OK);
    }
}

int Window::Shortcut(UINT key) const {
    if (Alt()) {
        if (key == VK_LEFT) return Back;
        if (key == VK_RIGHT) return Forward;
        if (key == 'D') return FocusAddress;
        return 0;
    }
    if (key == VK_F5) return Ctrl() || Shift() ? HardReload : Reload;
    if (key == VK_F11) return Fullscreen;
    if (key == VK_F12) return DevTools;
    if (key == VK_ESCAPE) {
        if (GetFocus() == address || (Current() && Current()->loading)) return Dismiss;
        return 0;
    }
    if (!Ctrl()) return 0;
    if (key >= '1' && key <= '9') return SelectNumber + key - '1';
    switch (key) {
    case 'L': return FocusAddress;
    case 'K': return Quick;
    case 'T': return Shift() ? Reopen : NewTab;
    case 'W': return CloseTab;
    case VK_TAB: return Shift() ? PreviousTab : NextTab;
    case 'N': return NewWindow;
    case 'R': return Shift() ? HardReload : Reload;
    case 'F': return Find;
    case 'G': return Shift() ? FindPrevious : FindNext;
    case 'J': return Downloads;
    case 'H': return History;
    case 'P': return Print;
    case 'S': return SavePage;
    case '0': return ZoomReset;
    case VK_OEM_PLUS: case VK_ADD: return ZoomIn;
    case VK_OEM_MINUS: case VK_SUBTRACT: return ZoomOut;
    default: return 0;
    }
}

void Window::Command(int action) {
    if (closing) return;
    auto* tab = Current();
    ComPtr<ICoreWebView2> web = tab ? tab->web : nullptr;
    if (action >= SelectNumber && action < SelectNumber + 9) {
        if (!tabs.empty()) Select(action == SelectNumber + 8 ? tabs.size() - 1 :
            static_cast<size_t>(action - SelectNumber), true);
        return;
    }
    switch (action) {
    case WindowMinimize: CaptionCommand(HTMINBUTTON); break;
    case WindowMaximize: CaptionCommand(HTMAXBUTTON); break;
    case WindowClose: CaptionCommand(HTCLOSE); break;
    case Back: if (web) web->GoBack(); break;
    case Forward: if (web) web->GoForward(); break;
    case Reload:
        if (tab && tab->browserLost) app.RecoverRuntime();
        else if (web && tab->loading) web->Stop();
        else if (web) web->Reload();
        else if (tab) Ensure(*tab);
        break;
    case HardReload:
        if (web) web->CallDevToolsProtocolMethod(L"Page.reload", L"{\"ignoreCache\":true}", nullptr);
        break;
    case More: Menu(more); break;
    case Settings: Configuration(); break;
    case Detach: MoveTab(active); break;
    case Quick: OpenPalette(PaletteMode::Search); break;
    case History: OpenPalette(PaletteMode::History); break;
    case Downloads: OpenPalette(PaletteMode::Downloads); break;
    case Find: OpenPalette(PaletteMode::Find); break;
    case FindNext: case FindPrevious: {
        ComPtr<ICoreWebView2_28> supported;
        ComPtr<ICoreWebView2Find> find;
        if (web && SUCCEEDED(web.As(&supported)) && SUCCEEDED(supported->get_Find(&find))) {
            if (action == FindNext) find->FindNext();
            else find->FindPrevious();
        }
        break;
    }
    case NewTab:
        Add(Home);
        Command(FocusAddress);
        break;
    case NewWindow: app.New(); break;
    case Reopen:
        if (!app.closed.empty() && tabs.size() < MaxTabs) {
            auto url = app.closed.front();
            app.closed.erase(app.closed.begin());
            Add(url);
        }
        break;
    case CloseTab: Close(active); break;
    case NextTab: if (!tabs.empty()) Select((active + 1) % tabs.size(), true); break;
    case PreviousTab: if (!tabs.empty()) Select((active + tabs.size() - 1) % tabs.size(), true); break;
    case ScrollLeft: if (scroll > 0) --scroll; Layout(false); break;
    case ScrollRight: if (lastVisible < tabs.size()) ++scroll; Layout(false); break;
    case FocusAddress:
        if (chromeHeight > 0) {
            SetFocus(address);
            SendMessageW(address, EM_SETSEL, 0, -1);
        }
        break;
    case Dismiss:
        if (GetFocus() == address) {
            if (palette && mode == PaletteMode::Address) ClosePalette(false);
            editing = false;
            Update();
            if (tab && tab->controller) tab->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        } else if (web && tab->loading) web->Stop();
        break;
    case Fullscreen: Full(true, !browserFull); break;
    case DevTools: if (web) web->OpenDevToolsWindow(); break;
    case Print: {
        ComPtr<ICoreWebView2_16> printing;
        if (web && SUCCEEDED(web.As(&printing))) printing->ShowPrintUI(COREWEBVIEW2_PRINT_DIALOG_KIND_SYSTEM);
        break;
    }
    case SavePage: {
        ComPtr<ICoreWebView2_25> save;
        if (web && SUCCEEDED(web.As(&save))) save->ShowSaveAsUI(
            Callback<ICoreWebView2ShowSaveAsUICompletedHandler>(
                [](HRESULT, COREWEBVIEW2_SAVE_AS_UI_RESULT) -> HRESULT { return S_OK; }).Get());
        break;
    }
    case ZoomIn: case ZoomOut: case ZoomReset:
        if (tab && tab->controller) {
            double zoom = 1.0;
            tab->controller->get_ZoomFactor(&zoom);
            tab->controller->put_ZoomFactor(action == ZoomReset ? 1.0 :
                std::clamp(zoom * (action == ZoomIn ? 1.1 : 1 / 1.1), 0.25, 5.0));
        }
        break;
    case ThemeSystem: case ThemeLight: case ThemeDark:
        app.theme = action - ThemeSystem;
        app.SaveSettings();
        for (auto& [handle, window] : app.windows) window->Theme();
        break;
    case RestoreSession: app.restore = !app.restore; app.SaveSettings(); break;
    case SleepTabs: app.sleeping = !app.sleeping; app.SaveSettings(); break;
    case SaveAs: app.askDownload = !app.askDownload; app.SaveSettings(); break;
    case ClearData: Clear(); break;
    case DefaultApps: ShellExecuteW(hwnd, L"open", L"ms-settings:defaultapps", nullptr, nullptr, SW_SHOWNORMAL); break;
    case About:
        MessageBoxW(hwnd, (std::wstring(BROWSER_NAME) + L" 0.4.3\nWebView2 Runtime " +
            (app.runtimeVersion.empty() ? L"unavailable" : app.runtimeVersion)).c_str(),
            BROWSER_NAME, MB_OK | MB_ICONINFORMATION);
        break;
    case Exit: app.Quit(); break;
    default: break;
    }
}

void Window::Full(bool browser, bool enabled) {
    const bool wasFull = browserFull || websiteFull;
    (browser ? browserFull : websiteFull) = enabled;
    const bool full = browserFull || websiteFull;
    if (wasFull == full) return;
    if (full) {
        GetWindowPlacement(hwnd, &normalPlacement);
        normalStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
        MONITORINFO monitor{sizeof(monitor)};
        GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
        RECT r = monitor.rcMonitor;
        SetWindowLongPtrW(hwnd, GWL_STYLE, normalStyle & ~WS_OVERLAPPEDWINDOW);
        SetWindowPos(hwnd, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top,
            SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    } else {
        SetWindowLongPtrW(hwnd, GWL_STYLE, normalStyle);
        SetWindowPlacement(hwnd, &normalPlacement);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
            SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    Layout();
}

SavedWindow Window::Snapshot() const {
    WINDOWPLACEMENT placement{sizeof(placement)};
    if (browserFull || websiteFull) placement = normalPlacement;
    else GetWindowPlacement(hwnd, &placement);
    SavedWindow snapshot{placement.rcNormalPosition, placement.showCmd == SW_SHOWMAXIMIZED, active, {}};
    for (const auto& tab : tabs)
        snapshot.urls.push_back(WebAddress(tab->url).empty() ? Home : tab->url);
    return snapshot;
}
void Window::Changed() {
    if (!closing && hwnd) SetTimer(hwnd, SaveTimer, 800, nullptr);
}

LRESULT CALLBACK Window::ChromeControl(HWND child, UINT message, WPARAM wparam, LPARAM lparam,
    UINT_PTR, DWORD_PTR reference) {
    auto self = reinterpret_cast<Window*>(reference);
    const int control = GetDlgCtrlID(child);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(child, ChromeControl, 1);
    if (message == WM_NCHITTEST && control >= WindowMinimize && control <= WindowClose) return HTTRANSPARENT;
    if (message == WM_GETDLGCODE && (control == Address || control == PaletteInput || control == PaletteList))
        return DefSubclassProc(child, message, wparam, lparam) | DLGC_WANTALLKEYS;
    if (message == WM_KEYDOWN && wparam == VK_RETURN && control == Address && !Alt() && !Shift() && !Composing(child)) {
        const auto value = ResolveAddress(ReadText(child));
        if (!value.empty()) {
            PostMessageW(self->hwnd, StatusMessage, Ctrl() ? 2 : 1, 0);
        } else MessageBeep(MB_ICONWARNING);
        return 0;
    }
    if (control == TabButton || control == TabCloseButton) {
        const auto id = static_cast<UINT_PTR>(GetWindowLongPtrW(child, GWLP_USERDATA));
        if (message == WM_MBUTTONUP) {
            PostMessageW(self->hwnd, CloseTabMessage, id, 0);
            return 0;
        }
        if (message == WM_CONTEXTMENU) {
            PostMessageW(self->hwnd, TabContextMessage, id, 0);
            return 0;
        }
        if (message == WM_MOUSEWHEEL) {
            PostMessageW(self->hwnd, TabWheelMessage, GET_WHEEL_DELTA_WPARAM(wparam) < 0, 0);
            return 0;
        }
        if (message == WM_LBUTTONUP && control == TabButton && GetCapture() == child) {
            RECT rect{};
            GetClientRect(child, &rect);
            POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (point.x < -4 || point.x >= rect.right + 4) {
                ClientToScreen(child, &point);
                ScreenToClient(self->hwnd, &point);
                PostMessageW(self->hwnd, TabDropMessage, id, point.x);
            }
        }
    }
    if (control == PaletteList && self->PaletteFancy()) {
        if (message == WM_MOUSEMOVE || message == WM_LBUTTONDOWN) {
            const auto hit = SendMessageW(child, LB_ITEMFROMPOINT, 0, lparam);
            const int row = HIWORD(hit) ? -1 : LOWORD(hit);
            if (message == WM_LBUTTONDOWN && row >= 0 &&
                static_cast<size_t>(row) < self->rows.size()) {
                SendMessageW(child, LB_SETCURSEL, row, 0);
                PostMessageW(self->palette, WM_COMMAND, MAKEWPARAM(PaletteList, LBN_DBLCLK), 0);
                return 0;
            }
            if (message == WM_MOUSEMOVE && row != self->hoverRow) {
                self->hoverRow = row;
                TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, child, 0};
                TrackMouseEvent(&tracking);
                InvalidateRect(child, nullptr, FALSE);
            }
        } else if (message == WM_MOUSELEAVE) {
            self->hoverRow = -1;
            InvalidateRect(child, nullptr, FALSE);
        }
    }
    if (message == WM_MOUSEMOVE && GetParent(child) == self->hwnd &&
        (GetWindowLongPtrW(child, GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW) {
        if (!GetPropW(child, L"VibeHover")) {
            SetPropW(child, L"VibeHover", reinterpret_cast<HANDLE>(1));
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, child, 0};
            TrackMouseEvent(&tracking);
            InvalidateRect(child, nullptr, FALSE);
        }
    }
    if (message == WM_MOUSELEAVE) {
        RemovePropW(child, L"VibeHover");
        InvalidateRect(child, nullptr, FALSE);
    }
    return DefSubclassProc(child, message, wparam, lparam);
}

void Window::DrawConnectionStatus(const DRAWITEMSTRUCT& item) {
    constexpr wchar_t label[] = L"Not secure";
    const auto& rect = item.rcItem;
    if (!contrast && app.drawing && badgeText) {
        if (!badgeTarget) {
            auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
            app.drawing->CreateDCRenderTarget(&properties, &badgeTarget);
        }
        ComPtr<ID2D1SolidColorBrush> ink;
        if (badgeTarget && SUCCEEDED(badgeTarget->BindDC(item.hDC, &rect)) &&
            SUCCEEDED(badgeTarget->CreateSolidColorBrush(D2D1::ColorF(dark ? 0xE7C58A : 0x654615), &ink))) {
            badgeTarget->BeginDraw();
            badgeTarget->Clear(D2D1::ColorF(dark ? 0x282C35 : 0xFFFFFF));
            badgeTarget->DrawText(label, ARRAYSIZE(label) - 1, badgeText.Get(), D2D1::RectF(0, 0,
                static_cast<float>(rect.right - rect.left), static_cast<float>(rect.bottom - rect.top)), ink.Get());
            if (SUCCEEDED(badgeTarget->EndDraw())) return;
            badgeTarget.Reset();
        }
    }
    FillRect(item.hDC, &rect, inputBrush);
    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, contrast ? GetSysColor(COLOR_WINDOWTEXT) :
        dark ? RGB(231, 197, 138) : RGB(101, 70, 21));
    auto bounds = rect;
    DrawTextW(item.hDC, label, -1, &bounds, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

void Window::DrawGlyph(HDC dc, RECT bounds, wchar_t glyph, wchar_t fallback, COLORREF color, IconSize size) {
    HFONT icons = toolbarIcons;
    switch (size) {
    case IconSize::Toolbar: break;
    case IconSize::Compact: icons = smallIcons; break;
    case IconSize::Caption: icons = captionIcons; break;
    case IconSize::TabClose: icons = tabCloseIcons; break;
    }
    auto chosen = icons ? icons : font;
    auto previous = chosen ? SelectObject(dc, chosen) : nullptr;
    const auto textColor = SetTextColor(dc, color);
    const auto backgroundMode = SetBkMode(dc, TRANSPARENT);
    const wchar_t symbol = icons ? glyph : fallback;
    DrawTextW(dc, &symbol, 1, &bounds, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SetBkMode(dc, backgroundMode);
    SetTextColor(dc, textColor);
    if (previous) SelectObject(dc, previous);
}

void Window::DrawChromeIcon(HDC dc, const RECT& bounds, UINT id, COLORREF color) {
    switch (id) {
    case WindowMinimize: DrawGlyph(dc, bounds, Glyph::Minimize, L'−', color, IconSize::Caption); break;
    case WindowMaximize: DrawGlyph(dc, bounds, IsZoomed(hwnd) ? Glyph::Restore : Glyph::Maximize, L'□', color, IconSize::Caption); break;
    case WindowClose: DrawGlyph(dc, bounds, Glyph::Close, L'×', color, IconSize::Caption); break;
    case Back: DrawGlyph(dc, bounds, Glyph::Back, L'←', color); break;
    case Forward: DrawGlyph(dc, bounds, Glyph::Forward, L'→', color); break;
    case Reload:
        if (Current() && Current()->loading) DrawGlyph(dc, bounds, Glyph::Stop, L'×', color);
        else DrawGlyph(dc, bounds, Glyph::Refresh, L'↻', color);
        break;
    case More: DrawGlyph(dc, bounds, Glyph::More, L'⋯', color); break;
    case NewTab: DrawGlyph(dc, bounds, Glyph::Add, L'+', color, IconSize::Compact); break;
    case ScrollLeft: DrawGlyph(dc, bounds, Glyph::Left, L'‹', color, IconSize::Compact); break;
    case ScrollRight: DrawGlyph(dc, bounds, Glyph::Right, L'›', color, IconSize::Compact); break;
    case TabCloseButton: DrawGlyph(dc, bounds, Glyph::Close, L'×', color, IconSize::TabClose); break;
    }
}

int Window::TopResizeBorder() const {
    return GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}

int Window::CaptionStart(int clientWidth) const {
    return std::max(0, clientWidth - Scale(46) * 3);
}

HWND Window::CaptionControl(int hit) const {
    if (hit == HTMINBUTTON) return minimize;
    if (hit == HTMAXBUTTON) return maximize;
    if (hit == HTCLOSE) return closeWindow;
    return nullptr;
}

void Window::SetCaptionHover(int hit) {
    if (captionHover == hit) return;
    if (auto previous = CaptionControl(captionHover)) InvalidateRect(previous, nullptr, FALSE);
    captionHover = hit;
    if (auto current = CaptionControl(captionHover)) InvalidateRect(current, nullptr, FALSE);
}

void Window::CaptionCommand(int hit) {
    if (hit == HTMINBUTTON) SendMessageW(hwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    if (hit == HTMAXBUTTON) SendMessageW(hwnd, WM_SYSCOMMAND, IsZoomed(hwnd) ? SC_RESTORE : SC_MAXIMIZE, 0);
    if (hit == HTCLOSE) SendMessageW(hwnd, WM_SYSCOMMAND, SC_CLOSE, 0);
}

LRESULT Window::HitTest(LPARAM coordinates) {
    const auto standard = DefWindowProcW(hwnd, WM_NCHITTEST, 0, coordinates);
    if (browserFull || websiteFull || standard != HTCLIENT) return standard;
    POINT point{GET_X_LPARAM(coordinates), GET_Y_LPARAM(coordinates)};
    ScreenToClient(hwnd, &point);
    if (!IsZoomed(hwnd) && point.y < TopResizeBorder()) {
        RECT client{};
        GetClientRect(hwnd, &client);
        if (point.x < TopResizeBorder()) return HTTOPLEFT;
        if (point.x >= client.right - TopResizeBorder()) return HTTOPRIGHT;
        return HTTOP;
    }
    if (point.y >= 0 && point.y < stripHeight && point.x >= captionStart) {
        const int index = std::min(2, (static_cast<int>(point.x) - captionStart) / Scale(46));
        constexpr int hitCodes[]{HTMINBUTTON, HTMAXBUTTON, HTCLOSE};
        return hitCodes[index];
    }
    if (point.y < stripHeight && point.x < captionStart) {
        const auto child = ChildWindowFromPointEx(hwnd, point, CWP_SKIPINVISIBLE);
        if (!child || child == hwnd) return HTCAPTION;
    }
    return HTCLIENT;
}

LRESULT Window::Message(UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_NCCALCSIZE: {
        if (browserFull || websiteFull) break;
        RECT* client = wparam ? &reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam)->rgrc[0] :
            reinterpret_cast<RECT*>(lparam);
        const RECT window = *client;
        DefWindowProcW(hwnd, message, wparam, lparam);
        client->top = window.top;
        if (IsZoomed(hwnd)) {
            MONITORINFO monitor{sizeof(monitor)};
            if (GetMonitorInfoW(MonitorFromRect(&window, MONITOR_DEFAULTTONEAREST), &monitor))
                client->top = std::max(client->top, monitor.rcWork.top);
        }
        return 0;
    }
    case WM_NCHITTEST: return HitTest(lparam);
    case WM_NCMOUSEMOVE:
        if (CaptionControl(static_cast<int>(wparam))) {
            SetCaptionHover(static_cast<int>(wparam));
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE | TME_NONCLIENT, hwnd};
            TrackMouseEvent(&tracking);
        } else SetCaptionHover(0);
        break;
    case WM_NCMOUSELEAVE: SetCaptionHover(0); break;
    case WM_NCLBUTTONDBLCLK:
    case WM_NCLBUTTONDOWN:
        if (auto control = CaptionControl(static_cast<int>(wparam))) {
            captionPressed = static_cast<int>(wparam);
            SetCaptionHover(captionPressed);
            InvalidateRect(control, nullptr, FALSE);
            SetCapture(hwnd);
            return 0;
        }
        break;
    case WM_MOUSEMOVE:
    case WM_LBUTTONUP:
        if (captionPressed) {
            POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            ClientToScreen(hwnd, &point);
            const auto hit = static_cast<int>(HitTest(MAKELPARAM(point.x, point.y)));
            SetCaptionHover(hit);
            if (message == WM_LBUTTONUP) {
                const auto pressed = captionPressed;
                ReleaseCapture();
                if (hit == pressed) CaptionCommand(hit);
            }
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        if (auto control = CaptionControl(captionPressed)) {
            captionPressed = 0;
            InvalidateRect(control, nullptr, FALSE);
            if (message == WM_CANCELMODE && GetCapture() == hwnd) ReleaseCapture();
        }
        break;
    case WM_CREATE: {
        dpi = GetDpiForWindow(hwnd);
        Theme();
        back = Button(*this, L"Back", Back);
        forward = Button(*this, L"Forward", Forward);
        reload = Button(*this, L"Reload", Reload);
        address = Control(WC_EDITW, L"", ES_AUTOHSCROLL | WS_TABSTOP, Address);
        SetWindowTheme(address, L"", L"");
        SendMessageW(address, EM_SETLIMITTEXT, 32768, 0);
        SendMessageW(address, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(L"Search or enter a URL"));
        identity = Control(WC_STATICW, L"Not secure", SS_OWNERDRAW, 0);
        more = Button(*this, L"Browser menu", More);
        plus = Button(*this, L"New tab", NewTab);
        left = Button(*this, L"Scroll tabs left", ScrollLeft);
        right = Button(*this, L"Scroll tabs right", ScrollRight);
        status = Button(*this, L"Reload page", StatusMessage);
        minimize = Control(WC_BUTTONW, L"Minimize window", BS_OWNERDRAW, WindowMinimize);
        maximize = Control(WC_BUTTONW, L"Maximize window", BS_OWNERDRAW, WindowMaximize);
        closeWindow = Control(WC_BUTTONW, L"Close window", BS_OWNERDRAW, WindowClose);
        SetTimer(hwnd, SleepTimer, 30000, nullptr);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto size = reinterpret_cast<MINMAXINFO*>(lparam);
        size->ptMinTrackSize.x = Scale(410);
        size->ptMinTrackSize.y = Scale(245);
        return 0;
    }
    case WM_DPICHANGED: {
        dpi = HIWORD(wparam);
        const RECT& placement = *reinterpret_cast<RECT*>(lparam);
        SetWindowPos(hwnd, nullptr, placement.left, placement.top, placement.right - placement.left,
            placement.bottom - placement.top, SWP_NOACTIVATE | SWP_NOZORDER);
        Theme();
        if (palette) {
            for (auto child : {query, results})
                SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            BuildRows();
        }
        Layout();
        return 0;
    }
    case WM_SIZE: {
        if (wparam != SIZE_MINIMIZED) {
            Layout();
            if (wparam != sizeMode && chromeHeight > 0) {
                RECT chrome{};
                GetClientRect(hwnd, &chrome);
                chrome.bottom = std::min<LONG>(chrome.bottom, chromeHeight);
                // Repaint native child controls after Windows moves the frame.
                RedrawWindow(hwnd, &chrome, nullptr,
                    RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
            }
        }
        sizeMode = wparam;
        Visibility();
        Changed();
        return 0;
    }
    case WM_MOVE:
        if (palette && mode == PaletteMode::Address) ClosePalette(false);
        for (const auto& tab : tabs) if (tab->controller) tab->controller->NotifyParentWindowPositionChanged();
        Changed();
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: Paint(); return 0;
    case WM_SETTINGCHANGE: case WM_SYSCOLORCHANGE: case WM_THEMECHANGED: Theme(); return 0;
    case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC: case WM_CTLCOLORLISTBOX: {
        auto dc = reinterpret_cast<HDC>(wparam);
        const auto surface = contrast ? GetSysColor(COLOR_WINDOW) :
            dark ? RGB(40, 44, 53) : RGB(255, 255, 255);
        SetTextColor(dc, contrast ? GetSysColor(COLOR_WINDOWTEXT) : dark ? RGB(242, 242, 242) : RGB(32, 32, 32));
        SetBkColor(dc, surface);
        return reinterpret_cast<LRESULT>(inputBrush ? inputBrush : GetSysColorBrush(COLOR_WINDOW));
    }
    case WM_MEASUREITEM: {
        auto item = reinterpret_cast<MEASUREITEMSTRUCT*>(lparam);
        if (!item || item->CtlType != ODT_MENU || !item->itemData) break;
        item->itemWidth = Scale(224);
        item->itemHeight = Scale(std::max(33, chromeTextHeight * 96 / static_cast<int>(dpi) + 12));
        return TRUE;
    }
    case WM_DRAWITEM: {
        auto item = reinterpret_cast<DRAWITEMSTRUCT*>(lparam);
        if (item && item->CtlType == ODT_MENU && item->itemData) {
            DrawOverflowItem(*item);
            return TRUE;
        }
        if (item && item->hwndItem == identity) {
            DrawConnectionStatus(*item);
            return TRUE;
        }
        if (!item || item->CtlType != ODT_BUTTON) break;
        const auto child = item->hwndItem;
        const auto id = static_cast<UINT_PTR>(GetWindowLongPtrW(child, GWLP_USERDATA));
        const bool isTab = item->CtlID == TabButton || item->CtlID == TabCloseButton;
        const bool selected = isTab && Current() && id == Current()->id;
        const bool hover = GetPropW(child, L"VibeHover") != nullptr || child == CaptionControl(captionHover);
        const bool press = (item->itemState & ODS_SELECTED) != 0 ||
            (child == CaptionControl(captionPressed) && hover);
        const bool disabled = (item->itemState & ODS_DISABLED) != 0;
        const bool navigation = item->CtlID == Back || item->CtlID == Forward ||
            item->CtlID == Reload || item->CtlID == More;
        auto dc = item->hDC;
        auto bounds = item->rcItem;
        const auto savedDc = SaveDC(dc);
        IntersectClipRect(dc, bounds.left, bounds.top, bounds.right, bounds.bottom);
        const auto base = contrast ? GetSysColor(COLOR_BTNFACE) : dark ?
            (navigation ? RGB(30, 33, 39) : RGB(25, 28, 34)) :
            (navigation ? RGB(246, 248, 252) : RGB(237, 241, 247));
        SetDCBrushColor(dc, base);
        FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        const bool closingHover = !contrast && item->CtlID == WindowClose && hover;
        const bool quietButtonSurface = !contrast && (item->CtlID == NewTab || item->CtlID == More);
        if (selected || press || (hover && !disabled) || quietButtonSurface) {
            const auto surface = closingHover ? (press ? RGB(173, 23, 39) : RGB(195, 35, 50)) :
                contrast ? GetSysColor(selected || press ? COLOR_HIGHLIGHT : COLOR_BTNFACE) :
                dark ? (press ? RGB(63, 74, 91) : hover ? RGB(49, 57, 70) :
                    quietButtonSurface ? RGB(36, 42, 52) : RGB(39, 45, 55)) :
                    (press ? RGB(219, 222, 246) : hover ? RGB(230, 233, 248) :
                    quietButtonSurface ? RGB(233, 238, 247) : RGB(255, 255, 255));
            SetDCBrushColor(dc, surface);
            auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
            auto pen = SelectObject(dc, GetStockObject(NULL_PEN));
            if (selected && !contrast) {
                // Each native button owns half of the joined tab surface.
                RoundRect(dc, bounds.left - (item->CtlID == TabCloseButton ? Scale(9) : 0), bounds.top,
                    bounds.right + (item->CtlID == TabButton ? Scale(9) : 0), bounds.bottom, Scale(12), Scale(12));
            } else if (contrast) FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            else {
                const int inset = quietButtonSurface ? Scale(4) : Scale(2);
                RoundRect(dc, bounds.left + inset, bounds.top + inset, bounds.right - inset,
                    bounds.bottom - inset, Scale(14), Scale(14));
            }
            SelectObject(dc, pen);
            SelectObject(dc, brush);
        }
        const auto ink = closingHover ? RGB(255, 255, 255) :
            contrast ? GetSysColor(selected || press ? COLOR_HIGHLIGHTTEXT : COLOR_BTNTEXT) :
            dark ? RGB(242, 242, 242) : RGB(32, 32, 32);
        const auto iconInk = disabled ? (contrast ? GetSysColor(COLOR_GRAYTEXT) :
            dark ? RGB(132, 145, 166) : RGB(121, 134, 154)) : ink;
        const auto tabCloseInk = !contrast && item->CtlID == TabCloseButton && !hover && !press ?
            (dark ? RGB(172, 183, 202) : RGB(83, 96, 118)) : iconInk;
        SetTextColor(item->hDC, iconInk);
        SetBkMode(item->hDC, TRANSPARENT);
        auto label = ReadText(child);
        UINT flags = DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS;
        switch (item->CtlID) {
        case Back: case Forward: case Reload: case More: case NewTab:
        case ScrollLeft: case ScrollRight: case TabCloseButton:
        case WindowMinimize: case WindowMaximize: case WindowClose:
            DrawChromeIcon(dc, bounds, item->CtlID, tabCloseInk);
            label.clear();
            break;
        case TabButton:
            bounds.left += Scale(9);
            flags = (flags & ~DT_CENTER) | DT_LEFT;
            if (auto tab = Lookup(id)) {
                label = tab->title;
                if (tab->favicon) {
                    const int iconSize = Scale(16);
                    HDC memory = CreateCompatibleDC(item->hDC);
                    if (memory) {
                        auto bitmap = SelectObject(memory, tab->favicon);
                        AlphaBlend(item->hDC, bounds.left, (bounds.bottom - bounds.top - iconSize) / 2,
                            iconSize, iconSize, memory, 0, 0, 24, 24, {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
                        SelectObject(memory, bitmap);
                        DeleteDC(memory);
                        bounds.left += iconSize + Scale(6);
                    }
                }
                if ((tab->muted || tab->audio || tab->loading) && bounds.right - bounds.left >= Scale(16)) {
                    RECT marker{bounds.left, bounds.top, bounds.left + Scale(17), bounds.bottom};
                    const auto icon = tab->loading ? Glyph::Refresh : tab->muted ? Glyph::Mute : Glyph::Volume;
                    DrawGlyph(dc, marker, icon, tab->loading ? L'…' : L'♪', iconInk, IconSize::Compact);
                    bounds.left += Scale(20);
                }
            }
            if (bounds.right - bounds.left < Scale(20)) label.clear();
            break;
        default: break;
        }
        DrawTextW(item->hDC, label.c_str(), static_cast<int>(label.size()), &bounds, flags);
        if ((item->itemState & ODS_FOCUS) && !(item->itemState & ODS_NOFOCUSRECT)) {
            auto focus = item->rcItem;
            InflateRect(&focus, -2, -2);
            DrawFocusRect(item->hDC, &focus);
        }
        if (savedDc) RestoreDC(dc, savedDc);
        return TRUE;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wparam), notification = HIWORD(wparam);
        auto child = reinterpret_cast<HWND>(lparam);
        if (id == Address && notification == EN_CHANGE && !filling) {
            editing = true;
            AddressSuggestions();
        }
        if (id == Address && (notification == EN_SETFOCUS || notification == EN_KILLFOCUS))
            InvalidateRect(hwnd, &addressField, FALSE);
        if (id == Address && notification == EN_KILLFOCUS) {
            if (palette && mode == PaletteMode::Address) ClosePalette(false);
            editing = false;
            if (!palette) Update();
        }
        if (id == Address || notification != BN_CLICKED) return 0;
        if (id == TabButton || id == TabCloseButton) {
            const auto index = Index(static_cast<UINT_PTR>(GetWindowLongPtrW(child, GWLP_USERDATA)));
            if (id == TabCloseButton) Close(index);
            else Select(index, true);
        } else if (id == StatusMessage) {
            if (app.runtimeFailed && app.runtimeError == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) {
                ShellExecuteW(hwnd, L"open", L"https://developer.microsoft.com/microsoft-edge/webview2/#download",
                    nullptr, nullptr, SW_SHOWNORMAL);
                app.StartRuntime();
            } else if (app.runtimeFailed) app.StartRuntime();
            else Command(Reload);
        } else Command(id);
        return 0;
    }
    case StatusMessage: {
        if (palette && mode == PaletteMode::Address) ClosePalette(false);
        auto url = ResolveAddress(ReadText(address));
        if (!url.empty()) {
            Navigate(url, wparam == 2);
            if (auto tab = Current(); tab && tab->controller)
                tab->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        }
        return 0;
    }
    case RecoverMessage:
        if (wparam == app.runtimeGeneration) app.RecoverRuntime();
        return 0;
    case CommandMessage: Command(static_cast<int>(wparam)); return 0;
    case DeferredMessage: {
        auto actions = std::move(deferred);
        deferred.clear();
        for (const auto& action : actions) action();
        return 0;
    }
    case CloseTabMessage: Close(Index(wparam)); return 0;
    case TabContextMessage: TabMenu(Index(wparam)); return 0;
    case TabWheelMessage: Command(wparam ? ScrollRight : ScrollLeft); return 0;
    case TabDropMessage: {
        const auto from = Index(wparam);
        if (from >= tabs.size() || !Current()) return 0;
        const auto selected = Current()->id;
        for (size_t to = scroll; to < lastVisible; ++to) {
            RECT hit{}, closeRect{};
            GetWindowRect(tabs[to]->button, &hit);
            GetWindowRect(tabs[to]->close, &closeRect);
            POINT a{hit.left, hit.top}, b{closeRect.right, hit.bottom};
            ScreenToClient(hwnd, &a);
            ScreenToClient(hwnd, &b);
            if (lparam < a.x || lparam >= b.x || to == from) continue;
            auto moving = std::move(tabs[from]);
            tabs.erase(tabs.begin() + from);
            tabs.insert(tabs.begin() + to, std::move(moving));
            active = Index(selected);
            Layout();
            Changed();
            break;
        }
        return 0;
    }
    case WM_TIMER:
        if (wparam == SaveTimer) {
            KillTimer(hwnd, SaveTimer);
            app.Save(false);
        } else if (wparam == SleepTimer) Sleep();
        return 0;
    case WM_COPYDATA: {
        const auto payload = reinterpret_cast<const COPYDATASTRUCT*>(lparam);
        if (!payload || payload->dwData != InstanceMagic || payload->cbData > 65536 ||
            !payload->cbData || payload->cbData % sizeof(wchar_t) != 0 || !payload->lpData) return FALSE;
        const auto raw = static_cast<const wchar_t*>(payload->lpData);
        auto addressValue = WebAddress(std::wstring_view(raw, payload->cbData / sizeof(wchar_t)));
        if (addressValue.empty()) return FALSE;
        if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        SetForegroundWindow(hwnd);
        Add(std::move(addressValue));
        return TRUE;
    }
    case WM_CLOSE: {
        if (app.windows.size() == 1 && !app.quitting) {
            const bool pending = std::ranges::any_of(app.downloads, [](const Download& item) {
                COREWEBVIEW2_DOWNLOAD_STATE state{};
                return SUCCEEDED(item.operation->get_State(&state)) &&
                    state == COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS;
            });
            if (pending && MessageBoxW(hwnd, L"Downloads are still running. Close Veylune?",
                BROWSER_NAME, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return 0;
            app.Save(true);
        }
        DestroyWindow(hwnd);
        return 0;
    }
    case WM_DESTROY: {
        closing = true;
        KillTimer(hwnd, SaveTimer);
        KillTimer(hwnd, SleepTimer);
        ClosePalette(false);
        auto actions = std::move(deferred);
        deferred.clear();
        for (const auto& action : actions) action();
        tabs.clear();
        target.Reset();
        if (font) DeleteObject(font);
        if (toolbarIcons) DeleteObject(toolbarIcons);
        if (smallIcons) DeleteObject(smallIcons);
        if (captionIcons) DeleteObject(captionIcons);
        if (tabCloseIcons) DeleteObject(tabCloseIcons);
        if (background) DeleteObject(background);
        if (inputBrush) DeleteObject(inputBrush);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        app.windows.erase(hwnd);
        if (app.windows.empty()) PostQuitMessage(0);
        else if (!app.quitting) app.Save(false);
        return 0;
    }
    default: break;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

LRESULT CALLBACK Window::Procedure(HWND handle, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        auto self = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
        self->hwnd = handle;
        SetWindowLongPtrW(handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto self = reinterpret_cast<Window*>(GetWindowLongPtrW(handle, GWLP_USERDATA));
    if (!self) return DefWindowProcW(handle, message, wparam, lparam);
    auto keepAlive = self->weak_from_this().lock();
    if (message == WM_NCDESTROY) SetWindowLongPtrW(handle, GWLP_USERDATA, 0);
    return self->Message(message, wparam, lparam);
}

LRESULT CALLBACK Window::PopupProcedure(HWND handle, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) SetWindowLongPtrW(handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(
        reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams));
    auto window = reinterpret_cast<Window*>(GetWindowLongPtrW(handle, GWLP_USERDATA));
    if (!window) return DefWindowProcW(handle, message, wparam, lparam);
    auto keepAlive = window->weak_from_this().lock();
    switch (message) {
    case WM_ERASEBKGND: {
        RECT rect{};
        GetClientRect(handle, &rect);
        auto dc = reinterpret_cast<HDC>(wparam);
        FillRect(dc, &rect, window->glass ? static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)) : window->background);
        if (window->mode == PaletteMode::Search) {
            const auto inputColor = window->contrast ? GetSysColor(COLOR_WINDOW) :
                window->dark ? RGB(40, 44, 53) : RGB(255, 255, 255);
            const auto outline = window->contrast ? GetSysColor(COLOR_WINDOWTEXT) :
                window->dark ? RGB(82, 91, 107) : RGB(195, 204, 217);
            SetDCBrushColor(dc, inputColor);
            SetDCPenColor(dc, outline);
            const auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
            const auto pen = SelectObject(dc, GetStockObject(DC_PEN));
            RoundRect(dc, window->Scale(12), window->Scale(11), rect.right - window->Scale(12),
                window->Scale(52), window->Scale(12), window->Scale(12));
            SelectObject(dc, pen);
            SelectObject(dc, brush);
            RECT icon{window->Scale(16), window->Scale(11), window->Scale(44), window->Scale(52)};
            window->DrawGlyph(dc, icon, Glyph::Search, L'⌕', outline, IconSize::Compact);
        }
        if (window->mode == PaletteMode::Search && !window->rows.empty()) {
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, window->contrast ? GetSysColor(COLOR_WINDOWTEXT) :
                window->dark ? RGB(204, 210, 219) : RGB(63, 73, 89));
            auto old = SelectObject(dc, window->font);
            RECT hint{window->Scale(15), rect.bottom - window->Scale(24),
                rect.right - window->Scale(15), rect.bottom - window->Scale(5)};
            DrawTextW(dc, L"↑ ↓  Select      Enter  Open      Esc  Dismiss", -1, &hint,
                DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            if (old) SelectObject(dc, old);
        }
        return 1;
    }
    case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC: case WM_CTLCOLORLISTBOX:
        return window->Message(message, wparam, lparam);
    case WM_DRAWITEM:
        if (wparam == PaletteList && lparam) {
            window->DrawPaletteRow(*reinterpret_cast<const DRAWITEMSTRUCT*>(lparam));
            return TRUE;
        }
        break;
    case WM_MOUSEACTIVATE:
        if (window->mode == PaletteMode::Address) return MA_NOACTIVATE;
        break;
    case WM_ACTIVATE:
        if (window->mode != PaletteMode::Address && LOWORD(wparam) == WA_INACTIVE && !window->menuActive) PostMessageW(handle, WM_CLOSE, 0, 0);
        break;
    case WM_CLOSE: window->ClosePalette(false); return 0;
    case WM_TIMER:
        if (wparam == 1 && window->mode == PaletteMode::Downloads) window->BuildRows();
        if (wparam == 2 && window->movingPalette) {
            const auto elapsed = std::min<ULONGLONG>(100, GetTickCount64() - window->paletteShown);
            const auto remaining = 100 - elapsed;
            const int offset = window->Scale(static_cast<int>(6 * remaining * remaining / 10000));
            if (offset != window->paletteOffset) {
                RECT bounds{};
                GetWindowRect(handle, &bounds);
                SetWindowPos(handle, nullptr, bounds.left, std::max(window->paletteMinY, window->paletteTop - offset),
                    0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER);
                window->paletteOffset = offset;
            }
            if (elapsed == 100) {
                KillTimer(handle, 2);
                window->movingPalette = false;
            }
        }
        return 0;
    case WM_COMMAND:
        if (LOWORD(wparam) == PaletteInput && HIWORD(wparam) == EN_CHANGE) window->BuildRows();
        if (LOWORD(wparam) == PaletteList && HIWORD(wparam) == LBN_DBLCLK) window->Accept(Ctrl());
        return 0;
    default: break;
    }
    return DefWindowProcW(handle, message, wparam, lparam);
}

static bool Filter(App& app, const MSG& message) {
    if (message.message != WM_KEYDOWN && message.message != WM_SYSKEYDOWN) return false;
    HWND top = GetAncestor(message.hwnd, GA_ROOT);
    auto located = app.windows.find(top);
    auto key = static_cast<UINT>(message.wParam);
    if (located == app.windows.end()) {
        for (auto& [handle, window] : app.windows) {
            if (window->palette != top) continue;
            auto keepAlive = window;
            if (Composing(window->query)) return false;
            if (key == VK_ESCAPE) {
                window->ClosePalette();
                return true;
            }
            if (key == VK_RETURN) {
                if (!(message.lParam & (1LL << 30))) window->Accept(Ctrl());
                return true;
            }
            if (key == VK_UP || key == VK_DOWN || key == VK_TAB) {
                window->StepResult(key == VK_UP || (key == VK_TAB && Shift()) ? -1 : 1);
                return true;
            }
            break;
        }
        return false;
    }
    auto window = located->second;
    if (message.hwnd == window->address && Composing(window->address)) return false;
    if (window->palette && window->mode == PaletteMode::Address && message.hwnd == window->address) {
        if (!Ctrl() && !Alt() && (key == VK_UP || key == VK_DOWN)) {
            window->StepResult(key == VK_UP ? -1 : 1);
            return true;
        }
        if (!Alt() && !Shift() && key == VK_RETURN && window->chosenAddress >= 0) {
            window->Accept(Ctrl());
            return true;
        }
    }
    if (key == VK_TAB && !Ctrl() && !Alt() && window->chromeHeight && IsChild(top, message.hwnd) &&
        GetParent(message.hwnd) == top) {
        std::vector<HWND> controls;
        for (size_t i = window->scroll; i < window->lastVisible; ++i) {
            controls.push_back(window->tabs[i]->button);
            controls.push_back(window->tabs[i]->close);
        }
        for (auto child : {window->left, window->right, window->plus, window->back, window->forward,
            window->reload, window->address, window->more, window->status}) controls.push_back(child);
        std::erase_if(controls, [](HWND child) { return !IsWindowVisible(child) || !IsWindowEnabled(child); });
        auto current = std::ranges::find(controls, message.hwnd);
        if (current != controls.end()) {
            const auto offset = current - controls.begin() + (Shift() ? -1 : 1);
            if (offset >= 0 && static_cast<size_t>(offset) < controls.size()) SetFocus(controls[offset]);
            else if (auto tab = window->Current(); tab && tab->controller)
                tab->controller->MoveFocus(Shift() ? COREWEBVIEW2_MOVE_FOCUS_REASON_PREVIOUS :
                    COREWEBVIEW2_MOVE_FOCUS_REASON_NEXT);
            return true;
        }
    }
    const int action = window->Shortcut(key);
    if (!action) return false;
    if (!(message.lParam & (1LL << 30)) || action == ZoomIn || action == ZoomOut)
        PostMessageW(top, CommandMessage, action, 0);
    return true;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    const auto processStarted = std::chrono::steady_clock::now();
    if (FAILED(OleInitialize(nullptr))) return 1;
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    const auto local = KnownFolder(FOLDERID_LocalAppData);
    if (local.empty()) {
        MessageBoxW(nullptr, L"The Windows Local AppData folder is unavailable.", BROWSER_NAME, MB_ICONERROR);
        OleUninitialize();
        return 1;
    }
    int argc{};
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const auto external = argv && argc > 1 ? WebAddress(argv[1]) : std::wstring{};
    LocalFree(argv);
    auto name = std::wstring(L"Local\\VibeBrowser-") + std::to_wstring(std::hash<std::wstring>{}(Fold(local.wstring())));
    HANDLE mutex = CreateMutexW(nullptr, FALSE, name.c_str());
    if (!mutex) {
        MessageBoxW(nullptr, L"Veylune could not initialize its instance lock.", BROWSER_NAME, MB_ICONERROR);
        OleUninitialize();
        return 1;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing{};
        for (int attempt = 0; attempt < 30 && !existing; ++attempt) {
            existing = FindWindowW(L"VibeBrowser.Window", nullptr);
            if (!existing) Sleep(50);
        }
        if (existing && !external.empty()) {
            COPYDATASTRUCT payload{InstanceMagic, static_cast<DWORD>(external.size() * sizeof(wchar_t)),
                const_cast<wchar_t*>(external.data())};
            SendMessageTimeoutW(existing, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&payload),
                SMTO_ABORTIFHUNG | SMTO_BLOCK, 2000, nullptr);
        } else if (existing) {
            if (IsIconic(existing)) ShowWindow(existing, SW_RESTORE);
            SetForegroundWindow(existing);
        }
        CloseHandle(mutex);
        OleUninitialize();
        return 0;
    }
    int exitCode = 0;
    {
        App app(instance, local / PROFILE_DIR);
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, app.drawing.GetAddressOf());
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(app.writing.GetAddressOf()));
        app.processStarted = processStarted;
        wchar_t tracePath[32768]{};
        DWORD length = GetEnvironmentVariableW(L"VIBE_STARTUP_TRACE", tracePath, ARRAYSIZE(tracePath));
        if (length && length < ARRAYSIZE(tracePath)) app.startupTracePath.assign(tracePath, length);
        app.StartupMark(L"load-profile");
        app.Load();
        if (app.Register()) {
            const bool recover = external.empty() && app.unclean && !app.saved.empty() &&
                MessageBoxW(nullptr, L"Restore the tabs from the last session?", BROWSER_NAME,
                    MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES;
            if (external.empty() && !app.saved.empty() && (recover || (!app.unclean && app.restore))) {
                for (const auto& previous : app.saved) app.New(Home, &previous);
            } else app.New(external.empty() ? Home : external);
            if (!app.windows.empty()) {
                app.Save(false);
                MSG message{};
                BOOL state{};
                while ((state = GetMessageW(&message, nullptr, 0, 0)) > 0) {
                    if (Filter(app, message)) continue;
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
                exitCode = state < 0 ? 1 : static_cast<int>(message.wParam);
                if (!app.windows.empty()) app.Quit();
            } else exitCode = 1;
        } else exitCode = 1;
    }
    CloseHandle(mutex);
    OleUninitialize();
    return exitCode;
}
