/*
 * types/rtcall.c - The `runtime.<name>` call table (see types/rtcall.h).
 */

#include "types/rtcall.h"

#include <stddef.h>
#include <string.h>

static const rtcall_t rtcalls[] = {
    /* Ids are hashed into cached objects: append rows, never reorder them. */
    {"os_args", "xo_os_args", RTCALL_LIST, 0, {}},
    {"os_env", "xo_os_env", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"fs_read", "xo_fs_read", RTCALL_RES_STR, 2, {TYPE_STR, TYPE_I64}},
    {"fs_list", "xo_fs_list", RTCALL_RES_LIST, 1, {TYPE_STR}},
    {"fs_kind", "xo_fs_kind", RTCALL_I64, 1, {TYPE_STR}},
    {"io_read", "xo_io_read", RTCALL_RES_STR, 0, {}},
    {"io_write", "xo_io_write", RTCALL_UNIT, 4, {TYPE_I64, TYPE_STR, TYPE_I64, TYPE_I64}},
    {"io_is_tty", "xo_io_is_tty", RTCALL_I64, 1, {TYPE_I64}},
    {"str_find", "xo_str_find", RTCALL_I64, 3, {RTCALL_ARG_TEXT, RTCALL_ARG_TEXT, TYPE_I64}},
    {"str_find_byte", "xo_str_find_byte", RTCALL_I64, 3, {RTCALL_ARG_TEXT, TYPE_UI8, TYPE_I64}},
    {"str_count_byte", "xo_str_count_byte", RTCALL_I64, 4,
     {RTCALL_ARG_TEXT, TYPE_UI8, TYPE_I64, TYPE_I64}},
    {"fs_real", "xo_fs_real", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"regex_compile", "xo_regex_compile", RTCALL_RES_STR, 2, {TYPE_STR, TYPE_STR}},
    {"regex_names", "xo_regex_names", RTCALL_LIST, 1, {TYPE_STR}},
    {"regex_has", "xo_regex_has", RTCALL_I64, 3, {TYPE_STR, TYPE_STR, TYPE_I64}},
    {"regex_matches", "xo_regex_matches", RTCALL_INTS, 6,
     {TYPE_STR, TYPE_STR, TYPE_I64, TYPE_I64, TYPE_I64, TYPE_I64}},
    {"regex_lines", "xo_regex_lines", RTCALL_INTS, 5,
     {TYPE_STR, TYPE_STR, TYPE_I64, TYPE_I64, TYPE_I64}},
    {"os_run", "xo_os_run", RTCALL_RES_STR, 2, {TYPE_STR, TYPE_STR}},
    {"fs_stat", "xo_fs_stat", RTCALL_INTS, 1, {TYPE_STR}},
    {"str_cut", "xo_str_cut", RTCALL_TEXT, 3, {RTCALL_ARG_TEXT, TYPE_I64, TYPE_I64}},
    {"str_decode", "xo_str_decode", RTCALL_RES_STR, 2, {TYPE_STR, TYPE_STR}},
    {"now_ns", "xo_time_ns", RTCALL_I64, 0, {}},
    {"str_of_byte", "xo_str_of_byte", RTCALL_RES_STR, 1, {TYPE_UI8}},
    {"fs_map", "xo_fs_map", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"io_read_lines", "xo_io_read_lines", RTCALL_RES_STR, 0, {}},
    {"io_hold", "xo_io_hold", RTCALL_UNIT, 0, {}},
    {"io_held", "xo_io_held", RTCALL_LIST, 0, {}},
    {"str_find_last_byte", "xo_str_find_last_byte", RTCALL_I64, 3, {RTCALL_ARG_TEXT, TYPE_UI8, TYPE_I64}},
    {"os_limit_threads", "xo_os_limit_threads", RTCALL_UNIT, 1, {TYPE_I64}},
    {"fs_write", "xo_fs_write", RTCALL_RES_UNIT, 2, {TYPE_STR, TYPE_STR}},
    {"fs_append", "xo_fs_append", RTCALL_RES_UNIT, 2, {TYPE_STR, TYPE_STR}},
    {"fs_make_dir", "xo_fs_make_dir", RTCALL_RES_UNIT, 1, {TYPE_STR}},
    {"fs_rename", "xo_fs_rename", RTCALL_RES_UNIT, 2, {TYPE_STR, TYPE_STR}},
    {"fs_copy", "xo_fs_copy", RTCALL_RES_UNIT, 2, {TYPE_STR, TYPE_STR}},
    {"fs_remove", "xo_fs_remove", RTCALL_RES_UNIT, 1, {TYPE_STR}},
    {"fs_remove_all", "xo_fs_remove_all", RTCALL_RES_UNIT, 1, {TYPE_STR}},
    {"json_parse", "xo_json_parse", RTCALL_RES_INTS, 1, {TYPE_STR}},
    {"json_end", "xo_json_end", RTCALL_I64, 2, {TYPE_STR, TYPE_I64}},
    {"json_unescape", "xo_json_unescape", RTCALL_RES_STR, 3, {TYPE_STR, TYPE_I64, TYPE_I64}},
    {"json_find", "xo_json_find", RTCALL_I64, 4, {TYPE_STR, RTCALL_ARG_INTS, TYPE_I64, TYPE_STR}},
    {"json_element", "xo_json_element", RTCALL_I64, 3, {RTCALL_ARG_INTS, TYPE_I64, TYPE_I64}},
    {"json_whole", "xo_json_whole", RTCALL_INTS, 3, {TYPE_STR, TYPE_I64, TYPE_I64}},
    {"json_indent", "xo_json_indent", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"net_connect", "xo_net_connect", RTCALL_RES_STR, 2, {TYPE_STR, TYPE_DURATION}},
    {"net_listen", "xo_net_listen", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"net_accept", "xo_net_accept", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"net_read", "xo_net_read", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"net_read_line", "xo_net_read_line", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"net_write", "xo_net_write", RTCALL_RES_UNIT, 2, {TYPE_STR, TYPE_STR}},
    {"net_address", "xo_net_address", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"net_timeout", "xo_net_timeout", RTCALL_UNIT, 2, {TYPE_STR, TYPE_DURATION}},
    {"net_close", "xo_net_close", RTCALL_UNIT, 1, {TYPE_STR}},
    {"net_share", "xo_net_share", RTCALL_UNIT, 0, {}},
    {"http_send", "xo_http_send", RTCALL_RES_STR, 5,
     {TYPE_STR, TYPE_STR, TYPE_STR, TYPE_STR, TYPE_DURATION}},
    {"http_add_header", "xo_http_add_header", RTCALL_RES_STR, 3, {TYPE_STR, TYPE_STR, TYPE_STR}},
    {"http_add_query", "xo_http_add_query", RTCALL_RES_STR, 3, {TYPE_STR, TYPE_STR, TYPE_STR}},
    {"http_header", "xo_http_header", RTCALL_RES_STR, 2, {TYPE_STR, TYPE_STR}},
    {"http_status", "xo_http_status", RTCALL_I64, 1, {TYPE_STR}},
    {"http_body_end", "xo_http_body_end", RTCALL_I64, 1, {TYPE_STR}},
    {"http_listen", "xo_http_listen", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"http_threads", "xo_http_threads", RTCALL_I64, 0, {}},
    {"http_next", "xo_http_next", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"http_part_end", "xo_http_part_end", RTCALL_I64, 2, {TYPE_STR, TYPE_I64}},
    {"http_query", "xo_http_query", RTCALL_RES_STR, 2, {TYPE_STR, TYPE_STR}},
    {"http_answer", "xo_http_answer", RTCALL_UNIT, 4, {TYPE_STR, TYPE_I64, TYPE_STR, TYPE_STR}},
    {"c_text", "xo_c_text", RTCALL_OPT_STR, 1, {RTCALL_ARG_PTR}},
    {"c_bytes", "xo_c_bytes", RTCALL_BYTES, 2, {RTCALL_ARG_PTR, TYPE_I64}},
    {"str_at", "xo_str_at", RTCALL_I64, 3, {RTCALL_ARG_TEXT, RTCALL_ARG_TEXT, TYPE_I64}},
    {"str_split", "xo_str_split", RTCALL_TEXTS, 2, {RTCALL_ARG_TEXT, RTCALL_ARG_TEXT}},
    {"str_replace", "xo_str_replace", RTCALL_TEXT, 3,
     {RTCALL_ARG_TEXT, RTCALL_ARG_TEXT, RTCALL_ARG_TEXT}},
};

