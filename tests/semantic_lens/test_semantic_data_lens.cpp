// TERMINA-31 Verification Suite:
//   1. 80-col wrapped 20-col MySQL wide table + non-destructive Raw cell byte-for-byte preservation
//   2. MySQL SELECT ... \G vertical cards -> column grid
//   3. 100-field Redis/Kvrocks HGETALL stream + drag-resize, auto-fit, CSV/TSV/Markdown/JSON/SQL-INSERT export
//   4. 5,000-line JSONL log + type-aware numeric/timestamp sort + instant filter + virtual scroll perf + Pretty JSON Tree
//   5. Alternate-screen zero false-trigger & 120ms debounce guardrails

#include "kova/ffi/kova_terminal_abi.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL [test_semantic_data_lens.cpp:%d]: %s\n", line, expr);
        std::exit(1);
    }
}
#define CHECK(expr) check_impl((expr), #expr, __LINE__)

std::string get_header(const kova_terminal_lens_t* lens, uint32_t col) {
    char buf[256]{};
    size_t n = kova_terminal_lens_header(lens, col, buf, sizeof(buf));
    return std::string(buf, n < sizeof(buf) ? n : sizeof(buf) - 1);
}

std::string get_cell(const kova_terminal_lens_t* lens, uint32_t vis_row, uint32_t col) {
    char buf[512]{};
    size_t n = kova_terminal_lens_cell(lens, vis_row, col, buf, sizeof(buf));
    return std::string(buf, n < sizeof(buf) ? n : sizeof(buf) - 1);
}

void test_80col_wrapped_20col_mysql_wide_table_and_raw_preservation() {
    kova_vt_session_t* vt = kova_vt_session_create(80, 24);
    CHECK(vt != nullptr);

    // Build a 20-column (>220 chars wide) MySQL box table wrapped across an 80-col pane!
    std::string border = "+";
    std::string header = "|";
    for (int c = 0; c < 20; ++c) {
        border += "--------+";
        char hb[16];
        std::snprintf(hb, sizeof(hb), " c%02d    |", c);
        header += hb;
    }
    std::string sql = border + "\r\n" + header + "\r\n" + border + "\r\n";
    for (int r = 0; r < 4; ++r) {
        std::string row = "|";
        for (int c = 0; c < 20; ++c) {
            char vb[16];
            std::snprintf(vb, sizeof(vb), " %6d |", (r + 1) * 100 + c);
            row += vb;
        }
        sql += row + "\r\n";
    }
    sql += border + "\r\n4 rows in set (0.01 sec)\r\n";

    CHECK(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(sql.data()), sql.size()));

    // Snapshot raw VtCellC grid BEFORE lens analysis to prove 100% non-destructive invariance
    std::vector<kova_vt_cell_c_t> raw_before(24u * 80u);
    for (uint32_t r = 0; r < 24u; ++r) {
        CHECK(kova_vt_session_read_row(vt, r, &raw_before[r * 80u], 80u));
    }

    kova_terminal_lens_t* lens = kova_terminal_lens_create();
    CHECK(lens != nullptr);
    auto t0 = std::chrono::steady_clock::now();
    uint32_t dialect = kova_terminal_lens_analyze_session(lens, vt, 10000);
    double detect_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    CHECK(dialect == KOVA_LENS_DIALECT_SQL_BOX_TABLE);
    CHECK(detect_ms < 2.0);

    kova_data_lens_summary_c_t sum{};
    CHECK(kova_terminal_lens_summary(lens, &sum));
    CHECK(sum.dialect == KOVA_LENS_DIALECT_SQL_BOX_TABLE);
    CHECK(sum.mode == KOVA_LENS_MODE_LENS);
    CHECK(sum.col_count == 20u);
    CHECK(sum.total_rows == 4u);
    CHECK(sum.visible_rows == 4u);
    CHECK(sum.sticky_header);

    // Verify lossless reconstruction of 20th column (wrapped across 3 physical 80-col rows!)
    CHECK(get_header(lens, 0) == "c00");
    CHECK(get_header(lens, 19) == "c19");
    CHECK(get_cell(lens, 0, 0) == "100");
    CHECK(get_cell(lens, 0, 19) == "119");
    CHECK(get_cell(lens, 3, 19) == "419");

    // Toggle [Raw | Lens] instantaneously & verify VtCellC is 100% byte-for-byte untouched
    CHECK(kova_terminal_lens_set_mode(lens, KOVA_LENS_MODE_RAW) == KOVA_LENS_MODE_RAW);
    CHECK(kova_terminal_lens_set_mode(lens, KOVA_LENS_MODE_LENS) == KOVA_LENS_MODE_LENS);

    std::vector<kova_vt_cell_c_t> raw_after(24u * 80u);
    for (uint32_t r = 0; r < 24u; ++r) {
        CHECK(kova_vt_session_read_row(vt, r, &raw_after[r * 80u], 80u));
    }
    CHECK(std::memcmp(raw_before.data(), raw_after.data(), raw_before.size() * sizeof(kova_vt_cell_c_t)) == 0);

    kova_terminal_lens_destroy(lens);
    kova_vt_session_destroy(vt);
    std::cout << "[PASS] 80-col wrapped 20-col MySQL wide table (" << detect_ms
              << " ms < 2.0 ms) & 100% Raw byte preservation\n";
}

