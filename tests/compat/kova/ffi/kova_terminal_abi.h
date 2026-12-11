#pragma once

#include "kova/ffi/kova_app_infra_abi.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KOVA_TERMINAL_ABI_VERSION 1u

typedef struct kova_vt_session kova_vt_session_t;
typedef struct kova_pty_actor kova_pty_actor_t;
typedef struct kova_vt_search kova_vt_search_t;
typedef struct kova_terminal_renderer_v2 kova_terminal_renderer_v2_t;
typedef struct kova_pty_transport kova_pty_transport_t;
typedef struct kova_vt_recorder kova_vt_recorder_t;
typedef struct kova_terminal_multipane kova_terminal_multipane_t;
typedef struct kova_terminal_workbench_v3 kova_terminal_workbench_v3_t;

typedef enum {
    KOVA_VT_ATTR_BOLD = 1u << 0,
    KOVA_VT_ATTR_DIM = 1u << 1,
    KOVA_VT_ATTR_ITALIC = 1u << 2,
    KOVA_VT_ATTR_UNDERLINE = 1u << 3,
    KOVA_VT_ATTR_REVERSE = 1u << 4,
    KOVA_VT_ATTR_WIDE_CONT = 1u << 5,
} kova_vt_attr_flags_c_t;

typedef struct {
    uint32_t codepoint;
    uint32_t fg_rgb; /* 0xRRGGBB */
    uint32_t bg_rgb; /* 0xRRGGBB */
    uint8_t width;   /* 1 = narrow, 2 = wide primary, 0 = wide continuation */
    uint8_t attrs;   /* kova_vt_attr_flags_c_t */
    uint16_t reserved; /* hyperlink slot id (0 = none) */
} kova_vt_cell_c_t;

typedef struct {
    uint32_t cols;
    uint32_t rows;
    uint32_t cursor_col;
    uint32_t cursor_row;
    bool cursor_visible;
    bool alternate_screen;
    bool app_cursor_keys;
    bool bracketed_paste;
    bool focus_reporting;
    bool mouse_sgr_1006;
    bool sync_output_2026;
    uint64_t frame_generation;
} kova_vt_state_snapshot_c_t;

/* KOV-996: libghostty-vt compatible C11 opaque session API */
uint32_t kova_terminal_abi_version(void);

kova_vt_session_t* kova_vt_session_create(uint32_t cols, uint32_t rows);
void kova_vt_session_destroy(kova_vt_session_t* session);

bool kova_vt_session_feed(kova_vt_session_t* session, const uint8_t* bytes, size_t len);
bool kova_vt_session_resize(kova_vt_session_t* session, uint32_t new_cols, uint32_t new_rows);

bool kova_vt_session_snapshot_state(const kova_vt_session_t* session,
                                    kova_vt_state_snapshot_c_t* out_state);
bool kova_vt_session_read_row(const kova_vt_session_t* session, uint32_t row,
                              kova_vt_cell_c_t* out_cells, size_t max_cells);
bool kova_vt_session_is_row_dirty(const kova_vt_session_t* session, uint32_t row);
void kova_vt_session_clear_dirty(kova_vt_session_t* session);

size_t kova_vt_session_window_title(const kova_vt_session_t* session, char* out_buf, size_t buf_cap);
uint32_t kova_vt_session_bell_count(const kova_vt_session_t* session);

/* Encode terminal keys honoring current session DECCKM / mode snapshot */
size_t kova_vt_session_encode_key(const kova_vt_session_t* session, uint32_t key_code,
                                  uint8_t modifiers, uint8_t* out_bytes, size_t buf_cap);

/* KOV-1000: Real POSIX PTY + single-owner bounded session actor */
kova_pty_actor_t* kova_pty_actor_spawn(const char* prog, const char* const* argv,
                                       uint16_t cols, uint16_t rows, size_t ring_capacity_bytes);
void kova_pty_actor_destroy(kova_pty_actor_t* actor);

bool kova_pty_actor_write(kova_pty_actor_t* actor, const uint8_t* bytes, size_t len);
bool kova_pty_actor_send_sigint(kova_pty_actor_t* actor);
bool kova_pty_actor_resize(kova_pty_actor_t* actor, uint16_t cols, uint16_t rows);

/* Polls non-blocking PTY master FD into bounded ring and feeds up to max_batch_bytes into VT session */
size_t kova_pty_actor_pump(kova_pty_actor_t* actor, size_t max_batch_bytes);
/* Flushes any pending VT DSR/DA automatic replies directly to the PTY master */
size_t kova_pty_actor_flush_vt_replies(kova_pty_actor_t* actor);

kova_vt_session_t* kova_pty_actor_vt_session(kova_pty_actor_t* actor);
bool kova_pty_actor_has_exited(kova_pty_actor_t* actor, int* out_exit_code);
uint64_t kova_pty_actor_total_bytes_fed(const kova_pty_actor_t* actor);
uint64_t kova_pty_actor_dropped_bytes(const kova_pty_actor_t* actor);

/* KOV-1001: Batched GPU/Texture character grid renderer sharing host device & glyph atlas */
typedef struct {
    float cell_width_px;
    float cell_height_px;
    float font_size_px;
    float padding_px;
    int32_t sel_start_col;
    int32_t sel_start_row;
    int32_t sel_end_col;
    int32_t sel_end_row;
} kova_terminal_render_opts_c_t;

typedef struct {
    uint32_t bg_span_draws;
    uint32_t glyph_draws;
    uint32_t dirty_rows_painted;
} kova_terminal_render_stats_c_t;

bool kova_terminal_render_to_texture(
    kova_gpu_device_t* dev,
    kova_gpu_texture_handle_c_t target_tex,
    kova_glyph_atlas_t* shared_atlas,
    kova_vt_session_t* session,
    const kova_terminal_render_opts_c_t* opts,
    kova_terminal_render_stats_c_t* out_stats);

/* ========================================================================== */
/* Stage 2B: Terminal V2 Daily-Driver & Warp Command Blocks (KOV-1004..1010)  */
/* ========================================================================== */

/* KOV-1004: Cross-platform PTY/ConPTY transport probe, SGR mouse/focus/paste & DSR/DA replies */
typedef enum {
    KOVA_PTY_BACKEND_LINUX_OPENPTY = 1,
    KOVA_PTY_BACKEND_MACOS_OPENPTY = 2,
    KOVA_PTY_BACKEND_WINDOWS_CONPTY = 3,
} kova_pty_backend_kind_c_t;

typedef enum {
    KOVA_MOUSE_ACT_PRESS = 0,
    KOVA_MOUSE_ACT_DRAG = 1,
    KOVA_MOUSE_ACT_RELEASE = 2,
    KOVA_MOUSE_ACT_WHEEL_UP = 3,
    KOVA_MOUSE_ACT_WHEEL_DOWN = 4,
} kova_terminal_mouse_action_c_t;

uint32_t kova_pty_platform_backend_kind(void);

size_t kova_vt_session_encode_mouse_sgr(const kova_vt_session_t* session,
                                        uint8_t button,
                                        uint8_t action,
                                        uint32_t col_zero_based,
                                        uint32_t row_zero_based,
                                        uint8_t modifiers,
                                        uint8_t* out_bytes,
                                        size_t buf_cap);

size_t kova_vt_session_encode_focus(const kova_vt_session_t* session,
                                    bool focused,
                                    uint8_t* out_bytes,
                                    size_t buf_cap);

size_t kova_vt_session_encode_paste(const kova_vt_session_t* session,
                                    const char* utf8_text,
                                    size_t utf8_len,
                                    uint8_t* out_bytes,
                                    size_t buf_cap);

size_t kova_vt_session_drain_pty_reply(kova_vt_session_t* session,
                                       uint8_t* out_bytes,
                                       size_t buf_cap);

/* KOV-1008: Dual-budget scrollback + idle compression, reflow selection, search & OSC policy */
typedef struct {
    uint32_t active_lines;
    uint32_t compressed_lines;
    uint64_t active_bytes;
    uint64_t evicted_lines;
    uint64_t saved_compressed_bytes;
} kova_scrollback_stats_c_t;

typedef struct {
    bool allow_osc52_write;
    bool allow_osc52_read;
    uint32_t max_osc52_bytes;
    uint32_t max_osc8_uri_bytes;
} kova_osc_security_policy_c_t;

typedef enum {
    KOVA_SEARCH_RUNNING = 0,
    KOVA_SEARCH_COMPLETED = 1,
    KOVA_SEARCH_CANCELED = 2,
} kova_vt_search_status_c_t;

typedef struct {
    int32_t row_index; /* negative = scrollback (-1 is newest scrollback row), >= 0 = primary row */
    uint32_t col_start;
    uint32_t col_end;
} kova_vt_search_match_c_t;

bool kova_vt_session_set_scrollback_budget(kova_vt_session_t* session,
                                           uint32_t max_lines,
                                           uint64_t max_bytes);
bool kova_vt_session_scrollback_stats(const kova_vt_session_t* session,
                                      kova_scrollback_stats_c_t* out_stats);
uint64_t kova_vt_session_idle_compress_scrollback(kova_vt_session_t* session);
bool kova_vt_session_read_scrollback_row(const kova_vt_session_t* session,
                                         uint32_t index_from_oldest,
                                         kova_vt_cell_c_t* out_cells,
                                         size_t max_cells);

bool kova_vt_session_set_tracked_selection(kova_vt_session_t* session,
                                           uint32_t start_row,
                                           uint32_t start_col,
                                           uint32_t end_row,
                                           uint32_t end_col);
bool kova_vt_session_get_tracked_selection(const kova_vt_session_t* session,
                                           uint32_t* out_start_row,
                                           uint32_t* out_start_col,
                                           uint32_t* out_end_row,
                                           uint32_t* out_end_col);

kova_vt_search_t* kova_vt_search_create(const kova_vt_session_t* session,
                                        const char* utf8_needle,
                                        size_t needle_len);
void kova_vt_search_destroy(kova_vt_search_t* search);
uint32_t kova_vt_search_tick(kova_vt_search_t* search, uint32_t max_rows_budget);
void kova_vt_search_cancel(kova_vt_search_t* search);
uint32_t kova_vt_search_status(const kova_vt_search_t* search);
size_t kova_vt_search_match_count(const kova_vt_search_t* search);
bool kova_vt_search_get_match(const kova_vt_search_t* search,
                              size_t index,
                              kova_vt_search_match_c_t* out_match);

