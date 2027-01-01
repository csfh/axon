/*
 * llvmgen/jit/jit.c - ORC LLJIT setup, runtime symbol registration,
 * object validation, and execution entry points.
 */

#include "llvmgen/jit/internal.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include <llvm-c/Object.h>

#include "base/time.h"
#include "axon_rt.h"

static const char *const JIT_OPT_PIPELINE = "default<O2>";

bool llvmgen_optimize(arena_t *arena, llvmgen_result_t *res) {
    if (res == nullptr || !res->ok || res->mod == nullptr) {
        return false;
    }
    return lg_run_passes(arena, res, JIT_OPT_PIPELINE, nullptr);
}


/* Calls `<main>` without printing and infers its POSIX exit code (0..255). */

bool llvmgen_jit_run(arena_t *arena, llvmgen_result_t *res, FILE *out, const char **err_out) {
    return llvmgen_jit_run_ex(arena, res, out, nullptr, nullptr, err_out);
}

/* The functions of the runtime that programs call. */
static const lg_symbol_t rt_syms[] = {
    {"axon_write_bytes", (void *)(uintptr_t)&axon_write_bytes},
    {"axon_write_bytes_lit", (void *)(uintptr_t)&axon_write_bytes_lit},
    {"axon_write_locator_lit", (void *)(uintptr_t)&axon_write_locator_lit},
    {"axon_write_duration", (void *)(uintptr_t)&axon_write_duration},
    {"axon_write_nl", (void *)(uintptr_t)&axon_write_nl},
    {"axon_print_lock", (void *)(uintptr_t)&axon_print_lock},
    {"axon_print_unlock", (void *)(uintptr_t)&axon_print_unlock},
    {"axon_print_i64", (void *)(uintptr_t)&axon_print_i64},
    {"axon_print_ui64", (void *)(uintptr_t)&axon_print_ui64},
    {"axon_print_f32", (void *)(uintptr_t)&axon_print_f32},
    {"axon_print_f64", (void *)(uintptr_t)&axon_print_f64},
    {"axon_print_bool", (void *)(uintptr_t)&axon_print_bool},
    {"axon_print_bytes", (void *)(uintptr_t)&axon_print_bytes},
    {"axon_print_bytes_lit", (void *)(uintptr_t)&axon_print_bytes_lit},
    {"axon_print_locator_lit", (void *)(uintptr_t)&axon_print_locator_lit},
    {"axon_print_duration", (void *)(uintptr_t)&axon_print_duration},
    {"axon_str_eq", (void *)(uintptr_t)&axon_str_eq},
    {"axon_str_cmp", (void *)(uintptr_t)&axon_str_cmp},
    {"axon_str_cat_region", (void *)(uintptr_t)&axon_str_cat_region},
    {"axon_str_cat_rc", (void *)(uintptr_t)&axon_str_cat_rc},
    {"axon_str_append", (void *)(uintptr_t)&axon_str_append},
    {"axon_str_cat_parts", (void *)(uintptr_t)&axon_str_cat_parts},
    {"axon_str_append_parts", (void *)(uintptr_t)&axon_str_append_parts},
    {"axon_strbuf_finish_append", (void *)(uintptr_t)&axon_strbuf_finish_append},
    {"axon_str_slice_check", (void *)(uintptr_t)&axon_str_slice_check},
    {"axon_str_case_region", (void *)(uintptr_t)&axon_str_case_region},
    {"axon_str_case_rc", (void *)(uintptr_t)&axon_str_case_rc},
    {"axon_str_repeat_region", (void *)(uintptr_t)&axon_str_repeat_region},
    {"axon_str_repeat_rc", (void *)(uintptr_t)&axon_str_repeat_rc},
    {"axon_str_join_region", (void *)(uintptr_t)&axon_str_join_region},
    {"axon_str_join_rc", (void *)(uintptr_t)&axon_str_join_rc},
    {"axon_str_parse_int", (void *)(uintptr_t)&axon_str_parse_int},
    {"axon_str_parse_float", (void *)(uintptr_t)&axon_str_parse_float},
    {"axon_region_init", (void *)(uintptr_t)&axon_region_init},
    {"axon_region_alloc", (void *)(uintptr_t)&axon_region_alloc},
    {"axon_region_destroy", (void *)(uintptr_t)&axon_region_destroy},
    {"axon_rc_alloc", (void *)(uintptr_t)&axon_rc_alloc},
    {"axon_rc_retain", (void *)(uintptr_t)&axon_rc_retain},
    {"axon_rc_release", (void *)(uintptr_t)&axon_rc_release},
    {"axon_rc_bad_retain", (void *)(uintptr_t)&axon_rc_bad_retain},
    {"axon_rc_release_last", (void *)(uintptr_t)&axon_rc_release_last},
    {"axon_list_new_region", (void *)(uintptr_t)&axon_list_new_region},
    {"axon_list_new_rc", (void *)(uintptr_t)&axon_list_new_rc},
    {"axon_list_reserve", (void *)(uintptr_t)&axon_list_reserve},
    {"axon_copy_is_shared", (void *)(uintptr_t)&axon_copy_is_shared},
    {"axon_copy_find", (void *)(uintptr_t)&axon_copy_find},
    {"axon_copy_note", (void *)(uintptr_t)&axon_copy_note},
    {"axon_copy_release", (void *)(uintptr_t)&axon_copy_release},
    {"axon_copy_end", (void *)(uintptr_t)&axon_copy_end},
    {"axon_sync_new", (void *)(uintptr_t)&axon_sync_new},
    {"axon_sync_start", (void *)(uintptr_t)&axon_sync_start},
    {"axon_sync_end", (void *)(uintptr_t)&axon_sync_end},
    {"axon_sync_copies", (void *)(uintptr_t)&axon_sync_copies},
    {"axon_sync_pause", (void *)(uintptr_t)&axon_sync_pause},
    {"axon_list_copy", (void *)(uintptr_t)&axon_list_copy},
    {"axon_list_drop_plain", (void *)(uintptr_t)&axon_list_drop_plain},
    {"axon_list_free_data", (void *)(uintptr_t)&axon_list_free_data},
    {"axon_list_cmp", (void *)(uintptr_t)&axon_list_cmp},
    {"axon_list_sort", (void *)(uintptr_t)&axon_list_sort},
    {"axon_text_order", (void *)(uintptr_t)&axon_text_order},
    {"axon_rows_find", (void *)(uintptr_t)&axon_rows_find},
    {"axon_rows_free", (void *)(uintptr_t)&axon_rows_free},
    {"axon_map_siphash24", (void *)(uintptr_t)&axon_map_siphash24},
    {"axon_map_mix", (void *)(uintptr_t)&axon_map_mix},
    {"axon_map_new_region", (void *)(uintptr_t)&axon_map_new_region},
    {"axon_map_new_rc", (void *)(uintptr_t)&axon_map_new_rc},
    {"axon_map_rehash", (void *)(uintptr_t)&axon_map_rehash},
    {"axon_map_make_room", (void *)(uintptr_t)&axon_map_make_room},
    {"axon_map_grow_entries", (void *)(uintptr_t)&axon_map_grow_entries},
    {"axon_map_free_buffers", (void *)(uintptr_t)&axon_map_free_buffers},
    {"axon_map_copy", (void *)(uintptr_t)&axon_map_copy},
    {"axon_map_drop_plain", (void *)(uintptr_t)&axon_map_drop_plain},
    {"axon_map_len", (void *)(uintptr_t)&axon_map_len},
    {"axon_map_bucket_index", (void *)(uintptr_t)&axon_map_bucket_index},
    {"axon_map_seed", (void *)(uintptr_t)&axon_map_seed},
    {"axon_map_find", (void *)(uintptr_t)&axon_map_find},
    {"axon_map_cmp", (void *)(uintptr_t)&axon_map_cmp},
    {"axon_map_keys", (void *)(uintptr_t)&axon_map_keys},
    {"axon_map_values", (void *)(uintptr_t)&axon_map_values},
    {"axon_map_entries", (void *)(uintptr_t)&axon_map_entries},
    {"axon_strbuf_init", (void *)(uintptr_t)&axon_strbuf_init},
    {"axon_strbuf_open_region", (void *)(uintptr_t)&axon_strbuf_open_region},
    {"axon_strbuf_str", (void *)(uintptr_t)&axon_strbuf_str},
    {"axon_strbuf_bytes", (void *)(uintptr_t)&axon_strbuf_bytes},
    {"axon_strbuf_str_quoted", (void *)(uintptr_t)&axon_strbuf_str_quoted},
    {"axon_strbuf_bytes_lit", (void *)(uintptr_t)&axon_strbuf_bytes_lit},
    {"axon_strbuf_locator_lit", (void *)(uintptr_t)&axon_strbuf_locator_lit},
    {"axon_strbuf_duration", (void *)(uintptr_t)&axon_strbuf_duration},
    {"axon_strbuf_i64", (void *)(uintptr_t)&axon_strbuf_i64},
    {"axon_strbuf_ui64", (void *)(uintptr_t)&axon_strbuf_ui64},
    {"axon_strbuf_f32", (void *)(uintptr_t)&axon_strbuf_f32},
    {"axon_strbuf_f64", (void *)(uintptr_t)&axon_strbuf_f64},
    {"axon_strbuf_bool", (void *)(uintptr_t)&axon_strbuf_bool},
    {"axon_strbuf_finish_region", (void *)(uintptr_t)&axon_strbuf_finish_region},
    {"axon_strbuf_finish_rc", (void *)(uintptr_t)&axon_strbuf_finish_rc},
    {"axon_strbuf_eprint_destroy", (void *)(uintptr_t)&axon_strbuf_eprint_destroy},
    {"axon_strbuf_print_destroy", (void *)(uintptr_t)&axon_strbuf_print_destroy},
    {"axon_strbuf_destroy", (void *)(uintptr_t)&axon_strbuf_destroy},
    {"axon_rt_rc_mode", (void *)(uintptr_t)&axon_rt_rc_mode},
    {"axon_sleep_ms", (void *)(uintptr_t)&axon_sleep_ms},
    {"axon_now_ms", (void *)(uintptr_t)&axon_now_ms},
    {"axon_rt_set_main_args", (void *)(uintptr_t)&axon_rt_set_main_args},
    {"axon_os_args", (void *)(uintptr_t)&axon_os_args},
    {"axon_os_env", (void *)(uintptr_t)&axon_os_env},
    {"axon_fs_read", (void *)(uintptr_t)&axon_fs_read},
    {"axon_fs_map", (void *)(uintptr_t)&axon_fs_map},
    {"axon_fs_list", (void *)(uintptr_t)&axon_fs_list},
    {"axon_fs_kind", (void *)(uintptr_t)&axon_fs_kind},
    {"axon_fs_real", (void *)(uintptr_t)&axon_fs_real},
    {"axon_regex_compile", (void *)(uintptr_t)&axon_regex_compile},
    {"axon_regex_names", (void *)(uintptr_t)&axon_regex_names},
    {"axon_regex_has", (void *)(uintptr_t)&axon_regex_has},
    {"axon_regex_matches", (void *)(uintptr_t)&axon_regex_matches},
    {"axon_regex_lines", (void *)(uintptr_t)&axon_regex_lines},
    {"axon_json_parse", (void *)(uintptr_t)&axon_json_parse},
    {"axon_json_end", (void *)(uintptr_t)&axon_json_end},
    {"axon_json_unescape", (void *)(uintptr_t)&axon_json_unescape},
    {"axon_json_find", (void *)(uintptr_t)&axon_json_find},
    {"axon_json_element", (void *)(uintptr_t)&axon_json_element},
    {"axon_json_whole", (void *)(uintptr_t)&axon_json_whole},
    {"axon_json_indent", (void *)(uintptr_t)&axon_json_indent},
    {"axon_strbuf_json_str", (void *)(uintptr_t)&axon_strbuf_json_str},
    {"axon_strbuf_json_bool", (void *)(uintptr_t)&axon_strbuf_json_bool},
    {"axon_strbuf_json_f32", (void *)(uintptr_t)&axon_strbuf_json_f32},
    {"axon_strbuf_json_f64", (void *)(uintptr_t)&axon_strbuf_json_f64},
    {"axon_strbuf_json_duration", (void *)(uintptr_t)&axon_strbuf_json_duration},
    {"axon_strbuf_json_value", (void *)(uintptr_t)&axon_strbuf_json_value},
    {"axon_os_run", (void *)(uintptr_t)&axon_os_run},
    {"axon_os_exit", (void *)(uintptr_t)&axon_os_exit},
    {"axon_os_limit_threads", (void *)(uintptr_t)&axon_os_limit_threads},
    {"axon_fs_stat", (void *)(uintptr_t)&axon_fs_stat},
    {"axon_fs_write", (void *)(uintptr_t)&axon_fs_write},
    {"axon_fs_append", (void *)(uintptr_t)&axon_fs_append},
    {"axon_fs_make_dir", (void *)(uintptr_t)&axon_fs_make_dir},
    {"axon_fs_rename", (void *)(uintptr_t)&axon_fs_rename},
    {"axon_fs_copy", (void *)(uintptr_t)&axon_fs_copy},
    {"axon_fs_remove", (void *)(uintptr_t)&axon_fs_remove},
    {"axon_fs_remove_all", (void *)(uintptr_t)&axon_fs_remove_all},
    {"axon_net_connect", (void *)(uintptr_t)&axon_net_connect},
    {"axon_net_listen", (void *)(uintptr_t)&axon_net_listen},
    {"axon_net_accept", (void *)(uintptr_t)&axon_net_accept},
    {"axon_net_read", (void *)(uintptr_t)&axon_net_read},
    {"axon_net_read_line", (void *)(uintptr_t)&axon_net_read_line},
    {"axon_net_write", (void *)(uintptr_t)&axon_net_write},
    {"axon_net_address", (void *)(uintptr_t)&axon_net_address},
    {"axon_net_timeout", (void *)(uintptr_t)&axon_net_timeout},
    {"axon_net_share", (void *)(uintptr_t)&axon_net_share},
    {"axon_net_close", (void *)(uintptr_t)&axon_net_close},
    {"axon_http_send", (void *)(uintptr_t)&axon_http_send},
    {"axon_http_add_header", (void *)(uintptr_t)&axon_http_add_header},
    {"axon_http_add_query", (void *)(uintptr_t)&axon_http_add_query},
    {"axon_http_header", (void *)(uintptr_t)&axon_http_header},
    {"axon_http_status", (void *)(uintptr_t)&axon_http_status},
    {"axon_http_body_end", (void *)(uintptr_t)&axon_http_body_end},
    {"axon_http_listen", (void *)(uintptr_t)&axon_http_listen},
    {"axon_http_threads", (void *)(uintptr_t)&axon_http_threads},
    {"axon_http_next", (void *)(uintptr_t)&axon_http_next},
    {"axon_http_part_end", (void *)(uintptr_t)&axon_http_part_end},
    {"axon_http_query", (void *)(uintptr_t)&axon_http_query},
    {"axon_http_answer", (void *)(uintptr_t)&axon_http_answer},
    {"axon_http_route_rank", (void *)(uintptr_t)&axon_http_route_rank},
    {"axon_http_route_fits", (void *)(uintptr_t)&axon_http_route_fits},
    {"axon_http_route_part", (void *)(uintptr_t)&axon_http_route_part},
    {"axon_http_cookie", (void *)(uintptr_t)&axon_http_cookie},
    {"axon_http_set_cookie", (void *)(uintptr_t)&axon_http_set_cookie},
    {"axon_http_find_file", (void *)(uintptr_t)&axon_http_find_file},
    {"axon_http_read_file", (void *)(uintptr_t)&axon_http_read_file},
    {"axon_html_escape", (void *)(uintptr_t)&axon_html_escape},
    {"axon_html_fill", (void *)(uintptr_t)&axon_html_fill},
    {"axon_c_text", (void *)(uintptr_t)&axon_c_text},
    {"axon_c_bytes", (void *)(uintptr_t)&axon_c_bytes},
    {"axon_c_give", (void *)(uintptr_t)&axon_c_give},
    {"axon_c_null", (void *)(uintptr_t)&axon_c_null},
    {"axon_c_fn", (void *)(uintptr_t)&axon_c_fn},
    {"axon_c_enter", (void *)(uintptr_t)&axon_c_enter},
    {"axon_c_take", (void *)(uintptr_t)&axon_c_take},
    {"axon_str_cut", (void *)(uintptr_t)&axon_str_cut},
    {"axon_str_of_byte", (void *)(uintptr_t)&axon_str_of_byte},
    {"axon_str_decode", (void *)(uintptr_t)&axon_str_decode},
    {"axon_time_ns", (void *)(uintptr_t)&axon_time_ns},
    {"axon_time_wall_ns", (void *)(uintptr_t)&axon_time_wall_ns},
    {"axon_time_duration_ns", (void *)(uintptr_t)&axon_time_duration_ns},
    {"axon_time_duration", (void *)(uintptr_t)&axon_time_duration},
    {"axon_time_days", (void *)(uintptr_t)&axon_time_days},
    {"axon_time_civil", (void *)(uintptr_t)&axon_time_civil},
    {"axon_time_offset", (void *)(uintptr_t)&axon_time_offset},
    {"axon_time_from_wall", (void *)(uintptr_t)&axon_time_from_wall},
    {"axon_time_format", (void *)(uintptr_t)&axon_time_format},
    {"axon_time_parse", (void *)(uintptr_t)&axon_time_parse},
    {"axon_encode_base64", (void *)(uintptr_t)&axon_encode_base64},
    {"axon_encode_from_base64", (void *)(uintptr_t)&axon_encode_from_base64},
    {"axon_encode_hex", (void *)(uintptr_t)&axon_encode_hex},
    {"axon_encode_from_hex", (void *)(uintptr_t)&axon_encode_from_hex},
    {"axon_encode_url", (void *)(uintptr_t)&axon_encode_url},
    {"axon_encode_from_url", (void *)(uintptr_t)&axon_encode_from_url},
    {"axon_hash_sha256", (void *)(uintptr_t)&axon_hash_sha256},
    {"axon_hash_sha512", (void *)(uintptr_t)&axon_hash_sha512},
    {"axon_hash_hmac", (void *)(uintptr_t)&axon_hash_hmac},
    {"axon_hash_same", (void *)(uintptr_t)&axon_hash_same},
    {"axon_hash_password", (void *)(uintptr_t)&axon_hash_password},
    {"axon_hash_check_password", (void *)(uintptr_t)&axon_hash_check_password},
    {"axon_random_from", (void *)(uintptr_t)&axon_random_from},
    {"axon_random_int", (void *)(uintptr_t)&axon_random_int},
    {"axon_random_token", (void *)(uintptr_t)&axon_random_token},
    {"axon_random_uuid", (void *)(uintptr_t)&axon_random_uuid},
    {"axon_io_read", (void *)(uintptr_t)&axon_io_read},
    {"axon_io_read_lines", (void *)(uintptr_t)&axon_io_read_lines},
    {"axon_io_hold", (void *)(uintptr_t)&axon_io_hold},
    {"axon_io_held", (void *)(uintptr_t)&axon_io_held},
    {"axon_io_write", (void *)(uintptr_t)&axon_io_write},
    {"axon_io_is_tty", (void *)(uintptr_t)&axon_io_is_tty},
    {"axon_str_find", (void *)(uintptr_t)&axon_str_find},
    {"axon_str_at", (void *)(uintptr_t)&axon_str_at},
    {"axon_str_split", (void *)(uintptr_t)&axon_str_split},
    {"axon_str_replace", (void *)(uintptr_t)&axon_str_replace},
    {"axon_str_find_byte", (void *)(uintptr_t)&axon_str_find_byte},
    {"axon_str_find_last_byte", (void *)(uintptr_t)&axon_str_find_last_byte},
    {"axon_str_count_byte", (void *)(uintptr_t)&axon_str_count_byte},
    {"axon_rt_contract_fail", (void *)(uintptr_t)&axon_rt_contract_fail},
    {"axon_rt_aot_init", (void *)(uintptr_t)&axon_rt_aot_init},
    {"axon_set_err_exit", (void *)(uintptr_t)&axon_set_err_exit},
    {"axon_take_err_exit", (void *)(uintptr_t)&axon_take_err_exit},
    {"axon_task_spawn", (void *)(uintptr_t)&axon_task_spawn},
    {"axon_task_complete_ok", (void *)(uintptr_t)&axon_task_complete_ok},
    {"axon_task_complete_err", (void *)(uintptr_t)&axon_task_complete_err},
    {"axon_task_join", (void *)(uintptr_t)&axon_task_join},
    {"axon_task_frame_enter", (void *)(uintptr_t)&axon_task_frame_enter},
    {"axon_task_frame_exit", (void *)(uintptr_t)&axon_task_frame_exit},
    {"axon_task_frame_exit_discard", (void *)(uintptr_t)&axon_task_frame_exit_discard},
    {"axon_task_frame_exit_task", (void *)(uintptr_t)&axon_task_frame_exit_task},
    {"axon_task_shutdown", (void *)(uintptr_t)&axon_task_shutdown},
};
static constexpr size_t NRT_SYMS = sizeof rt_syms / sizeof rt_syms[0];

