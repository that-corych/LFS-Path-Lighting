"""Compile the entry points embedded in the LFS add-on and the DXR worker."""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

SRC = Path(__file__).resolve().parents[1] / "src"
ENTRIES = (
    ("shaders.hpp", "geometrySource", "main", "gs", False),
    ("shaders.hpp", "maskSource", "main", "ps", False),
    ("shaders.hpp", "gatherSource", "main", "cs", False),
    ("shaders.hpp", "gatherSource", "main", "cs", True),
    ("shaders.hpp", "compositeSource", "vs", "vs", False),
    ("shaders.hpp", "compositeSource", "ps", "ps", False),
    ("prepare.hpp", "ngxInputs", "main", "cs", False),
    ("prepare.hpp", "ngxInputs", "depthOnly", "cs", False),
    ("stability.hpp", "stabilitySource", "main", "ps", False),
)


def embedded_shader(src, header, name):
    text = (src / header).read_text()
    match = re.search(rf'\b{name}\s*=\s*R"\((.*?)\)";', text, re.S)
    if not match:
        raise ValueError(f"{header} does not contain {name}")
    common = src / "surface.hlsli"
    return (common.read_text() if common.exists() else "") + "\n" + match.group(1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fxc", help="Windows SDK FXC for the production SM5 profiles")
    parser.add_argument("--dxc", default="dxc", help="DXC for DXR and the optional SM6 portability check")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as folder:
        source = Path(folder) / "shader.hlsl"
        out = Path(folder) / "compiled.bin"
        for header, name, entry, stage, multi in ENTRIES:
            source.write_text(("#define MULTI 1\n" if multi else "") + embedded_shader(SRC, header, name))
            profile = stage + ("_5_0" if args.fxc else "_6_0")
            print(name, entry, profile, "MULTI" if multi else "", flush=True)
            subprocess.run([args.fxc or args.dxc, "-O3", "-T", profile, "-E", entry,
                            "-Fo", str(out), str(source)], check=True)
        print("path.hlsl main cs_6_5", flush=True)
        subprocess.run([args.dxc, "-T", "cs_6_5", "-E", "main", "-Fo", str(out), str(SRC / "path.hlsl")], check=True)


if __name__ == "__main__":
    main()
