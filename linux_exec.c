#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "assh.h"

static int failed(char *output)
{
    strcpy(output, "Cannot start the server's shell.");
    return 0;
}

/* /bin/sh gives the client pipes, redirection and quoting as if typed at the
 * server. The command has no terminal: input is empty and output is piped. */
int host_exec(Connection *client, const char *cwd, const char *command, char *output)
{
    ExecOutput out;
    struct pollfd fds[2];
    char chunk[4096];
    int pipefd[2], status = 0, lost = 0, reaped = 0;
    pid_t child;

    out.text = output;
    out.length = 0;
    out.truncated = 0;
    if (pipe2(pipefd, O_CLOEXEC)) return failed(output);
    child = fork();
    if (child < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return failed(output);
    }
    if (!child) {
        static const char message[] = "Cannot enter the session directory.\n";
        int input = open("/dev/null", O_RDONLY | O_CLOEXEC);
        /* A new session has no terminal to prompt on and one group to stop. */
        setsid();
        if (input < 0 || dup2(input, STDIN_FILENO) < 0 ||
            dup2(pipefd[1], STDOUT_FILENO) < 0 || dup2(pipefd[1], STDERR_FILENO) < 0)
            _exit(126);
        if (chdir(cwd)) {
            if (write(STDERR_FILENO, message, sizeof(message) - 1) < 0) _exit(126);
            _exit(126);
        }
        unsetenv("ASSH_PASSWORD");
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }
    close(pipefd[1]);

    fds[0].fd = pipefd[0];
    fds[0].events = POLLIN;
    fds[1].fd = (int)client->handle;
    fds[1].events = POLLIN;
    while (!reaped && !lost) {
        ssize_t n;
        /* Once the output closes, only the shell's exit remains. */
        if (poll(fds, 2, fds[0].fd < 0 ? 10 : -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        /* A waiting client sends nothing, so a readable socket has closed. */
        if (fds[1].fd >= 0 && fds[1].revents) {
            char probe;
            n = recv(fds[1].fd, &probe, 1, MSG_PEEK | MSG_DONTWAIT);
            if (n > 0) fds[1].fd = -1; /* An early next command hides a close. */
            else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
                lost = 1;
        }
        if (fds[0].fd >= 0 && fds[0].revents) {
            n = read(fds[0].fd, chunk, sizeof(chunk));
            if (n > 0) exec_collect(&out, chunk, (size_t)n);
            else if (n == 0 || errno != EINTR) fds[0].fd = -1;
        }
        if (fds[0].fd < 0 && !lost) {
            pid_t done = waitpid(child, &status, WNOHANG);
            if (done == child) reaped = 1;
            else if (done < 0 && errno != EINTR) lost = 1;
        }
    }
    close(pipefd[0]);
    if (!reaped) {
        kill(-child, SIGKILL);
        kill(child, SIGKILL);
        while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
        return -1;
    }
    return exec_finish(&out, WIFEXITED(status) ? (unsigned long)WEXITSTATUS(status)
                                               : 128UL + (unsigned long)WTERMSIG(status));
}

int host_chdir(const char *cwd, const char *arg, char *path)
{
    char joined[2 * PATH_CAP + 2], *real;
    const char *home = getenv("HOME");
    struct stat st;
    int n, ok;
    if (arg[0] == '~' && (!arg[1] || arg[1] == '/') && home && *home == '/')
        n = snprintf(joined, sizeof(joined), "%s%s", home, arg + 1);
    else if (*arg == '/')
        n = snprintf(joined, sizeof(joined), "%s", arg);
    else
        n = snprintf(joined, sizeof(joined), "%s/%s", cwd, arg);
    if (n < 0 || (size_t)n >= sizeof(joined)) return 0;
    /* The link-free result also suits the portable file commands. */
    real = realpath(joined, NULL);
    if (!real) return 0;
    ok = !stat(real, &st) && S_ISDIR(st.st_mode) && strlen(real) < PATH_CAP &&
         valid_line(real);
    if (ok) strcpy(path, real);
    free(real);
    return ok;
}