bool lg_create_jit_with_rt(arena_t *arena, LLVMOrcLLJITRef *jit_out,
                           LLVMOrcJITDylibRef *jd_out, const char **err_out) {
    lg_init_native_target();

    LLVMOrcLLJITRef jit = nullptr;
    LLVMErrorRef err = LLVMOrcCreateLLJIT(&jit, nullptr);
    if (err != nullptr) {
        if (err_out != nullptr) {
            *err_out = lg_take_llvm_error(arena, err, "failed to create ORC LLJIT");
        } else {
            LLVMConsumeError(err);
        }
        return false;
    }

    LLVMOrcJITDylibRef jd = LLVMOrcLLJITGetMainJITDylib(jit);
    LLVMOrcCSymbolMapPair pairs[NRT_SYMS];
    for (size_t i = 0; i < NRT_SYMS; i++) {
        pairs[i].Name = LLVMOrcLLJITMangleAndIntern(jit, rt_syms[i].name);
        pairs[i].Sym.Address = (LLVMOrcExecutorAddress)(uintptr_t)rt_syms[i].address;
        pairs[i].Sym.Flags.GenericFlags = LLVMJITSymbolGenericFlagsExported;
        pairs[i].Sym.Flags.TargetFlags = 0;
    }
    LLVMOrcMaterializationUnitRef mu = LLVMOrcAbsoluteSymbols(pairs, NRT_SYMS);
    err = LLVMOrcJITDylibDefine(jd, mu);
    if (err != nullptr) {
        if (err_out != nullptr) {
            *err_out = lg_take_llvm_error(arena, err, "failed to define runtime symbols in JIT");
        } else {
            LLVMConsumeError(err);
        }
        LLVMErrorRef disp_err = LLVMOrcDisposeLLJIT(jit);
        if (disp_err != nullptr) LLVMConsumeError(disp_err);
        return false;
    }
    *jit_out = jit;
    *jd_out = jd;
    return true;
}

