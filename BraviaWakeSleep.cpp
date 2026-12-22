#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <winhttp.h>
#include <shellapi.h>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>
#include <thread>
#include <atomic>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")

constexpr UINT WM_TRAYICON       = WM_USER + 1;
constexpr UINT ID_TRAY_WAKE      = 1001;
constexpr UINT ID_TRAY_OFF       = 1002;
constexpr UINT ID_TRAY_REQ_PIN   = 1003;
constexpr UINT ID_TRAY_SET_PIN   = 1004;
constexpr UINT ID_TRAY_AUTOSTART = 1005;
constexpr UINT ID_TRAY_CFG       = 1006;
constexpr UINT ID_TRAY_EXIT      = 1007;

constexpr int ID_PIN_EDIT        = 2001;

constexpr const wchar_t* RUN_REG_PATH = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* RUN_VAL_NAME = L"BraviaWakeSleep";

struct BraviaConfig
{
    std::wstring ip = L"192.168.1.100";
    unsigned char mac[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF };
    bool onlyWOL = false;
    std::wstring pin;
    std::wstring authCookie;
};

NOTIFYICONDATAW nid = {};
std::atomic<bool> g_isBusy{ false };

std::wstring GetExePath()
{
    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    return std::wstring(exePath);
}

std::wstring GetIniPath()
{
    std::wstring path = GetExePath();
    size_t pos = path.find_last_of(L"\\/");
    if (pos != std::wstring::npos)
        path = path.substr(0, pos + 1);
    return path + L"BraviaWakeSleep.ini";
}

bool IsAutoStartEnabled()
{
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_REG_PATH, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
        return false;

    DWORD type = 0;
    DWORD size = 0;
    LSTATUS status = RegQueryValueExW(hKey, RUN_VAL_NAME, nullptr, &type, nullptr, &size);
    RegCloseKey(hKey);
    return (status == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && size > sizeof(wchar_t));
}

bool SetAutoStartEnabled(bool enable)
{
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_REG_PATH, 0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS)
        return false;

    LSTATUS status = ERROR_SUCCESS;
    if (enable)
    {
        std::wstring cmd = L"\"" + GetExePath() + L"\"";
        DWORD byteSize = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
        status = RegSetValueExW(hKey, RUN_VAL_NAME, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()), byteSize);
    }
    else
    {
        status = RegDeleteValueW(hKey, RUN_VAL_NAME);
        if (status == ERROR_FILE_NOT_FOUND)
            status = ERROR_SUCCESS;
    }

    RegCloseKey(hKey);
    return (status == ERROR_SUCCESS);
}

bool ParseMac(const std::wstring& macStr, unsigned char outMac[6])
{
    unsigned int bytes[6] = {};
    if (swscanf_s(macStr.c_str(), L"%x:%x:%x:%x:%x:%x",
        &bytes[0], &bytes[1], &bytes[2], &bytes[3], &bytes[4], &bytes[5]) != 6)
    {
        if (swscanf_s(macStr.c_str(), L"%x-%x-%x-%x-%x-%x",
            &bytes[0], &bytes[1], &bytes[2], &bytes[3], &bytes[4], &bytes[5]) != 6)
        {
            return false;
        }
    }
    for (int i = 0; i < 6; ++i)
        outMac[i] = static_cast<unsigned char>(bytes[i] & 0xFF);
    return true;
}

bool ParseBool(const std::wstring& str, bool defaultVal)
{
    if (str.empty())
        return defaultVal;

    std::wstring lower;
    for (wchar_t ch : str)
        lower.push_back(static_cast<wchar_t>(towlower(ch)));

    if (lower == L"true" || lower == L"1" || lower == L"yes" || lower == L"on")
        return true;
    if (lower == L"false" || lower == L"0" || lower == L"no" || lower == L"off")
        return false;

    return defaultVal;
}

