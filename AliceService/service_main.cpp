// AliceService — Win32 service (no Qt).
//
// Modes:
//   AliceService.exe --install    register + start the service (requires admin)
//   AliceService.exe --uninstall  stop + delete the service   (requires admin)
//   AliceService.exe              started by SCM; runs permanently
//
// On every "launch" command received via \\.\pipe\AliceLauncherPipe:
//   Launches Alice.exe in the active user's session using CreateProcessAsUserW
//   with the user's elevated token so the requireAdministrator manifest is
//   satisfied without showing a UAC prompt.
//
// Only errors are written to alice.log.

#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <shellapi.h>   // CommandLineToArgvW
#include <wtsapi32.h>
#include <userenv.h>
#include <sddl.h>
#include <string>
#include <cstdio>
#include <cstring>
#include <vector>

// ─── Constants ───────────────────────────────────────────────────────────────

static const wchar_t *SERVICE_NAME    = L"AliceLauncherService";
static const wchar_t *SERVICE_DISPLAY = L"Alice Launcher Service";
static const wchar_t *PIPE_NAME       = L"\\\\.\\pipe\\AliceLauncherPipe";

// ─── Globals ─────────────────────────────────────────────────────────────────

static SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
static SERVICE_STATUS        g_status       = {};
static HANDLE                g_stopEvent    = nullptr;

// ─── Forward declarations ─────────────────────────────────────────────────────

static void WINAPI ServiceMain(DWORD argc, LPWSTR *argv);
static void WINAPI ServiceCtrlHandler(DWORD ctrl);
static void        PipeLoop(const std::wstring &allowedUserSid);
static bool        LaunchAlice();
static std::wstring GetLogPath();
static void        MkPath(const std::wstring &path);
static void        LogError(const wchar_t *file, int line, const wchar_t *func,
                             const std::wstring &msg);
static int         InstallService(const std::wstring &allowedUserSid);
static int         UninstallService();

// ─── Logging (errors only) ────────────────────────────────────────────────────

// Resolves %APPDATA%\Alice\Alice\logs\alice.log for the active console user.
static std::wstring GetLogPath()
{
    DWORD sid = WTSGetActiveConsoleSessionId();
    if (sid == 0xFFFFFFFF) return {};

    HANDLE tok = nullptr;
    if (!WTSQueryUserToken(sid, &tok)) return {};

    wchar_t prof[MAX_PATH] = {};
    DWORD   sz             = MAX_PATH;
    bool    ok             = GetUserProfileDirectoryW(tok, prof, &sz) != FALSE;
    CloseHandle(tok);

    if (!ok || prof[0] == L'\0') return {};
    // Must match Alice's appLogFilePath: %APPDATA%\Alice\Alice\applog.txt
    return std::wstring(prof) + L"\\AppData\\Roaming\\Alice\\Alice\\applog.txt";
}

// Creates every component of `path` (like mkdir -p).
static void MkPath(const std::wstring &path)
{
    std::wstring cur;
    for (wchar_t c : path) {
        cur += c;
        if (c == L'\\' || c == L'/') CreateDirectoryW(cur.c_str(), nullptr);
    }
    CreateDirectoryW(path.c_str(), nullptr);
}

