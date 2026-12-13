"""Compile real C11 Terrim v1 shared libraries (.so/.dylib/.dll) and verify lazy first-use loading (TERMINA-41)."""
import os
from pathlib import Path
import platform
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

EXPORT_PRELUDE = """
#include "terrim/plugin_v1.h"
#include <stddef.h>
#include <string.h>

#if defined(_WIN32)
#  define TERRIM_EXPORT __declspec(dllexport)
#else
#  define TERRIM_EXPORT __attribute__((visibility("default")))
#endif
"""

GOOD_PLUGIN_C = EXPORT_PRELUDE + """
static uint64_t g_gen = 0;
static uint64_t g_active_req = 0;
static int g_polls_for_req = 0;

static terrim_status good_open(uint64_t generation, uint64_t granted, terrim_handle *out) {
    if (!generation || !out) return TERRIM_INVALID;
    if (g_gen != 0) return TERRIM_BUSY;
    if (granted != TERRIM_CAP_HOST_DIRECTORY) return TERRIM_DENIED;
    g_gen = generation;
    g_active_req = 0;
    g_polls_for_req = 0;
    *out = 0x5150ULL;
    return TERRIM_OK;
}

static terrim_status good_begin(terrim_handle h, const terrim_request_v1 *req) {
    if (!g_gen || h != 0x5150ULL || !req || req->size < sizeof(*req)) return TERRIM_INVALID;
    if (req->generation != g_gen) return TERRIM_STALE;
    if (!req->request_id || !req->timeout_ms || req->length > 0) return TERRIM_INVALID;
    if (req->operation != TERRIM_LIST_HOSTS) return TERRIM_DENIED;
    if (g_active_req != 0) return TERRIM_BUSY;
    g_active_req = req->request_id;
    g_polls_for_req = 0;
    return TERRIM_OK;
}

static terrim_status good_poll(terrim_handle h, terrim_reply_v1 *rep, uint8_t *out, uint32_t cap) {
    static const char PAYLOAD[] = "[{\\"alias\\":\\"prod-1\\",\\"label\\":\\"Production\\"},{\\"alias\\":\\"staging-1\\",\\"label\\":\\"Staging\\"}]";
    const uint32_t plen = (uint32_t)(sizeof(PAYLOAD) - 1u);
    if (h != 0x5150ULL || !g_active_req) return TERRIM_STALE;
    g_polls_for_req += 1;
    if (g_polls_for_req < 2) return TERRIM_PENDING;
    if (!rep || rep->size < sizeof(*rep) || !out) return TERRIM_INVALID;
    if (cap < plen) return TERRIM_TOO_LARGE;
    uint64_t done_id = g_active_req;
    g_active_req = 0;
    memcpy(out, PAYLOAD, plen);
    *rep = (terrim_reply_v1){ sizeof(*rep), plen, g_gen, done_id };
    return TERRIM_OK;
}

static terrim_status good_cancel(terrim_handle h, uint64_t req_id) {
    if (h != 0x5150ULL || !g_active_req || g_active_req != req_id) return TERRIM_STALE;
    g_active_req = 0;
    g_polls_for_req = 0;
    return TERRIM_OK;
}

static terrim_status good_close(terrim_handle h) {
    if (h != 0x5150ULL || !g_gen) return TERRIM_STALE;
    if (g_active_req != 0) return TERRIM_BUSY;
    g_gen = 0;
    return TERRIM_OK;
}

TERRIM_EXPORT const terrim_plugin_v1 *terrim_plugin_query(uint32_t requested_abi) {
    static const terrim_plugin_v1 TABLE = {
        sizeof(TABLE), TERRIM_ABI_V1, TERRIM_CAP_HOST_DIRECTORY,
        good_open, good_begin, good_poll, good_cancel, good_close
    };
    return requested_abi == TERRIM_ABI_V1 ? &TABLE : NULL;
}
"""

BAD_ABI_PLUGIN_C = EXPORT_PRELUDE + """
TERRIM_EXPORT const terrim_plugin_v1 *terrim_plugin_query(uint32_t requested_abi) {
    (void)requested_abi;
    static const terrim_plugin_v1 BAD_TABLE = {
        sizeof(BAD_TABLE), 2u, TERRIM_CAP_HOST_DIRECTORY,
        NULL, NULL, NULL, NULL, NULL
    };
    return &BAD_TABLE;
}
"""