void kova_vt_session_set_osc_policy(kova_vt_session_t* session,
                                    const kova_osc_security_policy_c_t* policy);
size_t kova_vt_session_last_authorized_clipboard(const kova_vt_session_t* session,
                                                 char* out_buf,
                                                 size_t buf_cap);
size_t kova_vt_session_cell_hyperlink(const kova_vt_session_t* session,
                                      uint32_t col,
                                      uint32_t row,
                                      char* out_buf,
                                      size_t buf_cap);
uint32_t kova_vt_session_blocked_effects_count(const kova_vt_session_t* session);

/* KOV-1005: Incremental dirty-row renderer, GPU staging ring & DEC 2026 hold + timeout */
typedef struct {
    uint32_t bg_span_draws;
    uint32_t glyph_draws;
    uint32_t dirty_rows_painted;
    uint32_t staging_slot_used;
    bool skipped_idle;
    bool held_by_sync_2026;
} kova_terminal_render_v2_stats_c_t;

uint64_t kova_vt_session_row_generation(const kova_vt_session_t* session, uint32_t row);
void kova_vt_session_set_clock_ms(kova_vt_session_t* session, uint64_t now_ms);

kova_terminal_renderer_v2_t* kova_terminal_renderer_v2_create(void);
void kova_terminal_renderer_v2_destroy(kova_terminal_renderer_v2_t* renderer);

bool kova_terminal_renderer_v2_render_incremental(
    kova_terminal_renderer_v2_t* renderer,
    kova_gpu_device_t* dev,
    kova_gpu_texture_handle_c_t target_tex,
    kova_glyph_atlas_t* shared_atlas,
    kova_vt_session_t* session,
    const kova_terminal_render_opts_c_t* opts,
    uint64_t now_ms,
    uint64_t sync_timeout_ms,
    uint64_t completed_gpu_fence,
    uint64_t submit_gpu_fence,
    kova_terminal_render_v2_stats_c_t* out_stats);

/* KOV-1009: Layout cell hit-testing, URL detection, IME preedit & on-demand virtual a11y */
bool kova_terminal_hit_test_cell(kova_ui_rect_c_t node_bounds,
                                 kova_ui_rect_c_t ancestor_clip,
                                 float padding_px,
                                 float cell_width_px,
                                 float cell_height_px,
                                 uint32_t cols,
                                 uint32_t rows,
                                 float world_x,
                                 float world_y,
                                 uint32_t* out_col,
                                 uint32_t* out_row,
                                 bool* out_right_half);

size_t kova_terminal_detect_url_at(const kova_vt_session_t* session,
                                   uint32_t col,
                                   uint32_t row,
                                   char* out_buf,
                                   size_t buf_cap);

size_t kova_terminal_project_a11y_row(const kova_vt_session_t* session,
                                      uint32_t row,
                                      char* out_utf8,
                                      size_t buf_cap);

bool kova_terminal_set_ime_preedit(kova_vt_session_t* session,
                                   const char* utf8_preedit,
                                   size_t len);
size_t kova_terminal_get_ime_preedit(const kova_vt_session_t* session,
                                     char* out_utf8,
                                     size_t buf_cap);
bool kova_terminal_ime_anchor_rect(const kova_vt_session_t* session,
                                   kova_ui_rect_c_t node_bounds,
                                   float padding_px,
                                   float cell_width_px,
                                   float cell_height_px,
                                   kova_ui_rect_c_t* out_rect);

/* KOV-1006 & KOV-1010: Opt-in OSC 133/633 + OSC 7 block index & idle-gated native command editor */
typedef enum {
    KOVA_SHELL_PHASE_RAW_FALLBACK = 0,
    KOVA_SHELL_PHASE_PROMPT_ACTIVE = 1,
    KOVA_SHELL_PHASE_COMMAND_IDLE = 2,
    KOVA_SHELL_PHASE_EXECUTING = 3,
    KOVA_SHELL_PHASE_FINISHED = 4,
} kova_shell_integration_phase_c_t;

typedef struct {
    uint64_t block_id;
    uint64_t prompt_start_byte_seq;
    uint64_t input_start_byte_seq;
    uint64_t exec_start_byte_seq;
    uint64_t finish_byte_seq;
    int32_t exit_code;
    bool finished;
    bool collapsed;
    uint64_t duration_ms;
    char cwd[128];
    char command_line[256];
} kova_command_block_c_t;

void kova_vt_session_set_shell_integration(kova_vt_session_t* session, bool opt_in_enabled);
uint32_t kova_vt_session_shell_phase(const kova_vt_session_t* session);
size_t kova_vt_session_current_cwd(const kova_vt_session_t* session, char* out_buf, size_t buf_cap);
size_t kova_vt_session_block_count(const kova_vt_session_t* session);
bool kova_vt_session_get_block(const kova_vt_session_t* session,
                               size_t index,
                               kova_command_block_c_t* out_block);
bool kova_vt_session_set_block_collapsed(kova_vt_session_t* session,
                                         uint64_t block_id,
                                         bool collapsed);

bool kova_pty_actor_is_echo_enabled(const kova_pty_actor_t* actor);
bool kova_vt_session_can_use_native_editor(const kova_vt_session_t* session,
                                           bool pty_termios_echo_enabled);

/* ========================================================================== */
/* Stage 3: Terminal V3 Remote SSH, Snapshots, Kitty Graphics & 4-Pane WB     */
/* ========================================================================== */

/* KOV-1012: Pluggable PtyTransport (Local / System SSH Connector / Remote Session Broker) */
typedef enum {
    KOVA_TRANSPORT_KIND_LOCAL_PTY = 1,
    KOVA_TRANSPORT_KIND_SYSTEM_SSH = 2,
    KOVA_TRANSPORT_KIND_REMOTE_BROKER = 3,
} kova_transport_kind_c_t;

typedef enum {
    KOVA_TRANSPORT_STATE_DISCONNECTED = 0,
    KOVA_TRANSPORT_STATE_CONNECTED = 1,
    KOVA_TRANSPORT_STATE_BACKPRESSURED = 2,
    KOVA_TRANSPORT_STATE_AUTH_FAILED = 3,
    KOVA_TRANSPORT_STATE_HOST_KEY_FAILED = 4,
    KOVA_TRANSPORT_STATE_EOF_DISCONNECTED = 5,
    KOVA_TRANSPORT_STATE_CANCELED = 6,
} kova_transport_state_c_t;

typedef struct {
    const char* host;
    const char* user;
    uint16_t port;
    uint16_t connect_timeout_sec;
    bool strict_host_key;
} kova_ssh_transport_spec_c_t;

size_t kova_pty_transport_format_ssh_command(const kova_ssh_transport_spec_c_t* spec,
                                             char* out_buf,
                                             size_t buf_cap);
uint32_t kova_pty_transport_classify_ssh_error(const char* stderr_utf8);

kova_pty_transport_t* kova_pty_transport_create(uint32_t transport_kind,
                                                uint16_t cols,
                                                uint16_t rows,
                                                size_t max_tx_pending_bytes,
                                                uint64_t broker_session_token);
void kova_pty_transport_destroy(kova_pty_transport_t* tp);

uint32_t kova_pty_transport_state(const kova_pty_transport_t* tp);
bool kova_pty_transport_write(kova_pty_transport_t* tp, const uint8_t* bytes, size_t len);
size_t kova_pty_transport_drain_tx(kova_pty_transport_t* tp, uint8_t* out_bytes, size_t max_bytes);
bool kova_pty_transport_inject_rx(kova_pty_transport_t* tp, const uint8_t* bytes, size_t len);
size_t kova_pty_transport_pump_to_vt(kova_pty_transport_t* tp,
                                     kova_vt_session_t* vt,
                                     size_t max_bytes);
bool kova_pty_transport_resize(kova_pty_transport_t* tp,
                               kova_vt_session_t* vt,
                               uint16_t new_cols,
                               uint16_t new_rows);
void kova_pty_transport_simulate_eof(kova_pty_transport_t* tp, bool broker_keeps_process_alive);
void kova_pty_transport_cancel(kova_pty_transport_t* tp);
bool kova_pty_transport_reconnect(kova_pty_transport_t* tp,
                                  uint64_t requested_broker_token,
                                  bool* out_resumed_live_process);

/* KOV-1016: Opt-in redacted event recorder & versioned KVTS v3 active-first + incremental snapshot */
#define KOVA_KVTS_SNAPSHOT_MAGIC 0x4b565453u
#define KOVA_KVTS_SNAPSHOT_VERSION 3u

typedef enum {
    KOVA_REC_EVENT_PTY_OUTPUT = 1,
    KOVA_REC_EVENT_RESIZE = 2,
    KOVA_REC_EVENT_USER_INPUT = 3,
} kova_rec_event_kind_c_t;

typedef enum {
    KOVA_SNAPSHOT_OK = 0,
    KOVA_SNAPSHOT_ERR_INVALID_ARG = 1,
    KOVA_SNAPSHOT_ERR_PERMISSION_UID = 2,
    KOVA_SNAPSHOT_ERR_BAD_MAGIC = 3,
    KOVA_SNAPSHOT_ERR_INCOMPATIBLE_VERSION = 4,
    KOVA_SNAPSHOT_ERR_TRUNCATED = 5,
    KOVA_SNAPSHOT_ERR_CHECKSUM = 6,
} kova_snapshot_status_c_t;

typedef struct {
    bool active_frame_restored;
    bool has_live_broker_process;
    uint32_t total_scrollback_rows;
    uint32_t restored_scrollback_rows;
} kova_snapshot_restore_info_c_t;

kova_vt_recorder_t* kova_vt_recorder_create(size_t max_quota_bytes);
void kova_vt_recorder_destroy(kova_vt_recorder_t* rec);
void kova_vt_recorder_set_enabled(kova_vt_recorder_t* rec, bool opt_in_enabled);
bool kova_vt_recorder_is_enabled(const kova_vt_recorder_t* rec);
void kova_vt_recorder_set_echo_enabled(kova_vt_recorder_t* rec, bool pty_echo_enabled);
bool kova_vt_recorder_record(kova_vt_recorder_t* rec,
                             uint64_t timestamp_ms,
                             uint32_t event_kind,
                             const uint8_t* payload,
                             size_t len);
size_t kova_vt_recorder_event_count(const kova_vt_recorder_t* rec);
size_t kova_vt_recorder_used_bytes(const kova_vt_recorder_t* rec);
size_t kova_vt_recorder_export_jsonl(const kova_vt_recorder_t* rec, char* out_buf, size_t buf_cap);
void kova_vt_recorder_purge(kova_vt_recorder_t* rec);

