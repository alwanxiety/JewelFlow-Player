from pathlib import Path
import shutil
import sys

root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("dist/ym_bridge")
playwright = root / "_internal" / "playwright"
if not (playwright / "driver" / "package" / "cli.js").is_file():
    raise SystemExit(f"Unexpected Playwright layout: {playwright}")

remove_dirs = [
    playwright / "driver" / "package" / "types",
    playwright / "driver" / "package" / "lib" / "vite",
    playwright / "driver" / "package" / "lib" / "tools" / "skills",
]
remove_files = [
    playwright / "driver" / "LICENSE",
    playwright / "driver" / "README.md",
    playwright / "driver" / "ThirdPartyNotices.txt",
    playwright / "driver" / "package" / "LICENSE",
    playwright / "driver" / "package" / "NOTICE",
    playwright / "driver" / "package" / "README.md",
    playwright / "driver" / "package" / "index.d.ts",
]
removed = 0
for path in remove_dirs:
    if path.is_dir():
        size = sum(f.stat().st_size for f in path.rglob("*") if f.is_file())
        shutil.rmtree(path)
        removed += size
for path in remove_files:
    if path.is_file():
        removed += path.stat().st_size
        path.unlink()
print(f"Trimmed Playwright runtime files: {removed} bytes")