void test_sql_vertical_cards_backslash_g() {
    kova_vt_session_t* vt = kova_vt_session_create(80, 24);
    CHECK(vt != nullptr);

    const std::string cards =
        "*************************** 1. row ***************************\r\n"
        "        id: 101\r\n"
        "      user: alice\r\n"
        "latency_ms: 42.5\r\n"
        "created_at: 2026-12-10T08:00:00Z\r\n"
        "*************************** 2. row ***************************\r\n"
        "        id: 102\r\n"
        "      user: bob\r\n"
        "latency_ms: 9.2\r\n"
        "created_at: 2026-12-11T09:30:00Z\r\n"
        "*************************** 3. row ***************************\r\n"
        "        id: 103\r\n"
        "      user: carol\r\n"
        "latency_ms: 120.0\r\n"
        "created_at: 2026-12-09T07:15:00Z\r\n"
        "3 rows in set (0.00 sec)\r\n";

    CHECK(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(cards.data()), cards.size()));
    kova_terminal_lens_t* lens = kova_terminal_lens_create();
    CHECK(kova_terminal_lens_analyze_session(lens, vt, 10000) == KOVA_LENS_DIALECT_SQL_VERTICAL_CARDS);

    kova_data_lens_summary_c_t sum{};
    CHECK(kova_terminal_lens_summary(lens, &sum));
    CHECK(sum.col_count == 4u && sum.total_rows == 3u);
    CHECK(kova_terminal_lens_col_type(lens, 2) == KOVA_LENS_COL_NUMBER);    // latency_ms
    CHECK(kova_terminal_lens_col_type(lens, 3) == KOVA_LENS_COL_TIMESTAMP); // created_at

    // Local numeric sort on latency_ms ascending: 9.2 (bob), 42.5 (alice), 120.0 (carol)
    CHECK(kova_terminal_lens_sort(lens, 2, true));
    CHECK(get_cell(lens, 0, 1) == "bob");
    CHECK(get_cell(lens, 1, 1) == "alice");
    CHECK(get_cell(lens, 2, 1) == "carol");

    kova_terminal_lens_destroy(lens);
    kova_vt_session_destroy(vt);
    std::cout << "[PASS] SQL vertical cards (\\G) -> column grid + numeric/timestamp inference & sort\n";
}

