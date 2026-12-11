// TERMINA-19 (Term E02 Research): Out-of-Process Kova Mux Daemon Attach/Detach,
// Active-First KVTS v3 Hydration, Credit-Paced Scrollback Streaming & Orphan Auto-Reap Probe.
//
// Dual-role executable:
//   1. Default (CTest runner): spawns separate OS child daemon processes (`--daemon ...`),
//      connects over an Owner-SID-restricted Windows Named Pipe (`\\.\pipe\kova-mux-probe-*`)
//      or `0600` POSIX Unix Domain Socket (`AF_UNIX` + `SO_PEERCRED` / `getpeereid`),
//      executes version/auth rejection checks, Client #1 attach -> live I/O -> detach,
//      detached 500-line + 512 KiB ring-overflow burst coalescing, Client #2 re-attach
//      Active-First (< 50 ms) + 10,500-line credit-paced background scrollback hydration,
//      100% cell/style/CJK/cursor parity verification, and abrupt-disconnect orphan auto-reap.
//   2. `--daemon <endpoint> --uid <uid> --token <hex> --idle-ms <ms> [--burst-test]`:
//      runs the headless out-of-process Mux session owner holding a real Pure-Kova
//      `kova_vt_session_t*`.

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "kova/ffi/kova_app_infra_abi.h"
#include "kova/ffi/kova_terminal_abi.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <source_location>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

double elapsed_ms(Clock::time_point t0, Clock::time_point t1) {
    return std::chrono::duration<double, std::milli>(t1 - t0).count();
}

void check(bool cond,
           std::string_view msg = "check failed",
           std::source_location at = std::source_location::current()) {
    if (cond) return;
    std::fprintf(stderr, "[KMUX-PROBE FAIL] %s:%u: %.*s\n",
                 at.file_name(), static_cast<unsigned>(at.line()),
                 static_cast<int>(msg.size()), msg.data());
    std::fflush(stderr);
    std::exit(EXIT_FAILURE);
}

// ============================================================================
// IEEE 802.3 CRC-32 (matches x/terminal/core/raw_mem.kova::crc32_bytes_raw)
// ============================================================================

uint32_t crc32_ieee(const uint8_t* data, size_t len) {
    if (!data || len == 0) return 0u;
    static const std::array<uint32_t, 256> kTable = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t n = 0; n < 256u; ++n) {
            uint32_t c = n;
            for (uint32_t k = 0; k < 8u; ++k) {
                c = (c & 1u) ? ((c >> 1u) ^ 0xEDB88320u) : (c >> 1u);
            }
            t[n] = c;
        }
        return t;
    }();
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc = (crc >> 8u) ^ kTable[(crc ^ data[i]) & 0xFFu];
    }
    return crc ^ 0xFFFFFFFFu;
}

void write_u32_le(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
}

uint32_t read_u32_le(const uint8_t* src) {
    return static_cast<uint32_t>(src[0]) |
           (static_cast<uint32_t>(src[1]) << 8u) |
           (static_cast<uint32_t>(src[2]) << 16u) |
           (static_cast<uint32_t>(src[3]) << 24u);
}

void write_u64_le(uint8_t* dst, uint64_t v) {
    write_u32_le(dst, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    write_u32_le(dst + 4, static_cast<uint32_t>(v >> 32u));
}

uint64_t read_u64_le(const uint8_t* src) {
    return static_cast<uint64_t>(read_u32_le(src)) |
           (static_cast<uint64_t>(read_u32_le(src + 4)) << 32u);
}

// ============================================================================
// KMUX v1 Framed Wire Protocol (ADR-001 Section 4)
// ============================================================================

constexpr uint32_t kKmuxMagic = 0x58554D4Bu; // "KMUX" little-endian
constexpr uint16_t kKmuxVersion = 1u;
constexpr uint32_t kKmuxMaxFrameBytes = 4u * 1024u * 1024u;

constexpr size_t kKvtsHeaderBytes = 40u;
constexpr size_t kKvtsCellBytes = 16u;
constexpr size_t kKvtsCompactRowHdrBytes = 8u;
constexpr size_t kKvtsSparseStyleSpanBytes = 16u;

enum KmuxMsgType : uint8_t {
    KMUX_MSG_HELLO_REQ = 1,
    KMUX_MSG_HELLO_ACK = 2,
    KMUX_MSG_ATTACH_REQ = 3,
    KMUX_MSG_ACTIVE_HYDRATE = 4,
    KMUX_MSG_HISTORY_CREDIT = 5,
    KMUX_MSG_HISTORY_CHUNK = 6,
    KMUX_MSG_INPUT_BYTES = 7,
    KMUX_MSG_LIVE_VT_DELTA = 8,
    KMUX_MSG_DETACHED_SIM_BURST = 9, // Probe hook: triggers detached server-side output burst
    KMUX_MSG_DETACH_REQ = 10,
    KMUX_MSG_SHUTDOWN_REQ = 11,
    KMUX_MSG_ERROR = 0x7F,
};

enum KmuxFlags : uint8_t {
    KMUX_FLAG_NONE = 0u,
    KMUX_FLAG_ACTIVE_ONLY = 1u << 0,
    KMUX_FLAG_HAS_MORE_HISTORY = 1u << 1,
    KMUX_FLAG_BACKPRESSURE_RESYNC = 1u << 2,
};

enum KmuxErrorCode : uint32_t {
    KMUX_ERR_NONE = 0,
    KMUX_ERR_VERSION_MISMATCH = 1,
    KMUX_ERR_AUTH_FAILED = 2,
    KMUX_ERR_BAD_FRAME = 3,
};

struct KmuxFrameHeader {
    uint32_t magic = kKmuxMagic;
    uint16_t version = kKmuxVersion;
    uint8_t msg_type = 0;
    uint8_t flags = 0;
    uint32_t payload_len = 0;
    uint32_t payload_crc32 = 0;
};
static_assert(sizeof(KmuxFrameHeader) == 16, "KmuxFrameHeader must be 16 bytes");

struct KmuxHelloPayload {
    uint32_t client_uid = 0;
    uint32_t client_pid = 0;
    uint64_t session_token = 0;
};

struct KmuxAttachReqPayload {
    uint64_t last_seen_byte_seq = 0;
    uint32_t viewport_cols = 0;
    uint32_t viewport_rows = 0;
};

struct KmuxHydrateTrailer {
    uint32_t total_scrollback_rows = 0;
    uint32_t mode_bits = 0; // bit0=cursor_vis, bit1=alt, bit2=decckm, bit3=paste, bit4=focus, bit5=sgr1006
    uint64_t pty_byte_seq = 0;
    uint64_t frame_generation = 0;
    uint64_t active_digest_fnv1a = 0;
    char window_title[64]{};
};
static_assert(sizeof(KmuxHydrateTrailer) == 96, "KmuxHydrateTrailer must be 96 bytes");

struct KmuxHistoryCreditPayload {
    uint32_t start_row_from_oldest = 0;
    uint32_t max_rows = 0;
};

struct KmuxHistoryChunkHeader {
    uint32_t start_row_from_oldest = 0;
    uint32_t row_count = 0;
    uint32_t cols = 0;
    uint32_t rows = 0;
};
static_assert(sizeof(KmuxHistoryChunkHeader) == 16, "KmuxHistoryChunkHeader must be 16 bytes");

// ============================================================================
// KVTS v3 Active-Only Slice & Compact History Chunk Extractor / Reassembler
// ============================================================================

void patch_kvts_crc32(uint8_t* blob, size_t total_len) {
    write_u32_le(blob + 32, 0u);
    write_u32_le(blob + 36, static_cast<uint32_t>(total_len));
    const uint32_t c0 = crc32_ieee(blob, 32u);
    const uint32_t c1 = crc32_ieee(blob + 36u, total_len - 36u);
    write_u32_le(blob + 32, c0 ^ c1);
}

// Extracts ONLY the 40-byte KVTS header + cols*rows*16B active screen cells
// (`sb_rows = 0`), avoiding head-of-line blocking on multi-megabyte scrollback.
std::vector<uint8_t> slice_kvts_active_only(const std::vector<uint8_t>& full_kvts) {
    check(full_kvts.size() >= kKvtsHeaderBytes, "full KVTS shorter than 40B header");
    const uint32_t cols = read_u32_le(full_kvts.data() + 12);
    const uint32_t rows = read_u32_le(full_kvts.data() + 16);
    const size_t active_len = kKvtsHeaderBytes + static_cast<size_t>(cols) * rows * kKvtsCellBytes;
    check(full_kvts.size() >= active_len, "full KVTS shorter than active frame");

    std::vector<uint8_t> out(full_kvts.begin(),
                             full_kvts.begin() + static_cast<std::ptrdiff_t>(active_len));
    write_u32_le(out.data() + 28, 0u); // sb_rows = 0 for immediate active-only validation
    patch_kvts_crc32(out.data(), out.size());
    return out;
}

// Extracts compact UTF-8 + SparseStyleSpan records for `[start_row, start_row + max_rows)`
// with zero active-screen redundancy on the wire.
std::vector<uint8_t> slice_kvts_history_wire_chunk(const std::vector<uint8_t>& full_kvts,
                                                   uint32_t start_row,
                                                   uint32_t max_rows,
                                                   uint32_t& out_count,
                                                   bool& out_has_more) {
    out_count = 0;
    out_has_more = false;
    const uint32_t cols = read_u32_le(full_kvts.data() + 12);
    const uint32_t rows = read_u32_le(full_kvts.data() + 16);
    const uint32_t total_sb = read_u32_le(full_kvts.data() + 28);
    if (start_row >= total_sb || max_rows == 0) {
        KmuxHistoryChunkHeader chdr{start_row, 0, cols, rows};
        std::vector<uint8_t> empty(sizeof(chdr));
        std::memcpy(empty.data(), &chdr, sizeof(chdr));
        return empty;
    }

    const uint32_t end_row = std::min<uint32_t>(total_sb, start_row + max_rows);
    const uint32_t count = end_row - start_row;
    out_count = count;
    out_has_more = (end_row < total_sb);

    const size_t active_bytes = static_cast<size_t>(cols) * rows * kKvtsCellBytes;
    const size_t off_table_pos = kKvtsHeaderBytes + active_bytes;
    const size_t data_base_pos = off_table_pos + static_cast<size_t>(total_sb) * 4u;

    const uint32_t first_rel = read_u32_le(full_kvts.data() + off_table_pos + static_cast<size_t>(start_row) * 4u);
    size_t slice_end_rel = 0;
    if (end_row < total_sb) {
        slice_end_rel = read_u32_le(full_kvts.data() + off_table_pos + static_cast<size_t>(end_row) * 4u);
    } else {
        const uint32_t last_rel =
            read_u32_le(full_kvts.data() + off_table_pos + static_cast<size_t>(end_row - 1u) * 4u);
        const uint8_t* rec = full_kvts.data() + data_base_pos + last_rel;
        const uint32_t hdr1 = read_u32_le(rec + 4);
        const size_t ulen = hdr1 & 0xFFFFu;
        const size_t scount = (hdr1 >> 16u) & 0xFFFFu;
        const size_t u_aligned = (ulen + 3u) & ~size_t{3u};
        slice_end_rel = static_cast<size_t>(last_rel) + kKvtsCompactRowHdrBytes + u_aligned +
                        scount * kKvtsSparseStyleSpanBytes;
    }

    const size_t data_slice_bytes = slice_end_rel - first_rel;
    std::vector<uint8_t> payload(sizeof(KmuxHistoryChunkHeader) + static_cast<size_t>(count) * 4u +
                                 data_slice_bytes);

    KmuxHistoryChunkHeader chdr{start_row, count, cols, rows};
    std::memcpy(payload.data(), &chdr, sizeof(chdr));

    uint8_t* dst_offs = payload.data() + sizeof(chdr);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t orig_rel =
            read_u32_le(full_kvts.data() + off_table_pos + static_cast<size_t>(start_row + i) * 4u);
        write_u32_le(dst_offs + static_cast<size_t>(i) * 4u, orig_rel - first_rel);
    }
    if (data_slice_bytes > 0) {
        std::memcpy(dst_offs + static_cast<size_t>(count) * 4u,
                    full_kvts.data() + data_base_pos + first_rel,
                    data_slice_bytes);
    }
    return payload;
}

