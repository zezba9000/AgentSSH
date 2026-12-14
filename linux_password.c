#define _POSIX_C_SOURCE 200809L
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

#include "assh.h"

static volatile sig_atomic_t interrupted;

static void interrupt_prompt(int sig)
{
    interrupted = sig;
}

static int prompt_password(const char *prompt, char *password)
{
    static const int signals[] = {SIGINT, SIGQUIT, SIGTERM, SIGHUP, SIGTSTP};
    struct sigaction action = {0}, saved[sizeof(signals) / sizeof(signals[0])];
    struct termios original, hidden;
    size_t i = 0;
    ssize_t n = -1;
    if (tcgetattr(STDIN_FILENO, &original)) return 0;
    hidden = original;
    hidden.c_lflag |= ICANON;
    hidden.c_lflag &= ~(ECHO | ECHONL);

    /* Interrupt read() on Ctrl+C, then restore echo before re-raising. */
    interrupted = 0;
    action.sa_handler = interrupt_prompt;
    sigemptyset(&action.sa_mask);
    for (; i < sizeof(signals) / sizeof(signals[0]); ++i) {
        if (sigaction(signals[i], &action, &saved[i])) goto restore;
    }
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &hidden)) goto restore;
    fputs(prompt, stderr);
    fflush(stderr);
    if (!interrupted) n = read(STDIN_FILENO, password, COMMAND_MAX + 1);
    if (tcsetattr(STDIN_FILENO, TCSANOW, &original)) n = -1;
    fputc('\n', stderr);
restore:
    while (i) {
        --i;
        sigaction(signals[i], &saved[i], NULL);
    }
    if (interrupted) {
        raise(interrupted);
        return 0;
    }
    if (n < 2 || password[n - 1] != '\n') return 0;
    password[n - 1] = '\0';
    return valid_text(password, (size_t)n - 1, 0);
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
    crypto_wipe(password, sizeof(password));
    fputs("A nonempty password is required. Set ASSH_PASSWORD for noninteractive use.\n",
          stderr);
    return NULL;
}