// Writes one error line matching Alice's structured log format:
//   [HH:mm:ss.zzz] [E] service_main.cpp:LINE (func) message
static void LogError(const wchar_t *file, int line, const wchar_t *func,
                     const std::wstring &msg)
{
    std::wstring logPath = GetLogPath();
    if (logPath.empty()) return;

    // Ensure log directory exists
    MkPath(logPath.substr(0, logPath.rfind(L'\\')));

    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t ts[32];
    swprintf_s(ts, L"%02d:%02d:%02d.%03d",
               st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

    // Format: [HH:mm:ss.zzz] [E] file:line (func) message\n
    std::wstring line_str = std::wstring(L"[") + ts + L"] [E] "
                          + file + L":" + std::to_wstring(line)
                          + L" (" + func + L") " + msg + L"\n";

    // Convert to UTF-8 (Alice's QTextStream writes UTF-8)
    int utf8Len = WideCharToMultiByte(CP_UTF8, 0,
                                      line_str.c_str(), -1,
                                      nullptr, 0, nullptr, nullptr);
    if (utf8Len <= 1) return;
    std::string utf8(static_cast<size_t>(utf8Len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, line_str.c_str(), -1,
                        &utf8[0], utf8Len, nullptr, nullptr);

    HANDLE fh = CreateFileW(logPath.c_str(),
                            FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (fh == INVALID_HANDLE_VALUE) return;
    DWORD written;
    WriteFile(fh, utf8.c_str(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    CloseHandle(fh);
}

#define LOG_ERR(msg) LogError(L"service_main.cpp", __LINE__, __FUNCTIONW__, msg)

// ─── Alice launcher ───────────────────────────────────────────────────────────

// Returns the directory that contains AliceService.exe.
static std::wstring GetExeDir()
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p(path);
    size_t slash = p.rfind(L'\\');
    return (slash != std::wstring::npos) ? p.substr(0, slash) : p;
}

static bool GetCurrentProcessUserSid(std::wstring &sidText)
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;

    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    if (bytes == 0) {
        CloseHandle(token);
        return false;
    }

    std::vector<BYTE> buffer(bytes);
    bool ok = GetTokenInformation(token, TokenUser, buffer.data(), bytes, &bytes) != FALSE;
    CloseHandle(token);
    if (!ok) return false;

    auto *user = reinterpret_cast<TOKEN_USER *>(buffer.data());
    LPWSTR text = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &text)) return false;
    sidText.assign(text);
    LocalFree(text);
    return true;
}

static bool IsValidSidText(const std::wstring &sidText)
{
    PSID sid = nullptr;
    if (!ConvertStringSidToSidW(sidText.c_str(), &sid)) return false;
    bool valid = IsValidSid(sid) != FALSE;
    LocalFree(sid);
    return valid;
}

static const wchar_t *SERVICE_PARAMETERS_KEY =
    L"SYSTEM\\CurrentControlSet\\Services\\AliceLauncherService\\Parameters";
static const wchar_t *ALLOWED_USER_SID_VALUE = L"AllowedUserSid";

static bool ReadAllowedUserSid(std::wstring &sidText)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, SERVICE_PARAMETERS_KEY, 0,
                      KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return false;

    DWORD type = 0;
    DWORD bytes = 0;
    LONG result = RegQueryValueExW(key, ALLOWED_USER_SID_VALUE, nullptr,
                                   &type, nullptr, &bytes);
    if (result != ERROR_SUCCESS || type != REG_SZ || bytes < sizeof(wchar_t)) {
        RegCloseKey(key);
        return false;
    }

    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 1, L'\0');
    result = RegQueryValueExW(key, ALLOWED_USER_SID_VALUE, nullptr, &type,
                              reinterpret_cast<BYTE *>(buffer.data()), &bytes);
    RegCloseKey(key);
    if (result != ERROR_SUCCESS || type != REG_SZ) return false;

    sidText.assign(buffer.data());
    return IsValidSidText(sidText);
}

