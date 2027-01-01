/*
 * types/rtcall.c - The `runtime.<name>` call table (see types/rtcall.h).
 */

#include "types/rtcall.h"

#include <stddef.h>
#include <string.h>

static const rtcall_t rtcalls[] = {
    /* Ids are hashed into cached objects: append rows, never reorder them. */
    {"os_args", "axon_os_args", RTCALL_LIST, 0, {}},
    {"os_env", "axon_os_env", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"fs_read", "axon_fs_read", RTCALL_RES_STR, 2, {TYPE_STR, TYPE_I64}},
    {"fs_list", "axon_fs_list", RTCALL_RES_LIST, 1, {TYPE_STR}},
    {"fs_kind", "axon_fs_kind", RTCALL_I64, 1, {TYPE_STR}},
    {"io_read", "axon_io_read", RTCALL_RES_STR, 0, {}},
    {"io_write", "axon_io_write", RTCALL_UNIT, 4, {TYPE_I64, TYPE_STR, TYPE_I64, TYPE_I64}},
    {"io_is_tty", "axon_io_is_tty", RTCALL_I64, 1, {TYPE_I64}},
    {"str_find", "axon_str_find", RTCALL_I64, 3, {RTCALL_ARG_TEXT, RTCALL_ARG_TEXT, TYPE_I64}},
    {"str_find_byte", "axon_str_find_byte", RTCALL_I64, 3, {RTCALL_ARG_TEXT, TYPE_UI8, TYPE_I64}},
    {"str_count_byte", "axon_str_count_byte", RTCALL_I64, 4,
     {RTCALL_ARG_TEXT, TYPE_UI8, TYPE_I64, TYPE_I64}},
    {"fs_real", "axon_fs_real", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"regex_compile", "axon_regex_compile", RTCALL_RES_STR, 2, {TYPE_STR, TYPE_STR}},
    {"regex_names", "axon_regex_names", RTCALL_LIST, 1, {TYPE_STR}},
    {"regex_has", "axon_regex_has", RTCALL_I64, 3, {TYPE_STR, TYPE_STR, TYPE_I64}},
    {"regex_matches", "axon_regex_matches", RTCALL_INTS, 6,
     {TYPE_STR, TYPE_STR, TYPE_I64, TYPE_I64, TYPE_I64, TYPE_I64}},
    {"regex_lines", "axon_regex_lines", RTCALL_INTS, 5,
     {TYPE_STR, TYPE_STR, TYPE_I64, TYPE_I64, TYPE_I64}},
    {"os_run", "axon_os_run", RTCALL_RES_STR, 2, {TYPE_STR, TYPE_STR}},
    {"fs_stat", "axon_fs_stat", RTCALL_INTS, 1, {TYPE_STR}},
    {"str_cut", "axon_str_cut", RTCALL_TEXT, 3, {RTCALL_ARG_TEXT, TYPE_I64, TYPE_I64}},
    {"str_decode", "axon_str_decode", RTCALL_RES_STR, 2, {TYPE_STR, TYPE_STR}},
    {"now_ns", "axon_time_ns", RTCALL_I64, 0, {}},
    {"str_of_byte", "axon_str_of_byte", RTCALL_RES_STR, 1, {TYPE_UI8}},
    {"fs_map", "axon_fs_map", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"io_read_lines", "axon_io_read_lines", RTCALL_RES_STR, 0, {}},
    {"io_hold", "axon_io_hold", RTCALL_UNIT, 0, {}},
    {"io_held", "axon_io_held", RTCALL_LIST, 0, {}},
    {"str_find_last_byte", "axon_str_find_last_byte", RTCALL_I64, 3, {RTCALL_ARG_TEXT, TYPE_UI8, TYPE_I64}},
    {"os_limit_threads", "axon_os_limit_threads", RTCALL_UNIT, 1, {TYPE_I64}},
    {"fs_write", "axon_fs_write", RTCALL_RES_UNIT, 2, {TYPE_STR, TYPE_STR}},
    {"fs_append", "axon_fs_append", RTCALL_RES_UNIT, 2, {TYPE_STR, TYPE_STR}},
    {"fs_make_dir", "axon_fs_make_dir", RTCALL_RES_UNIT, 1, {TYPE_STR}},
    {"fs_rename", "axon_fs_rename", RTCALL_RES_UNIT, 2, {TYPE_STR, TYPE_STR}},
    {"fs_copy", "axon_fs_copy", RTCALL_RES_UNIT, 2, {TYPE_STR, TYPE_STR}},
    {"fs_remove", "axon_fs_remove", RTCALL_RES_UNIT, 1, {TYPE_STR}},
    {"fs_remove_all", "axon_fs_remove_all", RTCALL_RES_UNIT, 1, {TYPE_STR}},
    {"json_parse", "axon_json_parse", RTCALL_RES_INTS, 1, {TYPE_STR}},
    {"json_end", "axon_json_end", RTCALL_I64, 2, {TYPE_STR, TYPE_I64}},
    {"json_unescape", "axon_json_unescape", RTCALL_RES_STR, 3, {TYPE_STR, TYPE_I64, TYPE_I64}},
    {"json_find", "axon_json_find", RTCALL_I64, 4, {TYPE_STR, RTCALL_ARG_INTS, TYPE_I64, TYPE_STR}},
    {"json_element", "axon_json_element", RTCALL_I64, 3, {RTCALL_ARG_INTS, TYPE_I64, TYPE_I64}},
    {"json_whole", "axon_json_whole", RTCALL_INTS, 3, {TYPE_STR, TYPE_I64, TYPE_I64}},
    {"json_indent", "axon_json_indent", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"net_connect", "axon_net_connect", RTCALL_RES_STR, 2, {TYPE_STR, TYPE_DURATION}},
    {"net_listen", "axon_net_listen", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"net_accept", "axon_net_accept", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"net_read", "axon_net_read", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"net_read_line", "axon_net_read_line", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"net_write", "axon_net_write", RTCALL_RES_UNIT, 2, {TYPE_STR, TYPE_STR}},
    {"net_address", "axon_net_address", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"net_timeout", "axon_net_timeout", RTCALL_UNIT, 2, {TYPE_STR, TYPE_DURATION}},
    {"net_close", "axon_net_close", RTCALL_UNIT, 1, {TYPE_STR}},
    {"net_share", "axon_net_share", RTCALL_UNIT, 0, {}},
    {"http_send", "axon_http_send", RTCALL_RES_STR, 5,
     {TYPE_STR, TYPE_STR, TYPE_STR, TYPE_STR, TYPE_DURATION}},
    {"http_add_header", "axon_http_add_header", RTCALL_RES_STR, 3, {TYPE_STR, TYPE_STR, TYPE_STR}},
    {"http_add_query", "axon_http_add_query", RTCALL_RES_STR, 3, {TYPE_STR, TYPE_STR, TYPE_STR}},
    {"http_header", "axon_http_header", RTCALL_RES_STR, 2, {TYPE_STR, TYPE_STR}},
    {"http_status", "axon_http_status", RTCALL_I64, 1, {TYPE_STR}},
    {"http_body_end", "axon_http_body_end", RTCALL_I64, 1, {TYPE_STR}},
    {"http_listen", "axon_http_listen", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"http_threads", "axon_http_threads", RTCALL_I64, 0, {}},
    {"http_next", "axon_http_next", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"http_part_end", "axon_http_part_end", RTCALL_I64, 2, {TYPE_STR, TYPE_I64}},
    {"http_query", "axon_http_query", RTCALL_RES_STR, 2, {TYPE_STR, TYPE_STR}},
    {"http_answer", "axon_http_answer", RTCALL_UNIT, 4, {TYPE_STR, TYPE_I64, TYPE_STR, TYPE_STR}},
    {"c_text", "axon_c_text", RTCALL_OPT_STR, 1, {RTCALL_ARG_PTR}},
    {"c_bytes", "axon_c_bytes", RTCALL_BYTES, 2, {RTCALL_ARG_PTR, TYPE_I64}},
    {"str_at", "axon_str_at", RTCALL_I64, 3, {RTCALL_ARG_TEXT, RTCALL_ARG_TEXT, TYPE_I64}},
    {"str_split", "axon_str_split", RTCALL_TEXTS, 2, {RTCALL_ARG_TEXT, RTCALL_ARG_TEXT}},
    {"str_replace", "axon_str_replace", RTCALL_TEXT, 3,
     {RTCALL_ARG_TEXT, RTCALL_ARG_TEXT, RTCALL_ARG_TEXT}},
    {"time_wall_ns", "axon_time_wall_ns", RTCALL_I64, 0, {}},
    {"time_duration_ns", "axon_time_duration_ns", RTCALL_I64, 1, {TYPE_DURATION}},
    {"time_duration", "axon_time_duration", RTCALL_DURATION, 2, {TYPE_I64, TYPE_I64}},
    {"time_days", "axon_time_days", RTCALL_I64, 3, {TYPE_I64, TYPE_I64, TYPE_I64}},
    {"time_civil", "axon_time_civil", RTCALL_I64, 1, {TYPE_I64}},
    {"time_offset", "axon_time_offset", RTCALL_I64, 1, {TYPE_I64}},
    {"time_from_wall", "axon_time_from_wall", RTCALL_I64, 1, {TYPE_I64}},
    {"time_format", "axon_time_format", RTCALL_TEXT, 4,
     {RTCALL_ARG_TEXT, TYPE_I64, TYPE_I64, TYPE_I64}},
    {"time_parse", "axon_time_parse", RTCALL_RES_INTS, 1, {TYPE_STR}},
    {"random_from", "axon_random_from", RTCALL_TEXT, 1, {TYPE_I64}},
    {"random_int", "axon_random_int", RTCALL_I64, 3, {TYPE_STR, TYPE_I64, TYPE_I64}},
    {"random_token", "axon_random_token", RTCALL_TEXT, 1, {TYPE_I64}},
    {"random_uuid", "axon_random_uuid", RTCALL_TEXT, 0, {}},
    {"os_exit", "axon_os_exit", RTCALL_UNIT, 2, {TYPE_I64, TYPE_STR}},
    {"encode_base64", "axon_encode_base64", RTCALL_TEXT, 2, {RTCALL_ARG_DATA, TYPE_I64}},
    {"encode_from_base64", "axon_encode_from_base64", RTCALL_RES_STR, 1, {RTCALL_ARG_DATA}},
    {"encode_hex", "axon_encode_hex", RTCALL_TEXT, 1, {RTCALL_ARG_DATA}},
    {"encode_from_hex", "axon_encode_from_hex", RTCALL_RES_STR, 1, {RTCALL_ARG_DATA}},
    {"encode_url", "axon_encode_url", RTCALL_TEXT, 1, {RTCALL_ARG_DATA}},
    {"encode_from_url", "axon_encode_from_url", RTCALL_RES_STR, 1, {RTCALL_ARG_DATA}},
    {"hash_sha256", "axon_hash_sha256", RTCALL_TEXT, 1, {RTCALL_ARG_DATA}},
    {"hash_sha512", "axon_hash_sha512", RTCALL_TEXT, 1, {RTCALL_ARG_DATA}},
    {"hash_hmac", "axon_hash_hmac", RTCALL_TEXT, 2, {RTCALL_ARG_DATA, RTCALL_ARG_DATA}},
    {"hash_same", "axon_hash_same", RTCALL_I64, 2, {RTCALL_ARG_DATA, RTCALL_ARG_DATA}},
    {"hash_password", "axon_hash_password", RTCALL_TEXT, 1, {RTCALL_ARG_DATA}},
    {"hash_check_password", "axon_hash_check_password", RTCALL_I64, 2, {RTCALL_ARG_DATA, RTCALL_ARG_DATA}},
    {"http_route_rank", "axon_http_route_rank", RTCALL_I64, 1, {TYPE_STR}},
    {"http_route_fits", "axon_http_route_fits", RTCALL_I64, 2, {TYPE_STR, TYPE_STR}},
    {"http_route_part", "axon_http_route_part", RTCALL_RES_STR, 3, {TYPE_STR, TYPE_STR, TYPE_STR}},
    {"http_cookie", "axon_http_cookie", RTCALL_RES_STR, 2, {TYPE_STR, TYPE_STR}},
    {"http_set_cookie", "axon_http_set_cookie", RTCALL_RES_STR, 3, {TYPE_STR, TYPE_STR, TYPE_DURATION}},
    {"http_find_file", "axon_http_find_file", RTCALL_TEXT, 4, {TYPE_STR, TYPE_STR, TYPE_STR, TYPE_STR}},
    {"http_read_file", "axon_http_read_file", RTCALL_RES_STR, 1, {TYPE_STR}},
    {"html_escape", "axon_html_escape", RTCALL_TEXT, 1, {TYPE_STR}},
    {"html_fill", "axon_html_fill", RTCALL_TEXT, 2, {TYPE_STR, TYPE_STR}},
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
    return strncmp(call->symbol, "axon_net_", 9) == 0 ||
           strncmp(call->symbol, "axon_http_", 10) == 0;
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
    case RTCALL_DURATION:
        return TYPE_DURATION;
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
    if (call->ret == RTCALL_DURATION) {
        return type == TYPE_DURATION;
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
