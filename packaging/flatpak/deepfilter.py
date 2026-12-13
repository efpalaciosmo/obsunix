"""Stage the same pinned LADSPA module as flatpak-builder in the SDK build."""
import hashlib
import json
from pathlib import Path
import platform
import subprocess
import tempfile


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


manifest = json.loads(Path(__file__).with_suffix(".json").read_text())
directory = Path("build-flatpak/src/media")
for source in manifest["sources"]:
    if platform.machine() not in source.get("only-arches", []):
        continue
    target = directory / source["dest-filename"]
    if target.exists() and digest(target) == source["sha256"]:
        continue
    directory.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=directory) as staging:
        download = Path(staging) / target.name
        subprocess.run(["curl", "-fsSL", "--retry", "2", source["url"], "-o", download], check=True)
        if digest(download) != source["sha256"]:
            raise SystemExit("DeepFilterNet checksum mismatch")
        download.replace(target)