size_t kova_vt_snapshot_serialize(const kova_vt_session_t* session,
                                  uint32_t owner_uid,
                                  uint8_t* out_blob,
                                  size_t buf_cap);
uint32_t kova_vt_snapshot_restore_active_first(const uint8_t* blob,
                                               size_t blob_len,
                                               uint32_t caller_uid,
                                               bool attach_live_broker_process,
                                               kova_vt_session_t* target_session,
                                               kova_snapshot_restore_info_c_t* out_info);
uint32_t kova_vt_snapshot_restore_history_chunk(const uint8_t* blob,
                                                size_t blob_len,
                                                uint32_t caller_uid,
                                                uint32_t start_history_row,
                                                uint32_t max_rows,
                                                kova_vt_session_t* target_session,
                                                uint32_t* out_rows_loaded);

/* KOV-1013: Kitty graphics protocol (\x1b_G...;\x1b\\), image budget, partial update & 6-layer Z-order */
typedef struct {
    uint32_t max_dim_px;
    uint64_t max_single_image_bytes;
    uint64_t max_total_cache_bytes;
} kova_kitty_budget_c_t;

typedef struct {
    uint32_t image_id;
    uint32_t width_px;
    uint32_t height_px;
    uint32_t anchor_col;
    uint32_t anchor_row;
    uint32_t cols_span;
    uint32_t rows_span;
    int32_t z_index;
    uint64_t generation;
} kova_kitty_image_info_c_t;

typedef struct {
    uint32_t bg_draws;
    uint32_t under_text_image_draws;
    uint32_t glyph_draws;
    uint32_t above_text_image_draws;
    uint32_t selection_draws;
    uint32_t cursor_draws;
} kova_terminal_v3_layer_stats_c_t;

void kova_vt_session_set_kitty_budget(kova_vt_session_t* session,
                                      const kova_kitty_budget_c_t* budget);
size_t kova_vt_session_kitty_image_count(const kova_vt_session_t* session);
uint64_t kova_vt_session_kitty_resident_bytes(const kova_vt_session_t* session);
uint64_t kova_vt_session_kitty_reclaimed_bytes(const kova_vt_session_t* session);
bool kova_vt_session_kitty_get_image(const kova_vt_session_t* session,
                                     uint32_t image_id,
                                     kova_kitty_image_info_c_t* out_info);
bool kova_vt_session_kitty_update_subrect(kova_vt_session_t* session,
                                          uint32_t image_id,
                                          uint32_t x,
                                          uint32_t y,
                                          uint32_t w,
                                          uint32_t h,
                                          const uint8_t* rgba_patch,
                                          size_t rgba_len);

bool kova_terminal_render_v3_layers_to_texture(
    kova_gpu_device_t* dev,
    kova_gpu_texture_handle_c_t target_tex,
    kova_glyph_atlas_t* shared_atlas,
    kova_vt_session_t* session,
    const kova_terminal_render_opts_c_t* opts,
    bool opt_in_ligatures,
    kova_terminal_v3_layer_stats_c_t* out_stats);

/* KOV-1017: Multi-pane shared GPU/Atlas scheduler (hidden frame pause) & Web/mobile embed profiles */
typedef enum {
    KOVA_EMBED_DESKTOP_NATIVE_GPU = 1,
    KOVA_EMBED_BROWSER_WASM_WEBGPU = 2,
    KOVA_EMBED_BROWSER_WASM_CANVAS2D = 3,
    KOVA_EMBED_MOBILE_IOS_TOUCH_IME = 4,
    KOVA_EMBED_MOBILE_ANDROID_TOUCH_IME = 5,
} kova_terminal_embed_target_c_t;

typedef struct {
    uint32_t target_kind;
    bool links_desktop_native_binary;
    bool supports_local_os_pty;
    bool supports_remote_broker;
    bool supports_gpu_atlas;
    bool supports_mobile_touch_ime;
} kova_terminal_embed_profile_c_t;

bool kova_terminal_query_embed_profile(uint32_t target_kind,
                                       kova_terminal_embed_profile_c_t* out_profile);

kova_terminal_multipane_t* kova_terminal_multipane_create(kova_gpu_device_t* shared_dev,
                                                          kova_glyph_atlas_t* shared_atlas);
void kova_terminal_multipane_destroy(kova_terminal_multipane_t* mp);
bool kova_terminal_multipane_add_pane(kova_terminal_multipane_t* mp,
                                      uint32_t pane_id,
                                      kova_vt_session_t* session,
                                      kova_gpu_texture_handle_c_t pane_tex,
                                      bool visible);
bool kova_terminal_multipane_set_visible(kova_terminal_multipane_t* mp,
                                         uint32_t pane_id,
                                         bool visible);
bool kova_terminal_multipane_feed_pane(kova_terminal_multipane_t* mp,
                                       uint32_t pane_id,
                                       const uint8_t* bytes,
                                       size_t len);
uint32_t kova_terminal_multipane_render_visible(kova_terminal_multipane_t* mp,
                                                const kova_terminal_render_opts_c_t* opts);
uint64_t kova_terminal_multipane_pane_frames(const kova_terminal_multipane_t* mp,
                                             uint32_t pane_id);

/* KOV-1014 & KOV-1018: 4-pane split/tab workbench, theme config & remote block annotation/export/rerun */
kova_terminal_workbench_v3_t* kova_terminal_workbench_v3_create(void);
void kova_terminal_workbench_v3_destroy(kova_terminal_workbench_v3_t* wb);
bool kova_terminal_workbench_v3_open_pane(kova_terminal_workbench_v3_t* wb,
                                          uint32_t pane_id,
                                          uint32_t tab_id,
                                          kova_vt_session_t* session,
                                          uint32_t mirror_of_pane_id);
bool kova_terminal_workbench_v3_bind_pane_pty(kova_terminal_workbench_v3_t* wb,
                                              uint32_t pane_id,
                                              kova_pty_actor_t* pty_actor);
bool kova_terminal_workbench_v3_focus_pane(kova_terminal_workbench_v3_t* wb, uint32_t pane_id);
bool kova_terminal_workbench_v3_switch_tab(kova_terminal_workbench_v3_t* wb, uint32_t tab_id);
uint32_t kova_terminal_workbench_v3_input_owner_pane(const kova_terminal_workbench_v3_t* wb);
uint32_t kova_terminal_workbench_v3_pane_count_in_tab(const kova_terminal_workbench_v3_t* wb,
                                                      uint32_t tab_id);
bool kova_terminal_workbench_v3_send_input_to_owner(kova_terminal_workbench_v3_t* wb,
                                                    const uint8_t* bytes,
                                                    size_t len);
size_t kova_terminal_workbench_v3_save_settings(const kova_terminal_workbench_v3_t* wb,
                                                const char* theme_name,
                                                uint32_t font_px,
                                                bool ligatures_opt_in,
                                                char* out_buf,
                                                size_t buf_cap);
bool kova_terminal_workbench_v3_load_settings(kova_terminal_workbench_v3_t* wb,
                                              const char* serialized,
                                              char* out_theme_buf,
                                              size_t theme_cap,
                                              uint32_t* out_font_px,
                                              bool* out_ligatures,
                                              bool* out_local_only);

bool kova_vt_session_annotate_block(kova_vt_session_t* session,
                                    uint64_t block_id,
                                    const char* utf8_note);
size_t kova_vt_session_export_block_markdown(const kova_vt_session_t* session,
                                             uint64_t block_id,
                                             const char* host_label,
                                             char* out_buf,
                                             size_t buf_cap);
size_t kova_vt_session_build_explicit_block_rerun(const kova_vt_session_t* session,
                                                  uint64_t block_id,
                                                  bool user_explicitly_confirmed,
                                                  bool pty_echo_enabled,
                                                  char* out_buf,
                                                  size_t buf_cap);

/* TERMINA-2: Key Encoder, Native OS Clipboard PAL, Selection Copy & OSC 52 Sync */
size_t kova_terminal_encode_key(bool app_cursor_keys,
                                uint32_t key_code,
                                bool shift,
                                bool ctrl,
                                bool alt,
                                char* out_buf,
                                size_t buf_cap);
size_t kova_terminal_encode_paste(const uint8_t* utf8_ptr,
                                  size_t utf8_len,
                                  bool bracketed_paste,
                                  char* out_buf,
                                  size_t buf_cap);
uint32_t kova_terminal_clipboard_backend_kind(void);
bool kova_terminal_clipboard_set_utf8(const uint8_t* utf8_ptr, size_t utf8_len);
int64_t kova_terminal_clipboard_get_utf8(uint8_t* out_buf, size_t buf_cap);
size_t kova_vt_session_extract_selection_utf8(const kova_vt_session_t* session,
                                              char* out_buf,
                                              size_t buf_cap);
bool kova_vt_session_copy_selection_to_clipboard(const kova_vt_session_t* session);
size_t kova_vt_session_paste_clipboard_encoded(const kova_vt_session_t* session,
                                               char* out_buf,
                                               size_t buf_cap);
bool kova_vt_session_sync_osc52_to_clipboard(const kova_vt_session_t* session);

/* TERMINA-4: 6 Built-in Themes, Local TOML Config Parser & CJK IME Overlay ABI */
typedef struct {
    uint32_t theme_index;
    uint32_t fg_rgb;
    uint32_t bg_rgb;
    uint32_t cursor_rgb;
    uint32_t selection_rgb;
    uint32_t fg_bg_contrast_x100;
    uint32_t ansi[16];
} kova_terminal_theme_info_c_t;

typedef struct {
    uint32_t theme_index;
    float font_size;
    float line_height;
    float padding;
    uint32_t cursor_style;
    uint32_t scrollback_limit;
    uint32_t shell_arg_count;
    uint32_t keybinding_count;
    bool custom_glyphs;
    bool ligatures;
} kova_terminal_config_snapshot_c_t;

typedef struct {
    kova_ui_rect_c_t caret_rect;
    kova_ui_rect_c_t overlay_rect;
    uint32_t start_col;
    uint32_t row;
    uint32_t total_cells;
    uint32_t glyph_count;
    bool active;
} kova_terminal_ime_overlay_geom_c_t;

uint32_t kova_terminal_theme_count(void);
uint32_t kova_terminal_wcag_contrast_x100(uint32_t rgb_a, uint32_t rgb_b);
bool kova_terminal_theme_info(uint32_t index,
                              kova_terminal_theme_info_c_t* out_info,
                              char* out_name_buf,
                              size_t name_cap);
