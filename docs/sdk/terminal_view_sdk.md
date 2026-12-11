# Embeddable `TerminalView` SDK (`x.terminal.sdk`)

`x.terminal.sdk` is the **frozen, versioned, zero-global-singleton** public facade for embedding GPU-accelerated Kova Terminal surfaces inside downstream host applications (including **Relay**, **Kova Editor**, IDEs, and multi-pane desktop/web/mobile workbenches).

## 1. Frozen Compatibility Contract

| Symbol | Frozen Value / Guarantee |
|---|---|
| `TERMINAL_SDK_ABI_VERSION` | `1` (monotonic u32; bumped only on breaking layout/contract changes) |
| `TERMINAL_SDK_MIN_COMPAT_ABI` | `1` |
| `TERMINAL_SDK_SEMVER` | `"1.0.0"` |
| `terminal_sdk_verify_abi_compat(requested_abi)` | Returns `true` iff `MIN_COMPAT_ABI <= requested_abi <= ABI_VERSION` |
| `TERMINAL_SDK_MAX_INSTANCES_PER_HOST` | `64` independent terminal instances per `TerminalSdkHostContext` |
| `TERMINAL_SDK_MAX_MIRRORS_PER_HOST` | `64` live mirrored surfaces per `TerminalSdkHostContext` |

### Compatibility Guarantees
1. **Zero Global Singletons**: No module-level mutable globals exist in `x.terminal.sdk`. Every instance, mirror, GPU device binding, glyph atlas binding, and focus state is owned explicitly by a caller-created `TerminalSdkHostContext`. Multiple host windows or tests coexist in one process with zero shared mutable state.
2. **Additive Evolution**: Within ABI `v1`, new configuration fields will always carry defaults and existing struct field names/semantics remain backward compatible.
3. **Strict Subsystem Isolation**: `x.terminal.sdk` depends solely on public `x.terminal.view.*` and `x.ui` / `x.infra.render` contracts and never couples to agent orchestration internals.

## 2. Core Architecture

### Shared GPU Device & Glyph Atlas
A host application creates **one** GPU device (`kova_gpu_device_t`) and **one** glyph atlas (`kova_glyph_atlas_t`) per window (or process) and passes their handles/IDs into `TerminalSdkHostContext.create(...)`.

- **Independent `EmbeddedTerminalInstance`**: Owns a distinct `session_id`, grid dimensions, dirty-row frame epoch, and `TerminalView` (`UiNode` / `DrawSurface`).
- **Live `EmbeddedTerminalMirror`**: Projects an existing `EmbeddedTerminalInstance` (`source_session_id`) onto a second viewport (e.g., split preview, pop-out log pane, or Relay remote mirror) sharing the **same** GPU device and glyph atlas while preserving independent visibility, scrollback offset, and optional read-only vs. interactive input policy.
- **Single Shared Frame Pass**: `render_shared_frame_pass()` renders only visible dirty instances and mirrors in one pass. Hidden tabs/panes continue absorbing PTY bytes with **zero** GPU draws.

### Conflict-Free Focus Arbitration
Host workbenches contain native text inputs (search bars, code editors, command palettes) and draggable splitters alongside embedded terminals. `TerminalSdkHostContext` arbitrates focus explicitly:

| Focus Owner (`FocusOwnerKind`) | `route_key_event(surface_id)` | IME Owner |
|---|---|---|
| `Unfocused` | `IgnoreUnfocused` | `0` (none) |
| `HostNativeInput` | `YieldToHostControl` | Host control ID |
| `HostSplitter` | `YieldToHostControl` | `0` (none) |
| `TerminalInstance` (matching ID, writable) | `DeliverToTerminalInstance` | Instance ID |
| `TerminalInstance` (read-only or non-matching ID) | `YieldToHostControl` | `0` / active owner |
| `TerminalMirror` (matching ID, interactive) | `DeliverToTerminalMirror` | Mirror ID |
| `TerminalMirror` (read-only) | `YieldToHostControl` | `0` |

Destroying a focused instance or mirror automatically calls `blur_if_owned(...)` so focus never dangles.

## 3. Minimal Embeddable Host Example (Kova)

