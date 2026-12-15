#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <wchar.h>

#include "assh.h"

static WCHAR dotnet[PATH_CAP], gcc[PATH_CAP];
static WCHAR directory[PATH_CAP];

/* Avoid the implicit current-directory search used by CreateProcess.
 * Only use local absolute PATH entries present when the server starts. */
static void locate(const WCHAR *p, const WCHAR *name, WCHAR *path)
{
    while (*p) {
        size_t n = wcscspn(p, L";");
        if (n >= 3 && p[1] == L':' && (p[2] == L'\\' || p[2] == L'/') &&
            n + 1 + wcslen(name) < PATH_CAP) {
            DWORD attr;
            wmemcpy(path, p, n);
            path[n] = L'\\';
            wcscpy(path + n + 1, name);
            attr = GetFileAttributesW(path);
            if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) return;
        }
        p += n;
        if (*p) ++p;
    }
    path[0] = 0;
}

void init_diagnostics(void)
{
    static WCHAR path[32768];
    DWORD n = GetEnvironmentVariableW(L"PATH", path, 32768);
    if (!n || n >= 32768) return;
    locate(path, L"dotnet.exe", dotnet);
    locate(path, L"gcc.exe", gcc);
    n = GetSystemDirectoryW(directory, PATH_CAP);
    if (!n || n >= PATH_CAP) directory[0] = 0;
}

/* Remove the shared password from the child environment, not the server's. */
static WCHAR *child_environment(void)
{
    static const WCHAR key[] = L"ASSH_PASSWORD=";
    WCHAR *env = GetEnvironmentStringsW(), *copy, *write;
    const WCHAR *p;
    size_t length = 1;
    if (!env) return NULL;
    for (p = env; *p; p += wcslen(p) + 1) length += wcslen(p) + 1;
    copy = calloc(length, sizeof(WCHAR));
    if (copy) {
        write = copy;
        for (p = env; *p; p += wcslen(p) + 1) {
            size_t n = wcslen(p) + 1;
            if (!_wcsnicmp(p, key, wcslen(key))) continue;
            wmemcpy(write, p, n);
            write += n;
        }
    }
    FreeEnvironmentStringsW(env);
    return copy;
}

enum DiagnosticResult diagnostic(enum Diagnostic tool, char *output, size_t *length)
{
    const WCHAR *path = tool == DOTNET_INFO ? dotnet : gcc;
    WCHAR *env;
    WCHAR info[] = L"dotnet.exe --info", version[] = L"gcc.exe --version";
    SECURITY_ATTRIBUTES attr = {sizeof(attr), NULL, TRUE};
    STARTUPINFOW startup = {0};
    PROCESS_INFORMATION process;
    HANDLE reader, writer, input;
    DWORD start;
    BOOL started;
    enum DiagnosticResult result = DIAG_FAILED;
    if (!*path) return DIAG_MISSING;
    if (!*directory || !CreatePipe(&reader, &writer, &attr, 0)) return DIAG_FAILED;
    input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        &attr, OPEN_EXISTING, 0, NULL);
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = input;
    startup.hStdOutput = startup.hStdError = writer;
    env = child_environment();
    started = env && input != INVALID_HANDLE_VALUE &&
              SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0) &&
              CreateProcessW(path, tool == DOTNET_INFO ? info : version, NULL, NULL, TRUE,
                             CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, env, directory,
                             &startup, &process);
    free(env);
    if (input != INVALID_HANDLE_VALUE) CloseHandle(input);
    CloseHandle(writer);
    if (!started) {
        CloseHandle(reader);
        return DIAG_FAILED;
    }
    CloseHandle(process.hThread);
    start = GetTickCount();
    for (;;) {
        DWORD available = 0, count, code, wait;
        if (GetTickCount() - start >= DIAG_TIMEOUT_MS) {
            result = DIAG_TIMEOUT;
            break;
        }
        if (!PeekNamedPipe(reader, NULL, 0, NULL, &available, NULL) &&
            GetLastError() != ERROR_BROKEN_PIPE) break;
        if (available) {
            if (available > OUTPUT_MAX - *length) {
                result = DIAG_TOO_LONG;
                break;
            }
            if (!ReadFile(reader, output + *length, available, &count, NULL)) break;
            *length += count;
            continue;
        }
        wait = WaitForSingleObject(process.hProcess, 10);
        if (wait == WAIT_TIMEOUT) continue;
        if (wait != WAIT_OBJECT_0) break;
        /* The last write may have arrived while we waited for exit. */
        if (PeekNamedPipe(reader, NULL, 0, NULL, &available, NULL) && available) continue;
        if (GetExitCodeProcess(process.hProcess, &code) && !code) result = DIAG_OK;
        break;
    }
    if (WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT)
        TerminateProcess(process.hProcess, 1);
    CloseHandle(process.hProcess);
    CloseHandle(reader);
    return result;
}