/* Runs the code at `addr`, or for a benchmark that at `bench_addr` again and again. */
static bool run_entry(arena_t *arena, LLVMOrcExecutorAddress addr,
                      LLVMOrcExecutorAddress bench_addr, type_id_t main_return_type,
                      bool main_uses_wrapper, uint64_t t_jit0, FILE *out,
                      const llvmgen_run_opts_t *opts, llvmgen_bench_t *bench_out,
                      const char **err_out) {
    bool do_profile = opts != nullptr && opts->profile;
    bool do_bench = opts != nullptr && opts->bench;
    axon_profile_t *prof = opts != nullptr ? opts->prof : nullptr;
    if (prof != nullptr) {
        prof->llvm_jit_ns = axon_now_ns() - t_jit0;
    }

    FILE *target_out = out != nullptr ? out : stdout;
    if (!do_bench) {
        if (do_profile) {
            axon_rt_stats_reset(true);
        } else {
            axon_rt_mem_reset();
        }
        uint64_t t_exec0 = prof != nullptr ? axon_now_ns() : 0;
        int exit_code = 0;
        if (main_uses_wrapper) {
            void (*fn)(void) = (void (*)(void))(uintptr_t)addr;
            fn();
            fflush(stdout);
            exit_code = main_return_type == TYPE_UNIT ? 0 : 1;
        } else {
            exit_code = lg_jit_run_exit_code(main_return_type, addr);
            fflush(target_out);
        }
        if (axon_take_err_exit()) {
            exit_code = 1;
        }
        /* Wait for all tasks (including detached ones) before disposing JIT code. */
        exit_code = axon_task_shutdown(exit_code);
        if (opts != nullptr && opts->exit_code_out != nullptr) {
            *opts->exit_code_out = exit_code;
        }
        if (prof != nullptr) {
            prof->exec_ns = axon_now_ns() - t_exec0;
        }
        if (do_profile) {
            if (opts->rt_out != nullptr) {
                *opts->rt_out = axon_rt_stats_get();
            }
            axon_rt_stats_reset(false);
        }
    } else {
        /* First run: show program output normally unless --json wants pure stdout. */
        axon_rt_mem_reset();
        int saved_first = opts->mute_program_out ? lg_jit_mute_stdout_begin() : -1;
        if (main_uses_wrapper) {
            void (*fn)(void) = (void (*)(void))(uintptr_t)addr;
            fn();
            fflush(stdout);
        } else {
            (void)lg_jit_run_exit_code(main_return_type, addr);
            fflush(target_out);
        }
        lg_jit_mute_stdout_end(saved_first);

        int saved = lg_jit_mute_stdout_begin();

        axon_rt_stats_reset(true);
        lg_jit_call_entry_discard(main_return_type, main_uses_wrapper, bench_addr);
        axon_rt_stats_t rt_stats = axon_rt_stats_get();
        axon_rt_stats_reset(false);

        uint64_t probe0 = axon_now_ns();
        lg_jit_call_entry_discard(main_return_type, main_uses_wrapper, bench_addr);
        uint64_t probe_ns = axon_now_ns() - probe0;

        uint64_t batch = 1;
        uint64_t samples = 0;
        if (opts->bench_iters > 0) {
            uint64_t req = opts->bench_iters;
            if (req <= 10000) {
                batch = 1;
                samples = req;
            } else {
                uint64_t max_samples = 10000;
                while (batch < 16384 && req / batch > max_samples) {
                    batch *= 2;
                }
                if (req % batch != 0) {
                    batch = 1;
                }
                samples = req / batch;
            }
        } else {
            uint64_t est = probe_ns > 0 ? probe_ns : 1;
            while (batch < 16384 && est * batch < 50000ULL) {
                batch *= 2;
            }
            uint64_t per_sample = est * batch;
            samples = 200000000ULL / (per_sample > 0 ? per_sample : 1);
            if (samples < 10) {
                samples = 10;
            } else if (samples > 2000) {
                samples = 2000;
            }
        }

        uint64_t warmup = opts->bench_warmup;
        if (warmup == 0) {
            warmup = (probe_ns > 5000000ULL) ? 1 : (probe_ns > 500000ULL ? 3 : 10);
        }
        for (uint64_t w = 0; w < warmup; w++) {
            lg_jit_call_entry_discard(main_return_type, main_uses_wrapper, bench_addr);
        }

        uint64_t *durs = arena_alloc(arena, (size_t)samples * sizeof *durs);
        if (durs == nullptr) {
            lg_jit_mute_stdout_end(saved);
            if (err_out != nullptr) *err_out = "out of memory allocating benchmark samples";
            return false;
        }

        uint64_t total_ns = 0;
        for (uint64_t s = 0; s < samples; s++) {
            uint64_t s0 = axon_now_ns();
            for (uint64_t b = 0; b < batch; b++) {
                lg_jit_call_entry_discard(main_return_type, main_uses_wrapper, bench_addr);
            }
            uint64_t dt = axon_now_ns() - s0;
            total_ns += dt;
            durs[s] = dt / batch;
        }

        lg_jit_mute_stdout_end(saved);
        (void)axon_task_shutdown(0);

        qsort(durs, (size_t)samples, sizeof *durs, lg_jit_cmp_u64);
        uint64_t iters = samples * batch;
        if (bench_out != nullptr) {
            *bench_out = (llvmgen_bench_t){
                .iters = iters,
                .batch = batch,
                .warmup = warmup,
                .min_ns = durs[0],
                .p50_ns = durs[samples / 2],
                .mean_ns = iters > 0 ? total_ns / iters : 0,
                .p95_ns = durs[(size_t)((double)(samples - 1) * 0.95)],
                .max_ns = durs[samples - 1],
                .total_ns = total_ns,
                .rt_stats = rt_stats,
            };
        }
    }

    return true;
}