static constexpr uint32_t NRTCALLS = sizeof rtcalls / sizeof rtcalls[0];

uint32_t rtcall_find(str_t name) {
    for (uint32_t i = 0; i < NRTCALLS; i++) {
        if (str_eq_cstr(name, rtcalls[i].name)) {
            return i;
        }
    }
    return RTCALL_NONE;
}

const rtcall_t *rtcall_get(uint32_t id) {
    return id < NRTCALLS ? &rtcalls[id] : nullptr;
}

bool rtcall_is_pure(const rtcall_t *call) {
    return strcmp(call->name, "str_find") == 0 || strcmp(call->name, "str_at") == 0 ||
           strcmp(call->name, "str_cut") == 0 || strcmp(call->name, "str_split") == 0 ||
           strcmp(call->name, "str_replace") == 0;
}

bool rtcall_shares_files(const rtcall_t *call) {
    return strncmp(call->symbol, "xo_net_", 7) == 0 || strncmp(call->symbol, "xo_http_", 8) == 0;
}

type_id_t rtcall_arg_type(type_table_t *types, const rtcall_t *call, uint32_t i) {
    return call->args[i] == RTCALL_ARG_INTS ? type_list(types, TYPE_I64) : call->args[i];
}

type_id_t rtcall_type(type_table_t *types, const rtcall_t *call) {
    type_id_t ok = TYPE_STR;
    switch (call->ret) {
    case RTCALL_UNIT:
        return TYPE_UNIT;
    case RTCALL_I64:
        return TYPE_I64;
    case RTCALL_LIST:
    case RTCALL_TEXTS: /* unless the argument is bytes */
        return type_list(types, TYPE_STR);
    case RTCALL_INTS:
        return type_list(types, TYPE_I64);
    case RTCALL_RES_LIST:
        ok = type_list(types, TYPE_STR);
        break;
    case RTCALL_RES_INTS:
        ok = type_list(types, TYPE_I64);
        break;
    case RTCALL_RES_UNIT:
        ok = TYPE_UNIT;
        break;
    case RTCALL_OPT_STR:
        return type_option(types, TYPE_STR);
    case RTCALL_BYTES:
        return TYPE_BYTES;
    case RTCALL_TEXT: /* unless the argument is bytes */
        return TYPE_STR;
    case RTCALL_RES_STR:
        break;
    }
    return ok == TYPE_NONE ? TYPE_NONE : type_result(types, ok, TYPE_STR);
}

