import hashlib
from pathlib import Path
import struct
import sys

output = Path(sys.argv[1])
root = Path(sys.argv[2])
entries = []
for item in sys.argv[3:]:
    name, source = item.split("=", 1)
    data = (root / source).read_bytes()
    name = name.encode("ascii")
    entries.append(struct.pack("<HI", len(name), len(data)) + name + data)

payload = b"".join(entries)
output.write_bytes(hashlib.sha256(payload).hexdigest()[:24].encode("ascii") + payload)