INIT_FAIL_PLUGIN_C = EXPORT_PRELUDE + """
static terrim_status fail_open(uint64_t g, uint64_t m, terrim_handle *out) {
    (void)g; (void)m; (void)out;
    return TERRIM_FAILED;
}
static terrim_status stub_begin(terrim_handle h, const terrim_request_v1 *r) { (void)h; (void)r; return TERRIM_FAILED; }
static terrim_status stub_poll(terrim_handle h, terrim_reply_v1 *r, uint8_t *o, uint32_t c) { (void)h; (void)r; (void)o; (void)c; return TERRIM_FAILED; }
static terrim_status stub_cancel(terrim_handle h, uint64_t id) { (void)h; (void)id; return TERRIM_STALE; }
static terrim_status stub_close(terrim_handle h) { (void)h; return TERRIM_OK; }

TERRIM_EXPORT const terrim_plugin_v1 *terrim_plugin_query(uint32_t requested_abi) {
    static const terrim_plugin_v1 TABLE = {
        sizeof(TABLE), TERRIM_ABI_V1, TERRIM_CAP_HOST_DIRECTORY,
        fail_open, stub_begin, stub_poll, stub_cancel, stub_close
    };
    return requested_abi == TERRIM_ABI_V1 ? &TABLE : NULL;
}
"""


def shared_ext() -> str:
    sys_name = platform.system().lower()
    if "windows" in sys_name:
        return ".dll"
    if "darwin" in sys_name:
        return ".dylib"
    return ".so"


def compile_shared_c11(cc: str, src_code: str, out_path: Path) -> None:
    c_file = out_path.with_suffix(".c")
    c_file.write_text(src_code, encoding="utf-8")
    sys_name = platform.system().lower()
    if "darwin" in sys_name:
        cmd = [cc, "-std=c11", "-pedantic", "-Wall", "-Wextra", "-Werror",
               "-dynamiclib", "-fPIC", "-I", str(ROOT / "include"), str(c_file), "-o", str(out_path)]
    elif "windows" in sys_name:
        cmd = [cc, "-std=c11", "-shared", "-I", str(ROOT / "include"), str(c_file), "-o", str(out_path)]
    else:
        cmd = [cc, "-std=c11", "-pedantic", "-Wall", "-Wextra", "-Werror",
               "-shared", "-fPIC", "-I", str(ROOT / "include"), str(c_file), "-o", str(out_path)]
    subprocess.run(cmd, check=True)


class LazyPluginLoaderTest(unittest.TestCase):
    def test_real_shared_libraries_lazy_loader(self):
        cc = os.environ.get("CC", "cc")
        runner = Path(os.environ.get("KOVA_PLUGIN_LOADER_TEST_BIN", str(ROOT / "build/test_plugin_loader")))
        self.assertTrue(runner.exists(), f"Build {runner} first with kova build tests/plugin/test_lazy_loader_cli.kova --system-libs")

        ext = shared_ext()
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            good_lib = work / f"libhosts_good{ext}"
            bad_abi_lib = work / f"libhosts_bad_abi{ext}"
            init_fail_lib = work / f"libhosts_init_fail{ext}"
            compile_shared_c11(cc, GOOD_PLUGIN_C, good_lib)
            compile_shared_c11(cc, BAD_ABI_PLUGIN_C, bad_abi_lib)
            compile_shared_c11(cc, INIT_FAIL_PLUGIN_C, init_fail_lib)

            proc = subprocess.run(
                [
                    str(runner),
                    f"--good-lib={good_lib}",
                    f"--bad-abi-lib={bad_abi_lib}",
                    f"--init-fail-lib={init_fail_lib}",
                ],
                cwd=ROOT,
                text=True,
                capture_output=True,
                timeout=30,
                check=True,
            )
            print(proc.stdout.strip())
            self.assertIn("TERMINA-41 METRICS:", proc.stdout)
            self.assertIn("PASS", proc.stdout)


if __name__ == "__main__":
    unittest.main()
