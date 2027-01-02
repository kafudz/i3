/*
 * vim:ts=4:sw=4:expandtab
 *
 * i3bar - an xcb-based status- and ws-bar for i3
 * © 2010 Axel Wagner and contributors (see also: LICENSE)
 *
 * mode.c: Handle mode event and show current binding mode in the bar
 *
 */
#include "common.h"

#include <stdlib.h>
#include <string.h>

#include <yajl/yajl_parse.h>

/* A datatype to pass through the callbacks to save the state */
struct mode_json_params {
    char *cur_key;
    char *name;
    bool pango_markup;
    mode *mode;
    bool has_name;
};

/*
 * Parse a string (change)
 *
 */
static int mode_string_cb(void *params_, const unsigned char *val, size_t len) {
    struct mode_json_params *params = (struct mode_json_params *)params_;

    if (params->cur_key != NULL && !strcmp(params->cur_key, "change")) {
        /* The key might occur multiple times, free the previous value. */
        FREE(params->name);
        sasprintf(&(params->name), "%.*s", (int)len, val);
        params->has_name = true;
        FREE(params->cur_key);
        return 1;
    }

    FREE(params->cur_key);
    return 0;
}

/*
 * Parse a boolean.
 *
 */
static int mode_boolean_cb(void *params_, int val) {
    struct mode_json_params *params = (struct mode_json_params *)params_;

    if (params->cur_key != NULL && strcmp(params->cur_key, "pango_markup") == 0) {
        DLOG("Setting pango_markup to %d.\n", val);
        params->pango_markup = val;

        FREE(params->cur_key);
        return 1;
    }

    FREE(params->cur_key);
    return 0;
}

/*
 * Parse a key.
 *
 * Essentially we just save it in the parsing state
 *
 */
static int mode_map_key_cb(void *params_, const unsigned char *keyVal, size_t keyLen) {
    struct mode_json_params *params = (struct mode_json_params *)params_;
    FREE(params->cur_key);
    sasprintf(&(params->cur_key), "%.*s", (int)keyLen, keyVal);
    return 1;
}

static int mode_end_map_cb(void *params_) {
    struct mode_json_params *params = (struct mode_json_params *)params_;

    if (!params->has_name) {
        /* No "change" key in the event: switch back to the default mode
         * (no indicator), just like i3 does when leaving a binding mode. */
        I3STRING_FREE(params->mode->name);
        params->mode->name_width = 0;
        FREE(params->cur_key);
        return 1;
    }

    /* Save the name */
    I3STRING_FREE(params->mode->name);
    params->mode->name = i3string_from_utf8(params->name);
    i3string_set_markup(params->mode->name, params->pango_markup);
    /* Save its rendered width */
    params->mode->name_width = predict_text_width(params->mode->name);

    DLOG("Got mode change: %s\n", i3string_as_utf8(params->mode->name));
    FREE(params->cur_key);

    return 1;
}

/* A datastructure to pass all these callbacks to yajl */
static yajl_callbacks mode_callbacks = {
    .yajl_string = mode_string_cb,
    .yajl_boolean = mode_boolean_cb,
    .yajl_map_key = mode_map_key_cb,
    .yajl_end_map = mode_end_map_cb,
};

static bool valid_mode_event(const unsigned char *json, size_t size) {
    yajl_val root = parse_json_document(json, size);
    bool valid = YAJL_IS_OBJECT(root);
    for (size_t i = 0; valid && i < root->u.object.len; i++) {
        const char *key = root->u.object.keys[i];
        yajl_val value = root->u.object.values[i];
        if (!strcmp(key, "change")) {
            valid = YAJL_IS_STRING(value);
        } else if (!strcmp(key, "pango_markup")) {
            valid = YAJL_IS_TRUE(value) || YAJL_IS_FALSE(value);
        } else {
            valid = YAJL_IS_NULL(value) || YAJL_IS_INTEGER(value);
        }
    }
    yajl_tree_free(root);
    return valid;
}

/*
 * Parse the received JSON string
 *
 */
void parse_mode_json(const unsigned char *json, size_t size) {
    struct mode_json_params params;
    mode binding;
    memset(&params, '\0', sizeof(params));
    memset(&binding, '\0', sizeof(binding));
    params.mode = &binding;

    if (!valid_mode_event(json, size) || !run_json_callbacks(&mode_callbacks, &params, json, size)) {
        /* Rather than exiting on a malformed event, keep the current mode. */
        ELOG("Could not parse mode event!\n");
        I3STRING_FREE(binding.name);
        FREE(params.cur_key);
        FREE(params.name);
        return;
    }

    /* We don't want to indicate default binding mode */
    if (binding.name != NULL && strcmp("default", i3string_as_utf8(binding.name)) == 0) {
        I3STRING_FREE(binding.name);
        binding.name_width = 0;
    }

    /* Set the new binding mode */
    set_current_mode(&binding);

    FREE(params.cur_key);
    FREE(params.name);
}
