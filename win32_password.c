#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

#include "assh.h"

static int prompt_password(const char *prompt, char *password)
{
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    WCHAR line[COMMAND_MAX + 3];
    DWORD mode, count = 0;
    BOOL ok;
    int bytes = 0;
    /* Wake on Ctrl+C so we can restore console echo before returning. */
    CONSOLE_READCONSOLE_CONTROL control = {sizeof(control), 0, 1u << 3, 0};
    if (!GetConsoleMode(input, &mode) ||
        !SetConsoleMode(input, (mode | ENABLE_LINE_INPUT) &
                               ~(ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT))) return 0;
    fputs(prompt, stderr);
    fflush(stderr);
    ok = ReadConsoleW(input, line, COMMAND_MAX + 3, &count, &control);
    if (!SetConsoleMode(input, mode)) ok = FALSE;
    fputc('\n', stderr);
    /* Unprocessed console input can terminate a line with CR alone. */
    if (ok && count && (line[count - 1] == L'\r' || line[count - 1] == L'\n')) {
        if (line[count - 1] == L'\n') --count;
        if (count && line[count - 1] == L'\r') --count;
        if (count) bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, line,
                                              (int)count, password, COMMAND_MAX, NULL, NULL);
    }
    SecureZeroMemory(line, sizeof(line));
    password[bytes] = '\0';
    return bytes && valid_text(password, (size_t)bytes, 0);
}

const char *read_password(const char *prompt)
{
    static char password[COMMAND_MAX + 1];
    const char *env = getenv("ASSH_PASSWORD");
    if (env) {
        if (valid_line(env)) return env;
    } else if (prompt_password(prompt, password)) {
        return password;
    }
    fputs("A nonempty password is required. Set ASSH_PASSWORD for noninteractive use.\n",
          stderr);
    return NULL;
}
