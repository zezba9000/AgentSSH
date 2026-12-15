#include "assh.h"

#include <string.h>
#include <time.h>

static const char help[] =
    "help             Show this list\n"
    "status           Show protocol and capabilities\n"
    "shell            Show the portable shell greeting\n"
    "exec COMMAND     Run one portable command\n"
    "echo [TEXT]      Return text\n"
    "date             Show UTC time\n"
    "dotnet --info    Show the server's .NET installation\n"
    "gcc --version    Show the server's GCC version\n"
    "pwd              Show the session directory\n"
    "cd [PATH]        Change directory (.. for parent, / for root)\n"
    "ls [PATH]        List a directory\n"
    "cat PATH         Read a UTF-8 text file\n"
    "pull REMOTE [LOCAL]  Download to a new file on the client\n"
    "push LOCAL [REMOTE]  Upload to a new file on the server\n"
    "Quote paths with spaces for pull and push.";

static int error_reply(char *output, const char *message)
{
    strcpy(output, message);
    return 0;
}

static int report(enum Diagnostic tool, char *output)
{
    size_t length = 0;
    enum DiagnosticResult result = diagnostic(tool, output, &length);
    if (result == DIAG_MISSING)
        return error_reply(output, tool == DOTNET_INFO ? "dotnet not found on the server's PATH."
                                                       : "gcc not found on the server's PATH.");
    if (result == DIAG_TIMEOUT) return error_reply(output, "Server diagnostic timed out.");
    if (result == DIAG_TOO_LONG) return error_reply(output, "Diagnostic output exceeds 64 KiB.");
    if (!valid_text(output, length, 1))
        return error_reply(output, "Expected UTF-8 text from the server diagnostic.");
    while (length && (output[length - 1] == '\n' || output[length - 1] == '\r')) --length;
    if (!length) return error_reply(output, "Server diagnostic failed or produced no output.");
    output[length] = '\0';
    return result == DIAG_OK;
}

static const char *split_verb(const char *line, char *verb, size_t capacity)
{
    size_t n;
    while (*line == ' ') ++line;
    n = strcspn(line, " ");
    if (!n || n >= capacity) return NULL;
    memcpy(verb, line, n);
    verb[n] = '\0';
    line += n;
    while (*line == ' ') ++line;
    return line;
}

int execute(Session *session, const char *command, char *output)
{
    char verb[32], path[PATH_CAP];
    const char *arg = split_verb(command, verb, sizeof(verb));
    if (arg && !strcmp(verb, "exec")) arg = split_verb(arg, verb, sizeof(verb));
    if (!arg) return error_reply(output, "Expected a command. Try help.");

    if (!strcmp(verb, "echo")) {
        strcpy(output, arg);
    } else if (!strcmp(verb, "help") && !*arg) {
        strcpy(output, help);
    } else if (!strcmp(verb, "status") && !*arg) {
        strcpy(output, ASSH_VERSION " shell=portable encryption=");
        strcat(output, session->encrypted ? ENC_NAME : "none");
        strcat(output, " files=read-create transfers=pull,push");
    } else if (!strcmp(verb, "shell") && !*arg) {
        strcpy(output, "AgentSSH portable shell. Type help for commands, exit to leave.");
    } else if (!strcmp(verb, "dotnet")) {
        if (strcmp(arg, "--info")) return error_reply(output, "Usage: dotnet --info");
        return report(DOTNET_INFO, output);
    } else if (!strcmp(verb, "gcc")) {
        if (strcmp(arg, "--version")) return error_reply(output, "Usage: gcc --version");
        return report(GCC_VERSION, output);
    } else if (!strcmp(verb, "date") && !*arg) {
        time_t now = time(NULL);
        struct tm *utc = gmtime(&now);
        if (!utc || !strftime(output, OUTPUT_MAX + 1, "%Y-%m-%dT%H:%M:%SZ", utc))
            return error_reply(output, "Clock unavailable.");
    } else if (!strcmp(verb, "pwd") && !*arg) {
        strcpy(output, session->cwd);
    } else if (!strcmp(verb, "cd") || !strcmp(verb, "ls") || !strcmp(verb, "cat")) {
        if (!*arg && !strcmp(verb, "cat")) return error_reply(output, "Usage: cat PATH");
        if (!*arg && !strcmp(verb, "cd")) arg = "/";
        if (!fs_resolve(session->cwd, arg, path)) return error_reply(output, "Invalid path.");
        if (!strcmp(verb, "ls")) return fs_list(path, output);
        if (!strcmp(verb, "cat")) return fs_cat(path, output);
        if (!fs_directory(path)) return error_reply(output, "Directory unavailable.");
        strcpy(session->cwd, path);
        strcpy(output, path);
    } else {
        return error_reply(output, "Unsupported command or invalid arguments. "
                                   "AgentSSH is not an OS shell. Try help.");
    }
    return 1;
}