void test_100_field_kvrocks_hgetall_and_all_5_exporters() {
    kova_vt_session_t* vt = kova_vt_session_create(80, 24);
    CHECK(vt != nullptr);

    std::string kv;
    for (int i = 0; i < 100; ++i) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%d) \"kv_key_%03d\"\r\n%d) \"value_%03d\"\r\n",
                      i * 2 + 1, i, i * 2 + 2, i);
        kv += buf;
    }
    CHECK(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(kv.data()), kv.size()));

    kova_terminal_lens_t* lens = kova_terminal_lens_create();
    CHECK(kova_terminal_lens_analyze_session(lens, vt, 10000) == KOVA_LENS_DIALECT_REDIS_KV_STREAM);

    kova_data_lens_summary_c_t sum{};
    CHECK(kova_terminal_lens_summary(lens, &sum));
    CHECK(sum.col_count == 2u && sum.total_rows == 100u);
    CHECK(get_header(lens, 0) == "Key" && get_header(lens, 1) == "Value");
    CHECK(get_cell(lens, 0, 0) == "kv_key_000" && get_cell(lens, 99, 1) == "value_099");

    // Drag-resize & double-click auto-fit column width
    CHECK(kova_terminal_lens_set_col_width(lens, 0, 220u) == 220u);
    CHECK(kova_terminal_lens_col_width(lens, 0) == 220u);
    uint32_t fit_w = kova_terminal_lens_autofit_col(lens, 0);
    CHECK(fit_w >= 48u && fit_w <= 200u);

    // Filter down to 1 row ("kv_key_042") & verify all 5 one-click export formats!
    CHECK(kova_terminal_lens_set_filter(lens, "kv_key_042", 10) == 1u);
    char exp[1024]{};

    CHECK(kova_terminal_lens_export(lens, KOVA_LENS_EXPORT_CSV, exp, sizeof(exp)) > 0);
    CHECK(std::string(exp).find("Key,Value\nkv_key_042,value_042\n") != std::string::npos);

    std::memset(exp, 0, sizeof(exp));
    CHECK(kova_terminal_lens_export(lens, KOVA_LENS_EXPORT_TSV, exp, sizeof(exp)) > 0);
    CHECK(std::string(exp).find("Key\tValue\nkv_key_042\tvalue_042\n") != std::string::npos);

    std::memset(exp, 0, sizeof(exp));
    CHECK(kova_terminal_lens_export(lens, KOVA_LENS_EXPORT_MARKDOWN, exp, sizeof(exp)) > 0);
    CHECK(std::string(exp).find("| Key | Value |\n| --- | --- |\n| kv_key_042 | value_042 |") != std::string::npos);

    std::memset(exp, 0, sizeof(exp));
    CHECK(kova_terminal_lens_export(lens, KOVA_LENS_EXPORT_JSON, exp, sizeof(exp)) > 0);
    CHECK(std::string(exp).find("[{\"Key\":\"kv_key_042\",\"Value\":\"value_042\"}]") != std::string::npos);

    std::memset(exp, 0, sizeof(exp));
    CHECK(kova_terminal_lens_export(lens, KOVA_LENS_EXPORT_SQL_INSERT, exp, sizeof(exp)) > 0);
    CHECK(std::string(exp).find("INSERT INTO lens_export (Key, Value) VALUES ('kv_key_042', 'value_042');") != std::string::npos);

    kova_terminal_lens_destroy(lens);
    kova_vt_session_destroy(vt);
    std::cout << "[PASS] 100-field Kvrocks HGETALL + drag-resize/auto-fit + CSV/TSV/Markdown/JSON/SQL-INSERT export\n";
}

