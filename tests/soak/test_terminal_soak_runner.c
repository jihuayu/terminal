/* Ultra-Thin C11 OS Metrics & CLI Runner for Pure-Kova Complex Soak Gate.
 * Strictly <= 220 LOC: OS telemetry syscalls + CLI argument parsing ONLY.
 * 100% of soak workload waves, latency percentiles, slope math & gates run in Pure Kova. */
#if defined(_WIN32) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif
#if !defined(_WIN32) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include "kova/ffi/kova_terminal_abi.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#else
#include <dirent.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#else
#include <sys/resource.h>
#endif
#include <time.h>
#include <unistd.h>
#endif

typedef struct {
    uint64_t rss_bytes;
    uint64_t private_bytes;
    uint32_t handle_count;
    uint32_t gdi_objects;
    uint32_t user_objects;
    uint32_t reserved;
} kova_soak_os_metrics_c_t;

/* Implemented in Pure Kova: tests/soak/terminal_soak_workload.kova */
extern int32_t kova_soak_run(uint32_t duration_sec,
                             uint32_t sample_interval_sec,
                             uint64_t seed,
                             bool skip_mux,
                             const char* csv_path,
                             const char* json_path);

uint64_t kova_soak_now_us(void) {
#if defined(_WIN32)
    static LARGE_INTEGER freq = {0};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (uint64_t)((now.QuadPart * 1000000LL) / (freq.QuadPart > 0 ? freq.QuadPart : 1LL));
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
#endif
}

void kova_soak_sleep_ms(uint32_t ms) {
#if defined(_WIN32)
    Sleep(ms);
#else
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
    (void)nanosleep(&ts, NULL);
#endif
}

bool kova_soak_sample_os_metrics(kova_soak_os_metrics_c_t* out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
#if defined(_WIN32)
    HANDLE proc = GetCurrentProcess();
    PROCESS_MEMORY_COUNTERS_EX pmc;
    memset(&pmc, 0, sizeof(pmc));
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(proc, (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc))) {
        out->rss_bytes = (uint64_t)pmc.WorkingSetSize;
        out->private_bytes = (uint64_t)pmc.PrivateUsage;
    }
    DWORD hcount = 0;
    if (GetProcessHandleCount(proc, &hcount)) {
        out->handle_count = (uint32_t)hcount;
    }
    out->gdi_objects = (uint32_t)GetGuiResources(proc, GR_GDIOBJECTS);
    out->user_objects = (uint32_t)GetGuiResources(proc, GR_USEROBJECTS);
    return true;
#else
#if defined(__APPLE__)
    mach_task_basic_info_data_t info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &count) != KERN_SUCCESS) {
        return false;
    }
    // The slope gate samples current residency. getrusage reports a lifetime peak.
    out->rss_bytes = (uint64_t)info.resident_size;
    out->private_bytes = out->rss_bytes;
#else
    FILE* f = fopen("/proc/self/statm", "r");
    if (f) {
        unsigned long size_pg = 0, rss_pg = 0;
        if (fscanf(f, "%lu %lu", &size_pg, &rss_pg) == 2) {
            long pg = sysconf(_SC_PAGESIZE);
            uint64_t pgb = pg > 0 ? (uint64_t)pg : 4096ULL;
            out->rss_bytes = (uint64_t)rss_pg * pgb;
            out->private_bytes = out->rss_bytes;
        }
        fclose(f);
    } else {
        struct rusage ru;
        if (getrusage(RUSAGE_SELF, &ru) == 0) {
            out->rss_bytes = (uint64_t)ru.ru_maxrss * 1024ULL;
            out->private_bytes = out->rss_bytes;
        }
    }
#endif
    DIR* d = opendir("/proc/self/fd");
    if (!d) d = opendir("/dev/fd");
    if (d) {
        uint32_t cnt = 0;
        struct dirent* ent;
        while ((ent = readdir(d)) != NULL) {
            if (ent->d_name[0] != '.') cnt++;
        }
        closedir(d);
        out->handle_count = cnt > 0 ? cnt - 1u : 0u;
    }
    return true;
#endif
}

bool kova_soak_write_file(const char* path, const char* data, size_t len) {
    if (!path || (!data && len > 0)) return false;
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    bool ok = (len == 0) || (fwrite(data, 1, len, f) == len);
    fclose(f);
    return ok;
}

kova_pty_actor_t* kova_soak_spawn_pty_child(void) {
#if defined(_WIN32)
    const char* prog = KOVA_PTY_TEST_CHILD;
    const char* argv[3] = {prog, "echo_stdin", NULL};
    return kova_pty_actor_spawn(prog, argv, 80, 24, 65536);
#else
    const char* prog = "/bin/sh";
    const char* argv[4] = {"/bin/sh", "-c", "read line; printf 'SOAK:%s\\n' \"$line\"", NULL};
    return kova_pty_actor_spawn(prog, argv, 80, 24, 65536);
#endif
}

static const char* arg_value(int argc, char** argv, int* idx, const char* prefix) {
    size_t plen = strlen(prefix);
    const char* a = argv[*idx];
    if (strncmp(a, prefix, plen) == 0) {
        if (a[plen] == '=') return a + plen + 1;
        if (a[plen] == '\0' && (*idx + 1) < argc) {
            *idx += 1;
            return argv[*idx];
        }
    }
    return NULL;
}

static void print_usage(void) {
    printf("Usage: kova_terminal_soak_tests [options]\n"
           "  --duration-sec=<N>         Soak duration in seconds (default: 2)\n"
           "  --sample-interval-sec=<N>  Sampling period in seconds (default: 5, clamped to 1 if duration < 10)\n"
           "  --seed=<u64>               Deterministic PRNG seed (default: 0x50A4C0DE)\n"
           "  --report-csv=<path>        Export per-sample telemetry CSV\n"
           "  --report-json=<path>       Export final gate summary JSON\n"
           "  --skip-mux                 Skip optional mux child probe\n");
}

int main(int argc, char** argv) {
    uint32_t duration_sec = 2u;
    uint32_t sample_interval_sec = 5u;
    uint64_t seed = 0x50A4C0DEULL;
    bool skip_mux = false;
    const char* csv_path = NULL;
    const char* json_path = NULL;

    for (int i = 1; i < argc; ++i) {
        const char* val = NULL;
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage();
            return 0;
        } else if (strcmp(argv[i], "--skip-mux") == 0) {
            skip_mux = true;
        } else if ((val = arg_value(argc, argv, &i, "--duration-sec")) != NULL) {
            duration_sec = (uint32_t)strtoul(val, NULL, 0);
        } else if ((val = arg_value(argc, argv, &i, "--sample-interval-sec")) != NULL) {
            sample_interval_sec = (uint32_t)strtoul(val, NULL, 0);
        } else if ((val = arg_value(argc, argv, &i, "--seed")) != NULL) {
            seed = (uint64_t)strtoull(val, NULL, 0);
        } else if ((val = arg_value(argc, argv, &i, "--report-csv")) != NULL) {
            csv_path = val;
        } else if ((val = arg_value(argc, argv, &i, "--report-json")) != NULL) {
            json_path = val;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            print_usage();
            return 2;
        }
    }
    return (int)kova_soak_run(duration_sec, sample_interval_sec, seed, skip_mux, csv_path, json_path);
}
