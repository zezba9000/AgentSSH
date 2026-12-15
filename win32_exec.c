#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "assh.h"

/* Run cmd.exe from the system directory, never from the session directory.
 * Select UTF-8 first so its output is valid reply text, then clear the error
 * level so only the client's command decides the exit status. */
#define SHELL_PREFIX L"cmd.exe /D /S /C \"chcp 65001>nul 2>&1&ver>nul&"

/* Set in a session process that host_session placed in the listener's job. */
static int in_session_job;

static int failed(char *output)
{
    strcpy(output, "Cannot start the server's shell.");
    return 0;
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

/* A typed path may use / as a separator. Windows APIs here need C:\dir. */
static int native_path(const char *path, WCHAR *native)
{
    WCHAR *p;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, native, PATH_CAP))
        return 0;
    for (p = native; *p; ++p) {
        if (*p == L'/') *p = L'\\';
    }
    return 1;
}

#define CMD_OPERATORS "&|<>()^"

/* cmd.exe ends a quoted string at every quote character. Programs do not:
 * to them \" inside a quoted argument is a quote character, as in
 *     powershell -Command "Get-Content log | Select-String \"error|fail\""
 * cmd.exe would read the text between the inner quotes itself and take its
 * | for a pipe. Put cmd.exe's escape character before its operators there,
 * so the argument reaches the program as written.
 * Returns 0 to run the line as typed: it has no inner quotes, or its \" may
 * be the end of a path, as in dir "C:\some dir\" & echo done. That is the
 * case when a \" is outside an argument's quotes or the quotes do not pair
 * up. out holds up to twice the length of in. */
static int shield_inner_quotes(const char *in, char *out)
{
    int program = 0; /* inside quotes as the program reads the line */
    int shell = 0;   /* inside quotes as cmd.exe reads it */
    int inner = 0;
    size_t slashes = 0;
    for (; *in; ++in) {
        char ch = *in;
        int escaped = slashes & 1;
        slashes = ch == '\\' ? slashes + 1 : 0;
        if (ch == '^' && !shell && in[1]) {
            /* An escape that was typed for cmd.exe stays as it is. */
            if (in[1] == '"') return 0;
            if (!program || strchr(CMD_OPERATORS, in[1])) {
                *out++ = ch;
                *out++ = *++in;
                continue;
            }
        }
        if (ch == '"') {
            if (escaped) {
                if (!program) return 0;
                inner = 1;
            } else if (program && in[1] == '"') {
                /* "" is one quote character to the program. cmd.exe leaves
                 * and enters its quotes again, which changes nothing. */
                *out++ = *in++;
                shell = !shell;
            } else {
                program = !program;
            }
            shell = !shell;
        } else if (program && !shell && strchr(CMD_OPERATORS, ch)) {
            *out++ = '^';
        }
        *out++ = ch;
    }
    *out = '\0';
    return inner && !program;
}

/* A waiting client sends nothing, so a readable socket has closed. */
static int client_lost(SOCKET s, int *watch)
{
    struct timeval none = {0, 0};
    fd_set readable;
    char probe;
    if (!*watch) return 0;
    FD_ZERO(&readable);
    FD_SET(s, &readable);
    if (select(0, &readable, NULL, NULL, &none) <= 0) return 0;
    if (recv(s, &probe, 1, MSG_PEEK) <= 0) return 1;
    *watch = 0; /* An early next command hides a close. */
    return 0;
}

/* cmd.exe gives the client pipes, redirection and quoting as if typed at the
 * server. The command has no console: input is empty and output is piped. */