bool kova_terminal_theme_find_by_name(const char* name_cstr, uint32_t* out_index);

bool kova_terminal_renderer_v2_set_theme(kova_terminal_renderer_v2_t* renderer,
                                         uint32_t fg_rgb,
                                         uint32_t bg_rgb,
                                         uint32_t cursor_rgb,
                                         uint32_t sel_rgb,
                                         uint32_t cursor_style);

bool kova_terminal_ime_overlay_geometry(const kova_vt_session_t* session,
                                        kova_ui_rect_c_t node_bounds,
                                        float padding_px,
                                        float cell_w_px,
                                        float cell_h_px,
                                        kova_terminal_ime_overlay_geom_c_t* out_geom);

size_t kova_terminal_config_resolve_default_path(uint32_t backend_kind,
                                                 const char* home_dir,
                                                 const char* xdg_config_home,
                                                 const char* appdata_dir,
                                                 char* out_buf,
                                                 size_t buf_cap);

bool kova_terminal_config_parse_toml(const char* toml_utf8,
                                     size_t toml_len,
                                     kova_terminal_config_snapshot_c_t* inout_cfg,
                                     char* out_font_family_buf,
                                     size_t font_family_cap,
                                     char* out_shell_buf,
                                     size_t shell_cap,
                                     uint32_t* out_err_line,
                                     char* out_err_buf,
                                     size_t err_cap);

/* TERMINA-3: Viewport scrollback composite rendering, anti-jump pinning & scrollbar */
uint32_t kova_vt_session_scroll_offset(const kova_vt_session_t* session);
uint32_t kova_vt_session_set_scroll_offset(kova_vt_session_t* session, uint32_t offset_lines);
uint32_t kova_vt_session_scroll_viewport(kova_vt_session_t* session, int32_t delta_lines);
bool kova_vt_session_snap_to_bottom(kova_vt_session_t* session);
bool kova_vt_session_read_viewport_row(kova_vt_session_t* session,
                                       uint32_t viewport_row,
                                       kova_vt_cell_c_t* out_cells,
                                       size_t max_cells);
bool kova_vt_session_set_viewport_selection(kova_vt_session_t* session,
                                            int32_t start_history_row,
                                            uint32_t start_col,
                                            int32_t end_history_row,
                                            uint32_t end_col);
void kova_vt_session_clear_viewport_selection(kova_vt_session_t* session);
bool kova_vt_session_get_viewport_selection(const kova_vt_session_t* session,
                                            int32_t* out_start_row,
                                            uint32_t* out_start_col,
                                            int32_t* out_end_row,
                                            uint32_t* out_end_col);
bool kova_vt_session_set_search_highlights(kova_vt_session_t* session,
                                           const kova_vt_search_match_c_t* matches,
                                           size_t match_count,
                                           int32_t active_index);
void kova_vt_session_clear_search_highlights(kova_vt_session_t* session);
bool kova_vt_session_scrollbar_metrics(const kova_vt_session_t* session,
                                       float viewport_w,
                                       float viewport_h,
                                       bool* out_visible,
                                       float* out_thumb_y,
                                       float* out_thumb_h,
                                       float* out_scroll_ratio);

/* TERMINA-10: Custom Procedural Glyphs & Opt-In Ligature ABI */
typedef enum {
    KOVA_CUSTOM_GLYPH_NONE = 0,
    KOVA_CUSTOM_GLYPH_BOX_DRAWING = 1,
    KOVA_CUSTOM_GLYPH_BLOCK_ELEMENT = 2,
    KOVA_CUSTOM_GLYPH_BRAILLE = 3,
    KOVA_CUSTOM_GLYPH_POWERLINE = 4,
} kova_custom_glyph_kind_c_t;

uint32_t kova_terminal_classify_custom_glyph(uint32_t codepoint);
bool kova_terminal_rasterize_custom_glyph_alpha(uint32_t codepoint,
                                                uint32_t cell_w_px,
                                                uint32_t cell_h_px,
                                                float dpi_scale,
                                                uint8_t* out_alpha_buf,
                                                size_t out_buf_cap);
uint32_t kova_terminal_match_ligature_at(const kova_vt_session_t* session,
                                         uint32_t row,
                                         uint32_t col);
bool kova_terminal_renderer_v2_set_glyph_opts(kova_terminal_renderer_v2_t* renderer,
                                              bool custom_glyphs,
                                              bool ligatures);

/* ========================================================================== */
/* TERMINA-16: Recursive Split Tree, Tabs, Zoom, Close Guard, CWD Inheritance, */
/*             Smart Selection & Zero-Alloc On-Demand Hover Scanner           */
/* ========================================================================== */

typedef struct kova_terminal_split_wb kova_terminal_split_wb_t;

typedef enum {
    KOVA_SPLIT_DIR_HORIZONTAL = 0,
    KOVA_SPLIT_DIR_VERTICAL = 1,
} kova_terminal_split_dir_c_t;

typedef enum {
    KOVA_FOCUS_DIR_LEFT = 0,
    KOVA_FOCUS_DIR_RIGHT = 1,
    KOVA_FOCUS_DIR_UP = 2,
    KOVA_FOCUS_DIR_DOWN = 3,
} kova_terminal_focus_dir_c_t;

typedef enum {
    KOVA_CLOSE_PANE_OK = 0,
    KOVA_CLOSE_PANE_BLOCKED_FOREGROUND = 1,
    KOVA_CLOSE_PANE_NOT_FOUND = 2,
} kova_terminal_close_pane_status_c_t;

typedef enum {
    KOVA_HOVER_TARGET_NONE = 0,
    KOVA_HOVER_TARGET_EXPLICIT_OSC8_URL = 1,
    KOVA_HOVER_TARGET_IMPLICIT_URL = 2,
    KOVA_HOVER_TARGET_FILE_LINE_COL = 3,
} kova_terminal_hover_kind_c_t;

typedef struct {
    uint32_t pane_id;
    uint32_t tab_id;
    float x;
    float y;
    float w;
    float h;
    uint32_t cols;
    uint32_t rows;
    bool zoomed;
} kova_terminal_pane_layout_c_t;

typedef struct {
    uint32_t kind;
    uint32_t col_start;
    uint32_t col_end;
    uint32_t line;
    uint32_t column;
    uint32_t target_len;
} kova_terminal_hover_target_c_t;

kova_terminal_split_wb_t* kova_terminal_split_wb_create(void);
void kova_terminal_split_wb_destroy(kova_terminal_split_wb_t* wb);
bool kova_terminal_split_wb_open_tab(kova_terminal_split_wb_t* wb,
                                     uint32_t tab_id,
                                     uint32_t pane_id,
                                     kova_vt_session_t* session,
                                     const char* initial_cwd_or_null);
bool kova_terminal_split_wb_split_pane(kova_terminal_split_wb_t* wb,
                                       uint32_t target_pane_id,
                                       uint32_t new_pane_id,
                                       kova_vt_session_t* new_session,
                                       uint32_t split_dir,
                                       uint32_t ratio_x1000,
                                       uint32_t* out_split_node_id);
bool kova_terminal_split_wb_resize_splitter(kova_terminal_split_wb_t* wb,
                                            uint32_t split_node_id,
                                            uint32_t new_ratio_x1000);
size_t kova_terminal_split_wb_compute_layout(kova_terminal_split_wb_t* wb,
                                             uint32_t tab_id,
                                             float viewport_w,
                                             float viewport_h,
                                             float cell_w,
                                             float cell_h,
                                             float padding_px,
                                             float splitter_px,
                                             bool apply_vt_resize,
                                             kova_terminal_pane_layout_c_t* out_rects,
                                             size_t max_rects);
bool kova_terminal_split_wb_focus_pane(kova_terminal_split_wb_t* wb, uint32_t pane_id);
bool kova_terminal_split_wb_switch_tab(kova_terminal_split_wb_t* wb, uint32_t tab_id);
uint32_t kova_terminal_split_wb_active_tab(const kova_terminal_split_wb_t* wb);
uint32_t kova_terminal_split_wb_focused_pane(const kova_terminal_split_wb_t* wb);
uint32_t kova_terminal_split_wb_toggle_zoom(kova_terminal_split_wb_t* wb);
uint32_t kova_terminal_split_wb_zoomed_pane(const kova_terminal_split_wb_t* wb, uint32_t tab_id);
uint32_t kova_terminal_split_wb_focus_direction(kova_terminal_split_wb_t* wb,
                                                uint32_t direction,
                                                float viewport_w,
                                                float viewport_h,
                                                float cell_w,
                                                float cell_h,
                                                float padding_px,
                                                float splitter_px);
uint32_t kova_terminal_split_wb_close_pane(kova_terminal_split_wb_t* wb,
                                           uint32_t pane_id,
                                           bool has_foreground_process,
                                           bool user_confirmed);
size_t kova_terminal_split_wb_pane_cwd(const kova_terminal_split_wb_t* wb,
                                       uint32_t pane_id,
                                       char* out_buf,
                                       size_t buf_cap);
uint32_t kova_terminal_multipane_sync_split_wb_visibility(kova_terminal_multipane_t* mp,
                                                          const kova_terminal_split_wb_t* wb);

bool kova_terminal_select_word_at(const kova_vt_session_t* session,
                                  uint32_t col,
                                  uint32_t row,
                                  bool include_path_chars,
                                  bool include_url_chars,
                                  uint32_t* out_col_start,
                                  uint32_t* out_col_end);
bool kova_terminal_select_logical_line_at(const kova_vt_session_t* session,
                                          uint32_t row,
                                          uint32_t* out_start_row,
                                          uint32_t* out_end_row);
size_t kova_terminal_extract_rect_selection_utf8(const kova_vt_session_t* session,
                                                 uint32_t start_row,
                                                 uint32_t start_col,
                                                 uint32_t end_row,
                                                 uint32_t end_col,
                                                 char* out_utf8,
                                                 size_t buf_cap);
int32_t kova_terminal_drag_edge_autoscroll(float pointer_y,
                                           float viewport_top,
                                           float viewport_bottom,
                                           float cell_height_px,
                                           int32_t max_lines_per_tick);
bool kova_terminal_scan_hover_at(const kova_vt_session_t* session,
                                 uint32_t col,
                                 uint32_t row,
                                 bool cmd_or_ctrl_held,
                                 kova_terminal_hover_target_c_t* out_meta,
                                 char* out_target_buf,
                                 size_t target_cap);

