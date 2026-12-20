#include "internal.hpp"
#include <windows.h>
#include <wincred.h>
#include <winhttp.h>
#include <algorithm>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace native_ra {
namespace {
std::wstring wide(std::string_view s) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0);
    if (!n) return {};
    std::wstring result(n, 0);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), result.data(), n);
    return result;
}
std::string utf8(std::wstring_view s) {
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
    if (!n) return {};
    std::string result(n, 0);
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s.data(), int(s.size()), result.data(), n, nullptr, nullptr);
    return result;
}
std::wstring target(Console c) {
    return L"NativeProjects/RetroAchievements/" + std::to_wstring(static_cast<unsigned>(c));
}
bool portuguese() { return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_PORTUGUESE; }
struct Internet {
    HINTERNET handle{};
    ~Internet() { if (handle) WinHttpCloseHandle(handle); }
};
}

Response request(std::string_view url, std::string_view body, std::string_view agent) {
    // The runtime only needs form POSTs. Never redirect credentials to a different origin.
    if (url != "https://retroachievements.org/dorequest.php" || body.empty() || body.size() > 1024 * 1024)
        return {-1, {}};
    const Response offline{-2, {}};
    Internet http{WinHttpOpen(wide(agent).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!http.handle || !WinHttpSetTimeouts(http.handle, 3000, 4000, 5000, 7000)) return offline;
    Internet server{WinHttpConnect(http.handle, L"retroachievements.org", INTERNET_DEFAULT_HTTPS_PORT, 0)};
    if (!server.handle) return offline;
    Internet call{WinHttpOpenRequest(server.handle, L"POST", L"/dorequest.php", nullptr, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)};
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    if (!call.handle || !WinHttpSetOption(call.handle, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy)))
        return offline;
    if (!WinHttpSendRequest(call.handle, L"Content-Type: application/x-www-form-urlencoded\r\n", -1L,
                            const_cast<char*>(body.data()), DWORD(body.size()), DWORD(body.size()), 0) ||
        !WinHttpReceiveResponse(call.handle, nullptr)) return offline;
    DWORD status = 0, len = sizeof(status);
    if (!WinHttpQueryHeaders(call.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX)) return offline;
    std::string reply;
    const auto start = GetTickCount64();
    for (;;) {
        char bytes[16384];
        DWORD got = 0;
        if (!WinHttpReadData(call.handle, bytes, sizeof(bytes), &got)) return offline;
        if (!got) break;
        if (reply.size() + got > 16 * 1024 * 1024 || GetTickCount64() - start > 15000) return offline;
        reply.append(bytes, got);
    }
    return {int(status), std::move(reply)};
}

Account account(Console c) {
    CREDENTIALW* value{};
    if (!CredReadW(target(c).c_str(), CRED_TYPE_GENERIC, 0, &value)) return {};
    Account result;
    if (value->UserName && value->CredentialBlob && value->CredentialBlobSize) {
        result.username = utf8(value->UserName);
        result.token.assign(reinterpret_cast<char*>(value->CredentialBlob), value->CredentialBlobSize);
        SecureZeroMemory(value->CredentialBlob, value->CredentialBlobSize);
    }
    CredFree(value);
    return result;
}

void configure(Console c) {
    constexpr auto title = L"RetroAchievements";
    const bool pt = portuguese();
    auto name = target(c);
    const auto previous = account(c);
    if (!previous.token.empty()) {
        auto text = wide(previous.username) + (pt ? L"  ·  Casual\n\nSair desta conta neste console?"
                                                  : L"  ·  Casual\n\nSign out on this console?");
        if (MessageBoxW(nullptr, text.c_str(), title, MB_YESNO | MB_DEFBUTTON2) == IDYES &&
            !CredDeleteW(name.c_str(), CRED_TYPE_GENERIC, 0))
            MessageBoxW(nullptr, pt ? L"Falha ao sair." : L"Could not sign out.", title, MB_ICONERROR);
        return;
    }
    CREDUI_INFOW dialog{sizeof(CREDUI_INFOW)};
    dialog.pszCaptionText = title;
    dialog.pszMessageText = pt
        ? L"Conta do RetroAchievements · Modo casual\nUsa a internet durante o jogo. Apenas o token fica salvo no Windows."
        : L"RetroAchievements account · Casual mode\nUses the internet during play. Windows stores the token, never the password.";
    wchar_t username[CREDUI_MAX_USERNAME_LENGTH + 1]{}, password[CREDUI_MAX_PASSWORD_LENGTH + 1]{};
    BOOL save = FALSE;
    auto status = CredUIPromptForCredentialsW(&dialog, name.c_str(), nullptr, 0, username, DWORD(std::size(username)),
        password, DWORD(std::size(password)), &save, CREDUI_FLAGS_GENERIC_CREDENTIALS | CREDUI_FLAGS_ALWAYS_SHOW_UI |
        CREDUI_FLAGS_DO_NOT_PERSIST | CREDUI_FLAGS_EXCLUDE_CERTIFICATES);
    auto secret = utf8(password);
    SecureZeroMemory(password, sizeof(password));
    if (status != NO_ERROR) {
        SecureZeroMemory(secret.data(), secret.size());
        if (status != ERROR_CANCELLED)
            MessageBoxW(nullptr, pt ? L"Login indisponível." : L"Sign-in unavailable.", title, MB_ICONERROR);
        return;
    }
    Client login(c, request, [](auto) {});
    auto user = login.login(utf8(username), secret);
    SecureZeroMemory(secret.data(), secret.size());
    auto display = wide(user.username);
    CREDENTIALW value{};
    value.Type = CRED_TYPE_GENERIC;
    value.TargetName = name.data();
    value.UserName = display.data();
    value.CredentialBlobSize = DWORD(user.token.size());
    value.CredentialBlob = reinterpret_cast<BYTE*>(user.token.data());
    value.Persist = CRED_PERSIST_LOCAL_MACHINE;
    if (user.token.empty() || display.empty() || !CredWriteW(&value, 0)) {
        MessageBoxW(nullptr, pt ? L"Não foi possível entrar ou salvar a sessão."
                                : L"Could not sign in or save the session.", title, MB_ICONWARNING);
        return;
    }
    MessageBoxW(nullptr, pt ? L"Modo casual ativado para os próximos jogos." : L"Casual mode enabled for future games.",
                title, MB_OK | MB_ICONINFORMATION);
}

// A short, non-activating notification owned by the host, never drawn into guest video.
void notify(std::string_view message) {
    std::fprintf(stderr, "[RetroAchievements] %.*s\n", int(message.size()), message.data());
    HWND game = GetForegroundWindow();
    DWORD owner = 0;
    GetWindowThreadProcessId(game, &owner);
    RECT bounds{};
    if (owner != GetCurrentProcessId() || !GetWindowRect(game, &bounds)) return;
    const auto text = L"RetroAchievements   ·   " + wide(message);
    std::thread([game, bounds, text] {
        const int width = std::clamp<int>(bounds.right - bounds.left - 32, 240, 480);
        HWND toast = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
            L"STATIC", text.c_str(), WS_POPUP | SS_CENTER | SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX,
            bounds.right - width - 16, bounds.top + 46, width, 42, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!toast) return;
        SendMessageW(toast, WM_SETFONT, WPARAM(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        SetWindowPos(toast, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOMOVE | SWP_NOSIZE);
        auto until = GetTickCount64() + 3200;
        while (GetTickCount64() < until && GetForegroundWindow() == game) {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_ALLINPUT);
        }
        DestroyWindow(toast);
    }).detach();
}
} // namespace native_ra