```kova
import x.infra.render.{RectF}
import x.terminal.sdk.{
    FocusOwnerKind, KeyRouteDecision, TERMINAL_SDK_ABI_VERSION,
    TerminalSdkConfig, TerminalSdkHostContext, terminal_sdk_verify_abi_compat,
}
import x.terminal.view.multipane_embed_profile.{EmbedHostTarget}

pub fn run_embedded_host_example(gpu_device_id: u64, glyph_atlas_id: u64) -> bool {
    if !terminal_sdk_verify_abi_compat(TERMINAL_SDK_ABI_VERSION) {
        return false
    }

    // 1. Create a host-owned context (zero global singletons)
    let mut host = TerminalSdkHostContext.create(
        1,
        EmbedHostTarget.DesktopNativeGpu,
        gpu_device_id,
        glyph_atlas_id,
    )

    // 2. Spawn 2 independent terminals + 1 live mirror sharing one GPU/atlas
    let term_a = host.spawn_instance(TerminalSdkConfig { cols: 100, rows: 30 }, true)
    let term_b = host.spawn_instance(TerminalSdkConfig { cols: 80, rows: 24 }, true)
    let mirror_a = host.attach_mirror(term_a, false, true)

    // 3. Arbitrate focus cleanly between a host native editor input and term_a
    let _ = host.focus_host_control(FocusOwnerKind.HostNativeInput, 9001)
    // Keys yield to the host editor while HostNativeInput owns focus:
    let yields_to_editor = host.route_key_event(term_a) == KeyRouteDecision.YieldToHostControl

    let _ = host.focus_instance(term_a)
    let routes_to_term = host.route_key_event(term_a) == KeyRouteDecision.DeliverToTerminalInstance

    // 4. Feed PTY output -> marks term_a and mirror_a dirty; render in one shared pass
    let _ = host.feed_instance_bytes(term_a, 128)
    let _ = host.set_mirror_scroll_offset(mirror_a, 12)
    let _ = host.resize_instance_bounds(term_b, RectF { x: 0.0, y: 0.0, w: 800.0, h: 480.0 })
    let pass = host.render_shared_frame_pass()

    // 5. Mount self-drawn UiNode surfaces directly into host layout
    let _view_a = host.build_instance_view(term_a)
    let _view_m = host.build_mirror_view(mirror_a)

    // 6. Deterministic teardown (zero leaks)
    let _ = host.destroy_mirror(mirror_a)
    let _ = host.destroy_instance(term_b)
    let _ = host.destroy_instance(term_a)
    let clean = host.active_handle_count() == 0
    host.destroy()

    return yields_to_editor && routes_to_term && pass.total_rendered >= 2 && clean
}
```

## 4. C11 ABI Embedding (Shared GPU/Atlas Lifecycle)

Downstream C/C++/Rust/Swift hosts using `kova_terminal_abi.h` follow the identical shared-device pattern:

```c
kova_ui_host_t* host = kova_ui_host_create(800.0f, 600.0f);
kova_gpu_device_t* gpu = kova_gpu_device_create_for_host(host);
kova_glyph_atlas_t* atlas = kova_glyph_atlas_create(1024, 1024);

// Multiple sessions & renderers share one GPU device and glyph atlas:
kova_vt_session_t* s1 = kova_vt_session_create(80, 24);
kova_vt_session_t* s2 = kova_vt_session_create(80, 24);
kova_terminal_renderer_v2_t* r1 = kova_terminal_renderer_v2_create();
kova_terminal_renderer_v2_t* r2 = kova_terminal_renderer_v2_create();
kova_terminal_renderer_v2_t* r1_mirror = kova_terminal_renderer_v2_create();

// Render s1 into both r1 and r1_mirror, and s2 into r2 using the same gpu + atlas...

// Teardown in reverse order guarantees zero handle leaks across 100+ cycles:
kova_terminal_renderer_v2_destroy(r1_mirror);
kova_terminal_renderer_v2_destroy(r2);
kova_terminal_renderer_v2_destroy(r1);
kova_vt_session_destroy(s2);
kova_vt_session_destroy(s1);
kova_glyph_atlas_destroy(atlas);
kova_gpu_device_destroy(gpu);
kova_ui_host_destroy(host);
```

## 5. Resource Lifecycle & 100-Cycle Leak Guarantee

`kova_terminal_sdk_tests` continuously verifies:
- **100 consecutive open/feed/render/destroy cycles** keep OS handle delta `<= 2` (`GetProcessHandleCount` on Windows, `/proc/self/fd` on Linux) and RSS growth `< 16 MiB`.
- Pure-Kova `TerminalSdkHostContext` reuses dead instance/mirror slots so internal `Vec` capacity stays O(concurrent live surfaces) rather than O(total historical sessions).
