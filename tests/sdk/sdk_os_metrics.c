/* Thin C11 OS process metrics & source-dir helper for Pure-Kova SDK tests. */
#if !defined(_WIN32) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif

#include <stdint.h>
#include <stdio.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#elif defined(__linux__)
#include <dirent.h>
#include <unistd.h>
#endif

uint64_t kova_sdk_test_handle_count(void) {
#if defined(_WIN32)
    DWORD count = 0;
    if (GetProcessHandleCount(GetCurrentProcess(), &count)) {
        return (uint64_t)count;
    }
    return 0;
#elif defined(__linux__)
    DIR* d = opendir("/proc/self/fd");
    if (!d) return 0;
    uint64_t count = 0;
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] != '.') count++;
    }
    closedir(d);
    return count > 0 ? count - 1u : 0u;
#else
    return 0;
#endif
}

uint64_t kova_sdk_test_rss_bytes(void) {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return (uint64_t)pmc.WorkingSetSize;
    }
    return 0;
#elif defined(__linux__)
    FILE* f = fopen("/proc/self/statm", "r");
    if (!f) return 0;
    unsigned long size_pages = 0;
    unsigned long resident_pages = 0;
    uint64_t bytes = 0;
    if (fscanf(f, "%lu %lu", &size_pages, &resident_pages) == 2) {
        long page_size = sysconf(_SC_PAGESIZE);
        if (page_size > 0) {
            bytes = (uint64_t)resident_pages * (uint64_t)page_size;
        }
    }
    fclose(f);
    return bytes;
#else
    return 0;
#endif
}

const char* kova_sdk_test_source_dir(void) {
#ifdef KOVA_TERMINAL_SOURCE_DIR
    return KOVA_TERMINAL_SOURCE_DIR;
#else
    return "";
#endif
}
