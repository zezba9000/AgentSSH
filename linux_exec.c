#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
#include <sys/event.h>
#include <sys/sysctl.h>
#else
#include <sys/prctl.h>
#endif
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include "lan.h"

static int failed(char *output)
{
    strcpy(output, "Cannot start the server's shell.");
    return 0;
}

/* /bin/sh gives the client pipes, redirection and quoting as if typed at the
 * server. The command has no terminal: input is empty and output is piped. */
int host_exec(Connection *client, const char *cwd, const char *command, char *output)
{
    ExecStream out;
    struct pollfd fds[2];
    char chunk[EXEC_CHUNK];
    int pipefd[2], status = 0, lost = 0, reaped = 0;
    pid_t child;

    out.client = client;
    out.held = 0;
    out.failed = 0;
    /* The listener ignores SIGCHLD. waitpid below needs the default. */
    signal(SIGCHLD, SIG_DFL);
#ifdef __APPLE__
    /* macOS has no pipe2. The shell must not keep the pipe open across exec. */
    if (pipe(pipefd)) return failed(output);
    if (fcntl(pipefd[0], F_SETFD, FD_CLOEXEC) || fcntl(pipefd[1], F_SETFD, FD_CLOEXEC)) {
        close(pipefd[0]);
        close(pipefd[1]);
        return failed(output);
    }
#else
    if (pipe2(pipefd, O_CLOEXEC)) return failed(output);
#endif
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
            if (n > 0) {
                exec_stream(&out, chunk, (size_t)n);
                if (out.failed) lost = 1;
            } else if (n == 0 || errno != EINTR) fds[0].fd = -1;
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
                                               : 128UL + (unsigned long)WTERMSIG(status),
                       output);
}

#ifdef __APPLE__
/* Sessions end when the listener does. Linux uses PR_SET_PDEATHSIG. macOS has
 * no equivalent, so a helper waits until the listener exits and then signals
 * this session. The helper also exits when the session does, and it must not
 * hold the client socket or the peer would not see a disconnect. */
static void watch_parent(int client_fd)
{
    pid_t parent = getppid(), self = getpid(), helper = fork();
    struct kevent change[2];
    int kq;
    if (helper != 0) return;
    if (client_fd >= 0) close(client_fd);
    if (parent <= 1) {
        kill(self, SIGTERM);
        _exit(0);
    }
    kq = kqueue();
    if (kq < 0) _exit(1);
    EV_SET(&change[0], (uintptr_t)parent, EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, NULL);
    EV_SET(&change[1], (uintptr_t)self, EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, NULL);
    if (kevent(kq, change, 2, NULL, 0, NULL) < 0 || getppid() == 1) {
        kill(self, SIGTERM);
        _exit(0);
    }
    for (;;) {
        struct kevent event;
        int n = kevent(kq, NULL, 0, &event, 1, NULL);
        if (n < 0 && errno == EINTR) continue;
        if (n > 0 && (pid_t)event.ident == parent) kill(self, SIGTERM);
        _exit(0);
    }
}
#endif

/* Like sshd, fork for each client. The child serves it and exits. */
int host_session(Connection *listener, Connection *client, const char *password)
{
    pid_t child;
    (void)password;
    /* Nobody waits for a finished session, so let the kernel reap it. */
    signal(SIGCHLD, SIG_IGN);
    child = fork();
    if (child < 0) return 0;
    if (child) return 1;
    close((int)listener->handle);
    lan_after_fork();
#ifdef __APPLE__
    watch_parent((int)client->handle);
#else
    (void)client;
    /* Sessions end when the listener does. */
    prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif
    return 2;
}

/* Only the Windows listener starts a separate session program. */
int host_adopt(const char *handle, Connection *client, char *password)
{
    (void)handle;
    (void)client;
    (void)password;
    return 0;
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

int host_os(char *output)
{
    struct utsname host;
    size_t n;
    if (uname(&host)) return 0;
#ifdef __APPLE__
    char version[256];
    size_t len = sizeof(version);
    version[0] = '\0';
    if (sysctlbyname("kern.osproductversion", version, &len, NULL, 0) || !version[0])
        snprintf(version, sizeof(version), "%s", host.release);
    n = (size_t)snprintf(output, OUTPUT_MAX + 1, OS_FORMAT, "macos", "macOS", version,
                         host.machine, "/bin/sh", "/");
#else
    char line[256], name[sizeof(line)];
    FILE *release = fopen("/etc/os-release", "r");
    snprintf(name, sizeof(name), "%s", host.sysname);
    /* A distribution names itself here, e.g. PRETTY_NAME="Debian GNU/Linux 13". */
    while (release && fgets(line, sizeof(line), release)) {
        char *value = line + 12;
        if (strncmp(line, "PRETTY_NAME=", 12)) continue;
        value[strcspn(value, "\r\n")] = '\0';
        n = strlen(value);
        if (n >= 2 && (*value == '"' || *value == '\'') && value[n - 1] == *value) {
            value[n - 1] = '\0';
            ++value;
        }
        if (*value) strcpy(name, value);
        break;
    }
    if (release) fclose(release);
    n = (size_t)snprintf(output, OUTPUT_MAX + 1, OS_FORMAT, "linux", name, host.release,
                         host.machine, "/bin/sh", "/");
#endif
    make_text(output, &n);
    return 1;
}