// Reassembles a compact wire history chunk into a valid KVTS v3 envelope for
// `kova_vt_snapshot_restore_history_chunk` (which appends strictly to `s.sb`).
uint32_t apply_history_wire_chunk(kova_vt_session_t* target_vt,
                                  uint32_t caller_uid,
                                  const uint8_t* chunk_ptr,
                                  size_t chunk_len,
                                  std::vector<uint8_t>& scratch_envelope,
                                  uint32_t& out_loaded) {
    out_loaded = 0;
    if (chunk_len < sizeof(KmuxHistoryChunkHeader)) return KOVA_SNAPSHOT_ERR_TRUNCATED;
    KmuxHistoryChunkHeader chdr{};
    std::memcpy(&chdr, chunk_ptr, sizeof(chdr));
    if (chdr.row_count == 0) return KOVA_SNAPSHOT_OK;

    const size_t rem_bytes = chunk_len - sizeof(chdr);
    if (rem_bytes < static_cast<size_t>(chdr.row_count) * 4u) return KOVA_SNAPSHOT_ERR_TRUNCATED;

    const size_t active_stub_bytes = static_cast<size_t>(chdr.cols) * chdr.rows * kKvtsCellBytes;
    const size_t total_len = kKvtsHeaderBytes + active_stub_bytes + rem_bytes;
    scratch_envelope.assign(total_len, 0u);

    write_u32_le(scratch_envelope.data() + 0, KOVA_KVTS_SNAPSHOT_MAGIC);
    write_u32_le(scratch_envelope.data() + 4, KOVA_KVTS_SNAPSHOT_VERSION);
    write_u32_le(scratch_envelope.data() + 8, caller_uid);
    write_u32_le(scratch_envelope.data() + 12, chdr.cols);
    write_u32_le(scratch_envelope.data() + 16, chdr.rows);
    write_u32_le(scratch_envelope.data() + 20, 0u);
    write_u32_le(scratch_envelope.data() + 24, 0u);
    write_u32_le(scratch_envelope.data() + 28, chdr.row_count);

    std::memcpy(scratch_envelope.data() + kKvtsHeaderBytes + active_stub_bytes,
                chunk_ptr + sizeof(chdr),
                rem_bytes);
    patch_kvts_crc32(scratch_envelope.data(), scratch_envelope.size());

    return kova_vt_snapshot_restore_history_chunk(
        scratch_envelope.data(), scratch_envelope.size(), caller_uid, 0u, chdr.row_count, target_vt, &out_loaded);
}

uint64_t compute_active_screen_digest(const kova_vt_session_t* vt) {
    kova_vt_state_snapshot_c_t st{};
    check(kova_vt_session_snapshot_state(vt, &st));
    uint64_t h = 14695981039346656037ULL;
    const auto mix_u32 = [&](uint32_t v) {
        for (int b = 0; b < 4; ++b) {
            h ^= static_cast<uint8_t>((v >> (b * 8)) & 0xFFu);
            h *= 1099511628211ULL;
        }
    };
    mix_u32(st.cols);
    mix_u32(st.rows);
    mix_u32(st.cursor_col);
    mix_u32(st.cursor_row);
    std::vector<kova_vt_cell_c_t> row(st.cols);
    for (uint32_t r = 0; r < st.rows; ++r) {
        check(kova_vt_session_read_row(vt, r, row.data(), row.size()));
        for (uint32_t c = 0; c < st.cols; ++c) {
            mix_u32(row[c].codepoint);
            mix_u32(row[c].fg_rgb);
            mix_u32(row[c].bg_rgb);
            mix_u32(static_cast<uint32_t>(row[c].width) |
                    (static_cast<uint32_t>(row[c].attrs) << 8u) |
                    (static_cast<uint32_t>(row[c].reserved) << 16u));
        }
    }
    return h;
}