static LONG WriteAllowedUserSid(const std::wstring &sidText)
{
    HKEY key = nullptr;
    DWORD disposition = 0;
    LONG result = RegCreateKeyExW(HKEY_LOCAL_MACHINE, SERVICE_PARAMETERS_KEY, 0,
                                  nullptr, REG_OPTION_NON_VOLATILE, KEY_SET_VALUE,
                                  nullptr, &key, &disposition);
    if (result != ERROR_SUCCESS) return result;

    result = RegSetValueExW(key, ALLOWED_USER_SID_VALUE, 0, REG_SZ,
                            reinterpret_cast<const BYTE *>(sidText.c_str()),
                            static_cast<DWORD>((sidText.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return result;
}

static bool IsAuthorizedLoaderClient(HANDLE pipe, const std::wstring &allowedUserSid)
{
    ULONG clientPid = 0;
    if (!GetNamedPipeClientProcessId(pipe, &clientPid)) return false;

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, clientPid);
    if (!process) return false;

    std::vector<wchar_t> imagePath(32768, L'\0');
    DWORD imageChars = static_cast<DWORD>(imagePath.size());
    bool pathRead = QueryFullProcessImageNameW(process, 0, imagePath.data(), &imageChars) != FALSE;
    if (!pathRead) {
        CloseHandle(process);
        return false;
    }
    imagePath.resize(imageChars);

    const std::wstring expectedPath = GetExeDir() + L"\\AliceLoader.exe";
    bool expectedImage = CompareStringOrdinal(imagePath.data(), static_cast<int>(imagePath.size()),
                                               expectedPath.c_str(), static_cast<int>(expectedPath.size()),
                                               TRUE) == CSTR_EQUAL;
    if (!expectedImage) {
        CloseHandle(process);
        return false;
    }

    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) {
        CloseHandle(process);
        return false;
    }
    CloseHandle(process);

    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    if (bytes == 0) {
        CloseHandle(token);
        return false;
    }
    std::vector<BYTE> userBuffer(bytes);
    bool tokenRead = GetTokenInformation(token, TokenUser, userBuffer.data(), bytes, &bytes) != FALSE;
    CloseHandle(token);
    if (!tokenRead) return false;

    PSID expectedSid = nullptr;
    if (!ConvertStringSidToSidW(allowedUserSid.c_str(), &expectedSid)) return false;
    auto *clientUser = reinterpret_cast<TOKEN_USER *>(userBuffer.data());
    bool sidMatches = EqualSid(expectedSid, clientUser->User.Sid) != FALSE;
    LocalFree(expectedSid);
    return sidMatches;
}

// Creates Alice.exe in the active user's interactive session using their
// elevated token, so requireAdministrator is satisfied without a UAC prompt.
static bool LaunchAlice()
{
    // ── Get active console session ────────────────────────────────────────────
    DWORD sid = WTSGetActiveConsoleSessionId();
    if (sid == 0xFFFFFFFF) {
        LOG_ERR(L"No active console session");
        return false;
    }

    // ── Get the user's token ──────────────────────────────────────────────────
    HANDLE userToken = nullptr;
    if (!WTSQueryUserToken(sid, &userToken)) {
        LOG_ERR(L"WTSQueryUserToken failed (error " + std::to_wstring(GetLastError()) + L")");
        return false;
    }

    // ── Pick elevated token when UAC is active ────────────────────────────────
    // TokenElevationTypeLimited  → standard user token; linked token is elevated
    // TokenElevationTypeFull     → already elevated (UAC off or built-in admin)
    // TokenElevationTypeDefault  → no UAC split (local admin, UAC fully disabled)
    HANDLE tokenToUse = userToken;
    TOKEN_ELEVATION_TYPE elevType = TokenElevationTypeDefault;
    DWORD sz = 0;
    if (GetTokenInformation(userToken, TokenElevationType, &elevType, sizeof(elevType), &sz)
        && elevType == TokenElevationTypeLimited)
    {
        TOKEN_LINKED_TOKEN linked = {};
        sz = sizeof(linked);
        if (GetTokenInformation(userToken, TokenLinkedToken, &linked, sz, &sz))
            tokenToUse = linked.LinkedToken;
    }

    // ── Create environment block for the user ─────────────────────────────────
    LPVOID envBlock = nullptr;
    CreateEnvironmentBlock(&envBlock, tokenToUse, FALSE); // failure is non-fatal

    // ── Build command line ────────────────────────────────────────────────────
    std::wstring dir     = GetExeDir();
    std::wstring exePath = dir + L"\\Alice.exe";
    std::wstring cmdLine = L"\"" + exePath + L"\" --startup";

    // ── Launch in the user's desktop ──────────────────────────────────────────
    STARTUPINFOW si   = {};
    si.cb             = sizeof(si);
    si.lpDesktop      = const_cast<wchar_t *>(L"winsta0\\default");

    PROCESS_INFORMATION pi = {};

    DWORD creationFlags = CREATE_UNICODE_ENVIRONMENT;
    bool ok = CreateProcessAsUserW(
        tokenToUse,
        exePath.c_str(),
        cmdLine.data(),
        nullptr, nullptr,
        FALSE,
        creationFlags,
        envBlock,
        dir.c_str(),
        &si, &pi) != FALSE;

    if (!ok)
        LOG_ERR(L"CreateProcessAsUser failed (error " + std::to_wstring(GetLastError()) + L")");

    // ── Cleanup ───────────────────────────────────────────────────────────────
    if (envBlock) DestroyEnvironmentBlock(envBlock);
    if (tokenToUse != userToken) CloseHandle(tokenToUse);
    CloseHandle(userToken);
    if (ok) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    return ok;
}

// ─── Service status helper ────────────────────────────────────────────────────

static void SetStatus(DWORD state, DWORD waitHint = 0)
{
    static DWORD checkpoint = 1;
    g_status.dwCurrentState  = state;
    g_status.dwWaitHint      = waitHint;
    g_status.dwCheckPoint    = (state == SERVICE_RUNNING || state == SERVICE_STOPPED)
                               ? 0 : checkpoint++;
    SetServiceStatus(g_statusHandle, &g_status);
}

// ─── Pipe server loop ─────────────────────────────────────────────────────────

// Runs on the ServiceMain thread.
// Creates a named pipe instance, waits for a client (using overlapped I/O so
// the stop event can interrupt the wait), reads the command, acts on it, loops.
static void PipeLoop(const std::wstring &allowedUserSid)
{
    while (WaitForSingleObject(g_stopEvent, 0) != WAIT_OBJECT_0) {

        // Grant the client end only to the account that enabled startup.
        // SYSTEM needs full access to create and service the pipe instance.
        const std::wstring sddl = L"D:P(A;;GA;;;SY)(A;;GRGW;;;" + allowedUserSid + L")";
        PSECURITY_DESCRIPTOR pipeSd = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                sddl.c_str(), SDDL_REVISION_1, &pipeSd, nullptr)) {
            LOG_ERR(L"Could not create named-pipe security descriptor (error "
                    + std::to_wstring(GetLastError()) + L")");
            Sleep(1000);
            continue;
        }

        SECURITY_ATTRIBUTES sa = {};
        sa.nLength              = sizeof(sa);
        sa.lpSecurityDescriptor = pipeSd;
        sa.bInheritHandle       = FALSE;

        HANDLE pipe = CreateNamedPipeW(
            PIPE_NAME,
            PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES,
            0, 256, 0, &sa);
        LocalFree(pipeSd);

        if (pipe == INVALID_HANDLE_VALUE) {
            LOG_ERR(L"CreateNamedPipe failed (error " + std::to_wstring(GetLastError()) + L")");
            Sleep(1000);
            continue;
        }

        // Wait for a client to connect — or for the stop event
        OVERLAPPED ov    = {};
        ov.hEvent        = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ov.hEvent) {
            LOG_ERR(L"CreateEvent for pipe connection failed (error "
                    + std::to_wstring(GetLastError()) + L")");
            CloseHandle(pipe);
            Sleep(1000);
            continue;
        }
        BOOL connected   = ConnectNamedPipe(pipe, &ov);
        DWORD connectErr = GetLastError();

        bool clientReady = false;
        if (!connected) {
            if (connectErr == ERROR_IO_PENDING) {
                // Normal overlapped path — wait on the event or stop signal
                HANDLE waitHandles[] = { ov.hEvent, g_stopEvent };
                DWORD result = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
                if (result == WAIT_OBJECT_0) {
                    DWORD transferred = 0;
                    clientReady = GetOverlappedResult(pipe, &ov, &transferred, FALSE) != FALSE;
                } else if (result == WAIT_OBJECT_0 + 1) {
                    CancelIoEx(pipe, &ov);
                    DWORD transferred = 0;
                    GetOverlappedResult(pipe, &ov, &transferred, TRUE);
                }
            } else if (connectErr == ERROR_PIPE_CONNECTED) {
                // Client connected before ConnectNamedPipe was called
                clientReady = true;
            }
        } else {
            clientReady = true; // already connected (synchronous)
        }

        if (clientReady) {
            if (!IsAuthorizedLoaderClient(pipe, allowedUserSid)) {
                LOG_ERR(L"Rejected named-pipe client: client SID or image path did not match AliceLoader");
            } else {
                char   buf[32] = {};
                DWORD  read    = 0;
                OVERLAPPED readOv = {};
                readOv.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                if (!readOv.hEvent) {
                    LOG_ERR(L"CreateEvent for pipe read failed (error "
                            + std::to_wstring(GetLastError()) + L")");
                } else {
                    BOOL readOk = ReadFile(pipe, buf, sizeof(buf), &read, &readOv);
                    if (!readOk && GetLastError() == ERROR_IO_PENDING) {
                        HANDLE waitHandles[] = { readOv.hEvent, g_stopEvent };
                        DWORD result = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
                        if (result == WAIT_OBJECT_0) {
                            readOk = GetOverlappedResult(pipe, &readOv, &read, FALSE);
                        } else if (result == WAIT_OBJECT_0 + 1) {
                            CancelIoEx(pipe, &readOv);
                            GetOverlappedResult(pipe, &readOv, &read, TRUE);
                            readOk = FALSE;
                        }
                    }

                    if (readOk && read == 6 && std::memcmp(buf, "launch", 6) == 0) {
                        LaunchAlice();
                    } else if (WaitForSingleObject(g_stopEvent, 0) != WAIT_OBJECT_0) {
                        LOG_ERR(L"Rejected invalid or unreadable named-pipe command");
                    }
                    CloseHandle(readOv.hEvent);
                }
            }
        }

        CloseHandle(ov.hEvent);
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
}

