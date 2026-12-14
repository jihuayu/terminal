# Terrim plugin contract v1

[TERMINA-38](https://linear.app/jihuayu/issue/TERMINA-38) freezes the [C interface](../include/terrim/plugin_v1.h) and the [host admission rules](../x/terminal/plugin/contract.kova). [TERMINA-41](https://linear.app/jihuayu/issue/TERMINA-41) implements explicit-enable, lazy first-use `RTLD_LOCAL` discovery and loading in [`x/terminal/plugin/loader.kova`](../x/terminal/plugin/loader.kova).

## Production Pure-Kova implementations

Two zero-global-state, 100% Pure-Kova dynamic shared-library plugins (`--emit-obj --export-only`, exporting only `terrim_plugin_query`) ship in production and load strictly on first workbench panel open (`0 dlopen` when disabled or idle):

1. **`terrim.hosts`** ([`plugins/terrim_ssh_hosts/main.kova`](../plugins/terrim_ssh_hosts/main.kova) -> `libterrim_ssh_hosts.so` / `.dylib` / `.dll`, host controller [`x/terminal/workbench/ssh_host_directory.kova`](../x/terminal/workbench/ssh_host_directory.kova), verified by [`tests/plugin/test_ssh_host_list.py`](../tests/plugin/test_ssh_host_list.py)): OpenSSH `config` host discovery with wildcard/`Match`/`-o...` option-injection filtering and zero `IdentityFile` or `ProxyCommand` exposure ([`docs/termina-44.md`](termina-44.md)).
2. **`terrim.containers`** ([`plugins/terrim_containers/main.kova`](../plugins/terrim_containers/main.kova) -> `libterrim_containers.so` / `.dylib` / `.dll`, host controller [`x/terminal/workbench/container_directory.kova`](../x/terminal/workbench/container_directory.kova), verified by [`tests/plugin/test_container_list.py`](../tests/plugin/test_container_list.py)): Docker, Podman, DevContainer (`.devcontainer/devcontainer.json`), and Compose (`compose.yaml`) container session discovery (`op = "list_containers"`) with strict token/runtime/workdir/shell whitelists and zero `.env`, `DOCKER_AUTH_CONFIG`, `~/.docker/config.json`, or `remoteEnv`/`containerEnv` exposure ([`docs/plugin-containers.md`](plugin-containers.md)).

## Manifest and negotiation

The host registers an explicitly supplied descriptor. Example for a directory provider:

```json
{
  "id": "terrim.hosts",
  "abi": 1,
  "mode": "in-process",
  "required": ["host-directory"],
  "entry": "terrim_plugin_query"
}
```

- ID is a stable ASCII identifier, 1–128 characters from letters, digits, period, underscore and dash. Reject duplicates, missing fields, incompatible ABI, unknown required capabilities and unrecognized modes. Ignore descriptive extension fields. Host settings own enablement, library location, trust and grants. A manifest cannot grant itself anything.
- Disabled means no runtime instance, discovery, thread, submission, polling or input hook. In-process v1 is for trusted code only. A native failure can terminate the process. Reserve the separate-process mode for a future adapter which serializes operation, generation, request ID, timeout, status and bytes, never pointers or function tables.
- Use the target's normal 64-bit C calling convention, natural alignment and exact-width types. Resolve the C symbol with the provider's export settings. Query with 1 on the plugin worker. Null means unsupported. Check the first size word before reading the known 56-byte prefix. Require ABI 1, every function present, and manifest requirements contained in both offered and allowed masks. Ignore unknown trailing bytes and unused offered bits. Pass only the required granted mask to open. Incompatible representation needs another ABI number. Never mutate, free or retain the provider table beyond provider lifetime.
- Host-directory is bit 0. LIST_HOSTS (1) accepts an empty input (or an operation descriptor such as `{"op":"list_containers"}` for `terrim.containers`). A successful result is a UTF-8 JSON array of objects with a string alias and optional string label (plus validated metadata fields). Aliases are opaque display and selection data. The application resolves a user selection through its own connection service. Reject malformed, duplicate or oversized results. No credentials, UI nodes, window handles, mutable session state or Kova objects cross this interface.

## Lifetime and worker contract

1. The control task creates one gate per instance with a fresh nonzero generation. A dedicated serialized worker calls open with that generation and receives a nonzero opaque provider-owned handle. Never reinterpret it as a pointer. No plugin code runs on input, rendering or VT execution paths. No callbacks enter the host.
2. Submit through a bounded, nonwaiting mailbox. Admit at most one request per instance, with strictly increasing nonzero ID and positive timeout in milliseconds against a monotonic clock. When full return BUSY immediately. Validate operation and grant before admission. If enqueue or begin fails, retire the slot with a terminal failure, without publishing a result.
3. The host sets request size to 40 or larger. The provider may read the known prefix and borrow input only during begin. Copy any data needed later. Length is at most 1 MiB. A zero-length span may have a null pointer. Successful begin returns OK. Poll on the worker with a bounded retry schedule only while active. Supply a host-owned reply (size initialized to 24), writable payload and capacity. PENDING leaves the slot live. On OK validate reply size, generation, ID, output length, capacity and payload before publication. Length excludes any terminator. No allocator or cross-call borrow is shared.
4. A negative status terminates that operation. INVALID covers malformed arguments, DENIED covers grants, STALE covers identity mismatches, TOO_LARGE rejects a complete payload that cannot fit. FAILED is an unspecified operation failure. Never display a partial result. Worker error messages carry the original request identity. The control task matches the envelope before reading any output. Mismatched envelopes cannot consume a newer ticket. A malformed reply on a matching worker envelope retires it as an error.
5. On timeout, user cancellation or disconnect, suppress delivery immediately and request cancellation on the worker. Record the originating reason for the caller. Cancel returns OK when quiescent or STALE if already finished. If quiescence is uncertain, quarantine the instance and never free live storage. Do not reuse the slot until the worker acknowledges retirement. Reject late completions even after restart. A stalled native call cannot be forcibly interrupted by the host.
6. Stop admission, cancel outstanding work, wait for quiescence on the worker, then close exactly once. BUSY forbids release. Successful close invalidates the handle. No hot unload. Never let exceptions unwind across C.

## Executable C11 example

Run `python3 tests/plugin/test_abi.py` to compile this in-memory provider and consumer in one executable. Run `kova test` for host-side timeout, generation, cancellation and admission checks. The pending provider simulates delayed completion. Compare the enabled and disabled desktop paths in `tests/plugin/test_ssh_host_list.py` and `tests/plugin/test_container_list.py`.

```c
#include "terrim/plugin_v1.h"
#include <assert.h>
#include <stddef.h>
#include <string.h>

_Static_assert(sizeof(terrim_plugin_v1) == 56, "table");
_Static_assert(offsetof(terrim_plugin_v1, close) == 48, "last callback");
_Static_assert(sizeof(terrim_request_v1) == 40, "request");
_Static_assert(offsetof(terrim_request_v1, bytes) == 24, "borrow");
_Static_assert(sizeof(terrim_reply_v1) == 24, "reply");

static uint64_t gen, active;
static int ready;
static terrim_status start(uint64_t g, uint64_t mask, terrim_handle *out) {
    if (!g || !out) return TERRIM_INVALID;
    if (gen) return TERRIM_BUSY;
    if (mask != TERRIM_CAP_HOST_DIRECTORY) return TERRIM_DENIED;
    gen = g;
    *out = 42;
    return TERRIM_OK;
}
static terrim_status begin(terrim_handle h, const terrim_request_v1 *r) {
    if (!gen || h != 42 || !r || r->size < sizeof(*r)) return TERRIM_INVALID;
    if (r->generation != gen) return TERRIM_STALE;
    if (!r->request_id || !r->timeout_ms || r->length) return TERRIM_INVALID;
    if (r->operation != TERRIM_LIST_HOSTS) return TERRIM_DENIED;
    if (active) return TERRIM_BUSY;
    active = r->request_id;
    return TERRIM_OK;
}
static terrim_status collect(terrim_handle h, terrim_reply_v1 *r,
                             uint8_t *out, uint32_t cap) {
    if (h != 42 || !active) return TERRIM_STALE;
    if (!ready) return TERRIM_PENDING;
    uint64_t id = active;
    active = 0;
    if (!r || r->size < sizeof(*r) || !out) return TERRIM_INVALID;
    if (cap < 2) return TERRIM_TOO_LARGE;
    memcpy(out, "[]", 2);
    *r = (terrim_reply_v1){sizeof(*r), 2, gen, id};
    return TERRIM_OK;
}
static terrim_status cancel(terrim_handle h, uint64_t id) {
    if (h != 42 || !active || active != id) return TERRIM_STALE;
    active = 0;
    return TERRIM_OK;
}
static terrim_status stop(terrim_handle h) {
    if (h != 42 || !gen) return TERRIM_STALE;
    if (active) return TERRIM_BUSY;
    gen = 0;
    return TERRIM_OK;
}
const terrim_plugin_v1 *terrim_plugin_query(uint32_t abi) {
    static const terrim_plugin_v1 table = {
        sizeof(table), 1, TERRIM_CAP_HOST_DIRECTORY, start, begin, collect, cancel, stop
    };
    return abi == 1 ? &table : NULL;
}
static int accept_table(const terrim_plugin_v1 *t) {
    return t && t->size >= sizeof(*t) && t->abi == 1 &&
           (t->capabilities & TERRIM_CAP_HOST_DIRECTORY) &&
           t->open && t->begin && t->poll && t->cancel && t->close;
}
int main(void) {
    const terrim_plugin_v1 *p = terrim_plugin_query(1);
    assert(accept_table(p));
    assert(!accept_table(terrim_plugin_query(0)));
    struct { terrim_plugin_v1 api; uint64_t extra; } extension = {*p, 7};
    extension.api.size = sizeof(extension);
    extension.api.capabilities |= 2;
    assert(accept_table(&extension.api));
    terrim_plugin_v1 bad = *p;
    bad.size--;
    assert(!accept_table(&bad));
    bad = *p;
    bad.abi = 0;
    assert(!accept_table(&bad));
    bad = *p;
    bad.cancel = NULL;
    assert(!accept_table(&bad));
    terrim_handle h = 0;
    assert(p->open(7, 0, &h) == TERRIM_DENIED);
    assert(p->open(7, 1, &h) == TERRIM_OK);
    terrim_request_v1 req = {sizeof(req), 1, 7, 1, NULL, 0, 100};
    terrim_reply_v1 reply = {sizeof(reply), 0, 0, 0};
    uint8_t out[3] = {0, 0, 99};
    req.size--;
    assert(p->begin(h, &req) == TERRIM_INVALID);
    req.size++;
    assert(p->begin(h, &req) == TERRIM_OK);
    assert(p->poll(h, &reply, out, 2) == TERRIM_PENDING);
    req.request_id = 2;
    for (int i = 0; i < 10000; ++i) assert(p->begin(h, &req) == TERRIM_BUSY);
    assert(p->close(h) == TERRIM_BUSY);
    assert(p->cancel(h, 2) == TERRIM_STALE);
    assert(p->cancel(h, 1) == TERRIM_OK);
    assert(p->poll(h, &reply, out, 2) == TERRIM_STALE);
    assert(p->begin(h, &req) == TERRIM_OK);
    ready = 1;
    assert(p->poll(h, &reply, out, 1) == TERRIM_TOO_LARGE && out[0] == 0);
    req.request_id++;
    assert(p->begin(h, &req) == TERRIM_OK);
    assert(p->poll(h, &reply, out, 2) == TERRIM_OK);
    assert(reply.generation == 7 && reply.request_id == 3 && reply.length == 2);
    assert(memcmp(out, "[]", 2) == 0 && out[2] == 99);
    assert(p->close(h) == TERRIM_OK);
    assert(p->close(h) == TERRIM_STALE);
    return 0;
}
```