/* TERMINA-7: DECSCUSR cursor style (0..6) & XTWINOPS cell pixel size */
uint32_t kova_vt_session_cursor_style(const kova_vt_session_t* session);
bool kova_vt_session_set_cell_pixel_size(kova_vt_session_t* session,
                                         uint32_t cell_w_px,
                                         uint32_t cell_h_px);

/* TERMINA-17: Keyboard-Only Vi Copy Mode & Full-Screen Quick Hints ABI */
typedef struct kova_terminal_vi_copy kova_terminal_vi_copy_t;
typedef struct kova_terminal_quick_hints kova_terminal_quick_hints_t;

typedef enum {
    KOVA_VI_SEL_NONE = 0,
    KOVA_VI_SEL_CHAR = 1,
    KOVA_VI_SEL_LINE = 2,
    KOVA_VI_SEL_BLOCK = 3,
} kova_vi_select_mode_c_t;

typedef enum {
    KOVA_VI_ACT_NONE = 0,
    KOVA_VI_ACT_MOVED = 1,
    KOVA_VI_ACT_YANKED = 2,
    KOVA_VI_ACT_EXITED = 3,
    KOVA_VI_ACT_SEARCH_UPDATED = 4,
    KOVA_VI_ACT_SEARCH_FOUND = 5,
    KOVA_VI_ACT_SEARCH_NOT_FOUND = 6,
} kova_vi_action_c_t;

typedef enum {
    KOVA_HINT_KIND_URL = 1,
    KOVA_HINT_KIND_PATH = 2,
    KOVA_HINT_KIND_GIT_SHA = 3,
    KOVA_HINT_KIND_IP = 4,
    KOVA_HINT_KIND_TOKEN = 5,
} kova_hint_kind_c_t;

typedef enum {
    KOVA_HINT_ACT_NONE = 0,
    KOVA_HINT_ACT_PREFIX = 1,
    KOVA_HINT_ACT_COPIED = 2,
    KOVA_HINT_ACT_OPEN_OR_PASTE = 3,
    KOVA_HINT_ACT_CANCELED = 4,
} kova_hint_action_c_t;

typedef struct {
    bool active;
    int64_t cursor_row;
    uint32_t cursor_col;
    uint32_t select_mode;
    int64_t anchor_row;
    uint32_t anchor_col;
    bool search_input_active;
} kova_vi_copy_snapshot_c_t;

typedef struct {
    uint32_t kind;
    uint32_t viewport_row;
    uint32_t start_col;
    uint32_t end_col;
    uint8_t label0;
    uint8_t label1;
    uint8_t label_len;
    uint8_t reserved;
    uint32_t text_off;
    uint32_t text_len;
} kova_quick_hint_entry_c_t;

kova_terminal_vi_copy_t* kova_terminal_vi_copy_create(void);
void kova_terminal_vi_copy_destroy(kova_terminal_vi_copy_t* vi);
bool kova_terminal_vi_copy_enter(kova_terminal_vi_copy_t* vi, kova_vt_session_t* session);
void kova_terminal_vi_copy_exit(kova_terminal_vi_copy_t* vi, kova_vt_session_t* session);
uint32_t kova_terminal_vi_copy_handle_key(kova_terminal_vi_copy_t* vi,
                                          kova_vt_session_t* session,
                                          uint32_t key_code,
                                          uint8_t modifiers);
bool kova_terminal_vi_copy_snapshot(const kova_terminal_vi_copy_t* vi,
                                    kova_vi_copy_snapshot_c_t* out_snap);
size_t kova_terminal_vi_copy_last_yanked(const kova_terminal_vi_copy_t* vi,
                                         char* out_buf,
                                         size_t buf_cap);

kova_terminal_quick_hints_t* kova_terminal_quick_hints_create(void);
void kova_terminal_quick_hints_destroy(kova_terminal_quick_hints_t* hints);
uint32_t kova_terminal_quick_hints_scan(kova_terminal_quick_hints_t* hints,
                                        const kova_vt_session_t* session);
void kova_terminal_quick_hints_exit(kova_terminal_quick_hints_t* hints);
uint32_t kova_terminal_quick_hints_handle_key(kova_terminal_quick_hints_t* hints,
                                              uint32_t key_code,
                                              uint8_t modifiers);
bool kova_terminal_quick_hints_is_active(const kova_terminal_quick_hints_t* hints);
uint32_t kova_terminal_quick_hints_count(const kova_terminal_quick_hints_t* hints);
bool kova_terminal_quick_hints_get_entry(const kova_terminal_quick_hints_t* hints,
                                         uint32_t index,
                                         kova_quick_hint_entry_c_t* out_entry,
                                         char* out_text_buf,
                                         size_t text_cap);
size_t kova_terminal_quick_hints_last_matched(const kova_terminal_quick_hints_t* hints,
                                              char* out_buf,
                                              size_t buf_cap);
bool kova_terminal_renderer_v2_set_quick_hints(kova_terminal_renderer_v2_t* renderer,
                                               kova_terminal_quick_hints_t* hints);

/* TERMINA-14: Shell integration sticky command header, prompt jump & block output copy */
typedef struct {
    bool visible;
    uint64_t block_id;
    int32_t prompt_row;
    int32_t exit_code;
    uint64_t duration_ms;
    bool finished;
    bool collapsed;
} kova_terminal_sticky_header_c_t;

bool kova_vt_session_sticky_header_state(const kova_vt_session_t* session,
                                         kova_terminal_sticky_header_c_t* out_state,
                                         char* out_cmd_buf,
                                         size_t cmd_cap);
uint64_t kova_vt_session_click_sticky_header(kova_vt_session_t* session);
uint64_t kova_vt_session_jump_prompt(kova_vt_session_t* session, int32_t direction);
size_t kova_vt_session_copy_block_output(kova_vt_session_t* session,
                                         uint64_t block_id,
                                         bool include_command,
                                         char* out_buf,
                                         size_t buf_cap);
bool kova_vt_session_copy_block_to_clipboard(kova_vt_session_t* session,
                                             uint64_t block_id,
                                             bool include_command);
bool kova_vt_session_toggle_block_collapsed(kova_vt_session_t* session, uint64_t block_id);

/* TERMINA-22: Built-in Terminal Inspector Sidebar & Controlled Agent/CDP API */
/* ========================================================================== */

typedef struct kova_terminal_inspector kova_terminal_inspector_t;
typedef struct kova_terminal_agent_bridge kova_terminal_agent_bridge_t;

#define KOVA_TRACE_DIR_RX 1u
#define KOVA_TRACE_DIR_TX 2u
#define KOVA_TRACE_DIR_ALL 3u

#define KOVA_TRACE_CAT_TEXT 1u
#define KOVA_TRACE_CAT_CSI 2u
#define KOVA_TRACE_CAT_OSC 4u
#define KOVA_TRACE_CAT_ESC 8u
#define KOVA_TRACE_CAT_APC_DCS 16u
#define KOVA_TRACE_CAT_CONTROL 32u
#define KOVA_TRACE_CAT_ALL 63u

#define KOVA_AGENT_CAP_READ_VIEWPORT 1u
#define KOVA_AGENT_CAP_READ_BLOCK 2u
#define KOVA_AGENT_CAP_SUBMIT_CMD 4u
#define KOVA_AGENT_CAP_INTERRUPT 8u
#define KOVA_AGENT_CAP_ALL 15u

typedef enum {
    KOVA_AGENT_OK = 0,
    KOVA_AGENT_ERR_UNAUTHORIZED = 1,
    KOVA_AGENT_ERR_SENSITIVE_MODE = 2,
    KOVA_AGENT_ERR_HUMAN_TAKEOVER_ACTIVE = 3,
    KOVA_AGENT_ERR_UNTRUSTED_OUTPUT_BLOCKED = 4,
    KOVA_AGENT_ERR_BLOCK_NOT_FOUND = 5,
    KOVA_AGENT_ERR_CANCELED = 6,
} kova_agent_bridge_status_c_t;

typedef enum {
    KOVA_AGENT_OP_RUNNING = 0,
    KOVA_AGENT_OP_EXITED = 1,
    KOVA_AGENT_OP_CANCELED_HUMAN = 2,
} kova_agent_op_state_c_t;

typedef enum {
    KOVA_OSC7577_SIG_NONE = 0,
    KOVA_OSC7577_SIG_VERIFIED = 1,
    KOVA_OSC7577_SIG_INVALID = 2,
    KOVA_OSC7577_SIG_UNTRUSTED = 3,
} kova_osc7577_sig_state_c_t;

typedef struct {
    uint32_t col;
    uint32_t row;
    uint32_t codepoint;
    uint32_t fg_rgb;
    uint32_t bg_rgb;
    uint8_t display_width;
    uint8_t attrs;
    bool is_wide_cont;
    uint8_t pad0;
    uint32_t hyperlink_kind;
    uint32_t hyperlink_line;
    uint32_t hyperlink_col;
} kova_inspector_cell_info_c_t;

typedef struct {
    uint32_t cols;
    uint32_t rows;
    uint32_t cursor_col;
    uint32_t cursor_row;
    uint32_t scroll_top;
    uint32_t scroll_bottom;
    uint32_t kitty_kbd_flags;
    bool cursor_visible;
    bool alternate_screen;
    bool app_cursor_keys;
    bool auto_wrap;
    bool origin_mode;
    bool bracketed_paste;
    bool focus_reporting;
    bool mouse_sgr_1006;
    bool sync_output_2026;
} kova_inspector_modes_c_t;

typedef struct {
    uint64_t seq;
    uint64_t timestamp_ms;
    uint8_t direction;
    uint8_t category;
    bool masked;
    uint8_t pad0;
    uint32_t raw_byte_len;
} kova_inspector_trace_entry_c_t;

typedef struct {
    uint32_t dirty_rows_last_frame;
    uint32_t glyph_draws_last_frame;
    uint32_t atlas_hit_rate_permille;
    uint32_t parse_us;
    uint32_t render_us;
    uint32_t scrollback_active_lines;
    uint32_t scrollback_compressed_lines;
    uint32_t pad0;
    uint64_t atlas_hits;
    uint64_t atlas_misses;
    uint64_t scrollback_active_bytes;
    uint64_t scrollback_saved_bytes;
} kova_inspector_perf_ledger_c_t;