static bool run_jit_loaded(arena_t *arena, LLVMOrcLLJITRef jit, const char *main_symbol,
                           type_id_t main_return_type, bool main_uses_wrapper,
                           uint64_t t_jit0, FILE *out,
                           const llvmgen_run_opts_t *opts, llvmgen_bench_t *bench_out,
                           const char **err_out) {
    bool do_bench = opts != nullptr && opts->bench;

    const char *entry_name = main_uses_wrapper ? "axon.main_print" : main_symbol;
    LLVMOrcExecutorAddress addr = 0;
    LLVMErrorRef err = LLVMOrcLLJITLookup(jit, &addr, entry_name);
    if (err != nullptr) {
        if (err_out != nullptr) {
            *err_out = lg_take_llvm_error(arena, err, "failed to look up entry symbol");
        } else {
            LLVMConsumeError(err);
        }
        LLVMErrorRef disp_err = LLVMOrcDisposeLLJIT(jit);
        if (disp_err != nullptr) LLVMConsumeError(disp_err);
        return false;
    }

    LLVMOrcExecutorAddress bench_addr = addr;
    if (do_bench && main_uses_wrapper) {
        err = LLVMOrcLLJITLookup(jit, &bench_addr, "axon.main_bench");
        if (err != nullptr) {
            if (err_out != nullptr) {
                *err_out = lg_take_llvm_error(arena, err, "failed to look up benchmark wrapper");
            } else {
                LLVMConsumeError(err);
            }
            LLVMErrorRef disp_err = LLVMOrcDisposeLLJIT(jit);
            if (disp_err != nullptr) LLVMConsumeError(disp_err);
            return false;
        }
    }
    bool ok = run_entry(arena, addr, bench_addr, main_return_type, main_uses_wrapper, t_jit0, out,
                        opts, bench_out, err_out);
    err = LLVMOrcDisposeLLJIT(jit);
    if (!ok) {
        LLVMConsumeError(err);
        return false;
    }
    if (err != nullptr) {
        if (err_out != nullptr) {
            *err_out = lg_take_llvm_error(arena, err, "failed to dispose ORC LLJIT");
        } else {
            LLVMConsumeError(err);
        }
        return false;
    }
    return true;
}