void test_5000_line_jsonl_and_pretty_json_tree() {
    kova_vt_session_t* vt = kova_vt_session_create(120, 24);
    CHECK(vt != nullptr);

    std::string jsonl;
    jsonl.reserve(450000);
    for (int i = 0; i < 5000; ++i) {
        char buf[128];
        const char* lvl = (i % 100 == 0) ? "ERROR" : "INFO";
        std::snprintf(buf, sizeof(buf),
                      "{\"id\":%d,\"ts\":\"2026-12-11T12:%02d:%02dZ\",\"level\":\"%s\",\"ms\":%d}\r\n",
                      i, (i / 60) % 60, i % 60, lvl, (i * 37) % 1000);
        jsonl += buf;
    }
    CHECK(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(jsonl.data()), jsonl.size()));

    kova_terminal_lens_t* lens = kova_terminal_lens_create();
    uint32_t dialect = kova_terminal_lens_analyze_session(lens, vt, 10000);
    CHECK(dialect == KOVA_LENS_DIALECT_JSONL_TABLE);

    kova_data_lens_summary_c_t sum{};
    CHECK(kova_terminal_lens_summary(lens, &sum));
    CHECK(sum.col_count == 4u && sum.total_rows == 5000u && sum.visible_rows == 5000u);
    CHECK(kova_terminal_lens_col_type(lens, 3) == KOVA_LENS_COL_NUMBER);

    // Virtualized viewport window read across 5,000 rows (< 4 ms)
    auto t_scroll = std::chrono::steady_clock::now();
    for (uint32_t r = 2500; r < 2524; ++r) {
        CHECK(!get_cell(lens, r, 0).empty());
    }
    double scroll_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_scroll).count();
    CHECK(scroll_ms < 4.0);

    // Numeric descending sort on ms + instant ERROR filter (5000 / 100 = 50 rows)
    CHECK(kova_terminal_lens_sort(lens, 3, false));
    CHECK(std::stoi(get_cell(lens, 0, 3)) >= 990);
    CHECK(kova_terminal_lens_set_filter(lens, "ERROR", 5) == 50u);

    // Pretty-printed JSON -> collapsible Tree projection
    kova_vt_session_t* vt_tree = kova_vt_session_create(80, 24);
    const char* pretty =
        "{\r\n"
        "  \"service\": \"kova-terminal\",\r\n"
        "  \"metrics\": {\r\n"
        "    \"fps\": 120,\r\n"
        "    \"latency_ms\": 0.18\r\n"
        "  }\r\n"
        "}\r\n";
    CHECK(kova_vt_session_feed(vt_tree, reinterpret_cast<const uint8_t*>(pretty), std::strlen(pretty)));
    CHECK(kova_terminal_lens_analyze_session(lens, vt_tree, 10000) == KOVA_LENS_DIALECT_JSON_TREE);
    CHECK(kova_terminal_lens_summary(lens, &sum));
    CHECK(sum.tree_node_count >= 4u);

    kova_terminal_lens_destroy(lens);
    kova_vt_session_destroy(vt_tree);
    kova_vt_session_destroy(vt);
    std::cout << "[PASS] 5,000-line JSONL (virtual scroll " << scroll_ms
              << " ms < 4 ms, sort/filter) & Pretty JSON Tree\n";
}

void test_alt_screen_zero_false_trigger_and_debounce() {
    CHECK(!kova_terminal_lens_should_auto_trigger(true, true, 500));
    CHECK(!kova_terminal_lens_should_auto_trigger(false, false, 80));
    CHECK(kova_terminal_lens_should_auto_trigger(false, false, 120));
    CHECK(kova_terminal_lens_should_auto_trigger(false, true, 0));

    kova_vt_session_t* vt = kova_vt_session_create(80, 24);
    const char* alt_table =
        "\x1b[?1049h"
        "+----+------+\r\n"
        "| id | name |\r\n"
        "+----+------+\r\n"
        "| 1  | vim  |\r\n"
        "+----+------+\r\n";
    CHECK(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(alt_table), std::strlen(alt_table)));

    kova_terminal_lens_t* lens = kova_terminal_lens_create();
    CHECK(kova_terminal_lens_analyze_session(lens, vt, 10000) == KOVA_LENS_DIALECT_NONE);
    kova_data_lens_summary_c_t sum{};
    CHECK(kova_terminal_lens_summary(lens, &sum));
    CHECK(sum.total_rows == 0u && sum.mode == KOVA_LENS_MODE_RAW);

    kova_terminal_lens_destroy(lens);
    kova_vt_session_destroy(vt);
    std::cout << "[PASS] Alternate-screen zero false-trigger & 120 ms idle debounce guardrails\n";
}

} // namespace

int main() {
    test_80col_wrapped_20col_mysql_wide_table_and_raw_preservation();
    test_sql_vertical_cards_backslash_g();
    test_100_field_kvrocks_hgetall_and_all_5_exporters();
    test_5000_line_jsonl_and_pretty_json_tree();
    test_alt_screen_zero_false_trigger_and_debounce();
    std::cout << "ALL TERMINA-31 SEMANTIC DATA LENS TESTS PASSED!\n";
    return 0;
}