// ─── Service control handler ──────────────────────────────────────────────────

static void WINAPI ServiceCtrlHandler(DWORD ctrl)
{
    switch (ctrl) {
        case SERVICE_CONTROL_STOP:
        case SERVICE_CONTROL_SHUTDOWN:
            SetStatus(SERVICE_STOP_PENDING, 3000);
            SetEvent(g_stopEvent);
            break;
        case SERVICE_CONTROL_INTERROGATE:
            break; // SCM will re-read g_status
    }
}

// ─── ServiceMain ─────────────────────────────────────────────────────────────

static void WINAPI ServiceMain(DWORD /*argc*/, LPWSTR * /*argv*/)
{
    // Register control handler
    g_statusHandle = RegisterServiceCtrlHandlerW(SERVICE_NAME, ServiceCtrlHandler);
    if (!g_statusHandle) return;

    // Describe capabilities
    g_status.dwServiceType             = SERVICE_WIN32_OWN_PROCESS;
    g_status.dwControlsAccepted        = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    g_status.dwServiceSpecificExitCode = 0;

    SetStatus(SERVICE_START_PENDING, 1000);

    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stopEvent) {
        g_status.dwWin32ExitCode = GetLastError();
        SetStatus(SERVICE_STOPPED);
        return;
    }

    SetStatus(SERVICE_RUNNING);

    // The service must fail closed if no authorized user SID was recorded
    // when startup was enabled. Re-enabling startup from Alice writes it.
    std::wstring allowedUserSid;
    if (ReadAllowedUserSid(allowedUserSid)) {
        PipeLoop(allowedUserSid);
    } else {
        LOG_ERR(L"AllowedUserSid is missing or invalid; named pipe is disabled");
        WaitForSingleObject(g_stopEvent, INFINITE);
    }

    CloseHandle(g_stopEvent);
    g_stopEvent = nullptr;

    SetStatus(SERVICE_STOPPED);
}

