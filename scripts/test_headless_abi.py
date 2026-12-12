"""Build four production C entry points without the desktop graph (Linux)."""
import ctypes as c
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile

SOURCE = Path(__file__).resolve().parents[1] / "x" / "terminal"
KOVA = shutil.which(os.environ.get("KOVA", "kova"))
EXPORTS = (
    "kova_vt_session_feed",
    "kova_vt_session_resize",
    "kova_vt_session_drain_pty_reply",
    "kova_vt_snapshot_serialize",
)
HARNESS = """package parity
import x.terminal.core.vt_engine.{
    vt_snapshot_serialize_obj, vt_session_feed_fast, vt_session_resize_obj,
    vt_session_create_obj, vt_session_destroy_obj,
}
import x.terminal.session.session.{drain_effects}

@export
@io
pub fn test_create(cols: u32, rows: u32) -> usize { return vt_session_create_obj(cols, rows) }

@export
@io
pub fn test_destroy(ptr: usize) -> void { vt_session_destroy_obj(ptr) }

@export
@io
pub fn test_direct(ptr: usize, data: usize, len: usize, dst: usize, cap: usize) -> usize {
    if !vt_session_resize_obj(ptr, 12, 3) || !vt_session_feed_fast(ptr, data, len) { return 0 }
    return drain_effects(ptr, dst, cap)
}
"""


def build(directory):
    if not KOVA:
        raise RuntimeError("Set KOVA to the compiler executable")
    compiler = str(Path(KOVA).resolve())
    for layer in ("core", "session"):
        shutil.copytree(SOURCE / layer, directory / "x" / "terminal" / layer)
    bridge = (SOURCE / "ffi/c_abi_exports.kova").read_text()
    functions = []
    for name in EXPORTS:
        matches = re.findall(rf"(?ms)^@export\n@io\npub fn {name}\(.*?^\}}", bridge)
        if len(matches) != 1:
            raise ValueError(f"Expected exactly one production export for {name}")
        functions.append(matches[0])
    (directory / "parity.kova").write_text(HARNESS + "\n\n".join(functions) + "\n")
    subprocess.run([compiler, "build", "parity.kova", "--emit-obj", "--export-only",
                    "-o", "parity.o"], cwd=directory, check=True)
    flags = subprocess.check_output([compiler, "print-link-args", "--emit-obj-runtime"],
                                    cwd=directory, text=True)
    subprocess.run(["cc", "-shared", "-Wl,--gc-sections", "parity.o", "-Wl,--start-group",
                    *shlex.split(flags), "-Wl,--end-group", "-o", "parity.so"],
                   cwd=directory, check=True)
    return c.CDLL(str(directory / "parity.so"))


def compare(lib):
    ptr, size, word = c.c_void_p, c.c_size_t, c.c_uint32

    def bind(name, result, *args):
        fn = getattr(lib, name)
        fn.restype, fn.argtypes = result, args
        return fn

    create = bind("test_create", ptr, word, word)
    destroy = bind("test_destroy", None, ptr)
    direct = bind("test_direct", size, ptr, ptr, size, ptr, size)
    feed = bind(EXPORTS[0], c.c_bool, ptr, ptr, size)
    resize = bind(EXPORTS[1], c.c_bool, ptr, word, word)
    drain = bind(EXPORTS[2], size, ptr, ptr, size)
    snapshot = bind(EXPORTS[3], size, ptr, word, ptr, size)
    payload = b"first\r\nsecond\r\nthird\r\nfourth\x1b[6n"
    x, y = c.create_string_buffer(4096), c.create_string_buffer(4096)
    a, b = create(10, 4), create(10, 4)
    try:
        assert a and b and a != b
        n = direct(a, payload, len(payload), x, len(x))
        assert 0 < n <= len(x)
        assert not feed(None, payload, 1)
        assert not feed(b, None, 1)
        assert not resize(None, 12, 3)
        assert resize(b, 12, 3)
        assert feed(b, payload, len(payload))
        assert drain(b, None, 0) == n
        assert drain(b, y, len(y)) == n
        assert x[:n] == y[:n]
        n = snapshot(a, 1, x, len(x))
        assert 0 < n <= len(x)
        assert snapshot(b, 1, y, len(y)) == n
        assert x[:n] == y[:n]
    finally:
        destroy(a)
        destroy(b)


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Run without Python optimization to enable assertions")
    with tempfile.TemporaryDirectory() as tmp:
        compare(build(Path(tmp)))
    print("PASS: 4 isolated C exports, reply and serialized grid/history parity")
