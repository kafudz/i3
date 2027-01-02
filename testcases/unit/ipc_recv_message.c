/*
 * vim:ts=4:sw=4:expandtab
 *
 * Unit test for the blocking receive function in libi3. Run with "meson test".
 *
 */
#include "libi3.h"

#include <i3/ipc.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

/* libi3 expects its users to provide logging. */
void verboselog(char *fmt, ...) {
}

void errorlog(char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
}

bool get_debug_logging(void) __attribute__((const));
bool get_debug_logging(void) {
    return false;
}

void debuglog(char *fmt, ...) {
}

static int failures;

static void check(bool ok, const char *what) {
    printf("%s - %s\n", ok ? "ok" : "not ok", what);
    failures += !ok;
}

static void on_alarm(int sig) {
}

/* Sends data in pieces of the given size to a non-blocking reader. */
static int receive(const uint8_t *data, size_t size, size_t piece, uint8_t **reply, uint32_t *length) {
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        perror("socketpair");
        exit(EXIT_FAILURE);
    }
    const pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        for (size_t sent = 0; sent < size; sent += piece) {
            usleep(3000);
            const size_t n = (size - sent < piece ? size - sent : piece);
            if (send(fds[1], data + sent, n, 0) != (ssize_t)n) {
                _exit(1);
            }
        }
        _exit(0);
    }
    close(fds[1]);
    set_nonblock(fds[0]);
    uint32_t type;
    *reply = NULL;
    const int ret = ipc_recv_message(fds[0], &type, length, reply);
    close(fds[0]);
    waitpid(pid, NULL, 0);
    return ret;
}

int main(void) {
    uint8_t msg[14 + 5] = "i3-ipc";
    const uint32_t size = 5;
    memcpy(msg + 6, &size, sizeof(size));
    memset(msg + 10, 0, sizeof(uint32_t));
    memcpy(msg + 14, "hello", 5);

    uint8_t *reply;
    uint32_t length;

    /* Frequent signals interrupt poll() and read(). */
    struct sigaction action = {.sa_handler = on_alarm};
    sigaction(SIGALRM, &action, NULL);
    const struct itimerval timer = {.it_interval = {0, 1000}, .it_value = {0, 1000}};
    setitimer(ITIMER_REAL, &timer, NULL);

    check(receive(msg, sizeof(msg), 1, &reply, &length) == 0 && length == 5 && memcmp(reply, "hello", 5) == 0,
          "fragmented message on a non-blocking socket with signals");
    free(reply);

    const struct itimerval off = {{0, 0}, {0, 0}};
    setitimer(ITIMER_REAL, &off, NULL);

    check(receive(msg, 0, 1, &reply, &length) == -2, "EOF before a message");
    check(receive(msg, 9, 3, &reply, &length) == -3, "EOF inside the header");
    check(receive(msg, 16, 3, &reply, &length) == -3 && reply == NULL, "EOF inside the payload frees the buffer");

    uint8_t two[2 * 14] = "i3-ipc";
    memcpy(two + 14, "i3-ipc\0\0\0\0\7", 11);
    int fds[2];
    uint32_t type = 99;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0 || send(fds[1], two, sizeof(two), 0) != sizeof(two)) {
        return EXIT_FAILURE;
    }
    reply = NULL;
    check(ipc_recv_message(fds[0], &type, &length, &reply) == 0 && type == 0 && length == 0, "zero-length payload");
    free(reply);
    reply = NULL;
    check(ipc_recv_message(fds[0], &type, &length, &reply) == 0 && type == 7, "consecutive messages stay separate");
    free(reply);
    close(fds[0]);
    close(fds[1]);

    check(receive((const uint8_t *)"x3-ipc\0\0\0\0\0\0\0\0", 14, 14, &reply, &length) == -3, "invalid magic");

    length = 99;
    check(receive(msg, 16, 16, &reply, &length) == -3 && reply == NULL && length == 0, "outputs are cleared on failure");

    const uint32_t huge = UINT32_MAX;
    memcpy(msg + 6, &huge, sizeof(huge));
    check(receive(msg, 14, 14, &reply, &length) == -3 && reply == NULL, "oversized message is rejected");

    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