// ─── Install / Uninstall ──────────────────────────────────────────────────────

static int InstallService(const std::wstring &allowedUserSid)
{
    if (!IsValidSidText(allowedUserSid)) return ERROR_INVALID_SID;

    wchar_t exePath[MAX_PATH] = {};
    DWORD pathLength = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    if (pathLength == 0 || pathLength >= MAX_PATH) return ERROR_INSUFFICIENT_BUFFER;
    const std::wstring binaryPath = std::wstring(L"\"") + exePath + L"\"";

    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr,
                                   SC_MANAGER_CREATE_SERVICE | SC_MANAGER_CONNECT);
    if (!scm) return static_cast<int>(GetLastError());

    SC_HANDLE svc = CreateServiceW(
        scm,
        SERVICE_NAME,
        SERVICE_DISPLAY,
        SERVICE_ALL_ACCESS,
        SERVICE_WIN32_OWN_PROCESS,
        SERVICE_AUTO_START,         // start automatically at boot
        SERVICE_ERROR_NORMAL,
        binaryPath.c_str(),
        nullptr, nullptr, nullptr,  // load group, tag, dependencies
        nullptr, nullptr);          // account (LocalSystem), password

    bool created = svc != nullptr;
    if (!svc) {
        DWORD err = GetLastError();
        if (err != ERROR_SERVICE_EXISTS) {
            CloseServiceHandle(scm);
            return static_cast<int>(err);
        }
        svc = OpenServiceW(scm, SERVICE_NAME,
                           SERVICE_QUERY_STATUS | SERVICE_STOP | SERVICE_START);
        if (!svc) {
            err = GetLastError();
            CloseServiceHandle(scm);
            return static_cast<int>(err);
        }
    }

    std::wstring existingSid;
    bool sameUser = !created && ReadAllowedUserSid(existingSid)
                 && CompareStringOrdinal(existingSid.c_str(), -1,
                                         allowedUserSid.c_str(), -1, TRUE) == CSTR_EQUAL;
    SERVICE_STATUS status = {};
    if (!QueryServiceStatus(svc, &status)) {
        DWORD err = GetLastError();
        CloseServiceHandle(svc);
        CloseServiceHandle(scm);
        return static_cast<int>(err);
    }

    if (!sameUser && status.dwCurrentState != SERVICE_STOPPED) {
        for (int i = 0; i < 40
             && (status.dwCurrentState == SERVICE_START_PENDING
                 || status.dwCurrentState == SERVICE_STOP_PENDING); ++i) {
            Sleep(250);
            if (!QueryServiceStatus(svc, &status)) {
                DWORD err = GetLastError();
                CloseServiceHandle(svc);
                CloseServiceHandle(scm);
                return static_cast<int>(err);
            }
        }

        if (status.dwCurrentState != SERVICE_STOPPED) {
            if (!ControlService(svc, SERVICE_CONTROL_STOP, &status)) {
                DWORD err = GetLastError();
                CloseServiceHandle(svc);
                CloseServiceHandle(scm);
                return static_cast<int>(err);
            }

            bool stopped = false;
            for (int i = 0; i < 40; ++i) {
                if (!QueryServiceStatus(svc, &status)) break;
                if (status.dwCurrentState == SERVICE_STOPPED) {
                    stopped = true;
                    break;
                }
                Sleep(250);
            }
            if (!stopped) {
                CloseServiceHandle(svc);
                CloseServiceHandle(scm);
                return ERROR_SERVICE_REQUEST_TIMEOUT;
            }
        }
    }

    if (!sameUser) {
        LONG result = WriteAllowedUserSid(allowedUserSid);
        if (result != ERROR_SUCCESS) {
            CloseServiceHandle(svc);
            CloseServiceHandle(scm);
            return static_cast<int>(result);
        }
    }

    // Start the service immediately so the secured pipe is ready for AliceLoader.
    if (status.dwCurrentState != SERVICE_RUNNING && !StartServiceW(svc, 0, nullptr)) {
        DWORD err = GetLastError();
        if (err != ERROR_SERVICE_ALREADY_RUNNING) {
            CloseServiceHandle(svc);
            CloseServiceHandle(scm);
            return static_cast<int>(err);
        }
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return 0;
}