typedef struct {
    uint64_t osc7501_updated_ms;
    bool osc7577_resume_present;
    uint8_t pad0;
    uint16_t pad1;
    uint32_t osc7577_sig_state;
    uint32_t detection_tier;
} kova_inspector_agent_telemetry_c_t;

typedef struct {
    uint64_t seq;
    uint64_t timestamp_ms;
    uint32_t token_id;
    uint32_t outcome;
} kova_agent_audit_entry_c_t;

kova_terminal_inspector_t* kova_terminal_inspector_create(uint32_t max_trace_entries);
void kova_terminal_inspector_destroy(kova_terminal_inspector_t* ins);
void kova_terminal_inspector_set_open(kova_terminal_inspector_t* ins, bool open);
bool kova_terminal_inspector_is_open(const kova_terminal_inspector_t* ins);
void kova_terminal_inspector_set_trace_paused(kova_terminal_inspector_t* ins, bool paused);
void kova_terminal_inspector_set_trace_filter(kova_terminal_inspector_t* ins, uint8_t dir_mask, uint8_t cat_mask);
bool kova_terminal_inspector_inspect_cell(const kova_vt_session_t* session,
                                          uint32_t col,
                                          uint32_t row,
                                          kova_inspector_cell_info_c_t* out_cell,
                                          char* out_link_buf,
                                          size_t link_cap);
bool kova_terminal_inspector_snapshot_modes(const kova_vt_session_t* session,
                                            uint32_t kitty_kbd_flags,
                                            kova_inspector_modes_c_t* out_modes);
bool kova_terminal_inspector_record_trace(kova_terminal_inspector_t* ins,
                                          const kova_vt_session_t* session,
                                          uint8_t direction,
                                          const uint8_t* bytes,
                                          size_t len,
                                          uint64_t timestamp_ms,
                                          bool pty_echo_enabled);
size_t kova_terminal_inspector_trace_count(const kova_terminal_inspector_t* ins);
bool kova_terminal_inspector_get_trace(const kova_terminal_inspector_t* ins,
                                       size_t index,
                                       kova_inspector_trace_entry_c_t* out_entry,
                                       char* out_decoded_buf,
                                       size_t buf_cap);
bool kova_terminal_inspector_record_perf(kova_terminal_inspector_t* ins,
                                         const kova_vt_session_t* session,
                                         uint32_t dirty_rows,
                                         uint32_t glyph_draws,
                                         uint64_t atlas_hits,
                                         uint64_t atlas_misses,
                                         uint32_t parse_us,
                                         uint32_t render_us);
bool kova_terminal_inspector_get_perf(const kova_terminal_inspector_t* ins,
                                      kova_inspector_perf_ledger_c_t* out_perf);
bool kova_terminal_inspector_record_osc7501(kova_terminal_inspector_t* ins,
                                            const char* payload,
                                            size_t payload_len,
                                            uint64_t now_ms);
bool kova_terminal_inspector_record_osc7577(kova_terminal_inspector_t* ins,
                                            uint32_t sig_state,
                                            const char* signer_id);
bool kova_terminal_inspector_set_detection_tier(kova_terminal_inspector_t* ins,
                                                uint32_t tier,
                                                const char* label);
bool kova_terminal_inspector_get_agent_telemetry(const kova_terminal_inspector_t* ins,
                                                 kova_inspector_agent_telemetry_c_t* out_meta,
                                                 char* out_agent_buf,
                                                 size_t agent_cap,
                                                 char* out_status_buf,
                                                 size_t status_cap,
                                                 char* out_signer_buf,
                                                 size_t signer_cap);

kova_terminal_agent_bridge_t* kova_terminal_agent_bridge_create(void);
void kova_terminal_agent_bridge_destroy(kova_terminal_agent_bridge_t* br);
uint32_t kova_terminal_agent_bridge_register_token(kova_terminal_agent_bridge_t* br,
                                                   uint32_t token_id,
                                                   const char* secret,
                                                   uint32_t caps_mask,
                                                   uint64_t expires_at_ms,
                                                   bool from_terminal_output,
                                                   uint64_t now_ms);
bool kova_terminal_agent_bridge_revoke_token(kova_terminal_agent_bridge_t* br,
                                             uint32_t token_id,
                                             uint64_t now_ms);
void kova_terminal_agent_bridge_set_privacy_state(kova_terminal_agent_bridge_t* br,
                                                  bool pty_echo_enabled,
                                                  bool sensitive_prompt_override);
uint32_t kova_terminal_agent_bridge_submit_command(kova_terminal_agent_bridge_t* br,
                                                   kova_vt_session_t* session,
                                                   kova_pty_actor_t* pty_actor,
                                                   uint32_t token_id,
                                                   const char* secret,
                                                   const uint8_t* cmd_utf8,
                                                   size_t cmd_len,
                                                   uint64_t block_id,
                                                   bool from_terminal_output,
                                                   uint64_t now_ms,
                                                   uint64_t* out_op_id);
bool kova_terminal_agent_bridge_mark_op_exited(kova_terminal_agent_bridge_t* br,
                                               uint64_t op_id,
                                               int32_t exit_code);
uint32_t kova_terminal_agent_bridge_await_block_exit(const kova_terminal_agent_bridge_t* br,
                                                     uint32_t token_id,
                                                     const char* secret,
                                                     uint64_t op_id,
                                                     uint64_t now_ms,
                                                     uint32_t* out_op_state,
                                                     int32_t* out_exit_code);
uint32_t kova_terminal_agent_bridge_read_block_output(kova_terminal_agent_bridge_t* br,
                                                      const kova_vt_session_t* session,
                                                      uint32_t token_id,
                                                      const char* secret,
                                                      uint64_t block_id,
                                                      uint64_t now_ms,
                                                      kova_command_block_c_t* out_block);
uint32_t kova_terminal_agent_bridge_read_viewport_cdp_json(kova_terminal_agent_bridge_t* br,
                                                           const kova_vt_session_t* session,
                                                           uint32_t token_id,
                                                           const char* secret,
                                                           uint64_t now_ms,
                                                           char* out_json_buf,
                                                           size_t buf_cap,
                                                           size_t* out_written);
uint32_t kova_terminal_agent_bridge_send_interrupt(kova_terminal_agent_bridge_t* br,
                                                   kova_pty_actor_t* pty_actor,
                                                   uint32_t token_id,
                                                   const char* secret,
                                                   uint64_t now_ms);
uint32_t kova_terminal_agent_bridge_human_takeover(kova_terminal_agent_bridge_t* br,
                                                   kova_pty_actor_t* pty_actor,
                                                   uint64_t now_ms);
void kova_terminal_agent_bridge_resume_agent(kova_terminal_agent_bridge_t* br, uint64_t now_ms);
size_t kova_terminal_agent_bridge_audit_count(const kova_terminal_agent_bridge_t* br);
bool kova_terminal_agent_bridge_get_audit(const kova_terminal_agent_bridge_t* br,
                                          size_t index,
                                          kova_agent_audit_entry_c_t* out_entry,
                                          char* out_actor_buf,
                                          size_t actor_cap,
                                          char* out_action_buf,
                                          size_t action_cap,
                                          char* out_detail_buf,
                                          size_t detail_cap);

/* TERMINA-18: Real System OpenSSH Transport, SSH_ASKPASS IPC & ~/.ssh/config Discovery */
typedef enum {
    KOVA_SSH_ASKPASS_PROMPT_UNKNOWN = 0,
    KOVA_SSH_ASKPASS_PROMPT_HOST_KEY_FIRST_TIME = 1,
    KOVA_SSH_ASKPASS_PROMPT_HOST_KEY_TAMPERING = 2,
    KOVA_SSH_ASKPASS_PROMPT_PASSWORD = 3,
    KOVA_SSH_ASKPASS_PROMPT_PASSPHRASE = 4,
    KOVA_SSH_ASKPASS_PROMPT_OTP_2FA = 5,
} kova_ssh_askpass_prompt_kind_c_t;

typedef struct {
    const char* host;
    const char* user;
    const char* identity_file;
    const char* proxy_jump;
    uint16_t port;
    uint16_t server_alive_interval_sec;
    uint16_t connect_timeout_sec;
    uint8_t strict_host_key_mode; /* 0 = accept-new, 1 = yes, 2 = ask */
    bool interactive_auth;
    bool forward_agent;
} kova_ssh_launch_spec_c_t;

typedef struct {
    uint16_t port;
    bool forward_agent;
    uint8_t reserved;
    char alias[128];
    char hostname[256];
    char user[128];
    char identity_file[256];
    char proxy_jump[256];
} kova_ssh_config_host_c_t;

uint32_t kova_ssh_classify_askpass_prompt(const char* prompt_utf8, size_t prompt_len);
bool kova_ssh_is_host_key_tampering_blocked(uint32_t prompt_kind);
void kova_ssh_secure_zero(void* ptr, size_t len);
bool kova_ssh_probe_system_version(const char* ssh_bin_or_null, char* out_buf, size_t buf_cap);
size_t kova_ssh_format_interactive_command(const kova_ssh_launch_spec_c_t* spec,
                                           char* out_buf,
                                           size_t buf_cap);
size_t kova_ssh_config_parse_hosts(const char* config_utf8,
                                   size_t config_len,
                                   kova_ssh_config_host_c_t* out_hosts,
                                   size_t max_hosts);
size_t kova_ssh_config_discover_file(const char* config_path_or_null,
                                     kova_ssh_config_host_c_t* out_hosts,
                                     size_t max_hosts);
kova_pty_actor_t* kova_ssh_pty_actor_spawn_interactive(const char* prog,
                                                       const char* const* argv,
                                                       uint16_t cols,
                                                       uint16_t rows,
                                                       size_t ring_capacity_bytes,
                                                       const char* askpass_bin,
                                                       const char* askpass_endpoint,
                                                       const char* askpass_token);

/* TERMINA-31: Zero-Install SSH Semantic Data Lens ABI */
typedef struct kova_terminal_lens kova_terminal_lens_t;

typedef enum {
    KOVA_LENS_MODE_RAW = 0,
    KOVA_LENS_MODE_LENS = 1,
} kova_lens_mode_c_t;

typedef enum {
    KOVA_LENS_DIALECT_NONE = 0,
    KOVA_LENS_DIALECT_SQL_BOX_TABLE = 1,
    KOVA_LENS_DIALECT_SQL_VERTICAL_CARDS = 2,
    KOVA_LENS_DIALECT_REDIS_KV_STREAM = 3,
    KOVA_LENS_DIALECT_JSONL_TABLE = 4,
    KOVA_LENS_DIALECT_JSON_TREE = 5,
} kova_lens_dialect_c_t;