int host_exec(Connection *client, const char *cwd, const char *command, char *output)
{
    static WCHAR line[2 * COMMAND_MAX + 64], again[2 * COMMAND_MAX + 64];
    static char shielded[2 * COMMAND_MAX + 1];
    static ExecStream out;
    WCHAR shell[MAX_PATH + 16], directory[PATH_CAP], *env;
    SECURITY_ATTRIBUTES attr = {sizeof(attr), NULL, TRUE};
    STARTUPINFOW startup = {0};
    PROCESS_INFORMATION process;
    HANDLE reader, writer, input, job;
    char chunk[EXEC_CHUNK];
    DWORD code = 1;
    DWORD flags = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED;
    UINT n;
    size_t used;
    int started, lost = 0, watch = 1;

    out.client = client;
    out.held = 0;
    out.failed = 0;
    n = GetSystemDirectoryW(shell, MAX_PATH);
    if (!n || n >= MAX_PATH || !native_path(cwd, directory)) return failed(output);
    wcscat(shell, L"\\cmd.exe");
    wcscpy(line, SHELL_PREFIX);
    used = wcslen(line);
    if (shield_inner_quotes(command, shielded)) command = shielded;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, command, -1,
                             line + used, 2 * COMMAND_MAX + 1)) return failed(output);
    wcscat(line, L"\"");
    wcscpy(again, line); /* CreateProcessW may change its command line. */

    if (!CreatePipe(&reader, &writer, &attr, 0)) return failed(output);
    input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        &attr, OPEN_EXISTING, 0, NULL);
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = input;
    startup.hStdOutput = startup.hStdError = writer;
    env = child_environment();
    /* Start suspended so the job below also holds every program it starts.
     * A session process belongs to the listener's job, which ends with the
     * server. Leave that job so a background program outlives it as before,
     * unless an outer job forbids leaving. */
    started = env && input != INVALID_HANDLE_VALUE &&
              SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0) &&
              ((in_session_job &&
                CreateProcessW(shell, line, NULL, NULL, TRUE,
                               flags | CREATE_BREAKAWAY_FROM_JOB, env, directory,
                               &startup, &process)) ||
               CreateProcessW(shell, again, NULL, NULL, TRUE, flags, env, directory,
                              &startup, &process));
    free(env);
    if (input != INVALID_HANDLE_VALUE) CloseHandle(input);
    CloseHandle(writer);
    if (!started) {
        CloseHandle(reader);
        return failed(output);
    }
    job = CreateJobObjectW(NULL, NULL);
    if (job && !AssignProcessToJobObject(job, process.hProcess)) {
        CloseHandle(job);
        job = NULL;
    }
    ResumeThread(process.hThread);
    CloseHandle(process.hThread);

    for (;;) {
        DWORD available = 0, count, wait;
        if (out.failed || client_lost((SOCKET)client->handle, &watch)) {
            lost = 1;
            break;
        }
        if (PeekNamedPipe(reader, NULL, 0, NULL, &available, NULL) && available) {
            if (available > sizeof(chunk)) available = (DWORD)sizeof(chunk);
            if (!ReadFile(reader, chunk, available, &count, NULL)) break;
            exec_stream(&out, chunk, count);
            continue;
        }
        wait = WaitForSingleObject(process.hProcess, 10);
        if (wait == WAIT_TIMEOUT) continue;
        /* The last write may have arrived while we waited for exit. */
        if (PeekNamedPipe(reader, NULL, 0, NULL, &available, NULL) && available) continue;
        if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(process.hProcess, &code)) code = 1;
        break;
    }
    if (lost) {
        if (job) TerminateJobObject(job, 1);
        else TerminateProcess(process.hProcess, 1);
    }
    if (job) CloseHandle(job);
    CloseHandle(process.hProcess);
    CloseHandle(reader);
    return lost ? -1 : exec_finish(&out, code, output);
}

/* What the listener passes to a new session process through a pipe. */
typedef struct {
    WSAPROTOCOL_INFOW socket;
    HANDLE ready;
    char password[COMMAND_MAX + 1];
} SessionStart;

/* Windows has no fork, so the listener starts asshd again with the same
 * arguments plus --session and shares the accepted socket with it. */
int host_session(Connection *listener, Connection *client, const char *password)
{
    static HANDLE job;
    static SessionStart start;
    SECURITY_ATTRIBUTES attr = {sizeof(attr), NULL, TRUE};
    STARTUPINFOW startup = {0};
    PROCESS_INFORMATION process;
    WCHAR program[PATH_CAP], *line;
    const WCHAR *typed = GetCommandLineW();
    HANDLE reader, writer, waits[2];
    size_t capacity = wcslen(typed) + 48;
    DWORD n;
    int ok = 0;
    (void)listener;
    if (!job) {
        /* Sessions end when the listener does, however it is stopped. */
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
        limits.BasicLimitInformation.LimitFlags =
            JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_BREAKAWAY_OK;
        job = CreateJobObjectW(NULL, NULL);
        if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation,
                                         &limits, sizeof(limits));
    }
    n = GetModuleFileNameW(NULL, program, PATH_CAP);
    if (!n || n >= PATH_CAP) return 0;
    start.ready = CreateEventW(&attr, TRUE, FALSE, NULL);
    if (!start.ready) return 0;
    line = malloc(capacity * sizeof(WCHAR));
    if (!line || !CreatePipe(&reader, &writer, &attr, sizeof(start))) {
        free(line);
        CloseHandle(start.ready);
        return 0;
    }
    swprintf(line, capacity, L"%ls --session %llu", typed,
             (unsigned long long)(uintptr_t)reader);
    startup.cb = sizeof(startup);
    /* The child inherits only the pipe's read end, the event and the
     * standard handles. Sockets and the write end are not inheritable. */
    if (SetHandleInformation(writer, HANDLE_FLAG_INHERIT, 0) &&
        CreateProcessW(program, line, NULL, NULL, TRUE, CREATE_SUSPENDED, NULL, NULL,
                       &startup, &process)) {
        if (job) AssignProcessToJobObject(job, process.hProcess);
        ResumeThread(process.hThread);
        strcpy(start.password, password);
        ok = !WSADuplicateSocketW((SOCKET)client->handle, process.dwProcessId,
                                  &start.socket) &&
             WriteFile(writer, &start, sizeof(start), &n, NULL) && n == sizeof(start);
        /* Keep our socket until the child has opened its own. */
        waits[0] = start.ready;
        waits[1] = process.hProcess;
        if (ok) ok = WaitForMultipleObjects(2, waits, FALSE, 10000) == WAIT_OBJECT_0;
        if (!ok) TerminateProcess(process.hProcess, 1);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    CloseHandle(start.ready);
    SecureZeroMemory(&start, sizeof(start));
    CloseHandle(reader);
    CloseHandle(writer);
    free(line);
    return ok;
}

