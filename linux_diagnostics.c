#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "assh.h"

static char dotnet[PATH_CAP], gcc[PATH_CAP];

/* Resolve only absolute PATH entries, before any client can upload files. */
static void locate(const char *name, char *path)
{
    const char *p = getenv("PATH");
    while (p && *p) {
        size_t n = strcspn(p, ":");
        if (*p == '/' && n + 1 + strlen(name) < PATH_CAP) {
            struct stat st;
            memcpy(path, p, n);
            path[n] = '/';
            strcpy(path + n + 1, name);
            if (!stat(path, &st) && S_ISREG(st.st_mode) && !access(path, X_OK)) return;
        }
        p += n;
        if (*p) ++p;
    }
    path[0] = '\0';
}

void init_diagnostics(void)
{
    locate("dotnet", dotnet);
    locate("gcc", gcc);
}

static int64_t milliseconds(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

enum DiagnosticResult diagnostic(enum Diagnostic tool, char *output, size_t *length)
{
    const char *path = tool == DOTNET_INFO ? dotnet : gcc;
    const char *option = tool == DOTNET_INFO ? "--info" : "--version";
    int pipefd[2], status;
    pid_t child;
    struct pollfd reader;
    int64_t deadline;
    enum DiagnosticResult result = DIAG_FAILED;
    if (!*path) return DIAG_MISSING;
    if (pipe(pipefd)) return DIAG_FAILED;
    child = fork();
    if (!child) {
        int input;
        close(pipefd[0]);
        input = open("/dev/null", O_RDONLY);
        if (input < 0 || dup2(input, STDIN_FILENO) < 0 ||
            dup2(pipefd[1], STDOUT_FILENO) < 0 || dup2(pipefd[1], STDERR_FILENO) < 0)
            _exit(126);
        if (input > STDERR_FILENO) close(input);
        if (pipefd[1] > STDERR_FILENO) close(pipefd[1]);
        /* Don't load project settings from a session or upload directory. */
        if (chdir("/") || unsetenv("ASSH_PASSWORD")) _exit(126);
        execl(path, path, option, (char *)NULL);
        perror(path);
        _exit(127);
    }
    close(pipefd[1]);
    if (child < 0) {
        close(pipefd[0]);
        return DIAG_FAILED;
    }
    reader.fd = pipefd[0];
    reader.events = POLLIN;
    deadline = milliseconds() + DIAG_TIMEOUT_MS;
    for (;;) {
        int remaining = (int)(deadline - milliseconds());
        int ready;
        ssize_t n;
        if (remaining <= 0) {
            result = DIAG_TIMEOUT;
            break;
        }
        if (reader.fd < 0) {
            /* A tool can close stdout and stderr before it exits. */
            pid_t done = waitpid(child, &status, WNOHANG);
            if (done == child)
                return WIFEXITED(status) && !WEXITSTATUS(status) ? DIAG_OK : DIAG_FAILED;
            if (done < 0 && errno != EINTR) return DIAG_FAILED;
            poll(NULL, 0, 10);
            continue;
        }
        ready = poll(&reader, 1, remaining);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0) break;
        if (!ready) continue;
        n = read(reader.fd, output + *length, OUTPUT_MAX + 1 - *length);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) break;
        if (!n) {
            close(reader.fd);
            reader.fd = -1;
            continue;
        }
        *length += (size_t)n;
        if (*length > OUTPUT_MAX) {
            result = DIAG_TOO_LONG;
            break;
        }
    }
    if (reader.fd >= 0) close(reader.fd);
    kill(child, SIGKILL);
    while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {}
    return result;
}
