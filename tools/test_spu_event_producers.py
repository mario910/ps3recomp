#!/usr/bin/env python3
"""Run real SPU channel event producers against concurrent reservation writes."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
spu = root / "runtime/spu"
units = ["spu_drain", "spu_lockstep", "spu_coherency", "spu_workload",
         "spurs_policy", "spurs_job", "spurs_job_pool", "spurs_job_ls",
         "spu_tsp_weak", "spu_vm_pagemap", "spurs_policy_blob_weak", "spu_interp"]
with tempfile.TemporaryDirectory(prefix="spu-event-producers-") as directory:
    binary = Path(directory) / ("events.exe" if os.name == "nt" else "events")
    libs = ["-lSynchronization"] if os.name == "nt" else ["-pthread", "-lm"]
    subprocess.run([os.environ.get("CC", "cc"), "-std=gnu17", "-O1", "-UNDEBUG",
                    "-I" + str(root / "include"), "-I" + str(spu),
                    "-I" + str(root / "runtime/platform"),
                    str(spu / "tests/test_spu_lockline_peer.c"),
                    *[str(spu / (unit + ".c")) for unit in units],
                    str(root / "runtime/platform/win32_compat.c"),
                    str(root / "libs/system/host_controls.c"), *libs, "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=30)