int host_adopt(const char *handle, Connection *client, char *password)
{
    static SessionStart start;
    HANDLE reader = (HANDLE)(uintptr_t)strtoull(handle, NULL, 10);
    DWORD n = 0, used = 0;
    SOCKET s;
    while (used < sizeof(start) &&
           ReadFile(reader, (char *)&start + used, (DWORD)sizeof(start) - used, &n, NULL) && n)
        used += n;
    CloseHandle(reader);
    if (used != sizeof(start)) return 0;
    s = WSASocketW(FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO,
                   &start.socket, 0, WSA_FLAG_OVERLAPPED);
    if (s == INVALID_SOCKET || !SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0))
        return 0;
    client->handle = s;
    client->start = client->end = 0;
    client->encrypted = 0;
    start.password[COMMAND_MAX] = '\0';
    strcpy(password, start.password);
    SetEvent(start.ready);
    CloseHandle(start.ready);
    SecureZeroMemory(&start, sizeof(start));
    in_session_job = 1;
    return valid_line(password);
}

int host_chdir(const char *cwd, const char *arg, char *path)
{
    WCHAR base[PATH_CAP], typed[PATH_CAP], input[PATH_CAP];
    WCHAR joined[2 * PATH_CAP + 2], full[PATH_CAP];
    DWORD n, attr;
    if (!native_path(cwd, base) || !native_path(arg, typed)) return 0;
    n = ExpandEnvironmentStringsW(typed, input, PATH_CAP);
    if (!n || n > PATH_CAP) return 0;
    if (input[0] && input[1] == L':') {
        /* "C:" alone means that drive's root, as it does for the portable cd. */
        if (input[2] && input[2] != L'\\') return 0;
        wcscpy(joined, input);
        if (!input[2]) wcscat(joined, L"\\");
    } else if (input[0] == L'\\') {
        if (input[1] == L'\\') return 0; /* UNC and device paths */
        wmemcpy(joined, base, 2);
        wcscpy(joined + 2, input);
    } else {
        wcscpy(joined, base);
        if (joined[wcslen(joined) - 1] != L'\\') wcscat(joined, L"\\");
        wcscat(joined, input);
    }
    n = GetFullPathNameW(joined, PATH_CAP, full, NULL);
    if (n < 3 || n >= PATH_CAP || full[1] != L':' || full[2] != L'\\') return 0;
    attr = GetFileAttributesW(full);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    while (n > 3 && full[n - 1] == L'\\') full[--n] = L'\0';
    if (full[0] >= L'a' && full[0] <= L'z') full[0] = (WCHAR)(full[0] - L'a' + L'A');
    return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, full, -1,
                               path, PATH_CAP, NULL, NULL) && valid_line(path);
}

int host_os(char *output)
{
    typedef LONG (WINAPI *VersionCall)(OSVERSIONINFOEXW *);
    OSVERSIONINFOEXW info = {0};
    SYSTEM_INFO cpu;
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    /* GetVersionEx reports Windows 8 to a program without a matching
     * manifest. RtlGetVersion reports the installed version. */
    VersionCall get = ntdll ? (VersionCall)(void (*)(void))GetProcAddress(ntdll, "RtlGetVersion")
                            : NULL;
    const char *name = "Windows", *arch = "unknown";
    char number[48];
    info.dwOSVersionInfoSize = sizeof(info);
    if (!get || get(&info)) return 0;
    /* Windows 11 kept major version 10 and is told apart by its build. */
    if (info.wProductType != VER_NT_WORKSTATION) name = "Windows Server";
    else if (info.dwMajorVersion == 10)
        name = info.dwBuildNumber >= 22000 ? "Windows 11" : "Windows 10";
    GetNativeSystemInfo(&cpu);
    if (cpu.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64) arch = "x64";
    else if (cpu.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64) arch = "arm64";
    else if (cpu.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL) arch = "x86";
    snprintf(number, sizeof(number), "%lu.%lu.%lu", (unsigned long)info.dwMajorVersion,
             (unsigned long)info.dwMinorVersion, (unsigned long)info.dwBuildNumber);
    snprintf(output, OUTPUT_MAX + 1, OS_FORMAT, "windows", name, number, arch, "cmd.exe", "\\");
    return 1;
}