bool llvmgen_validate_object(const uint8_t *obj_bytes, size_t obj_size) {
    if (obj_bytes == nullptr || obj_size == 0) {
        return false;
    }
    if (lg_can_link(obj_bytes, obj_size)) {
        return true;
    }
    LLVMMemoryBufferRef mb = LLVMCreateMemoryBufferWithMemoryRange(
        (const char *)obj_bytes, obj_size, "axon.check", /*RequiresNullTerminator=*/0);
    if (mb == nullptr) {
        return false;
    }
    char *msg = nullptr;
    LLVMBinaryRef bin = LLVMCreateBinary(mb, nullptr, &msg);
    bool ok = bin != nullptr;
    if (bin != nullptr) {
        LLVMDisposeBinary(bin);
    }
    if (msg != nullptr) {
        LLVMDisposeMessage(msg);
    }
    LLVMDisposeMemoryBuffer(mb);
    return ok;
}

/* Links objects with the runtime and the C functions of `ir`. */
static bool link_with_rt(arena_t *arena, const llvmgen_obj_t *objs, size_t n_objs,
                         const char *entry, const ir_module_t *ir, lg_linked_t *out) {
    lg_symbol_t *c_fns = nullptr;
    size_t nc = 0;
    const char *ignored = nullptr; /* LLVM's way comes to the same error */
    if (!lg_find_c_fns(arena, ir, &c_fns, &nc, &ignored)) {
        return false;
    }
    lg_symbol_t *known = arena_alloc(arena, (NRT_SYMS + nc) * sizeof *known);
    if (known == nullptr) {
        return false;
    }
    memcpy(known, rt_syms, sizeof rt_syms);
    if (nc > 0) {
        memcpy(known + NRT_SYMS, c_fns, nc * sizeof *known);
    }
    return lg_link(arena, objs, n_objs, known, NRT_SYMS + nc, entry, out);
}

