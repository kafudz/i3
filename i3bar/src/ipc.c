/*
 * vim:ts=4:sw=4:expandtab
 *
 * i3bar - an xcb-based status- and ws-bar for i3
 * © 2010 Axel Wagner and contributors (see also: LICENSE)
 *
 * ipc.c: Communicating with i3
 *
 */
#include "common.h"

#include <errno.h>
#include <ev.h>
#include <i3/ipc.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <yajl/yajl_tree.h>
#ifdef I3_ASAN_ENABLED
#include <sanitizer/lsan_interface.h>
#endif

ev_io *i3_connection;

const char *sock_path;

typedef void (*handler_t)(const unsigned char *, size_t);

/*
 * Returns true when i3bar is configured to read workspace information from i3
 * via JSON over the i3 IPC interface, as opposed to reading workspace
 * information from the workspace_command via JSON over stdout.
 *
 */
static bool i3_provides_workspaces(void) {
    return !config.disable_ws && config.workspace_command == NULL;
}

/*
 * Returns whether the given JSON object has "success": true, logging the error
 * message otherwise.
 *
 */
static bool reply_succeeded(yajl_val object, const char *what) {
    const char *success_path[] = {"success", NULL};
    if (YAJL_IS_TRUE(yajl_tree_get(object, success_path, yajl_t_any))) {
        return true;
    }

    const char *error_path[] = {"error", NULL};
    yajl_val error = yajl_tree_get(object, error_path, yajl_t_string);
    ELOG("%s failed: %s\n", what, (error != NULL ? YAJL_GET_STRING(error) : "(no error message)"));
    return false;
}

/*
 * Called, when we get a reply to a command from i3. There is one result per
 * command. Failures are only logged, the bar keeps running.
 *
 */
static void got_command_reply(const unsigned char *reply, size_t size) {
    yajl_val root = yajl_tree_parse((const char *)reply, NULL, 0);
    if (!YAJL_IS_ARRAY(root)) {
        ELOG("Malformed command reply: %s\n", reply);
    } else {
        for (size_t i = 0; i < root->u.array.len; i++) {
            reply_succeeded(root->u.array.values[i], "Command");
        }
    }
    yajl_tree_free(root);
}

/*
 * Called, when we get a reply with workspaces data
 *
 */
static void got_workspace_reply(const unsigned char *reply, size_t size) {
    DLOG("Got workspace data!\n");
    parse_workspaces_json(reply, size);
    draw_bars(false);
}

/*
 * Called, when we get a reply for a subscription. Without the events the bar
 * goes stale, so a failure is reported.
 *
 */
static void got_subscribe_reply(const unsigned char *reply, size_t size) {
    yajl_val root = yajl_tree_parse((const char *)reply, NULL, 0);
    if (!YAJL_IS_OBJECT(root)) {
        ELOG("Malformed subscribe reply: %s\n", reply);
    } else {
        reply_succeeded(root, "Subscribing to events");
    }
    yajl_tree_free(root);
}

/*
 * Called, when we get a reply with outputs data
 *
 */
static void got_output_reply(const unsigned char *reply, size_t size) {
    DLOG("Parsing outputs JSON...\n");
    if (!parse_outputs_json(reply, size)) {
        return;
    }
    DLOG("Reconfiguring windows...\n");
    reconfig_windows(false);

    i3_output *o_walk;
    SLIST_FOREACH (o_walk, outputs, slist) {
        kick_tray_clients(o_walk);
    }

    if (i3_provides_workspaces()) {
        i3_send_msg(I3_IPC_MESSAGE_TYPE_GET_WORKSPACES, NULL);
    } else if (config.workspace_command) {
        /* Communication with the workspace child is one-way. Since we called
         * free_outputs() and free_workspaces() we have lost our workspace
         * information which will result in no workspace buttons. A
         * well-behaving client should be subscribed to output events as well
         * and re-send the output information to i3bar. Even in that case
         * though there is a race condition where the child can send the new
         * workspace information after the output change before i3bar receives
         * the output event from i3. For this reason, we re-parse the latest
         * received JSON. */
        repeat_last_ws_json();
    }

    draw_bars(false);
}

/*
 * Called when we get the configuration for our bar instance
 *
 */