// ============================================================================
// Cross-Platform Single-User Secure IPC Stream (Named Pipe on Win32, UDS POSIX)
// ============================================================================

#if defined(_WIN32)
using IpcHandle = HANDLE;
const IpcHandle kInvalidIpc = INVALID_HANDLE_VALUE;
#else
using IpcHandle = int;
constexpr IpcHandle kInvalidIpc = -1;
#endif

void ipc_close(IpcHandle& h) {
    if (h == kInvalidIpc) return;
#if defined(_WIN32)
    ::CloseHandle(h);
#else
    ::close(h);
#endif
    h = kInvalidIpc;
}

bool ipc_write_all(IpcHandle h, const void* src, size_t len) {
    const auto* p = static_cast<const uint8_t*>(src);
    size_t sent = 0;
    while (sent < len) {
#if defined(_WIN32)
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - sent, 1u << 20));
        DWORD got = 0;
        if (!::WriteFile(h, p + sent, chunk, &got, nullptr) || got == 0) return false;
        sent += got;
#else
        const ssize_t got = ::write(h, p + sent, len - sent);
        if (got <= 0) {
            if (got < 0 && errno == EINTR) continue;
            return false;
        }
        sent += static_cast<size_t>(got);
#endif
    }
    return true;
}

bool ipc_read_exact(IpcHandle h, void* dst, size_t len) {
    auto* p = static_cast<uint8_t*>(dst);
    size_t recvd = 0;
    while (recvd < len) {
#if defined(_WIN32)
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - recvd, 1u << 20));
        DWORD got = 0;
        if (!::ReadFile(h, p + recvd, chunk, &got, nullptr) || got == 0) return false;
        recvd += got;
#else
        const ssize_t got = ::read(h, p + recvd, len - recvd);
        if (got <= 0) {
            if (got < 0 && errno == EINTR) continue;
            return false;
        }
        recvd += static_cast<size_t>(got);
#endif
    }
    return true;
}

bool send_kmux_frame(IpcHandle h, uint8_t msg_type, uint8_t flags, const void* payload, size_t len) {
    if (len > kKmuxMaxFrameBytes) return false;
    KmuxFrameHeader hdr{};
    hdr.magic = kKmuxMagic;
    hdr.version = kKmuxVersion;
    hdr.msg_type = msg_type;
    hdr.flags = flags;
    hdr.payload_len = static_cast<uint32_t>(len);
    hdr.payload_crc32 = (len > 0) ? crc32_ieee(static_cast<const uint8_t*>(payload), len) : 0u;
    if (!ipc_write_all(h, &hdr, sizeof(hdr))) return false;
    if (len > 0 && !ipc_write_all(h, payload, len)) return false;
    return true;
}

bool recv_kmux_frame(IpcHandle h, KmuxFrameHeader& out_hdr, std::vector<uint8_t>& out_payload) {
    if (!ipc_read_exact(h, &out_hdr, sizeof(out_hdr))) return false;
    if (out_hdr.magic != kKmuxMagic || out_hdr.payload_len > kKmuxMaxFrameBytes) return false;
    out_payload.resize(out_hdr.payload_len);
    if (out_hdr.payload_len > 0) {
        if (!ipc_read_exact(h, out_payload.data(), out_hdr.payload_len)) return false;
        if (crc32_ieee(out_payload.data(), out_payload.size()) != out_hdr.payload_crc32) return false;
    }
    return true;
}

uint32_t current_os_uid() {
#if defined(_WIN32)
    // Derive a deterministic 32-bit RID/hash from the current process TokenUser SID.
    HANDLE tok = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &tok)) return 1000u;
    DWORD need = 0;
    (void)::GetTokenInformation(tok, TokenUser, nullptr, 0, &need);
    std::vector<uint8_t> buf(need);
    uint32_t uid = 1000u;
    if (need > 0 && ::GetTokenInformation(tok, TokenUser, buf.data(), need, &need)) {
        auto* tu = reinterpret_cast<TOKEN_USER*>(buf.data());
        const DWORD sid_len = ::GetLengthSid(tu->User.Sid);
        uid = crc32_ieee(reinterpret_cast<const uint8_t*>(tu->User.Sid), sid_len);
        if (uid == 0u) uid = 1u;
    }
    ::CloseHandle(tok);
    return uid;
#else
    return static_cast<uint32_t>(::geteuid());
#endif
}

uint32_t current_os_pid() {
#if defined(_WIN32)
    return static_cast<uint32_t>(::GetCurrentProcessId());
#else
    return static_cast<uint32_t>(::getpid());
#endif
}

#if defined(_WIN32)
std::wstring widen_utf8(std::string_view s) {
    if (s.empty()) return {};
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(std::max(0, n)), L'\0');
    if (n > 0) ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// Builds a strict Owner-SID-only DACL so no other local account or SMB remote client
// can open the Named Pipe (`ADR-001` single-user boundary).
struct OwnerOnlyPipeSecurity {
    std::vector<uint8_t> token_user_buf;
    std::vector<uint8_t> acl_buf;
    SECURITY_DESCRIPTOR sd{};
    SECURITY_ATTRIBUTES sa{};
    bool valid = false;

    OwnerOnlyPipeSecurity() {
        HANDLE tok = nullptr;
        if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &tok)) return;
        DWORD need = 0;
        (void)::GetTokenInformation(tok, TokenUser, nullptr, 0, &need);
        if (need == 0) {
            ::CloseHandle(tok);
            return;
        }
        token_user_buf.resize(need);
        if (!::GetTokenInformation(tok, TokenUser, token_user_buf.data(), need, &need)) {
            ::CloseHandle(tok);
            return;
        }
        ::CloseHandle(tok);

        PSID user_sid = reinterpret_cast<TOKEN_USER*>(token_user_buf.data())->User.Sid;
        const DWORD acl_bytes = sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD) + ::GetLengthSid(user_sid) + 32u;
        acl_buf.assign(acl_bytes, 0u);
        auto* acl = reinterpret_cast<PACL>(acl_buf.data());
        if (!::InitializeAcl(acl, acl_bytes, ACL_REVISION)) return;
        if (!::AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, user_sid)) return;
        if (!::InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION)) return;
        if (!::SetSecurityDescriptorDacl(&sd, TRUE, acl, FALSE)) return;

        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = &sd;
        sa.bInheritHandle = FALSE;
        valid = true;
    }
};
#endif

