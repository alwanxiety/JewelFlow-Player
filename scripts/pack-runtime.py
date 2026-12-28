import hashlib
import lzma
from pathlib import Path
import struct
import sys

MANIFEST_NAME = ".jewel-manifest"
MAGIC = b"JFR2"
ALGORITHM_LZMA2 = 6
LZMA2_PROP = 0x16


def compress_lzma2(data: bytes) -> bytes:
    return lzma.compress(
        data,
        format=lzma.FORMAT_RAW,
        filters=[{"id": lzma.FILTER_LZMA2, "preset": 6}],
    )


RESERVED_NAMES = {
    MANIFEST_NAME,
    ".jewel-state",
    ".jewel-playwright-manifest",
    ".jewel-playwright-state",
}

output = Path(sys.argv[1])
root = Path(sys.argv[2])
exclude_prefixes = []
include_prefixes = []
items = []
args = sys.argv[3:]
index = 0
while index < len(args):
    arg = args[index]
    if arg == "--exclude-prefix" and index + 1 < len(args):
        exclude_prefixes.append(args[index + 1])
        index += 2
        continue
    if arg == "--include-prefix" and index + 1 < len(args):
        include_prefixes.append(args[index + 1])
        index += 2
        continue
    items.append(arg)
    index += 1
payload_entries = []
seen = set()


def matches_filter(name: str) -> bool:
    if include_prefixes:
        return any(name.startswith(prefix) for prefix in include_prefixes)
    return not any(name.startswith(prefix) for prefix in exclude_prefixes)


def add_file(name: str, source: Path) -> None:
    if not matches_filter(name):
        return
    if name in RESERVED_NAMES:
        raise SystemExit(f"Reserved runtime entry: {name}")
    if name in seen:
        raise SystemExit(f"Duplicate runtime entry: {name}")
    seen.add(name)
    payload_entries.append((name, source.read_bytes()))


for item in items:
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

if not payload_entries:
    raise SystemExit("No runtime files matched the requested filters")

payload_entries.sort(key=lambda entry: entry[0])
manifest = "".join(
    f"{hashlib.sha256(data).hexdigest()}\t{len(data)}\t{name}\n"
    for name, data in payload_entries
).encode("ascii")
payload = b"".join(
    struct.pack("<HI", len(name.encode("ascii")), len(data)) + name.encode("ascii") + data
    for name, data in payload_entries
)
compressed = compress_lzma2(payload)
runtime_id = hashlib.sha256(manifest + payload).hexdigest()[:24].encode("ascii")
header = (
    runtime_id
    + MAGIC
    + struct.pack("<BB2xIQQ", ALGORITHM_LZMA2, LZMA2_PROP,
                  len(manifest), len(compressed), len(payload))
)
output.write_bytes(header + manifest + compressed)