static void got_bar_config(const unsigned char *reply, size_t size) {
    if (!config.bar_id) {
        DLOG("Received bar list \"%s\"\n", reply);
        parse_get_first_i3bar_config(reply, size);

        if (!config.bar_id) {
            ELOG("No bar configuration found, please configure a bar block in your i3 config file.\n");
            exit(EXIT_FAILURE);
        }

        LOG("Using first bar config: %s. Use --bar_id to manually select a different bar configuration.\n", config.bar_id);
        i3_send_msg(I3_IPC_MESSAGE_TYPE_GET_BAR_CONFIG, config.bar_id);
        return;
    }

    DLOG("Received bar config \"%s\"\n", reply);
    /* We initiate the main function by requesting infos about the outputs and
     * workspaces. Everything else (creating the bars, showing the right workspace-
     * buttons and more) is taken care of by the event-drivenness of the code */
    i3_send_msg(I3_IPC_MESSAGE_TYPE_GET_OUTPUTS, NULL);

    if (!parse_config_json(reply, size)) {
        /* There is no previous configuration to fall back to. */
        exit(EXIT_FAILURE);
    }

    /* Now we can actually use 'config', so let's subscribe to the appropriate
     * events and request the workspaces if necessary. */
    subscribe_events();
    if (i3_provides_workspaces()) {
        i3_send_msg(I3_IPC_MESSAGE_TYPE_GET_WORKSPACES, NULL);
    }

    /* Initialize the rest of XCB */
    init_xcb_late(config.fontname);

    /* Resolve color strings to colorpixels and save them, then free the strings. */
    init_colors(&(config.colors));

    start_child(config.command);
    start_ws_child(config.workspace_command);
}

/* Data structure to easily call the reply handlers later */
handler_t reply_handlers[] = {
    &got_command_reply,   /* I3_IPC_REPLY_TYPE_COMMAND */
    &got_workspace_reply, /* I3_IPC_REPLY_TYPE_WORKSPACES */
    &got_subscribe_reply, /* I3_IPC_REPLY_TYPE_SUBSCRIBE */
    &got_output_reply,    /* I3_IPC_REPLY_TYPE_OUTPUTS */
    NULL,                 /* I3_IPC_REPLY_TYPE_TREE */
    NULL,                 /* I3_IPC_REPLY_TYPE_MARKS */
    &got_bar_config,      /* I3_IPC_REPLY_TYPE_BAR_CONFIG */
    NULL,                 /* I3_IPC_REPLY_TYPE_VERSION */
    NULL,                 /* I3_IPC_REPLY_TYPE_BINDING_MODES */
    NULL,                 /* I3_IPC_REPLY_TYPE_CONFIG */
    NULL,                 /* I3_IPC_REPLY_TYPE_TICK */
    NULL,                 /* I3_IPC_REPLY_TYPE_SYNC */
};

/*
 * Called, when a workspace event arrives (i.e. the user changed the workspace)
 *
 */
static void got_workspace_event(const unsigned char *event, size_t size) {
    DLOG("Got workspace event!\n");
    i3_send_msg(I3_IPC_MESSAGE_TYPE_GET_WORKSPACES, NULL);
}

/*
 * Called, when an output event arrives (i.e. the screen configuration changed)
 *
 */
static void got_output_event(const unsigned char *event, size_t size) {
    DLOG("Got output event!\n");
    i3_send_msg(I3_IPC_MESSAGE_TYPE_GET_OUTPUTS, NULL);
}

/*
 * Called, when a mode event arrives (i3 changed binding mode).
 *
 */
static void got_mode_event(const unsigned char *event, size_t size) {
    DLOG("Got mode event!\n");
    parse_mode_json(event, size);
    draw_bars(false);
}

static bool strings_differ(char *a, char *b) {
    const bool a_null = (a == NULL);
    const bool b_null = (b == NULL);
    if (a_null != b_null) {
        return true;
    }
    if (a_null && b_null) {
        return false;
    }
    return strcmp(a, b) != 0;
}

/*
 * Called, when a barconfig_update event arrives (i.e. i3 changed the bar hidden_state or mode)
 *
 */
