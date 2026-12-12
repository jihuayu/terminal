/* SPDX-License-Identifier: Apache-2.0 OR MIT
 * Frozen LP64/LLP64 C ABI. See docs/plugin-v1.md for the lifetime contract.
 */
#ifndef TERRIM_PLUGIN_V1_H
#define TERRIM_PLUGIN_V1_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TERRIM_ABI_V1 UINT32_C(1)
#define TERRIM_CAP_HOST_DIRECTORY UINT64_C(1)
#define TERRIM_LIST_HOSTS UINT32_C(1)
#define TERRIM_MAX_BYTES UINT32_C(1048576)

typedef int32_t terrim_status;
#define TERRIM_OK         0
#define TERRIM_PENDING    1
#define TERRIM_INVALID   -1
#define TERRIM_BUSY      -2
#define TERRIM_STALE     -3
#define TERRIM_DENIED    -4
#define TERRIM_TOO_LARGE -5
#define TERRIM_FAILED    -6
#define TERRIM_CANCELLED -7
#define TERRIM_TIMEOUT   -8

typedef uint64_t terrim_handle;

typedef struct terrim_request_v1 {
    uint32_t size;
    uint32_t operation;
    uint64_t generation;
    uint64_t request_id;
    const uint8_t *bytes;
    uint32_t length;
    uint32_t timeout_ms;
} terrim_request_v1;

typedef struct terrim_reply_v1 {
    uint32_t size;
    uint32_t length;
    uint64_t generation;
    uint64_t request_id;
} terrim_reply_v1;

typedef struct terrim_plugin_v1 {
    uint32_t size;
    uint32_t abi;
    uint64_t capabilities;
    terrim_status (*open)(uint64_t generation, uint64_t granted, terrim_handle *out);
    terrim_status (*begin)(terrim_handle instance, const terrim_request_v1 *request);
    terrim_status (*poll)(terrim_handle instance, terrim_reply_v1 *reply,
                          uint8_t *out, uint32_t capacity);
    terrim_status (*cancel)(terrim_handle instance, uint64_t request_id);
    terrim_status (*close)(terrim_handle instance);
} terrim_plugin_v1;

/* The provider exports this C symbol and owns its immutable result. */
const terrim_plugin_v1 *terrim_plugin_query(uint32_t requested_abi);

#ifdef __cplusplus
}
#endif
#endif