BraviaConfig LoadConfig()
{
    BraviaConfig cfg;
    std::wstring iniPath = GetIniPath();

    if (GetFileAttributesW(iniPath.c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        WritePrivateProfileStringW(L"Bravia", L"IP",         cfg.ip.c_str(), iniPath.c_str());
        WritePrivateProfileStringW(L"Bravia", L"MAC",        L"AA:BB:CC:DD:EE:FF", iniPath.c_str());
        WritePrivateProfileStringW(L"Bravia", L"OnlyWOL",    L"false", iniPath.c_str());
        WritePrivateProfileStringW(L"Bravia", L"PIN",        L"", iniPath.c_str());
        WritePrivateProfileStringW(L"Bravia", L"AuthCookie", L"", iniPath.c_str());
        return cfg;
    }

    wchar_t buf[1024] = {};
    GetPrivateProfileStringW(L"Bravia", L"IP", L"192.168.1.100", buf, 1024, iniPath.c_str());
    cfg.ip = buf;

    GetPrivateProfileStringW(L"Bravia", L"MAC", L"AA:BB:CC:DD:EE:FF", buf, 1024, iniPath.c_str());
    ParseMac(buf, cfg.mac);

    GetPrivateProfileStringW(L"Bravia", L"OnlyWOL", L"__MISSING__", buf, 1024, iniPath.c_str());
    if (wcscmp(buf, L"__MISSING__") == 0)
    {
        WritePrivateProfileStringW(L"Bravia", L"OnlyWOL", L"false", iniPath.c_str());
        cfg.onlyWOL = false;
    }
    else
    {
        cfg.onlyWOL = ParseBool(buf, false);
    }

    GetPrivateProfileStringW(L"Bravia", L"PIN", L"", buf, 1024, iniPath.c_str());
    cfg.pin = buf;

    GetPrivateProfileStringW(L"Bravia", L"AuthCookie", L"", buf, 1024, iniPath.c_str());
    cfg.authCookie = buf;

    return cfg;
}

void UpdateIniValue(const wchar_t* key, const std::wstring& value)
{
    std::wstring iniPath = GetIniPath();
    WritePrivateProfileStringW(L"Bravia", key, value.c_str(), iniPath.c_str());
}

std::wstring Base64EncodeAscii(const std::string& input)
{
    static const wchar_t table[] =
        L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::wstring out;
    int val = 0, valb = -6;
    for (unsigned char c : input)
    {
        val = (val << 8) + c;
        valb += 8;
        while (valb >= 0)
        {
            out.push_back(table[(val >> valb) & 0x3F]);
            valb -= 6;
        }
    }
    if (valb > -6)
        out.push_back(table[((val << 8) >> (valb + 8)) & 0x3F]);
    while (out.size() % 4)
        out.push_back(L'=');
    return out;
}

std::string WideToUtf8(const std::wstring& wstr)
{
    if (wstr.empty())
        return {};
    int size = WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), static_cast<int>(wstr.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), static_cast<int>(wstr.size()), &out[0], size, nullptr, nullptr);
    return out;
}

void ShowTrayBalloon(const wchar_t* title, const wchar_t* message, DWORD infoFlags = NIIF_INFO)
{
    nid.uFlags |= NIF_INFO;
    wcscpy_s(nid.szInfoTitle, title);
    wcscpy_s(nid.szInfo, message);
    nid.dwInfoFlags = infoFlags;
    Shell_NotifyIconW(NIM_MODIFY, &nid);
    nid.uFlags &= ~NIF_INFO;
}

void SendWakeOnLan(const unsigned char mac[6])
{
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
        return;

    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock != INVALID_SOCKET)
    {
        BOOL broadcast = TRUE;
        setsockopt(sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&broadcast), sizeof(broadcast));

        unsigned char packet[102];
        memset(packet, 0xFF, 6);
        for (int i = 1; i <= 16; ++i)
            memcpy(packet + (i * 6), mac, 6);

        sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(9);
        addr.sin_addr.s_addr = INADDR_BROADCAST;

        sendto(sock, reinterpret_cast<const char*>(packet), sizeof(packet), 0, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        Sleep(50);
        sendto(sock, reinterpret_cast<const char*>(packet), sizeof(packet), 0, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));

        closesocket(sock);
    }
    WSACleanup();
}