static void got_bar_config_update(const unsigned char *event, size_t size) {
    /* check whether this affect this bar instance by checking the bar_id */
    char *expected_id;
    sasprintf(&expected_id, "\"id\":\"%s\"", config.bar_id);
    const char *found_id = strstr((const char *)event, expected_id);
    FREE(expected_id);
    if (found_id == NULL) {
        return;
    }

    /* update the configuration with the received settings */
    DLOG("Received bar config update \"%s\"\n", event);

    char *old_command = (config.command != NULL ? sstrdup(config.command) : NULL);
    char *old_workspace_command = (config.workspace_command != NULL ? sstrdup(config.workspace_command) : NULL);
    bar_display_mode_t old_mode = config.hide_on_modifier;

    if (!parse_config_json(event, size)) {
        ELOG("Keeping the previous bar configuration\n");
        free(old_command);
        free(old_workspace_command);
        return;
    }

    /* reconfigure the bar based on the current outputs */
    i3_send_msg(I3_IPC_MESSAGE_TYPE_GET_OUTPUTS, NULL);

    if (old_mode != config.hide_on_modifier) {
        reconfig_windows(true);
    }

    /* update fonts and colors */
    init_xcb_late(config.fontname);
    init_colors(&(config.colors));

    /* restart status command process */
    if (!status_child_is_alive() || strings_differ(old_command, config.command)) {
        kill_child();
        clear_statusline(&statusline_head, true);
        /* Drop partially parsed blocks from the buffer as well (the buffer
         * exclusively owns its blocks, see stdin_end_array()). */
        clear_statusline(&statusline_buffer, true);
        start_child(config.command);
    }
    free(old_command);

    /* restart workspace command process */
    if (!ws_child_is_alive() || strings_differ(old_workspace_command, config.workspace_command)) {
        free_workspaces();
        kill_ws_child();
        start_ws_child(config.workspace_command);
    }
    free(old_workspace_command);

    draw_bars(false);
}

/* Data structure to easily call the event handlers later */
handler_t event_handlers[] = {
    &got_workspace_event,
    &got_output_event,
    &got_mode_event,
    NULL,
    &got_bar_config_update,
};

#define IPC_HEADER_SIZE (sizeof(I3_IPC_MAGIC) - 1 + 2 * sizeof(uint32_t))

/* The message which is currently being received. */
static struct {
    uint8_t header[IPC_HEADER_SIZE];
    size_t header_read;
    uint32_t size;
    uint32_t type;
    unsigned char *payload;
    size_t payload_read;
} frame;

/*
 * Reads whatever is available without waiting, so that i3bar stays responsive
 * while a message is incomplete. The socket itself stays blocking for writes.
 * Returns true once a whole message has arrived.
 *
 */
static bool read_frame(int fd) {
    while (true) {
        const bool in_header = (frame.header_read < IPC_HEADER_SIZE);
        if (!in_header && frame.payload_read == frame.size) {
            return true;
        }

        void *target = (in_header ? (void *)(frame.header + frame.header_read)
                                  : (void *)(frame.payload + frame.payload_read));
        const size_t wanted = (in_header ? IPC_HEADER_SIZE - frame.header_read
                                         : frame.size - frame.payload_read);
        const ssize_t n = recv(fd, target, wanted, MSG_DONTWAIT);
        if (n == -1) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return false;
            }
            ELOG("read() failed: %s\n", strerror(errno));
            exit(EXIT_FAILURE);
        }
        if (n == 0) {
            if (frame.header_read > 0 && (in_header || frame.size > 0)) {
                ELOG("i3 closed the connection in the middle of a message\n");
                exit(EXIT_FAILURE);
            }
            /* EOF received. Since i3 will restart i3bar instances as appropriate,
             * we exit here. */
            DLOG("EOF received, exiting...\n");
            clean_xcb();
#ifdef I3_ASAN_ENABLED
            __lsan_do_leak_check();
#endif
            exit(EXIT_SUCCESS);
        }

        if (!in_header) {
            frame.payload_read += n;
            continue;
        }

        frame.header_read += n;
        if (frame.header_read < IPC_HEADER_SIZE) {
            continue;
        }

        const size_t magic_size = strlen(I3_IPC_MAGIC);
        if (memcmp(frame.header, I3_IPC_MAGIC, magic_size) != 0) {
            ELOG("Wrong magic code: %.*s\n Expected: %s\n",
                 (int)magic_size, (char *)frame.header, I3_IPC_MAGIC);
            exit(EXIT_FAILURE);
        }
        memcpy(&(frame.size), frame.header + magic_size, sizeof(uint32_t));
        memcpy(&(frame.type), frame.header + magic_size + sizeof(uint32_t), sizeof(uint32_t));
        if (frame.size > I3_IPC_MAX_REPLY_SIZE) {
            ELOG("IPC message of %" PRIu32 " bytes exceeds the limit\n", frame.size);
            exit(EXIT_FAILURE);
        }
        /* One more byte for the terminating NUL which the handlers expect. */
        frame.payload = smalloc((size_t)frame.size + 1);
    }
}

