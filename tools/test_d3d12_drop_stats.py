#!/usr/bin/env python3
"""Check the retained D3D12 pipeline guards and buffer budget on Windows."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCES = ["libs/video/tests/test_d3d12_drop_stats.c"] + ["libs/video/" + n + ".c" for n in (
    "rsx_commands", "rsx_dispatch", "rsx_texture_layout", "rsx_vertex_compact", "rsx_vertex_fetch",
    "rsx_vp_decompiler", "rsx_fp_decompiler", "rsx_tiling", "rsx_texture_pack", "rsx_host_window")]
SOURCES += ["libs/system/host_controls.c", "libs/system/host_overlay.c"]


def main():
    if os.name != "nt":
        print("SKIP: D3D12 needs Windows")
        return 0
    cc = shutil.which(os.environ.get("CC", "clang-cl"))
    if not cc:
        print("FAIL: clang-cl is required (run from an x64 MSVC developer environment)")
        return 1
    with tempfile.TemporaryDirectory(prefix="d3d12-drops-") as tmp:
        exe = Path(tmp) / "test_d3d12_drop_stats.exe"
        cmd = [cc, "/nologo", "/std:c17", "/O1", "/MT", "/w", "/D_CRT_SECURE_NO_WARNINGS",
               "/Iinclude", "/Ilibs/video", "/Ilibs", "/Iruntime", "/I.", f"/Fo{tmp}\\",
               *SOURCES, f"/Fe{exe}", "/link", "d3d12.lib", "dxgi.lib", "dxguid.lib", "d3dcompiler.lib",
               "user32.lib", "gdi32.lib", "ole32.lib"]
        r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
        if r.returncode:
            print("FAIL: fixture did not build")
            print((r.stdout + r.stderr)[-6000:])
            return 1
        subprocess.run([str(exe)], cwd=tmp, check=True, timeout=60)
        print("PASS")
        return 0


if __name__ == "__main__":
    sys.exit(main())