void SendBraviaRegister(const BraviaConfig& cfg, const std::wstring& pin)
{
    HINTERNET hSession = WinHttpOpen(L"BraviaWakeSleep/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession)
        return;

    WinHttpSetTimeouts(hSession, 2000, 2000, 2000, 2000);

    HINTERNET hConnect = WinHttpConnect(hSession, cfg.ip.c_str(), INTERNET_DEFAULT_HTTP_PORT, 0);
    if (hConnect)
    {
        HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"POST", L"/sony/accessControl", nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
        if (hRequest)
        {
            std::wstring headers = L"Content-Type: application/json\r\n";
            if (!pin.empty())
            {
                std::string creds = ":" + WideToUtf8(pin);
                headers += L"Authorization: Basic " + Base64EncodeAscii(creds) + L"\r\n";
            }

            const char* body =
                "{\"id\":8,\"method\":\"actRegister\",\"version\":\"1.0\","
                "\"params\":[{\"clientid\":\"BraviaWakeSleep:1\",\"nickname\":\"BraviaWakeSleep PC\",\"level\":\"private\"},"
                "[{\"value\":\"yes\",\"function\":\"WOL\"}]]}";

            if (WinHttpSendRequest(hRequest, headers.c_str(), static_cast<DWORD>(-1L), const_cast<char*>(body), static_cast<DWORD>(strlen(body)), static_cast<DWORD>(strlen(body)), 0) &&
                WinHttpReceiveResponse(hRequest, nullptr))
            {
                DWORD statusCode = 0;
                DWORD statusSize = sizeof(statusCode);
                WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                    WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);

                if (pin.empty())
                {
                    if (statusCode == 401 || statusCode == 200)
                        ShowTrayBalloon(L"BraviaWakeSleep", L"Check your TV screen for the 4-digit PIN, then select 'Enter PIN & Pair TV'.");
                    else
                        ShowTrayBalloon(L"BraviaWakeSleep", L"Unexpected response from TV when requesting PIN.", NIIF_WARNING);
                }
                else
                {
                    if (statusCode == 200)
                    {
                        DWORD headerLen = 0;
                        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_SET_COOKIE, WINHTTP_HEADER_NAME_BY_INDEX,
                            nullptr, &headerLen, WINHTTP_NO_HEADER_INDEX);

                        if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && headerLen > 0)
                        {
                            std::vector<wchar_t> cookieBuf(headerLen / sizeof(wchar_t) + 1, L'\0');
                            if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_SET_COOKIE, WINHTTP_HEADER_NAME_BY_INDEX,
                                cookieBuf.data(), &headerLen, WINHTTP_NO_HEADER_INDEX))
                            {
                                std::wstring setCookie(cookieBuf.data());
                                size_t semi = setCookie.find(L';');
                                std::wstring authPair = (semi != std::wstring::npos) ? setCookie.substr(0, semi) : setCookie;
                                UpdateIniValue(L"AuthCookie", authPair);
                                ShowTrayBalloon(L"BraviaWakeSleep", L"Paired successfully! Auth cookie saved to BraviaWakeSleep.ini.");
                            }
                        }
                        else
                        {
                            ShowTrayBalloon(L"BraviaWakeSleep", L"TV accepted PIN, but no auth cookie header was returned.", NIIF_WARNING);
                        }
                    }
                    else
                    {
                        ShowTrayBalloon(L"BraviaWakeSleep", L"Pairing failed. Verify the 4-digit PIN and try again.", NIIF_ERROR);
                    }
                }
            }
            else
            {
                ShowTrayBalloon(L"BraviaWakeSleep", L"Could not reach TV. Check IP address in BraviaWakeSleep.ini.", NIIF_ERROR);
            }

            WinHttpCloseHandle(hRequest);
        }
        WinHttpCloseHandle(hConnect);
    }
    WinHttpCloseHandle(hSession);
}

