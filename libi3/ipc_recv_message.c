/*
 * vim:ts=4:sw=4:expandtab
 *
 * i3 - an improved tiling window manager
 * © 2009 Michael Stapelberg and contributors (see also: LICENSE)
 *
 */
#include "libi3.h"

#include <errno.h>
#include <i3/ipc.h>
#include <inttypes.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Sleeps until a non-blocking socket has data again. */
static bool wait_readable(int sockfd) {
    struct pollfd pfd = {.fd = sockfd, .events = POLLIN};
    return poll(&pfd, 1, -1) != -1 || errno == EINTR;
}

/*
 * Reads a message from the given socket file descriptor and stores its length
 * (reply_length) as well as a pointer to its contents (reply).
 *
 * Returns -1 when read() fails, errno will remain.
 * Returns -2 on EOF.
 * Returns -3 when the IPC protocol is violated (invalid magic, unexpected
 * message type, EOF instead of a message). Additionally, the error will be
 * printed to stderr.
 * Returns 0 on success.
 *
 */
int ipc_recv_message(int sockfd, uint32_t *message_type,
                     uint32_t *reply_length, uint8_t **reply) {
    /* Defined values for every failure. */
    *reply = NULL;
    *reply_length = 0;

    /* Read the message header first */
    const uint32_t to_read = strlen(I3_IPC_MAGIC) + sizeof(uint32_t) + sizeof(uint32_t);
    char msg[to_read];
    char *walk = msg;

    uint32_t read_bytes = 0;
    while (read_bytes < to_read) {
        int n = read(sockfd, msg + read_bytes, to_read - read_bytes);
        if (n == -1) {
            if (errno == EINTR || ((errno == EAGAIN || errno == EWOULDBLOCK) && wait_readable(sockfd))) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            if (read_bytes == 0) {
                return -2;
            } else {
                ELOG("IPC: unexpected EOF while reading header, got %" PRIu32 " bytes, want %" PRIu32 " bytes\n",
                     read_bytes, to_read);
                return -3;
            }
        }

        read_bytes += n;
    }

    if (memcmp(walk, I3_IPC_MAGIC, strlen(I3_IPC_MAGIC)) != 0) {
        ELOG("IPC: invalid magic in header, got \"%.*s\", want \"%s\"\n",
             (int)strlen(I3_IPC_MAGIC), walk, I3_IPC_MAGIC);
        return -3;
    }

    walk += strlen(I3_IPC_MAGIC);
    uint32_t length;
    memcpy(&length, walk, sizeof(uint32_t));
    walk += sizeof(uint32_t);
    if (message_type != NULL) {
        memcpy(message_type, walk, sizeof(uint32_t));
    }

    if (length > I3_IPC_MAX_REPLY_SIZE) {
        ELOG("IPC: message of %" PRIu32 " bytes exceeds the limit\n", length);
        return -3;
    }

    *reply = smalloc(length);

    read_bytes = 0;
    while (read_bytes < length) {
        const int n = read(sockfd, *reply + read_bytes, length - read_bytes);
        if (n == -1) {
            if (errno == EINTR || ((errno == EAGAIN || errno == EWOULDBLOCK) && wait_readable(sockfd))) {
                continue;
            }
            free(*reply);
            *reply = NULL;
            return -1;
        }
        if (n == 0) {
            ELOG("IPC: unexpected EOF while reading payload, got %" PRIu32 " bytes, want %" PRIu32 " bytes\n",
                 read_bytes, length);
            free(*reply);
            *reply = NULL;
            return -3;
        }

        read_bytes += n;
    }

    *reply_length = length;
    return 0;
}