bool rtcall_returns(const type_table_t *types, const rtcall_t *call, type_id_t type) {
    if (call->ret == RTCALL_UNIT || call->ret == RTCALL_I64) {
        return type == (call->ret == RTCALL_UNIT ? TYPE_UNIT : TYPE_I64);
    }
    if (call->ret == RTCALL_TEXT) {
        return type_is_str_like(type);
    }
    if (call->ret == RTCALL_TEXTS) {
        return type_is_list(types, type) && type_is_str_like(type_list_elem(types, type));
    }
    if (call->ret == RTCALL_BYTES || call->ret == RTCALL_OPT_STR) {
        return type == (call->ret == RTCALL_BYTES ? TYPE_BYTES : type_find_option(types, TYPE_STR));
    }
    if (call->ret != RTCALL_LIST && call->ret != RTCALL_INTS) {
        const result_sig_t *rs = type_result_sig(types, type);
        if (rs == nullptr || rs->err != TYPE_STR) {
            return false;
        }
        type = rs->ok;
        if (call->ret == RTCALL_RES_STR || call->ret == RTCALL_RES_UNIT) {
            return type == (call->ret == RTCALL_RES_STR ? TYPE_STR : TYPE_UNIT);
        }
    }
    bool ints = call->ret == RTCALL_INTS || call->ret == RTCALL_RES_INTS;
    return type_is_list(types, type) &&
           type_list_elem(types, type) == (ints ? TYPE_I64 : TYPE_STR);
}
