/*
 * vim:ts=4:sw=4:expandtab
 *
 * i3bar - an xcb-based status- and ws-bar for i3
 * © 2010 Axel Wagner and contributors (see also: LICENSE)
 *
 * workspaces.c: Maintaining the workspace lists
 *
 */
#include "common.h"

#include <stdlib.h>
#include <string.h>

#include <yajl/yajl_parse.h>

/* A datatype to pass through the callbacks to save the state */
struct workspaces_json_params {
    struct ws_head *workspaces;
    i3_ws *workspaces_walk;
    char *cur_key;
    bool need_output;
    bool parsing_rect;
};

/*
 * Parse a boolean value (visible, focused, urgent)
 */
static int workspaces_boolean_cb(void *params_, const int val) {
    struct workspaces_json_params *params = params_;

    if (!strcmp(params->cur_key, "visible")) {
        params->workspaces_walk->visible = val;
        FREE(params->cur_key);
        return 1;
    }

    if (!strcmp(params->cur_key, "focused")) {
        params->workspaces_walk->focused = val;
        FREE(params->cur_key);
        return 1;
    }

    if (!strcmp(params->cur_key, "urgent")) {
        params->workspaces_walk->urgent = val;
        FREE(params->cur_key);
        return 1;
    }

    FREE(params->cur_key);
    return 0;
}

/*
 * Parse an integer (num or the rect)
 */
static int workspaces_integer_cb(void *params_, const long long val) {
    struct workspaces_json_params *params = params_;

    if (!strcmp(params->cur_key, "id")) {
        params->workspaces_walk->id = val;
        FREE(params->cur_key);
        return 1;
    }

    if (!strcmp(params->cur_key, "num")) {
        params->workspaces_walk->num = (int)val;
        FREE(params->cur_key);
        return 1;
    }

    /* rect is unused, so we don't bother to save it */
    if (!strcmp(params->cur_key, "x")) {
        FREE(params->cur_key);
        return 1;
    }

    if (!strcmp(params->cur_key, "y")) {
        FREE(params->cur_key);
        return 1;
    }

    if (!strcmp(params->cur_key, "width")) {
        FREE(params->cur_key);
        return 1;
    }

    if (!strcmp(params->cur_key, "height")) {
        FREE(params->cur_key);
        return 1;
    }

    FREE(params->cur_key);
    return 0;
}

/*
 * Parse a string (name, output)
 */
static int workspaces_string_cb(void *params_, const unsigned char *val, const size_t len) {
    struct workspaces_json_params *params = params_;

    if (!strcmp(params->cur_key, "name")) {
        const char *ws_name = (const char *)val;
        params->workspaces_walk->canonical_name = sstrndup(ws_name, len);

        if ((config.strip_ws_numbers || config.strip_ws_name) && params->workspaces_walk->num >= 0) {
            /* Special case: strip off the workspace number/name */
            /* IMPROVEMENT: Changed from 'static' to local stack variable for safety and cleanliness */
            char ws_num[32];

            snprintf(ws_num, sizeof(ws_num), "%d", params->workspaces_walk->num);

            /* Calculate the length of the number str in the name */
            size_t offset = strspn(ws_name, ws_num);

            /* Also strip off the conventional ws name delimiter */
            if (offset && ws_name[offset] == ':') {
                offset += 1;
            }

            if (config.strip_ws_numbers) {
                /* Offset may be equal to length, in which case display the number */
                params->workspaces_walk->name = offset < len
                                                    ? i3string_from_markup_with_length(ws_name + offset, len - offset)
                                                    : i3string_from_markup(ws_num);
            } else {
                params->workspaces_walk->name = i3string_from_markup(ws_num);
            }
        } else {
            /* Default case: just save the name */
            params->workspaces_walk->name = i3string_from_markup_with_length(ws_name, len);
        }

        /* Save its rendered width */
        params->workspaces_walk->name_width = predict_text_width(params->workspaces_walk->name);

        DLOG("Got workspace canonical: %s, name: '%s', name_width: %d, glyphs: %zu\n",
             params->workspaces_walk->canonical_name,
             i3string_as_utf8(params->workspaces_walk->name),
             params->workspaces_walk->name_width,
             i3string_get_num_glyphs(params->workspaces_walk->name));
             
        FREE(params->cur_key);
        return 1;
    }

    if (!strcmp(params->cur_key, "output")) {
        /* We add the ws to the TAILQ of the output it belongs to */
        char *output_name = NULL;
        sasprintf(&output_name, "%.*s", (int)len, val);

        i3_output *target = get_output_by_name(output_name);
        i3_ws *ws = params->workspaces_walk;
        
        if (target != NULL) {
            ws->output = target;
            TAILQ_INSERT_TAIL(ws->output->workspaces, ws, tailq);
        }

        params->need_output = false;
        FREE(output_name);
        FREE(params->cur_key);
        return 1;
    }

    return 0;
}