static int UninstallService()
{
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return static_cast<int>(GetLastError());

    SC_HANDLE svc = OpenServiceW(scm, SERVICE_NAME,
                                 SERVICE_STOP | DELETE | SERVICE_QUERY_STATUS);
    if (!svc) {
        DWORD err = GetLastError();
        CloseServiceHandle(scm);
        if (err == ERROR_SERVICE_DOES_NOT_EXIST) return 0; // idempotent
        return static_cast<int>(err);
    }

    // Ask it to stop
    SERVICE_STATUS ss = {};
    ControlService(svc, SERVICE_CONTROL_STOP, &ss);

    // Wait up to 10 s for the service to reach STOPPED
    for (int i = 0; i < 20; ++i) {
        if (!QueryServiceStatus(svc, &ss)) break;
        if (ss.dwCurrentState == SERVICE_STOPPED) break;
        Sleep(500);
    }

    DeleteService(svc);
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return 0;
}

// ─── Entry point ─────────────────────────────────────────────────────────────

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
    int     argc  = 0;
    LPWSTR *argv  = CommandLineToArgvW(GetCommandLineW(), &argc);

    if (argc >= 3 && _wcsicmp(argv[1], L"--install-for-user") == 0) {
        std::wstring sid(argv[2]);
        LocalFree(argv);
        return InstallService(sid);
    }
    if (argc >= 2 && _wcsicmp(argv[1], L"--install") == 0) {
        std::wstring sid;
        bool haveSid = GetCurrentProcessUserSid(sid);
        LocalFree(argv);
        return haveSid ? InstallService(sid) : ERROR_ACCESS_DENIED;
    }
    if (argc >= 2 && _wcsicmp(argv[1], L"--uninstall") == 0) {
        LocalFree(argv);
        return UninstallService();
    }
    LocalFree(argv);

    // No arguments → we were started by SCM
    SERVICE_TABLE_ENTRYW table[] = {
        { const_cast<wchar_t *>(SERVICE_NAME), ServiceMain },
        { nullptr, nullptr }
    };
    StartServiceCtrlDispatcherW(table);
    return 0;
}