typedef enum {
    KOVA_LENS_COL_STRING = 0,
    KOVA_LENS_COL_NUMBER = 1,
    KOVA_LENS_COL_TIMESTAMP = 2,
} kova_lens_col_type_c_t;

typedef enum {
    KOVA_LENS_EXPORT_CSV = 1,
    KOVA_LENS_EXPORT_TSV = 2,
    KOVA_LENS_EXPORT_MARKDOWN = 3,
    KOVA_LENS_EXPORT_JSON = 4,
    KOVA_LENS_EXPORT_SQL_INSERT = 5,
} kova_lens_export_format_c_t;

typedef struct {
    uint32_t dialect;
    uint32_t mode;
    uint32_t col_count;
    uint32_t total_rows;
    uint32_t visible_rows;
    uint32_t tree_node_count;
    bool sticky_header;
    bool truncated_by_cap;
} kova_data_lens_summary_c_t;

kova_terminal_lens_t* kova_terminal_lens_create(void);
void kova_terminal_lens_destroy(kova_terminal_lens_t* lens);
bool kova_terminal_lens_should_auto_trigger(bool is_alt_screen, bool block_closed, uint64_t idle_ms);
uint32_t kova_terminal_lens_analyze_session(kova_terminal_lens_t* lens,
                                            const kova_vt_session_t* session,
                                            uint32_t max_lines);
bool kova_terminal_lens_summary(const kova_terminal_lens_t* lens,
                                kova_data_lens_summary_c_t* out_summary);
uint32_t kova_terminal_lens_set_mode(kova_terminal_lens_t* lens, uint32_t mode);
bool kova_terminal_lens_sort(kova_terminal_lens_t* lens, uint32_t col, bool ascending);
uint32_t kova_terminal_lens_set_filter(kova_terminal_lens_t* lens,
                                       const char* query_ptr,
                                       size_t query_len);
uint32_t kova_terminal_lens_set_col_width(kova_terminal_lens_t* lens, uint32_t col, uint32_t width_px);
uint32_t kova_terminal_lens_autofit_col(kova_terminal_lens_t* lens, uint32_t col);
uint32_t kova_terminal_lens_col_width(const kova_terminal_lens_t* lens, uint32_t col);
uint32_t kova_terminal_lens_col_type(const kova_terminal_lens_t* lens, uint32_t col);
size_t kova_terminal_lens_header(const kova_terminal_lens_t* lens,
                                 uint32_t col,
                                 char* out_buf,
                                 size_t buf_cap);
size_t kova_terminal_lens_cell(const kova_terminal_lens_t* lens,
                               uint32_t visible_row_idx,
                               uint32_t col,
                               char* out_buf,
                               size_t buf_cap);
size_t kova_terminal_lens_export(const kova_terminal_lens_t* lens,
                                 uint32_t format,
                                 char* out_buf,
                                 size_t buf_cap);

/* TERMINA-8: Dynamic Colors (OSC 4/10/11/12/104/110-112) & Rich SGR Decorations */
enum {
    KOVA_VT_ATTR_STRIKETHROUGH = 64,
    KOVA_VT_ATTR_HIDDEN = 128,
};

enum {
    KOVA_VT_UL_NONE = 0,
    KOVA_VT_UL_SINGLE = 1,
    KOVA_VT_UL_DOUBLE = 2,
    KOVA_VT_UL_CURLY = 3,
    KOVA_VT_UL_DOTTED = 4,
    KOVA_VT_UL_DASHED = 5,
};

bool kova_vt_session_set_theme_colors(kova_vt_session_t* session,
                                      uint32_t fg_rgb,
                                      uint32_t bg_rgb,
                                      uint32_t cursor_rgb);
bool kova_vt_session_get_dynamic_colors(const kova_vt_session_t* session,
                                        uint32_t* out_fg_rgb,
                                        uint32_t* out_bg_rgb,
                                        uint32_t* out_cursor_rgb);
uint32_t kova_vt_session_get_palette_color(const kova_vt_session_t* session,
                                           uint32_t index);
bool kova_vt_session_get_cell_decor(const kova_vt_session_t* session,
                                    uint32_t col,
                                    uint32_t row,
                                    uint8_t* out_ul_style,
                                    bool* out_has_ul_color,
                                    uint32_t* out_ul_rgb,
                                    bool* out_overline);

/* TERMINA-15: PTY TTY Flags Probe & Idle-Gated Native Multiline Command Editor ABI */
#define KOVA_TTY_FLAG_ECHO   (1u << 0)
#define KOVA_TTY_FLAG_ICANON (1u << 1)
#define KOVA_TTY_FLAG_KNOWN  (1u << 2)

bool kova_pty_actor_query_tty_flags(const kova_pty_actor_t* actor, uint32_t* out_flags);

typedef struct kova_terminal_cmd_editor kova_terminal_cmd_editor_t;

typedef enum {
    KOVA_CMD_FALLBACK_NONE = 0,
    KOVA_CMD_FALLBACK_OPT_OUT = 1,
    KOVA_CMD_FALLBACK_NOT_IDLE = 2,
    KOVA_CMD_FALLBACK_ALT_SCREEN = 3,
    KOVA_CMD_FALLBACK_NO_ECHO_SECRET = 4,
    KOVA_CMD_FALLBACK_UNVERIFIED_SUBSHELL_OR_SSH = 5,
    KOVA_CMD_FALLBACK_REPL_PROMPT = 6,
    KOVA_CMD_FALLBACK_SUBMITTED = 7,
    KOVA_CMD_FALLBACK_CTRL_C = 8,
} kova_cmd_fallback_reason_c_t;

typedef enum {
    KOVA_CMD_ED_ACT_BYPASS_RAW = 0,
    KOVA_CMD_ED_ACT_UPDATED = 1,
    KOVA_CMD_ED_ACT_SUBMITTED = 2,
    KOVA_CMD_ED_ACT_CTRL_C_RAW = 3,
} kova_cmd_editor_action_c_t;

typedef struct {
    bool enabled;
    bool secret_mode_active;
    bool has_selection;
    uint32_t fallback_reason;
    uint32_t caret_byte_offset;
    uint32_t caret_row;
    uint32_t caret_col;
    uint32_t line_count;
    uint32_t sel_start;
    uint32_t sel_end;
    uint32_t buffer_len;
    uint32_t ghost_len;
    uint32_t history_count;
} kova_cmd_editor_snapshot_c_t;

kova_terminal_cmd_editor_t* kova_terminal_cmd_editor_create(void);
void kova_terminal_cmd_editor_destroy(kova_terminal_cmd_editor_t* ed);
bool kova_terminal_cmd_editor_set_opt_in(kova_terminal_cmd_editor_t* ed, bool enabled);
bool kova_terminal_cmd_editor_sync_state(kova_terminal_cmd_editor_t* ed,
                                         bool opt_in,
                                         uint32_t shell_phase,
                                         bool alt_screen,
                                         bool echo_enabled,
                                         bool unverified_subshell_or_ssh,
                                         const char* prompt_cstr_or_null);
bool kova_terminal_cmd_editor_sync_pty(kova_terminal_cmd_editor_t* ed,
                                       kova_pty_actor_t* actor,
                                       bool subshell_or_ssh_unverified);
bool kova_terminal_cmd_editor_snapshot(const kova_terminal_cmd_editor_t* ed,
                                       kova_cmd_editor_snapshot_c_t* out_snap);
size_t kova_terminal_cmd_editor_get_buffer(const kova_terminal_cmd_editor_t* ed,
                                           char* out_buf,
                                           size_t buf_cap);
size_t kova_terminal_cmd_editor_get_ghost_suffix(const kova_terminal_cmd_editor_t* ed,
                                                 char* out_buf,
                                                 size_t buf_cap);
bool kova_terminal_cmd_editor_add_history(kova_terminal_cmd_editor_t* ed, const char* cmd_cstr);
size_t kova_terminal_cmd_editor_history_count(const kova_terminal_cmd_editor_t* ed);
size_t kova_terminal_cmd_editor_history_get(const kova_terminal_cmd_editor_t* ed,
                                            size_t index,
                                            char* out_buf,
                                            size_t buf_cap);
uint32_t kova_terminal_cmd_editor_click(kova_terminal_cmd_editor_t* ed,
                                        int32_t row,
                                        int32_t col,
                                        bool extend_sel);
bool kova_terminal_cmd_editor_insert_text(kova_terminal_cmd_editor_t* ed,
                                          const char* utf8_ptr,
                                          size_t utf8_len);
uint32_t kova_terminal_cmd_editor_handle_key(kova_terminal_cmd_editor_t* ed,
                                             uint32_t key_code,
                                             uint8_t modifiers,
                                             kova_pty_actor_t* optional_pty_actor,
                                             char* out_payload,
                                             size_t payload_cap,
                                             size_t* out_payload_len);

/* TERMINA-13: Desktop Notifications (OSC 9 / 99 / 777), Non-Flashing Visual Bell & Scroll-Anchored Images */
typedef struct {
    uint64_t seq;
    uint32_t protocol; /* 9, 99, 777 */
    uint32_t urgency;  /* 0=low, 1=normal, 2=critical */
    uint64_t timestamp_ms;
    uint32_t id_len;
    uint32_t title_len;
    uint32_t body_len;
} kova_terminal_notification_meta_c_t;

size_t kova_vt_session_notification_count(const kova_vt_session_t* session);
bool kova_vt_session_pop_notification(kova_vt_session_t* session,
                                      kova_terminal_notification_meta_c_t* out_meta,
                                      char* out_id,
                                      size_t id_cap,
                                      char* out_title,
                                      size_t title_cap,
                                      char* out_body,
                                      size_t body_cap);
bool kova_vt_session_visual_bell_state(const kova_vt_session_t* session,
                                       uint64_t now_ms,
                                       bool* out_active,
                                       float* out_intensity);
bool kova_vt_session_image_viewport_rect(const kova_vt_session_t* session,
                                         uint32_t image_id,
                                         int32_t* out_vp_row,
                                         uint32_t* out_col,
                                         uint32_t* out_cols_span,
                                         uint32_t* out_rows_span,
                                         bool* out_visible);