/*
 * Called, when we get a message from i3. Handles at most one message per call.
 *
 */
static void got_data(struct ev_loop *loop, ev_io *watcher, int events) {
    DLOG("Got data!\n");
    if (!read_frame(watcher->fd)) {
        return;
    }

    const uint32_t size = frame.size;
    uint32_t type = frame.type;
    unsigned char *buffer = frame.payload;
    buffer[size] = '\0';
    frame.header_read = 0;
    frame.payload_read = 0;
    frame.payload = NULL;

    /* And call the callback (indexed by the type) */
    if (type & (1UL << 31)) {
        type ^= 1UL << 31;
        /* We cannot blindly index the array: a type we do not know (e.g.
         * from a newer i3) would read past the array and call a garbage
         * pointer. */
        if (type < sizeof(event_handlers) / sizeof(event_handlers[0]) &&
            event_handlers[type] != NULL) {
            event_handlers[type](buffer, size);
        } else {
            DLOG("Received unknown event type %d, ignoring it\n", type);
        }
    } else {
        if (type < sizeof(reply_handlers) / sizeof(reply_handlers[0]) &&
            reply_handlers[type]) {
            reply_handlers[type](buffer, size);
        } else {
            DLOG("Received unknown reply type %d, ignoring it\n", type);
        }
    }

    FREE(buffer);
}

/*
 * Sends a message to i3.
 * type must be a valid I3_IPC_MESSAGE_TYPE (see i3/ipc.h for further information)
 *
 */
int i3_send_msg(uint32_t type, const char *payload) {
    uint32_t len = 0;
    if (payload != NULL) {
        len = strlen(payload);
    }

    /* We are a wellbehaved client and send a proper header first */
    uint32_t to_write = strlen(I3_IPC_MAGIC) + sizeof(uint32_t) * 2 + len;
    /* TODO: I'm not entirely sure if this buffer really has to contain more
     * than the pure header (why not just write() the payload from *payload?),
     * but we leave it for now */
    char *buffer = smalloc(to_write);
    char *walk = buffer;

    memcpy(buffer, I3_IPC_MAGIC, strlen(I3_IPC_MAGIC));
    walk += strlen(I3_IPC_MAGIC);
    memcpy(walk, &len, sizeof(uint32_t));
    walk += sizeof(uint32_t);
    memcpy(walk, &type, sizeof(uint32_t));
    walk += sizeof(uint32_t);

    if (payload != NULL) {
        memcpy(walk, payload, len);
    }

    swrite(i3_connection->fd, buffer, to_write);

    FREE(buffer);

    return 1;
}

/*
 * Initiate a connection to i3.
 * socket_path must be a valid path to the ipc_socket of i3
 *
 */
void init_connection(const char *socket_path) {
    sock_path = socket_path;
    int sockfd = ipc_connect(socket_path);
    i3_connection = smalloc(sizeof(ev_io));
    ev_io_init(i3_connection, &got_data, sockfd, EV_READ);
    ev_io_start(main_loop, i3_connection);
}

/*
 * Destroy the connection to i3.
 */
void destroy_connection(void) {
    close(i3_connection->fd);
    ev_io_stop(main_loop, i3_connection);
    FREE(frame.payload);
    frame.header_read = 0;
    frame.payload_read = 0;
}

/*
 * Subscribe to all the i3-events, we need
 *
 */
void subscribe_events(void) {
    if (i3_provides_workspaces()) {
        i3_send_msg(I3_IPC_MESSAGE_TYPE_SUBSCRIBE, "[ \"workspace\", \"output\", \"mode\", \"barconfig_update\" ]");
    } else {
        i3_send_msg(I3_IPC_MESSAGE_TYPE_SUBSCRIBE, "[ \"output\", \"mode\", \"barconfig_update\" ]");
    }
}