/*
 * We hit the start of a JSON map (rect or a new workspace)
 */
static int workspaces_start_map_cb(void *params_) {
    struct workspaces_json_params *params = params_;

    if (params->cur_key == NULL) {
        i3_ws *new_workspace = scalloc(1, sizeof(i3_ws));
        new_workspace->num = -1;

        params->workspaces_walk = new_workspace;
        params->need_output = true;
        params->parsing_rect = false;
    } else {
        params->parsing_rect = true;
    }

    return 1;
}

static int workspaces_end_map_cb(void *params_) {
    struct workspaces_json_params *params = params_;

    if (params->parsing_rect) {
        params->parsing_rect = false;
        return 1;
    }

    i3_ws *ws = params->workspaces_walk;
    if (!ws || ws->output) {
        return 1; /* workspace already assigned to output */
    }

    /* If we processed the output field but didn't find the output, the
     * workspace belongs to an output this bar instance doesn't manage. */
    if (!params->need_output) {
        I3STRING_FREE(ws->name);
        FREE(ws->canonical_name);
        FREE(params->workspaces_walk);
        return 1;
    }

    if (!ws->name || SLIST_EMPTY(outputs)) { /* Invalid state */
        I3STRING_FREE(ws->name);
        FREE(ws->canonical_name);
        FREE(params->workspaces_walk);
        return 1;
    }

    /* Handle no output case - fallback to primary */
    ws->output = get_output_by_name("primary");
    if (ws->output == NULL) {
        ws->output = SLIST_FIRST(outputs);
    }
    
    /* IMPROVEMENT: Defensive NULL check before TAILQ insertion */
    if (ws->output != NULL) {
        TAILQ_INSERT_TAIL(ws->output->workspaces, ws, tailq);
    } else {
        /* Critical fallback failure: clean up to prevent memory leaks or crashes */
        ELOG("Critical: No valid output found for workspace '%s'. Discarding.\n",
             ws->canonical_name ? ws->canonical_name : "unknown");
        I3STRING_FREE(ws->name);
        FREE(ws->canonical_name);
        FREE(params->workspaces_walk);
    }

    return 1;
}

/*
 * Parse a key.
 * Essentially we just save it in the parsing state
 */
static int workspaces_map_key_cb(void *params_, const unsigned char *keyVal, const size_t keyLen) {
    struct workspaces_json_params *params = params_;
    FREE(params->cur_key);
    sasprintf(&params->cur_key, "%.*s", (int)keyLen, keyVal);
    return 1;
}

/* A data structure to pass all these callbacks to yajl */
static yajl_callbacks workspaces_callbacks = {
    .yajl_boolean = workspaces_boolean_cb,
    .yajl_integer = workspaces_integer_cb,
    .yajl_string = workspaces_string_cb,
    .yajl_start_map = workspaces_start_map_cb,
    .yajl_end_map = workspaces_end_map_cb,
    .yajl_map_key = workspaces_map_key_cb,
};

