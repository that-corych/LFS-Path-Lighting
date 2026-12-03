from datetime import datetime, timezone
from hashlib import sha256
from pathlib import Path
import struct
import subprocess
from zipfile import ZipFile, ZipInfo, ZIP_DEFLATED

repo = Path(__file__).resolve().parents[1]
revision = "1241d7597bcf65d89b7ed6033afbf8f304c33cef"
inputs = repo / "ci-binaries"
destination = repo / "dist/v0.1.2"
destination.mkdir(parents=True, exist_ok=True)
assert (inputs / "source.txt").read_text().strip() == revision
hashes = dict(reversed(line.split()) for line in (inputs / "hashes.txt").read_text().splitlines())
expected = {"LfsPathLighting.addon32": (0x14c, 0x10b, True), "LfsPathRenderer.exe": (0x8664, 0x20b, False)}
assert set(hashes) == set(expected)
files = {}
previous_zip = repo / "previous.zip"
assert sha256(previous_zip.read_bytes()).hexdigest() == "f735127f98fd19e3b32b43c48c35db6b9549cbc8625b22ad48c67f1cda644cbb"
with ZipFile(previous_zip) as previous:
    for name in previous.namelist():
        if name in expected:
            binary = (inputs / name).read_bytes()
            assert sha256(binary).hexdigest() == hashes[name]
            assert binary[:2] == b"MZ" and binary != previous.read(name)
            pe = struct.unpack_from("<I", binary, 60)[0]
            assert binary[pe:pe+4] == b"PE\0\0"
            actual = (struct.unpack_from("<H", binary, pe+4)[0],
                      struct.unpack_from("<H", binary, pe+24)[0],
                      bool(struct.unpack_from("<H", binary, pe+22)[0] & 0x2000))
            assert actual == expected[name], (name, actual)
            files[name] = binary
            print(name, len(binary), hashes[name])
        else:
            source = "scripts/" + name if name.endswith(".ps1") else name
            files[name] = subprocess.check_output(["git", "show", revision+":"+source], cwd=repo)
for name in ["docs/blackwood-validation.md", "docs/bridge-checks.md", "scripts/compare_bridge.py"]:
    files[name] = subprocess.check_output(["git", "show", revision+":"+name], cwd=repo)
stamp = int(subprocess.check_output(["git", "show", "-s", "--format=%ct", revision], cwd=repo))
zip_path = destination / "LFS-Path-Lighting-v0.1.2-Windows.zip"
with ZipFile(zip_path, "w") as archive:
    for name, data in sorted(files.items()):
        entry = ZipInfo(name, datetime.fromtimestamp(stamp, timezone.utc).timetuple()[:6])
        entry.create_system = 0
        archive.writestr(entry, data, compress_type=ZIP_DEFLATED, compresslevel=9)
with ZipFile(zip_path) as archive:
    assert archive.testzip() is None
    assert set(archive.namelist()) == set(files)
    for name, data in files.items():
        assert archive.read(name) == data
digest = sha256(zip_path.read_bytes()).hexdigest()
(destination / "SHA256SUMS.txt").write_text(f"{digest}  {zip_path.name}\n", encoding="ascii")
print(zip_path, zip_path.stat().st_size, digest)
