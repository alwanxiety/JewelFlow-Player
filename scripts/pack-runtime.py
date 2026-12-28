import ctypes
from ctypes import wintypes
import hashlib
from pathlib import Path
import struct
import sys

MANIFEST_NAME = ".jewel-manifest"
MAGIC = b"JFR2"
ALGORITHM_LZMS = 5


def compress_lzms(data: bytes) -> bytes:
    cabinet = ctypes.WinDLL("cabinet")
    create = cabinet.CreateCompressor
    create.argtypes = [wintypes.DWORD, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
    create.restype = wintypes.BOOL
    compress = cabinet.Compress
    compress.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                         ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD)]
    compress.restype = wintypes.BOOL
    close = cabinet.CloseCompressor
    close.argtypes = [ctypes.c_void_p]
    close.restype = wintypes.BOOL

    handle = ctypes.c_void_p()
    if not create(ALGORITHM_LZMS, None, ctypes.byref(handle)):
        raise OSError(ctypes.GetLastError(), "CreateCompressor failed")
    try:
        capacity = len(data) + 1024 * 1024
        source = ctypes.create_string_buffer(data, len(data))
        output = ctypes.create_string_buffer(capacity)
        written = wintypes.DWORD(0)
        if not compress(handle, source, len(data), output, capacity, ctypes.byref(written)):
            raise OSError(ctypes.GetLastError(), "Compress failed")
        return output.raw[:written.value]
    finally:
        close(handle)


output = Path(sys.argv[1])
root = Path(sys.argv[2])
payload_entries = []
seen = set()


def add_file(name: str, source: Path) -> None:
    if name == MANIFEST_NAME:
        raise SystemExit(f"Reserved runtime entry: {name}")
    if name in seen:
        raise SystemExit(f"Duplicate runtime entry: {name}")
    seen.add(name)
    payload_entries.append((name, source.read_bytes()))


for item in sys.argv[3:]:
    name, source = item.split("=", 1)
    source_path = root / source
    if source_path.is_dir():
        prefix = "" if name in ("", ".") else name.strip("/")
        for path in sorted(source_path.rglob("*")):
            if path.is_file():
                relative = path.relative_to(source_path).as_posix()
                add_file(f"{prefix}/{relative}" if prefix else relative, path)
    else:
        add_file(name, source_path)

payload_entries.sort(key=lambda entry: entry[0])
manifest = "".join(
    f"{hashlib.sha256(data).hexdigest()}\t{len(data)}\t{name}\n"
    for name, data in payload_entries
).encode("ascii")
payload = b"".join(
    struct.pack("<HI", len(name.encode("ascii")), len(data)) + name.encode("ascii") + data
    for name, data in payload_entries
)
compressed = compress_lzms(payload)
runtime_id = hashlib.sha256(manifest + payload).hexdigest()[:24].encode("ascii")
header = (
    runtime_id
    + MAGIC
    + struct.pack("<B3xIQQ", ALGORITHM_LZMS, len(manifest), len(compressed), len(payload))
)
output.write_bytes(header + manifest + compressed)