IpcHandle ipc_client_connect(const std::string& endpoint, int timeout_ms) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
#if defined(_WIN32)
    const std::wstring wpipe = widen_utf8(endpoint);
    while (Clock::now() < deadline) {
        HANDLE h = ::CreateFileW(wpipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) return h;
        const DWORD err = ::GetLastError();
        if (err == ERROR_PIPE_BUSY) {
            (void)::WaitNamedPipeW(wpipe.c_str(), 20);
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    return INVALID_HANDLE_VALUE;
#else
    while (Clock::now() < deadline) {
        int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return -1;
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", endpoint.c_str());
        if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
            return fd;
        }
        ::close(fd);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return -1;
#endif
}

// ============================================================================
// Deterministic Terminal Workload Generator (TrueColor + CJK + DEC Modes)
// ============================================================================

void feed_sv(kova_vt_session_t* vt, std::string_view sv) {
    check(kova_vt_session_feed(vt, reinterpret_cast<const uint8_t*>(sv.data()), sv.size()));
}

std::string format_workload_line(uint32_t seq) {
    const uint32_t r = 60u + ((seq * 37u) % 180u);
    const uint32_t g = 80u + ((seq * 53u) % 160u);
    const uint32_t b = 100u + ((seq * 71u) % 150u);
    char buf[256]{};
    if ((seq % 5u) == 0u) {
        std::snprintf(buf, sizeof(buf),
                      "\x1b[38;2;%u;%u;%um[SEQ-%05u] KovaMux 节点同步 你好 status=OK latency=%uus\x1b[0m\r\n",
                      r, g, b, seq, 120u + (seq % 80u));
    } else {
        std::snprintf(buf, sizeof(buf),
                      "\x1b[38;2;%u;%u;%um[SEQ-%05u] worker=%02u tx_bytes=%u state=COMMITTED\x1b[0m\r\n",
                      r, g, b, seq, seq % 16u, seq * 64u);
    }
    return std::string(buf);
}

void populate_initial_daemon_session(kova_vt_session_t* vt, uint64_t& inout_byte_seq) {
    check(kova_vt_session_set_scrollback_budget(vt, 20000u, 32ull * 1024ull * 1024ull));
    // Enable DEC modes + window title so mode hydration is tested across processes
    const std::string init_modes =
        "\x1b]0;kova-mux:prod-db-01\x07\x1b[?1h\x1b[?2004h\x1b[?1006h";
    feed_sv(vt, init_modes);
    inout_byte_seq += init_modes.size();

    // Feed 10,035 lines into a 120x36 grid -> 10,000 scrollback rows + 35 active rows + status line
    std::string batch;
    batch.reserve(65536);
    for (uint32_t i = 0; i < 10035u; ++i) {
        batch += format_workload_line(i);
        if (batch.size() >= 32768u) {
            feed_sv(vt, batch);
            inout_byte_seq += batch.size();
            batch.clear();
        }
    }
    batch += "\x1b[1;38;2;88;166;255m[MUX-ACTIVE] session=01 attached=READY cursor_anchor=>\x1b[0m";
    feed_sv(vt, batch);
    inout_byte_seq += batch.size();
}

void apply_detached_burst_mutation(kova_vt_session_t* vt,
                                   uint64_t& inout_byte_seq,
                                   uint64_t& inout_ring_min_seq,
                                   size_t ring_cap_bytes) {
    // 1. Simulate a 540 KiB detached compile/log flood exceeding the 256 KiB live-delta ring,
    //    plus 500 retained structured lines & updated window title.
    std::string flood(32768u, '.');
    flood.back() = '\r';
    size_t burst_total = 0;
    for (int k = 0; k < 17; ++k) { // 17 * 32 KiB = 544 KiB (> 256 KiB ring budget)
        feed_sv(vt, flood);
        inout_byte_seq += flood.size();
        burst_total += flood.size();
    }
    feed_sv(vt, "\x1b[2K\r");
    inout_byte_seq += 5u;

    std::string lines;
    lines.reserve(32768);
    for (uint32_t i = 10035u; i < 10535u; ++i) {
        lines += format_workload_line(i);
    }
    lines += "\x1b]0;kova-mux:prod-db-01 [POST-BURST]\x07";
    lines += "\x1b[1;38;2;80;250;123m[MUX-RESYNC-OK] 500_NEW_LINES_AND_544KB_COALESCED 你好!\x1b[0m";
    feed_sv(vt, lines);
    inout_byte_seq += lines.size();
    burst_total += lines.size();

    if (inout_byte_seq > ring_cap_bytes) {
        inout_ring_min_seq = inout_byte_seq - ring_cap_bytes;
    }
    (void)burst_total;
}

KmuxHydrateTrailer build_hydrate_trailer(const kova_vt_session_t* vt,
                                         uint32_t total_sb_rows,
                                         uint64_t pty_byte_seq) {
    kova_vt_state_snapshot_c_t st{};
    check(kova_vt_session_snapshot_state(vt, &st));
    KmuxHydrateTrailer tr{};
    tr.total_scrollback_rows = total_sb_rows;
    tr.mode_bits = (st.cursor_visible ? (1u << 0) : 0u) |
                   (st.alternate_screen ? (1u << 1) : 0u) |
                   (st.app_cursor_keys ? (1u << 2) : 0u) |
                   (st.bracketed_paste ? (1u << 3) : 0u) |
                   (st.focus_reporting ? (1u << 4) : 0u) |
                   (st.mouse_sgr_1006 ? (1u << 5) : 0u);
    tr.pty_byte_seq = pty_byte_seq;
    tr.frame_generation = st.frame_generation;
    tr.active_digest_fnv1a = compute_active_screen_digest(vt);
    (void)kova_vt_session_window_title(vt, tr.window_title, sizeof(tr.window_title));
    return tr;
}

// ============================================================================
// Out-of-Process Headless Mux Daemon Role (`--daemon`)
// ============================================================================

struct DaemonConfig {
    std::string endpoint;
    uint32_t owner_uid = 0;
    uint64_t session_token = 0;
    int idle_timeout_ms = 5000;
};

bool serve_one_client(IpcHandle conn,
                      const DaemonConfig& cfg,
                      kova_vt_session_t* vt,
                      uint64_t& pty_byte_seq,
                      uint64_t& ring_min_seq,
                      bool& out_shutdown_requested) {
    static constexpr size_t kDeltaRingCapacity = 256u * 1024u;
    bool authenticated = false;
    std::vector<uint8_t> cached_full_kvts;

#if defined(_WIN32)
    ULONG peer_pid = 0;
    if (!::GetNamedPipeClientProcessId(conn, &peer_pid) || peer_pid == 0) {
        return false;
    }
#else
#if defined(__linux__)
    ucred cr{};
    socklen_t cr_len = sizeof(cr);
    if (::getsockopt(conn, SOL_SOCKET, SO_PEERCRED, &cr, &cr_len) == 0) {
        if (static_cast<uint32_t>(cr.uid) != cfg.owner_uid) return false;
    }
#elif defined(__APPLE__)
    uid_t peer_uid = 0;
    gid_t peer_gid = 0;
    if (::getpeereid(conn, &peer_uid, &peer_gid) == 0) {
        if (static_cast<uint32_t>(peer_uid) != cfg.owner_uid) return false;
    }
#endif
#endif

    KmuxFrameHeader hdr{};
    std::vector<uint8_t> payload;
    while (recv_kmux_frame(conn, hdr, payload)) {
        if (hdr.version != kKmuxVersion) {
            const uint32_t err = KMUX_ERR_VERSION_MISMATCH;
            (void)send_kmux_frame(conn, KMUX_MSG_ERROR, 0, &err, sizeof(err));
            return true;
        }

        if (hdr.msg_type == KMUX_MSG_HELLO_REQ) {
            if (payload.size() != sizeof(KmuxHelloPayload)) {
                const uint32_t err = KMUX_ERR_BAD_FRAME;
                (void)send_kmux_frame(conn, KMUX_MSG_ERROR, 0, &err, sizeof(err));
                return true;
            }
            KmuxHelloPayload hello{};
            std::memcpy(&hello, payload.data(), sizeof(hello));
            if (hello.client_uid != cfg.owner_uid || hello.session_token != cfg.session_token) {
                const uint32_t err = KMUX_ERR_AUTH_FAILED;
                (void)send_kmux_frame(conn, KMUX_MSG_ERROR, 0, &err, sizeof(err));
                return true;
            }
            authenticated = true;
            const uint32_t server_pid = current_os_pid();
            if (!send_kmux_frame(conn, KMUX_MSG_HELLO_ACK, 0, &server_pid, sizeof(server_pid))) return false;
            continue;
        }

        if (!authenticated) {
            const uint32_t err = KMUX_ERR_AUTH_FAILED;
            (void)send_kmux_frame(conn, KMUX_MSG_ERROR, 0, &err, sizeof(err));
            return true;
        }

        switch (hdr.msg_type) {
        case KMUX_MSG_ATTACH_REQ: {
            if (payload.size() != sizeof(KmuxAttachReqPayload)) return false;
            KmuxAttachReqPayload req{};
            std::memcpy(&req, payload.data(), sizeof(req));
            if (req.viewport_cols > 0 && req.viewport_rows > 0) {
                (void)kova_vt_session_resize(vt, req.viewport_cols, req.viewport_rows);
            }

            const size_t full_needed = kova_vt_snapshot_serialize(vt, cfg.owner_uid, nullptr, 0);
            cached_full_kvts.resize(full_needed);
            check(kova_vt_snapshot_serialize(vt, cfg.owner_uid, cached_full_kvts.data(), cached_full_kvts.size()) ==
                  full_needed);

            const uint32_t total_sb = read_u32_le(cached_full_kvts.data() + 28);
            std::vector<uint8_t> active_only = slice_kvts_active_only(cached_full_kvts);
            const KmuxHydrateTrailer tr = build_hydrate_trailer(vt, total_sb, pty_byte_seq);

            std::vector<uint8_t> msg(active_only.size() + sizeof(tr));
            std::memcpy(msg.data(), active_only.data(), active_only.size());
            std::memcpy(msg.data() + active_only.size(), &tr, sizeof(tr));

            uint8_t flags = KMUX_FLAG_ACTIVE_ONLY;
            if (total_sb > 0) flags |= KMUX_FLAG_HAS_MORE_HISTORY;
            if (req.last_seen_byte_seq > 0 && req.last_seen_byte_seq < ring_min_seq) {
                flags |= KMUX_FLAG_BACKPRESSURE_RESYNC;
            }
            if (!send_kmux_frame(conn, KMUX_MSG_ACTIVE_HYDRATE, flags, msg.data(), msg.size())) return false;
            break;
        }
        case KMUX_MSG_HISTORY_CREDIT: {
            if (payload.size() != sizeof(KmuxHistoryCreditPayload) || cached_full_kvts.empty()) return false;
            KmuxHistoryCreditPayload cred{};
            std::memcpy(&cred, payload.data(), sizeof(cred));
            uint32_t emitted = 0;
            bool has_more = false;
            std::vector<uint8_t> chunk =
                slice_kvts_history_wire_chunk(cached_full_kvts, cred.start_row_from_oldest, cred.max_rows, emitted, has_more);
            const uint8_t flags = has_more ? KMUX_FLAG_HAS_MORE_HISTORY : KMUX_FLAG_NONE;
            if (!send_kmux_frame(conn, KMUX_MSG_HISTORY_CHUNK, flags, chunk.data(), chunk.size())) return false;
            break;
        }
        case KMUX_MSG_INPUT_BYTES: {
            // Echo processed command output into live VT state and stream delta back
            std::string echo = "\r\n\x1b[36m[LIVE-ECHO] ";
            echo.append(reinterpret_cast<const char*>(payload.data()), payload.size());
            echo += "\x1b[0m";
            feed_sv(vt, echo);
            pty_byte_seq += echo.size();
            if (pty_byte_seq > kDeltaRingCapacity) ring_min_seq = pty_byte_seq - kDeltaRingCapacity;

            std::vector<uint8_t> delta(8u + echo.size());
            write_u64_le(delta.data(), pty_byte_seq);
            std::memcpy(delta.data() + 8u, echo.data(), echo.size());
            if (!send_kmux_frame(conn, KMUX_MSG_LIVE_VT_DELTA, 0, delta.data(), delta.size())) return false;
            break;
        }
        case KMUX_MSG_DETACH_REQ: {
            if ((hdr.flags & 0x80u) != 0u) {
                // Probe signal: detach immediately, then simulate heavy detached background output
                // while zero clients are connected!
                apply_detached_burst_mutation(vt, pty_byte_seq, ring_min_seq, kDeltaRingCapacity);
            }
            return true;
        }
        case KMUX_MSG_SHUTDOWN_REQ: {
            out_shutdown_requested = true;
            const uint32_t ok = 0;
            (void)send_kmux_frame(conn, KMUX_MSG_HELLO_ACK, 0, &ok, sizeof(ok));
            return true;
        }
        default:
            return false;
        }
    }
    return true;
}

int run_daemon_process(const DaemonConfig& cfg) {
    kova_vt_session_t* vt = kova_vt_session_create(120, 36);
    check(vt != nullptr, "daemon failed to create 120x36 kova_vt_session");
    uint64_t pty_byte_seq = 0;
    uint64_t ring_min_seq = 0;
    populate_initial_daemon_session(vt, pty_byte_seq);

    bool shutdown_requested = false;

#if defined(_WIN32)
    OwnerOnlyPipeSecurity sec;
    check(sec.valid, "failed to construct Owner-SID-only Named Pipe DACL");
    const std::wstring wpipe = widen_utf8(cfg.endpoint);
    HANDLE connect_evt = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    check(connect_evt != nullptr, "CreateEventW failed");

    while (!shutdown_requested) {
        HANDLE pipe = ::CreateNamedPipeW(
            wpipe.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            1, // Single active mux listener instance; rejects pipe-squatting
            256 * 1024,
            256 * 1024,
            0,
            &sec.sa);
        if (pipe == INVALID_HANDLE_VALUE) {
            ::CloseHandle(connect_evt);
            kova_vt_session_destroy(vt);
            return 2;
        }

        ::ResetEvent(connect_evt);
        OVERLAPPED ov{};
        ov.hEvent = connect_evt;
        const BOOL connected_now = ::ConnectNamedPipe(pipe, &ov);
        if (!connected_now) {
            const DWORD err = ::GetLastError();
            if (err == ERROR_IO_PENDING) {
                const DWORD w = ::WaitForSingleObject(connect_evt, static_cast<DWORD>(cfg.idle_timeout_ms));
                if (w == WAIT_TIMEOUT) {
                    // Idle orphan auto-reap triggered cleanly!
                    ::CancelIo(pipe);
                    ::CloseHandle(pipe);
                    break;
                }
                DWORD dummy = 0;
                if (!::GetOverlappedResult(pipe, &ov, &dummy, FALSE)) {
                    ::CloseHandle(pipe);
                    continue;
                }
            } else if (err != ERROR_PIPE_CONNECTED) {
                ::CloseHandle(pipe);
                break;
            }
        }

        (void)serve_one_client(pipe, cfg, vt, pty_byte_seq, ring_min_seq, shutdown_requested);
        ::FlushFileBuffers(pipe);
        ::DisconnectNamedPipe(pipe);
        ::CloseHandle(pipe);
    }
    ::CloseHandle(connect_evt);
#else
    ::unlink(cfg.endpoint.c_str());
    int listen_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    check(listen_fd >= 0, "socket(AF_UNIX) failed");

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", cfg.endpoint.c_str());
    const mode_t old_umask = ::umask(0077);
    const int bind_rc = ::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    ::umask(old_umask);
    check(bind_rc == 0, "bind(AF_UNIX) failed");
    (void)::chmod(cfg.endpoint.c_str(), 0600);
    check(::listen(listen_fd, 4) == 0, "listen(AF_UNIX) failed");

    while (!shutdown_requested) {
        pollfd pfd{listen_fd, POLLIN, 0};
        const int prc = ::poll(&pfd, 1, cfg.idle_timeout_ms);
        if (prc == 0) {
            // Idle orphan auto-reap triggered cleanly!
            break;
        }
        if (prc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        int conn = ::accept(listen_fd, nullptr, nullptr);
        if (conn < 0) continue;
        (void)serve_one_client(conn, cfg, vt, pty_byte_seq, ring_min_seq, shutdown_requested);
        ::close(conn);
    }
    ::close(listen_fd);
    ::unlink(cfg.endpoint.c_str());
#endif

    kova_vt_session_destroy(vt);
    return 0;
}

// ============================================================================
// Child Daemon Process Spawner & Waiter
// ============================================================================

struct ChildProcess {
#if defined(_WIN32)
    HANDLE hProcess = nullptr;
    DWORD pid = 0;
#else
    pid_t pid = -1;
#endif
};

ChildProcess spawn_daemon_subprocess(const char* self_exe,
                                     const std::string& endpoint,
                                     uint32_t uid,
                                     uint64_t token,
                                     int idle_ms) {
    ChildProcess out{};
#if defined(_WIN32)
    wchar_t self_path[MAX_PATH]{};
    const DWORD n = ::GetModuleFileNameW(nullptr, self_path, MAX_PATH);
    check(n > 0 && n < MAX_PATH, "GetModuleFileNameW failed");

    std::wstring cmd = L"\"";
    cmd += self_path;
    cmd += L"\" --daemon \"";
    cmd += widen_utf8(endpoint);
    cmd += L"\" --uid " + std::to_wstring(uid);
    cmd += L" --token " + std::to_wstring(token);
    cmd += L" --idle-ms " + std::to_wstring(idle_ms);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const BOOL ok = ::CreateProcessW(self_path, cmd.data(), nullptr, nullptr, FALSE,
                                     CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    check(ok != FALSE, "CreateProcessW(--daemon) failed");
    ::CloseHandle(pi.hThread);
    out.hProcess = pi.hProcess;
    out.pid = pi.dwProcessId;
    (void)self_exe;
#else
    const std::string s_uid = std::to_string(uid);
    const std::string s_tok = std::to_string(token);
    const std::string s_idle = std::to_string(idle_ms);
    const pid_t pid = ::fork();
    check(pid >= 0, "fork(--daemon) failed");
    if (pid == 0) {
        char* argv_child[] = {
            const_cast<char*>(self_exe),
            const_cast<char*>("--daemon"),
            const_cast<char*>(endpoint.c_str()),
            const_cast<char*>("--uid"),
            const_cast<char*>(s_uid.c_str()),
            const_cast<char*>("--token"),
            const_cast<char*>(s_tok.c_str()),
            const_cast<char*>("--idle-ms"),
            const_cast<char*>(s_idle.c_str()),
            nullptr,
        };
        ::execv(self_exe, argv_child);
        ::_exit(127);
    }
    out.pid = pid;
#endif
    return out;
}

bool wait_child_exit(ChildProcess& proc, int timeout_ms, int& out_exit_code) {
#if defined(_WIN32)
    if (!proc.hProcess) return true;
    const DWORD w = ::WaitForSingleObject(proc.hProcess, static_cast<DWORD>(timeout_ms));
    if (w != WAIT_OBJECT_0) {
        ::TerminateProcess(proc.hProcess, 99);
        (void)::WaitForSingleObject(proc.hProcess, 1000);
        ::CloseHandle(proc.hProcess);
        proc.hProcess = nullptr;
        return false;
    }
    DWORD code = 1;
    (void)::GetExitCodeProcess(proc.hProcess, &code);
    out_exit_code = static_cast<int>(code);
    ::CloseHandle(proc.hProcess);
    proc.hProcess = nullptr;
    return true;
#else
    if (proc.pid <= 0) return true;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    while (Clock::now() < deadline) {
        int status = 0;
        const pid_t r = ::waitpid(proc.pid, &status, WNOHANG);
        if (r == proc.pid) {
            out_exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 128;
            proc.pid = -1;
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ::kill(proc.pid, SIGKILL);
    (void)::waitpid(proc.pid, nullptr, 0);
    proc.pid = -1;
    return false;
#endif
}

// ============================================================================
// End-to-End Out-of-Process Mux Probe & Benchmark Runner
// ============================================================================

std::string make_endpoint_name(const char* tag) {
    const uint32_t pid = current_os_pid();
    const auto tick = static_cast<unsigned long long>(
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count());
#if defined(_WIN32)
    return "\\\\.\\pipe\\kova-mux-probe-" + std::string(tag) + "-" + std::to_string(pid) + "-" +
           std::to_string(tick);
#else
    return "/tmp/kova-mux-" + std::string(tag) + "-" + std::to_string(current_os_uid()) + "-" +
           std::to_string(pid) + ".sock";
#endif
}

int run_probe_suite(const char* self_exe) {
    const uint32_t uid = current_os_uid();
    constexpr uint64_t kSessionToken = 0x4B4F56414D555831ULL; // "KOVAMUX1"
    const std::string endpoint = make_endpoint_name("main");

    // Build an in-process authoritative reference session mirroring the daemon's initial + post-burst state
    // so we can verify 100% cell-by-cell parity across process boundaries!
    kova_vt_session_t* ref_vt = kova_vt_session_create(120, 36);
    check(ref_vt != nullptr);
    uint64_t ref_seq = 0;
    uint64_t ref_ring_min = 0;
    populate_initial_daemon_session(ref_vt, ref_seq);

    ChildProcess daemon = spawn_daemon_subprocess(self_exe, endpoint, uid, kSessionToken, /*idle_ms=*/8000);

    // ------------------------------------------------------------------------
    // Gate 1: Protocol Version Negotiation & Unauthorized Token Rejection
    // ------------------------------------------------------------------------
    {
        IpcHandle c_bad_ver = ipc_client_connect(endpoint, 4000);
        check(c_bad_ver != kInvalidIpc, "failed to connect to daemon for version test");
        KmuxFrameHeader bad_hdr{};
        bad_hdr.magic = kKmuxMagic;
        bad_hdr.version = 99u; // Unsupported future version
        bad_hdr.msg_type = KMUX_MSG_HELLO_REQ;
        check(ipc_write_all(c_bad_ver, &bad_hdr, sizeof(bad_hdr)));

        KmuxFrameHeader resp_hdr{};
        std::vector<uint8_t> resp_body;
        check(recv_kmux_frame(c_bad_ver, resp_hdr, resp_body));
        check(resp_hdr.msg_type == KMUX_MSG_ERROR && resp_body.size() == 4u);
        check(read_u32_le(resp_body.data()) == KMUX_ERR_VERSION_MISMATCH,
              "daemon must reject unsupported protocol version with KMUX_ERR_VERSION_MISMATCH");
        ipc_close(c_bad_ver);

        IpcHandle c_bad_auth = ipc_client_connect(endpoint, 4000);
        check(c_bad_auth != kInvalidIpc, "failed to connect to daemon for auth test");
        KmuxHelloPayload bad_hello{uid, current_os_pid(), 0xDEADBEEFCAFEULL};
        check(send_kmux_frame(c_bad_auth, KMUX_MSG_HELLO_REQ, 0, &bad_hello, sizeof(bad_hello)));
        check(recv_kmux_frame(c_bad_auth, resp_hdr, resp_body));
        check(resp_hdr.msg_type == KMUX_MSG_ERROR && resp_body.size() == 4u);
        check(read_u32_le(resp_body.data()) == KMUX_ERR_AUTH_FAILED,
              "daemon must reject wrong session token with KMUX_ERR_AUTH_FAILED");
        ipc_close(c_bad_auth);
    }

    // ------------------------------------------------------------------------
    // Gate 2: Client #1 Attach -> Active-First Hydration (< 50 ms) -> Live I/O -> Detach
    // ------------------------------------------------------------------------
    double c1_connect_auth_ms = 0.0;
    double c1_active_hydrate_ms = 0.0;
    size_t c1_active_wire_bytes = 0;
    uint64_t c1_last_seq = 0;

    {
        const auto t0 = Clock::now();
        IpcHandle c1 = ipc_client_connect(endpoint, 4000);
        check(c1 != kInvalidIpc, "Client #1 failed to connect to daemon");

        KmuxHelloPayload hello{uid, current_os_pid(), kSessionToken};
        check(send_kmux_frame(c1, KMUX_MSG_HELLO_REQ, 0, &hello, sizeof(hello)));
        KmuxFrameHeader hdr{};
        std::vector<uint8_t> body;
        check(recv_kmux_frame(c1, hdr, body));
        check(hdr.msg_type == KMUX_MSG_HELLO_ACK && body.size() == 4u, "Client #1 HELLO_ACK failed");
        const auto t1 = Clock::now();
        c1_connect_auth_ms = elapsed_ms(t0, t1);

        KmuxAttachReqPayload areq{0ULL, 120u, 36u};
        check(send_kmux_frame(c1, KMUX_MSG_ATTACH_REQ, 0, &areq, sizeof(areq)));
        check(recv_kmux_frame(c1, hdr, body));
        check(hdr.msg_type == KMUX_MSG_ACTIVE_HYDRATE, "expected KMUX_MSG_ACTIVE_HYDRATE");
        check((hdr.flags & KMUX_FLAG_ACTIVE_ONLY) != 0u);
        check((hdr.flags & KMUX_FLAG_HAS_MORE_HISTORY) != 0u);
        check(body.size() > sizeof(KmuxHydrateTrailer));
        c1_active_wire_bytes = sizeof(KmuxFrameHeader) + body.size();

        const size_t kvts_len = body.size() - sizeof(KmuxHydrateTrailer);
        KmuxHydrateTrailer tr{};
        std::memcpy(&tr, body.data() + kvts_len, sizeof(tr));

        kova_vt_session_t* client1_vt = kova_vt_session_create(80, 24);
        kova_snapshot_restore_info_c_t rinfo{};
        check(kova_vt_snapshot_restore_active_first(
                  body.data(), kvts_len, uid, /*attach_live_broker=*/true, client1_vt, &rinfo) ==
              KOVA_SNAPSHOT_OK);
        const auto t2 = Clock::now();
        c1_active_hydrate_ms = elapsed_ms(t1, t2);

        check(rinfo.active_frame_restored && rinfo.has_live_broker_process);
        check(tr.total_scrollback_rows == 10000u, "Client #1 expected 10,000 buffered scrollback rows on daemon");
        check(compute_active_screen_digest(client1_vt) == tr.active_digest_fnv1a,
              "Client #1 hydrated active screen digest mismatch vs daemon");
        check(compute_active_screen_digest(client1_vt) == compute_active_screen_digest(ref_vt),
              "Client #1 hydrated active screen digest mismatch vs reference");
        check(std::string_view(tr.window_title) == "kova-mux:prod-db-01", "Client #1 window title mismatch");
        check((tr.mode_bits & ((1u << 2) | (1u << 3) | (1u << 5))) ==
                  ((1u << 2) | (1u << 3) | (1u << 5)),
              "Client #1 DEC mode bitmask (DECCKM + BracketedPaste + SGR1006) mismatch");
        check(c1_active_hydrate_ms < 50.0, "Client #1 active-first hydration exceeded 50 ms budget");

        // Send live user input while attached and verify live VT delta round-trip
        const std::string_view live_cmd = "SELECT status FROM cluster_health;";
        check(send_kmux_frame(c1, KMUX_MSG_INPUT_BYTES, 0, live_cmd.data(), live_cmd.size()));
        check(recv_kmux_frame(c1, hdr, body));
        check(hdr.msg_type == KMUX_MSG_LIVE_VT_DELTA && body.size() > 8u);
        c1_last_seq = read_u64_le(body.data());
        check(kova_vt_session_feed(client1_vt, body.data() + 8u, body.size() - 8u));

        // Apply same live echo + detached burst to our reference oracle
        std::string echo = "\r\n\x1b[36m[LIVE-ECHO] ";
        echo += live_cmd;
        echo += "\x1b[0m";
        feed_sv(ref_vt, echo);
        ref_seq += echo.size();
        apply_detached_burst_mutation(ref_vt, ref_seq, ref_ring_min, 256u * 1024u);

        // Detach Client #1 (flag 0x80 instructs daemon to execute detached 544 KiB + 500-line burst
        // after Client #1 disconnects!)
        check(send_kmux_frame(c1, KMUX_MSG_DETACH_REQ, 0x80u, nullptr, 0));
        ipc_close(c1);
        kova_vt_session_destroy(client1_vt);
    }

    // ------------------------------------------------------------------------
    // Gate 3: Client #2 Re-Attach After Detached Burst -> Active-First Resync
    //         + Credit-Paced 10,500-Row Progressive Scrollback Hydration
    // ------------------------------------------------------------------------
    double c2_connect_auth_ms = 0.0;
    double c2_active_hydrate_ms = 0.0;
    double c2_history_stream_ms = 0.0;
    size_t c2_active_wire_bytes = 0;
    size_t c2_history_wire_bytes = 0;
    uint32_t c2_total_history_rows = 0;
    uint32_t c2_history_chunks = 0;

    {
        const auto t0 = Clock::now();
        IpcHandle c2 = ipc_client_connect(endpoint, 4000);
        check(c2 != kInvalidIpc, "Client #2 failed to reconnect to daemon");

        KmuxHelloPayload hello{uid, current_os_pid(), kSessionToken};
        check(send_kmux_frame(c2, KMUX_MSG_HELLO_REQ, 0, &hello, sizeof(hello)));
        KmuxFrameHeader hdr{};
        std::vector<uint8_t> body;
        check(recv_kmux_frame(c2, hdr, body));
        check(hdr.msg_type == KMUX_MSG_HELLO_ACK, "Client #2 HELLO_ACK failed");
        const auto t1 = Clock::now();
        c2_connect_auth_ms = elapsed_ms(t0, t1);

        // Pass Client #1's stale sequence number (`c1_last_seq`) to verify ring-overflow coalescing
        KmuxAttachReqPayload areq{c1_last_seq, 120u, 36u};
        check(send_kmux_frame(c2, KMUX_MSG_ATTACH_REQ, 0, &areq, sizeof(areq)));
        check(recv_kmux_frame(c2, hdr, body));
        check(hdr.msg_type == KMUX_MSG_ACTIVE_HYDRATE);
        check((hdr.flags & KMUX_FLAG_BACKPRESSURE_RESYNC) != 0u,
              "daemon must coalesce >256 KiB detached burst into KMUX_FLAG_BACKPRESSURE_RESYNC snapshot");
        c2_active_wire_bytes = sizeof(KmuxFrameHeader) + body.size();

        const size_t kvts_len = body.size() - sizeof(KmuxHydrateTrailer);
        KmuxHydrateTrailer tr{};
        std::memcpy(&tr, body.data() + kvts_len, sizeof(tr));

        kova_vt_session_t* client2_vt = kova_vt_session_create(80, 24);
        check(kova_vt_session_set_scrollback_budget(client2_vt, 20000u, 32ull * 1024ull * 1024ull));
        kova_snapshot_restore_info_c_t rinfo{};
        check(kova_vt_snapshot_restore_active_first(
                  body.data(), kvts_len, uid, /*attach_live_broker=*/true, client2_vt, &rinfo) ==
              KOVA_SNAPSHOT_OK);
        const auto t2 = Clock::now();
        c2_active_hydrate_ms = elapsed_ms(t1, t2);

        check(c2_active_hydrate_ms < 50.0, "Client #2 active-first re-attach exceeded 50 ms budget");
        check(std::string_view(tr.window_title) == "kova-mux:prod-db-01 [POST-BURST]",
              "Client #2 post-burst window title mismatch");

        // Verify 100% cell-by-cell active screen equality across all 36x120 cells + cursor state!
        kova_vt_state_snapshot_c_t st_ref{}, st_c2{};
        check(kova_vt_session_snapshot_state(ref_vt, &st_ref));
        check(kova_vt_session_snapshot_state(client2_vt, &st_c2));
        check(st_c2.cols == 120u && st_c2.rows == 36u);
        check(st_c2.cursor_col == st_ref.cursor_col && st_c2.cursor_row == st_ref.cursor_row,
              "Client #2 cursor position mismatch vs daemon reference");

        std::vector<kova_vt_cell_c_t> row_ref(120), row_c2(120);
        for (uint32_t r = 0; r < 36u; ++r) {
            check(kova_vt_session_read_row(ref_vt, r, row_ref.data(), 120));
            check(kova_vt_session_read_row(client2_vt, r, row_c2.data(), 120));
            for (uint32_t c = 0; c < 120u; ++c) {
                check(row_c2[c].codepoint == row_ref[c].codepoint &&
                          row_c2[c].fg_rgb == row_ref[c].fg_rgb &&
                          row_c2[c].bg_rgb == row_ref[c].bg_rgb &&
                          row_c2[c].width == row_ref[c].width &&
                          row_c2[c].attrs == row_ref[c].attrs,
                      "Client #2 active screen cell mismatch after detached burst resync");
            }
        }

        // Background credit-paced progressive scrollback hydration (2-chunk sliding credit window, 512 rows/chunk)
        const auto th0 = Clock::now();
        constexpr uint32_t kChunkRows = 512u;
        constexpr uint32_t kCreditWindow = 2u;
        uint32_t next_req_row = 0;
        uint32_t in_flight = 0;
        std::vector<uint8_t> scratch_env;

        while (next_req_row < tr.total_scrollback_rows && in_flight < kCreditWindow) {
            KmuxHistoryCreditPayload cred{next_req_row, kChunkRows};
            check(send_kmux_frame(c2, KMUX_MSG_HISTORY_CREDIT, 0, &cred, sizeof(cred)));
            next_req_row += kChunkRows;
            ++in_flight;
        }

        while (in_flight > 0) {
            check(recv_kmux_frame(c2, hdr, body));
            check(hdr.msg_type == KMUX_MSG_HISTORY_CHUNK);
            --in_flight;
            ++c2_history_chunks;
            c2_history_wire_bytes += sizeof(KmuxFrameHeader) + body.size();

            uint32_t loaded_now = 0;
            check(apply_history_wire_chunk(client2_vt, uid, body.data(), body.size(), scratch_env, loaded_now) ==
                  KOVA_SNAPSHOT_OK);
            c2_total_history_rows += loaded_now;

            if (next_req_row < tr.total_scrollback_rows) {
                KmuxHistoryCreditPayload cred{next_req_row, kChunkRows};
                check(send_kmux_frame(c2, KMUX_MSG_HISTORY_CREDIT, 0, &cred, sizeof(cred)));
                next_req_row += kChunkRows;
                ++in_flight;
            }
        }
        const auto th1 = Clock::now();
        c2_history_stream_ms = elapsed_ms(th0, th1);

        kova_scrollback_stats_c_t sb_ref{}, sb_c2{};
        check(kova_vt_session_scrollback_stats(ref_vt, &sb_ref));
        check(kova_vt_session_scrollback_stats(client2_vt, &sb_c2));
        check(c2_total_history_rows == sb_ref.active_lines && sb_c2.active_lines == sb_ref.active_lines,
              "Client #2 progressive scrollback line count mismatch");
        check(c2_total_history_rows >= 10500u, "expected >= 10,500 hydrated scrollback rows");

        // Verify exact cell-by-cell scrollback equality across boundary, CJK (%5==0), and post-burst rows!
        const std::array<uint32_t, 8> kSampleRows = {
            0u, 1u, 5u, 2500u, 5000u, 9999u, 10250u, sb_ref.active_lines - 1u};
        for (uint32_t idx : kSampleRows) {
            check(kova_vt_session_read_scrollback_row(ref_vt, idx, row_ref.data(), 120));
            check(kova_vt_session_read_scrollback_row(client2_vt, idx, row_c2.data(), 120));
            for (uint32_t c = 0; c < 120u; ++c) {
                check(row_c2[c].codepoint == row_ref[c].codepoint &&
                          row_c2[c].fg_rgb == row_ref[c].fg_rgb &&
                          row_c2[c].bg_rgb == row_ref[c].bg_rgb &&
                          row_c2[c].width == row_ref[c].width &&
                          row_c2[c].attrs == row_ref[c].attrs,
                      "Client #2 hydrated scrollback row cell/style/CJK mismatch");
            }
        }

        // Request clean daemon shutdown and verify zero orphan process
        check(send_kmux_frame(c2, KMUX_MSG_SHUTDOWN_REQ, 0, nullptr, 0));
        (void)recv_kmux_frame(c2, hdr, body);
        ipc_close(c2);
        kova_vt_session_destroy(client2_vt);
    }

    int daemon_exit_code = -1;
    check(wait_child_exit(daemon, 4000, daemon_exit_code), "daemon subprocess did not exit cleanly after SHUTDOWN");
    check(daemon_exit_code == 0, "daemon subprocess exited with non-zero status");
    kova_vt_session_destroy(ref_vt);

    // ------------------------------------------------------------------------
    // Gate 4: Abrupt Client Crash / Pipe Drop -> Orphan Daemon Idle Auto-Reap
    // ------------------------------------------------------------------------
    double orphan_reap_ms = 0.0;
    {
        const std::string ep_orphan = make_endpoint_name("orphan");
        ChildProcess orphan_daemon =
            spawn_daemon_subprocess(self_exe, ep_orphan, uid, kSessionToken, /*idle_ms=*/160);
        IpcHandle crash_client = ipc_client_connect(ep_orphan, 4000);
        check(crash_client != kInvalidIpc, "failed to connect to orphan-test daemon");
        // Abruptly close pipe/socket mid-session without DETACH or SHUTDOWN!
        ipc_close(crash_client);

        const auto tr0 = Clock::now();
        int orphan_code = -1;
        check(wait_child_exit(orphan_daemon, 3000, orphan_code),
              "orphan daemon failed to auto-reap after idle timeout (process leak!)");
        orphan_reap_ms = elapsed_ms(tr0, Clock::now());
        check(orphan_code == 0, "orphan daemon auto-reap returned non-zero exit code");
    }

    const size_t raw_history_bytes = static_cast<size_t>(c2_total_history_rows) * 120u * kKvtsCellBytes;
    const double compression_ratio =
        (c2_history_wire_bytes > 0) ? (static_cast<double>(raw_history_bytes) / static_cast<double>(c2_history_wire_bytes))
                                    : 0.0;

    std::printf(
        "[KMUX-PROBE] Out-of-Process Attach/Detach & Incremental Screen Resync PASS\n"
        "  transport                : %s\n"
        "  grid                     : 120x36 (4,320 active cells)\n"
        "  client1_connect_auth_ms  : %.3f ms\n"
        "  client1_active_hydrate   : %.3f ms (wire=%zu B, gate < 50.0 ms)\n"
        "  client2_connect_auth_ms  : %.3f ms\n"
        "  client2_active_resync    : %.3f ms (wire=%zu B, coalesced 544 KiB burst, gate < 50.0 ms)\n"
        "  client2_history_stream   : %.3f ms (%u rows in %u credit-paced chunks)\n"
        "  history_wire_payload     : %zu B vs %zu B raw VtCellC (%.2fx smaller)\n"
        "  orphan_idle_autoreap_ms  : %.3f ms (0 leaked daemon processes)\n",
#if defined(_WIN32)
        "win32_named_pipe_owner_dacl",
#else
        "posix_uds_0600_peercred",
#endif
        c1_connect_auth_ms,
        c1_active_hydrate_ms,
        c1_active_wire_bytes,
        c2_connect_auth_ms,
        c2_active_hydrate_ms,
        c2_active_wire_bytes,
        c2_history_stream_ms,
        c2_total_history_rows,
        c2_history_chunks,
        c2_history_wire_bytes,
        raw_history_bytes,
        compression_ratio,
        orphan_reap_ms);
    std::fflush(stdout);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--daemon") {
            DaemonConfig cfg{};
            if (i + 1 < argc) cfg.endpoint = argv[++i];
            for (int j = i + 1; j < argc; ++j) {
                const std::string_view arg(argv[j]);
                if (arg == "--uid" && j + 1 < argc) {
                    cfg.owner_uid = static_cast<uint32_t>(std::strtoul(argv[++j], nullptr, 10));
                } else if (arg == "--token" && j + 1 < argc) {
                    cfg.session_token = std::strtoull(argv[++j], nullptr, 10);
                } else if (arg == "--idle-ms" && j + 1 < argc) {
                    cfg.idle_timeout_ms = static_cast<int>(std::strtol(argv[++j], nullptr, 10));
                }
            }
            check(!cfg.endpoint.empty(), "--daemon requires endpoint argument");
            return run_daemon_process(cfg);
        }
    }
    return run_probe_suite(argc > 0 ? argv[0] : "kova_terminal_mux_probe_tests");
}