bool llvmgen_jit_run_objects(arena_t *arena,
                             const llvmgen_obj_t *objs, size_t n_objs,
                             const uint8_t main_hash[AXON_BLAKE3_OUT_LEN],
                             type_id_t main_return_type,
                             bool main_uses_wrapper, FILE *out,
                             const llvmgen_run_opts_t *opts,
                             llvmgen_bench_t *bench_out,
                             size_t *failed_obj_index,
                             const char **err_out) {
    if (failed_obj_index != nullptr) {
        *failed_obj_index = SIZE_MAX;
    }
    if (objs == nullptr || n_objs == 0 || main_hash == nullptr) {
        if (err_out != nullptr) *err_out = "no object buffers to load into ORC LLJIT";
        return false;
    }
    axon_profile_t *prof = opts != nullptr ? opts->prof : nullptr;
    uint64_t t_jit0 = prof != nullptr ? axon_now_ns() : 0;
    char main_sym[72];
    llvmgen_fn_symbol(main_hash, main_sym);

    /* What prints the value of a main function, if it has one, is only looked up below. */
    lg_linked_t linked = {0};
    if (!main_uses_wrapper &&
        link_with_rt(arena, objs, n_objs, main_sym, opts != nullptr ? opts->ir : nullptr,
                     &linked)) {
        LLVMOrcExecutorAddress addr = (uintptr_t)linked.entry;
        bool ok = run_entry(arena, addr, addr, main_return_type, false, t_jit0, out, opts,
                            bench_out, err_out);
        lg_unlink(&linked);
        return ok;
    }

    LLVMOrcLLJITRef jit = nullptr;
    LLVMOrcJITDylibRef jd = nullptr;
    if (!lg_create_jit_with_rt(arena, &jit, &jd, err_out)) {
        return false;
    }
    if (!lg_define_c_fns(arena, jit, jd, opts != nullptr ? opts->ir : nullptr, err_out)) {
        LLVMErrorRef disp_err = LLVMOrcDisposeLLJIT(jit);
        if (disp_err != nullptr) LLVMConsumeError(disp_err);
        return false;
    }

    for (size_t i = 0; i < n_objs; i++) {
        LLVMMemoryBufferRef mb = nullptr;
        char *buf_err = nullptr;
        if (objs[i].path != nullptr) {
            if (LLVMCreateMemoryBufferWithContentsOfFile(objs[i].path, &mb, &buf_err) != 0) {
                if (failed_obj_index != nullptr) *failed_obj_index = i;
                if (err_out != nullptr) {
                    *err_out = lg_fmt_error(arena, "failed to read object '%s': %s",
                                            objs[i].path,
                                            buf_err != nullptr ? buf_err : "unknown error");
                }
                if (buf_err != nullptr) LLVMDisposeMessage(buf_err);
                LLVMErrorRef disp_err = LLVMOrcDisposeLLJIT(jit);
                if (disp_err != nullptr) LLVMConsumeError(disp_err);
                return false;
            }
        } else {
            if (objs[i].bytes == nullptr || objs[i].size == 0) {
                if (failed_obj_index != nullptr) *failed_obj_index = i;
                if (err_out != nullptr) *err_out = "empty object buffer";
                LLVMErrorRef disp_err = LLVMOrcDisposeLLJIT(jit);
                if (disp_err != nullptr) LLVMConsumeError(disp_err);
                return false;
            }
            const char *name = objs[i].name != nullptr ? objs[i].name : "axon.obj";
            mb = LLVMCreateMemoryBufferWithMemoryRangeCopy((const char *)objs[i].bytes,
                                                           objs[i].size, name);
        }
        LLVMErrorRef err = LLVMOrcLLJITAddObjectFile(jit, jd, mb);
        if (err != nullptr) {
            if (failed_obj_index != nullptr) *failed_obj_index = i;
            if (err_out != nullptr) {
                *err_out = lg_take_llvm_error(arena, err, "failed to load object into ORC LLJIT");
            } else {
                LLVMConsumeError(err);
            }
            LLVMErrorRef disp_err = LLVMOrcDisposeLLJIT(jit);
            if (disp_err != nullptr) LLVMConsumeError(disp_err);
            return false;
        }
    }

    return run_jit_loaded(arena, jit, main_sym, main_return_type, main_uses_wrapper, t_jit0, out,
                          opts, bench_out, err_out);
}