/* TERMINA-9: Kitty Keyboard Protocol (`CSI u`), xterm `modifyOtherKeys` & Fine Mouse (`1000/1002/1003/1016`) */
typedef enum {
    KOVA_KITTY_KBD_DISAMBIGUATE = 1u << 0,
    KOVA_KITTY_KBD_REPORT_EVENTS = 1u << 1,
    KOVA_KITTY_KBD_REPORT_ALTERNATES = 1u << 2,
    KOVA_KITTY_KBD_REPORT_ALL_KEYS = 1u << 3,
    KOVA_KITTY_KBD_REPORT_TEXT = 1u << 4,
} kova_kitty_kbd_flags_c_t;

typedef enum {
    KOVA_KITTY_MOD_SHIFT = 1u << 0,
    KOVA_KITTY_MOD_ALT = 1u << 1,
    KOVA_KITTY_MOD_CTRL = 1u << 2,
    KOVA_KITTY_MOD_SUPER = 1u << 3,
    KOVA_KITTY_MOD_HYPER = 1u << 4,
    KOVA_KITTY_MOD_META = 1u << 5,
    KOVA_KITTY_MOD_CAPS_LOCK = 1u << 6,
    KOVA_KITTY_MOD_NUM_LOCK = 1u << 7,
} kova_kitty_mod_flags_c_t;

typedef enum {
    KOVA_KEY_EVENT_PRESS = 1,
    KOVA_KEY_EVENT_REPEAT = 2,
    KOVA_KEY_EVENT_RELEASE = 3,
} kova_key_event_type_c_t;

typedef enum {
    KOVA_MOUSE_TRACK_OFF = 0,
    KOVA_MOUSE_TRACK_NORMAL_1000 = 1,
    KOVA_MOUSE_TRACK_BUTTON_1002 = 2,
    KOVA_MOUSE_TRACK_ANY_1003 = 3,
} kova_mouse_track_mode_c_t;

#define KOVA_MOUSE_ACT_HOVER_MOVE 5u

typedef struct {
    uint32_t key_code;
    uint32_t shifted_key;
    uint32_t base_layout_key;
    uint32_t associated_text_cp;
    uint8_t modifiers;
    uint8_t event_type;
} kova_kitty_key_event_c_t;

uint32_t kova_vt_session_kitty_kbd_flags(const kova_vt_session_t* session);
uint32_t kova_vt_session_kitty_kbd_stack_depth(const kova_vt_session_t* session);
uint8_t kova_vt_session_modify_other_keys_mode(const kova_vt_session_t* session);
uint8_t kova_vt_session_mouse_track_mode(const kova_vt_session_t* session);
bool kova_vt_session_mouse_sgr_pixels_1016(const kova_vt_session_t* session);
size_t kova_vt_session_encode_kitty_key(const kova_vt_session_t* session,
                                        const kova_kitty_key_event_c_t* ev,
                                        uint8_t* out_bytes,
                                        size_t buf_cap);
size_t kova_vt_session_encode_mouse_event(const kova_vt_session_t* session,
                                          uint8_t button,
                                          uint8_t action,
                                          uint32_t col_zero_based,
                                          uint32_t row_zero_based,
                                          uint32_t px_x,
                                          uint32_t px_y,
                                          uint8_t modifiers,
                                          uint8_t* out_bytes,
                                          size_t buf_cap);

/* TERMINA-12: Multi-Font Fallback Chain & HiDPI Integer-Pixel Metrics ABI */
void kova_terminal_snap_hidpi_metrics(float raw_cell_w,
                                      float raw_cell_h,
                                      float raw_baseline,
                                      float dpi_scale,
                                      float line_height,
                                      float* out_cell_w,
                                      float* out_cell_h,
                                      float* out_baseline);
size_t kova_terminal_config_resolve_font_fallback(const char* toml_utf8,
                                                  size_t toml_len,
                                                  uint32_t backend_kind,
                                                  char* out_joined_utf8,
                                                  size_t out_cap);

/* TERMINA-11: Multi-Codepoint Grapheme Cluster Side-Table (UAX #29) */
#define KOVA_VT_GRAPHEME_TAG 0x80000000u

size_t kova_vt_session_read_cell_utf8(const kova_vt_session_t* session,
                                      uint32_t col,
                                      uint32_t row,
                                      char* out_utf8,
                                      size_t buf_cap);
uint32_t kova_vt_session_grapheme_count(const kova_vt_session_t* session);

/* TERMINA-20 (ADR-001): Pure-Kova KMUX v1 Snapshot, Token, E2E Client & Remote Mux ABI */
typedef struct kova_remote_mux_ctrl kova_remote_mux_ctrl_t;

typedef enum {
    KOVA_REMOTE_STATE_DISCONNECTED = 0,
    KOVA_REMOTE_STATE_CONNECTING = 1,
    KOVA_REMOTE_STATE_CONNECTED_RAW_SSH = 2,
    KOVA_REMOTE_STATE_CONNECTED_MUX_LIVE = 3,
    KOVA_REMOTE_STATE_DISCONNECTED_RAW_RESIDUE = 4,
    KOVA_REMOTE_STATE_MUX_RECONNECTING = 5,
    KOVA_REMOTE_STATE_MUX_REATTACHED = 6,
    KOVA_REMOTE_STATE_RECONNECT_CANCELED = 7,
} kova_remote_mux_state_code_c_t;

typedef struct {
    uint32_t state_code;
    uint32_t dead_tunnel_timeouts;
    uint32_t reconnect_attempt;
    uint32_t reattach_count;
    uint64_t mux_session_id;
    uint64_t last_seen_byte_seq;
    uint64_t last_pong_rtt_ms;
    uint64_t next_backoff_ms;
    uint64_t backoff_remaining_ms;
    bool has_remote_mux_daemon;
    bool remote_process_alive;
    bool requires_residue_banner;
    bool ping_inflight;
} kova_remote_mux_state_c_t;

size_t kova_vt_snapshot_serialize_active_only(const kova_vt_session_t* session,
                                              uint32_t owner_uid,
                                              uint8_t* out_blob,
                                              size_t buf_cap);
size_t kova_vt_snapshot_serialize_history_range(const kova_vt_session_t* session,
                                                uint32_t start_row,
                                                uint32_t max_rows,
                                                uint8_t* out_chunk,
                                                size_t buf_cap,
                                                uint32_t* out_total_sb_rows,
                                                uint32_t* out_chunk_rows);
uint32_t kova_vt_snapshot_restore_history_wire_chunk(const uint8_t* chunk_blob,
                                                     size_t chunk_len,
                                                     kova_vt_session_t* target_session,
                                                     uint32_t* out_rows_loaded);
size_t kova_vt_snapshot_serialize_ext_state_v1(const kova_vt_session_t* session,
                                               uint8_t* out_tlv,
                                               size_t buf_cap);
bool kova_vt_snapshot_restore_ext_state_v1(const uint8_t* tlv_blob,
                                           size_t tlv_len,
                                           kova_vt_session_t* target_session);

bool kova_kmux_generate_token_hex(char out_hex[65]);
bool kova_kmux_write_token_file(const char* path, const char* token_hex64);
bool kova_kmux_read_token_file(const char* path, char out_hex[65]);
bool kova_kmux_ct_memeq(const void* a, const void* b, size_t len);

bool kova_kmux_e2e_verify_negative_auth(const char* endpoint, const char* valid_token);
bool kova_kmux_e2e_client1_populate_and_hardkill(const char* endpoint,
                                                 const char* token,
                                                 const char* pty_child_bin,
                                                 uint64_t* out_session_id);
bool kova_kmux_e2e_client2_reattach_verify(const char* endpoint,
                                           const char* token,
                                           uint64_t expected_session_id,
                                           uint64_t* out_active_hydrate_ms,
                                           uint64_t* out_history_stream_ms,
                                           uint32_t* out_hydrated_rows);
bool kova_kmux_e2e_verify_stdio_conn_and_shutdown(void* stdio_conn,
                                                  const char* token,
                                                  uint64_t expected_session_id);
bool kova_kmux_e2e_trigger_empty_daemon_autoreap(const char* endpoint, const char* token);

size_t kova_ssh_format_remote_mux_command(const kova_ssh_launch_spec_c_t* spec,
                                          const char* remote_mux_bin,
                                          const char* workspace_name,
                                          char* out_buf,
                                          size_t buf_cap);
uint64_t kova_remote_mux_compute_backoff_ms(uint32_t attempt_one_based);

kova_remote_mux_ctrl_t* kova_remote_mux_ctrl_create(bool has_remote_mux_daemon);
void kova_remote_mux_ctrl_destroy(kova_remote_mux_ctrl_t* ctrl);
void kova_remote_mux_ctrl_begin_connect(kova_remote_mux_ctrl_t* ctrl);
void kova_remote_mux_ctrl_complete_raw_ssh(kova_remote_mux_ctrl_t* ctrl);
void kova_remote_mux_ctrl_complete_mux_connect(kova_remote_mux_ctrl_t* ctrl,
                                               uint64_t mux_session_id,
                                               uint64_t initial_byte_seq);
void kova_remote_mux_ctrl_on_transport_drop(kova_remote_mux_ctrl_t* ctrl);
bool kova_remote_mux_ctrl_send_ping(kova_remote_mux_ctrl_t* ctrl, uint64_t now_ms);
void kova_remote_mux_ctrl_on_pong(kova_remote_mux_ctrl_t* ctrl, uint64_t now_ms);
bool kova_remote_mux_ctrl_check_ping_timeout(kova_remote_mux_ctrl_t* ctrl,
                                             uint64_t now_ms,
                                             uint64_t timeout_ms);
bool kova_remote_mux_ctrl_tick_backoff(kova_remote_mux_ctrl_t* ctrl, uint64_t elapsed_ms);
void kova_remote_mux_ctrl_on_reconnect_failed(kova_remote_mux_ctrl_t* ctrl);
bool kova_remote_mux_ctrl_complete_reattach(kova_remote_mux_ctrl_t* ctrl,
                                            uint64_t resumed_mux_session_id,
                                            uint64_t hydrated_byte_seq);
void kova_remote_mux_ctrl_cancel_reconnect(kova_remote_mux_ctrl_t* ctrl);
bool kova_remote_mux_ctrl_snapshot(const kova_remote_mux_ctrl_t* ctrl,
                                   kova_remote_mux_state_c_t* out_state);
size_t kova_remote_mux_ctrl_banner_label(const kova_remote_mux_ctrl_t* ctrl,
                                         char* out_buf,
                                         size_t buf_cap);

#ifdef __cplusplus
}
#endif