/* Names are drawn into a bar, nobody needs more than this. */
#define WS_NAME_MAX 4096

/* Accepts the workspace_command protocol, a superset of i3’s reply. */
static bool valid_workspace(yajl_val ws) {
    if (!YAJL_IS_OBJECT(ws)) {
        return false;
    }
    bool has_name = false;
    for (size_t i = 0; i < ws->u.object.len; i++) {
        const char *key = ws->u.object.keys[i];
        yajl_val value = ws->u.object.values[i];
        bool valid;
        if (!strcmp(key, "name")) {
            const char *name = YAJL_GET_STRING(value);
            valid = has_name = (name != NULL && strlen(name) <= WS_NAME_MAX);
        } else if (YAJL_IS_NULL(value)) {
            valid = true;
        } else if (!strcmp(key, "id")) {
            valid = YAJL_IS_INTEGER(value);
        } else if (!strcmp(key, "num")) {
            valid = YAJL_IS_INTEGER(value) && YAJL_GET_INTEGER(value) >= INT32_MIN &&
                    YAJL_GET_INTEGER(value) <= INT32_MAX;
        } else if (!strcmp(key, "visible") || !strcmp(key, "focused") || !strcmp(key, "urgent")) {
            valid = YAJL_IS_TRUE(value) || YAJL_IS_FALSE(value);
        } else if (!strcmp(key, "output")) {
            valid = YAJL_IS_STRING(value);
        } else if (!strcmp(key, "rect")) {
            /* Unused, but the callbacks only know these keys. */
            valid = YAJL_IS_OBJECT(value);
            for (size_t j = 0; valid && j < value->u.object.len; j++) {
                const char *member = value->u.object.keys[j];
                valid = (!strcmp(member, "x") || !strcmp(member, "y") ||
                         !strcmp(member, "width") || !strcmp(member, "height")) &&
                        YAJL_IS_INTEGER(value->u.object.values[j]);
            }
        } else {
            valid = false;
        }
        if (!valid) {
            return false;
        }
    }
    return has_name;
}

static void workspaces_failed(const unsigned char *json) {
    ELOG("Invalid workspaces JSON: %.200s\n", (const char *)json);
    if (config.workspace_command) {
        /* Show the script’s author that something is wrong. */
        kill_ws_child();
        set_workspace_button_error("Could not parse workspace_command's JSON");
    }
}

/*
 * Parse the received JSON string. An invalid reply from i3 leaves the previous
 * workspaces in place.
 */
void parse_workspaces_json(const unsigned char *json, const size_t size) {
    yajl_val root = parse_json_document(json, size);
    bool valid = YAJL_IS_ARRAY(root);
    for (size_t i = 0; valid && i < root->u.array.len; i++) {
        valid = valid_workspace(root->u.array.values[i]);
    }
    yajl_tree_free(root);
    if (!valid) {
        workspaces_failed(json);
        return;
    }

    free_workspaces();

    struct workspaces_json_params params = {0};
    if (!run_json_callbacks(&workspaces_callbacks, &params, json, size)) {
        workspaces_failed(json);
    }
    FREE(params.cur_key);
}

/*
 * free() all workspace data structures. Does not free() the heads of the tailqueues.
 */
void free_workspaces(void) {
    if (outputs == NULL) {
        return;
    }

    i3_output *outputs_walk;
    SLIST_FOREACH (outputs_walk, outputs, slist) {
        if (outputs_walk->workspaces != NULL && !TAILQ_EMPTY(outputs_walk->workspaces)) {
            i3_ws *ws_walk;
            TAILQ_FOREACH (ws_walk, outputs_walk->workspaces, tailq) {
                I3STRING_FREE(ws_walk->name);
                FREE(ws_walk->canonical_name);
            }
            FREE_TAILQ(outputs_walk->workspaces, i3_ws);
        }
    }
}