bool llvmgen_jit_run_ex(arena_t *arena, llvmgen_result_t *res, FILE *out,
                        const llvmgen_run_opts_t *opts, llvmgen_bench_t *bench_out,
                        const char **err_out) {
    if (res == nullptr || !res->ok || res->mod == nullptr || res->ctx == nullptr) {
        if (err_out != nullptr) *err_out = "no verified LLVM module to run";
        llvmgen_dispose(res);
        return false;
    }
    bool do_bench = opts != nullptr && opts->bench;
    axon_profile_t *prof = opts != nullptr ? opts->prof : nullptr;

    bool main_uses_wrapper = res->main_shape_id != UINT32_MAX ||
                             type_is_str_like(res->main_return_type) || res->main_is_list ||
                             type_is_closure(res->types, res->main_return_type) ||
                             type_is_sum(res->types, res->main_return_type) ||
                             type_is_task(res->types, res->main_return_type);
    if (main_uses_wrapper) {
        if (!lg_emit_main_value_printer(arena, res, "axon.0", "axon.main_print", false, false)) {
            if (err_out != nullptr) *err_out = res->error;
            llvmgen_dispose(res);
            return false;
        }
        if (do_bench && !lg_emit_main_value_printer(arena, res, "axon.0", "axon.main_bench", false, false)) {
            if (err_out != nullptr) *err_out = res->error;
            llvmgen_dispose(res);
            return false;
        }
    }

    uint64_t t0 = prof != nullptr ? axon_now_ns() : 0;
    if (!llvmgen_optimize(arena, res)) {
        if (err_out != nullptr) *err_out = res->error;
        llvmgen_dispose(res);
        return false;
    }
    if (prof != nullptr) {
        prof->llvm_opt_ns = axon_now_ns() - t0;
    }

    uint64_t t_jit0 = prof != nullptr ? axon_now_ns() : 0;
    LLVMOrcLLJITRef jit = nullptr;
    LLVMOrcJITDylibRef jd = nullptr;
    if (!lg_create_jit_with_rt(arena, &jit, &jd, err_out)) {
        llvmgen_dispose(res);
        return false;
    }

    LLVMOrcThreadSafeContextRef ts_ctx = LLVMOrcCreateNewThreadSafeContextFromLLVMContext(res->ctx);
    res->ctx = nullptr;
    LLVMOrcThreadSafeModuleRef ts_mod = LLVMOrcCreateNewThreadSafeModule(res->mod, ts_ctx);
    res->mod = nullptr;
    LLVMOrcDisposeThreadSafeContext(ts_ctx);

    LLVMErrorRef err = LLVMOrcLLJITAddLLVMIRModule(jit, jd, ts_mod);
    if (err != nullptr) {
        if (err_out != nullptr) {
            *err_out = lg_take_llvm_error(arena, err, "failed to add module to ORC LLJIT");
        } else {
            LLVMConsumeError(err);
        }
        LLVMErrorRef disp_err = LLVMOrcDisposeLLJIT(jit);
        if (disp_err != nullptr) LLVMConsumeError(disp_err);
        return false;
    }
    return run_jit_loaded(arena, jit, "axon.0", res->main_return_type, main_uses_wrapper, t_jit0,
                          out, opts, bench_out, err_out);
}