void SendBraviaPower(const BraviaConfig& cfg, bool turnOn)
{
    HINTERNET hSession = WinHttpOpen(L"BraviaWakeSleep/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession)
        return;

    WinHttpSetTimeouts(hSession, 1500, 1500, 1500, 1500);

    HINTERNET hConnect = WinHttpConnect(hSession, cfg.ip.c_str(), INTERNET_DEFAULT_HTTP_PORT, 0);
    if (hConnect)
    {
        HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"POST", L"/sony/system", nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
        if (hRequest)
        {
            std::wstring headers = L"Content-Type: application/json\r\n";
            if (!cfg.authCookie.empty())
                headers += L"Cookie: " + cfg.authCookie + L"\r\n";

            const char* body = turnOn
                ? "{\"method\":\"setPowerStatus\",\"id\":55,\"params\":[{\"status\":true}],\"version\":\"1.0\"}"
                : "{\"method\":\"setPowerStatus\",\"id\":55,\"params\":[{\"status\":false}],\"version\":\"1.0\"}";

            WinHttpSendRequest(hRequest, headers.c_str(), static_cast<DWORD>(-1L), const_cast<char*>(body), static_cast<DWORD>(strlen(body)), static_cast<DWORD>(strlen(body)), 0);
            WinHttpReceiveResponse(hRequest, nullptr);
            WinHttpCloseHandle(hRequest);
        }
        WinHttpCloseHandle(hConnect);
    }
    WinHttpCloseHandle(hSession);
}

void TriggerPowerAsync(bool turnOn)
{
    bool expected = false;
    if (!g_isBusy.compare_exchange_strong(expected, true))
        return;

    std::thread([turnOn]() {
        BraviaConfig cfg = LoadConfig();
        if (turnOn)
        {
            SendWakeOnLan(cfg.mac);
            if (!cfg.onlyWOL)
                SendBraviaPower(cfg, true);
        }
        else
        {
            if (!cfg.onlyWOL)
                SendBraviaPower(cfg, false);
        }
        g_isBusy.store(false);
    }).detach();
}

void TriggerRegisterAsync(const std::wstring& pin)
{
    bool expected = false;
    if (!g_isBusy.compare_exchange_strong(expected, true))
        return;

    std::thread([pin]() {
        BraviaConfig cfg = LoadConfig();
        if (!cfg.onlyWOL)
            SendBraviaRegister(cfg, pin);
        g_isBusy.store(false);
    }).detach();
}

struct PinDialogState
{
    std::wstring pin;
    bool accepted = false;
    bool done = false;
};

LRESULT CALLBACK PinDlgProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    auto* state = reinterpret_cast<PinDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg)
    {
    case WM_CREATE:
    {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        state = reinterpret_cast<PinDialogState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));

        HFONT hFont = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));

        HWND hLabel = CreateWindowExW(0, L"STATIC", L"Enter the 4-digit PIN shown on your Bravia TV:",
            WS_CHILD | WS_VISIBLE, 14, 14, 260, 20, hwnd, nullptr, cs->hInstance, nullptr);
        SendMessageW(hLabel, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);

        HWND hEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", state->pin.c_str(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_NUMBER | ES_CENTER,
            14, 40, 260, 24, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_PIN_EDIT)), cs->hInstance, nullptr);
        SendMessageW(hEdit, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);
        SendMessageW(hEdit, EM_SETLIMITTEXT, 8, 0);

        HWND hOk = CreateWindowExW(0, L"BUTTON", L"OK",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
            110, 76, 78, 26, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)), cs->hInstance, nullptr);
        SendMessageW(hOk, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);

        HWND hCancel = CreateWindowExW(0, L"BUTTON", L"Cancel",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP,
            196, 76, 78, 26, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDCANCEL)), cs->hInstance, nullptr);
        SendMessageW(hCancel, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);

        SetFocus(hEdit);
        return 0;
    }

    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK && state)
        {
            wchar_t buf[32] = {};
            GetDlgItemTextW(hwnd, ID_PIN_EDIT, buf, 32);
            state->pin = buf;
            state->accepted = true;
            state->done = true;
            DestroyWindow(hwnd);
            return 0;
        }
        else if (LOWORD(wParam) == IDCANCEL && state)
        {
            state->accepted = false;
            state->done = true;
            DestroyWindow(hwnd);
            return 0;
        }
        break;

    case WM_CLOSE:
        if (state)
        {
            state->accepted = false;
            state->done = true;
        }
        DestroyWindow(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool PromptForPinDialog(HINSTANCE hInstance, HWND parent, std::wstring& outPin)
{
    static bool registered = false;
    const wchar_t DLG_CLASS[] = L"BraviaWakeSleepPinDlg";
    if (!registered)
    {
        WNDCLASSW wc = {};
        wc.lpfnWndProc   = PinDlgProc;
        wc.hInstance     = hInstance;
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = DLG_CLASS;
        RegisterClassW(&wc);
        registered = true;
    }

    PinDialogState state;
    state.pin = outPin;

    int width = 304;
    int height = 148;
    int x = (GetSystemMetrics(SM_CXSCREEN) - width) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - height) / 2;

    HWND hDlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME | WS_EX_TOPMOST,
        DLG_CLASS, L"BraviaWakeSleep - Enter TV PIN",
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        x, y, width, height,
        parent, nullptr, hInstance, &state);

    if (!hDlg)
        return false;

    ShowWindow(hDlg, SW_SHOW);
    UpdateWindow(hDlg);

    MSG msg;
    while (!state.done && GetMessageW(&msg, nullptr, 0, 0))
    {
        if (!IsDialogMessageW(hDlg, &msg))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (state.accepted && !state.pin.empty())
    {
        outPin = state.pin;
        return true;
    }
    return false;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
    case WM_POWERBROADCAST:
        if (wParam == PBT_POWERSETTINGCHANGE)
        {
            auto* pbs = reinterpret_cast<POWERBROADCAST_SETTING*>(lParam);
            if (IsEqualGUID(pbs->PowerSetting, GUID_CONSOLE_DISPLAY_STATE) && pbs->DataLength >= sizeof(DWORD))
            {
                DWORD state = *reinterpret_cast<DWORD*>(pbs->Data);
                if (state == 0)
                    TriggerPowerAsync(false);
                else if (state == 1)
                    TriggerPowerAsync(true);
            }
        }
        return TRUE;

    case WM_TRAYICON:
        if (lParam == WM_RBUTTONUP)
        {
            BraviaConfig cfg = LoadConfig();
            POINT pt;
            GetCursorPos(&pt);
            HMENU hMenu = CreatePopupMenu();
            AppendMenuW(hMenu, MF_STRING, ID_TRAY_WAKE, L"Wake TV");

            if (!cfg.onlyWOL)
            {
                AppendMenuW(hMenu, MF_STRING, ID_TRAY_OFF,     L"Sleep TV");
                AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(hMenu, MF_STRING, ID_TRAY_REQ_PIN, L"Request PIN on TV");
                AppendMenuW(hMenu, MF_STRING, ID_TRAY_SET_PIN, L"Enter PIN && Pair TV...");
            }

            AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
            UINT autoFlags = MF_STRING | (IsAutoStartEnabled() ? MF_CHECKED : MF_UNCHECKED);
            AppendMenuW(hMenu, autoFlags, ID_TRAY_AUTOSTART, L"Auto-Start with Windows");
            AppendMenuW(hMenu, MF_STRING, ID_TRAY_CFG,       L"Edit Config (INI)");
            AppendMenuW(hMenu, MF_STRING, ID_TRAY_EXIT,      L"Exit");

            SetForegroundWindow(hwnd);
            TrackPopupMenu(hMenu, TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, hwnd, nullptr);
            DestroyMenu(hMenu);
        }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wParam))
        {
        case ID_TRAY_WAKE:
            TriggerPowerAsync(true);
            break;

        case ID_TRAY_OFF:
            TriggerPowerAsync(false);
            break;

        case ID_TRAY_REQ_PIN:
            TriggerRegisterAsync(L"");
            break;

        case ID_TRAY_SET_PIN:
        {
            BraviaConfig cfg = LoadConfig();
            if (!cfg.onlyWOL)
            {
                std::wstring pin = cfg.pin;
                HINSTANCE hInst = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
                if (PromptForPinDialog(hInst, hwnd, pin))
                {
                    UpdateIniValue(L"PIN", pin);
                    TriggerRegisterAsync(pin);
                }
            }
            break;
        }

        case ID_TRAY_AUTOSTART:
        {
            bool targetState = !IsAutoStartEnabled();
            SetAutoStartEnabled(targetState);
            break;
        }

        case ID_TRAY_CFG:
        {
            LoadConfig();
            std::wstring iniPath = GetIniPath();
            ShellExecuteW(nullptr, L"open", iniPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        }

        case ID_TRAY_EXIT:
            DestroyWindow(hwnd);
            break;
        }
        return 0;

    case WM_DESTROY:
        Shell_NotifyIconW(NIM_DELETE, &nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int)
{
    LoadConfig();

    const wchar_t CLASS_NAME[] = L"BraviaWakeSleepHiddenWnd";
    WNDCLASSW wc = {};
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInstance;
    wc.lpszClassName = CLASS_NAME;
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(0, CLASS_NAME, L"BraviaWakeSleep", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, hInstance, nullptr);
    if (!hwnd)
        return 1;

    HPOWERNOTIFY hPowerNotify = RegisterPowerSettingNotification(hwnd, &GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE);

    nid.cbSize           = sizeof(nid);
    nid.hWnd             = hwnd;
    nid.uID              = 1;
    nid.uFlags           = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAYICON;
    nid.hIcon            = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(nid.szTip, L"BraviaWakeSleep (Auto TV Power)");
    Shell_NotifyIconW(NIM_ADD, &nid);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0))
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (hPowerNotify)
        UnregisterPowerSettingNotification(hPowerNotify);

    return 0;
}
