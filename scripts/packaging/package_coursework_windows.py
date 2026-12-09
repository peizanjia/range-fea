"""Build the Windows classroom edition using the project's existing CMake and CPack targets."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from zipfile import ZipFile


ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build" / "coursework-windows"
WORK = ROOT / "artifacts" / "coursework-windows"


def verify_zip(archive, gmsh_enabled=False):
    demo_models = (
        "examples/coursework-141/models/07-fine-opened.rbm",
        "examples/coursework-141/models/09-fine-opened-solved.rbm",
        "examples/antenna-control/antenna.rbm",
        "examples/antenna-control/antenna-ringdown.rcontrol",
    )
    required = [
        "bin/fea.exe", "bin/fea-solver.exe", "bin/range-workflow-native.exe",
        "bin/range-workflow-isolation-launcher.exe", "bin/range-mesh-worker.exe",
        "bin/platforms/qwindows.dll", "bin/vcomp140.dll", "bin/libcrypto-3-x64.dll",
        "runtime/python/python.exe", "runtime/python/runtime-files.json",
        "share/range-workflow/range_workflow/__init__.py",
        "share/range-workflow/range_workflow/antenna_control.py",
        "share/range-workflow/range_workflow/antenna_dynamics.py",
        "share/range-workflow/range_workflow/antenna_mechanics.py",
        *demo_models,
        "examples/antenna-control/antenna.npz", "examples/antenna-control/geometry.json",
        "examples/antenna-control/default.json", "examples/antenna-control/hammer-1Ns.json",
        "examples/antenna-control/hammer-10Ns-40ms.json", "examples/antenna-control/n5-ringdown.json",
        "examples/antenna-control/hammer.csv",
        "examples/antenna-control/README.md", "examples/antenna-control/scope.png",
        "examples/antenna-control/cold-impact.png", "examples/antenna-control/n5-ringdown.png",
        "examples/antenna-control/n5-ringdown-scope.png", "examples/antenna-control/native-model.png",
        "examples/antenna-control/small-arm.png",
        "examples/antenna-control/live-sensor-probe.png", "examples/antenna-control/Open-Control.cmd",
        "examples/antenna-control/Open-Antenna-Control.cmd",
        "examples/coursework-141/course-report.pdf", "examples/coursework-141/README.md",
        "examples/coursework-141/models/00-baseline-frame.rbm",
        "examples/coursework-141/models/01-frame-141.rbm",
        "examples/coursework-141/models/02-assign-conditions.rbm",
        "examples/coursework-141/models/06-fine-baseline.rbm",
        "examples/coursework-141/models/08-gmsh-adaptive-seed-A.rbm",
        "examples/coursework-141/adaptive/l-base.rbm",
        "examples/coursework-141/piezo/cantilever-MPC.csv",
    ]
    with ZipFile(archive) as bundle:
        members = set(bundle.namelist())
        if gmsh_enabled:
            required.append("bin/range-gmsh-sketch.exe")
            if not any(f"{archive.stem}/bin/{name}" in members for name in ("gmsh-4.15.dll", "gmsh.dll")):
                raise SystemExit("Coursework ZIP is missing the selected Gmsh runtime DLL.")
        missing = [name for name in required if f"{archive.stem}/{name}" not in members]
        if missing:
            raise SystemExit(f"Coursework ZIP is missing: {', '.join(missing)}")
        for name in demo_models:
            with bundle.open(f"{archive.stem}/{name}") as packaged:
                packaged_digest = hashlib.file_digest(packaged, "sha256").digest()
            with (ROOT / "src/fea" / name).open("rb") as source:
                if packaged_digest != hashlib.file_digest(source, "sha256").digest():
                    raise SystemExit(f"Packaged demonstration model differs from the source: {name}")
        corrupt = bundle.testzip()
        if corrupt:
            raise SystemExit(f"Invalid ZIP member: {corrupt}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qt", type=Path, required=True, help="Qt MSVC x64 kit directory")
    parser.add_argument("--openssl", type=Path, required=True, help="OpenSSL 3 x64 development and runtime prefix")
    parser.add_argument("--gmsh", type=Path, help="Optional Gmsh SDK for the external mesh backend")
    parser.add_argument("--jobs", type=int, default=2, help="Parallel compiler jobs (default 2)")
    args = parser.parse_args()
    if sys.platform != "win32" or args.jobs < 1:
        parser.error("Run on Windows in an x64 MSVC developer shell with a positive job count.")
    qt, openssl = args.qt.resolve(), args.openssl.resolve()
    for path in (qt / "bin/windeployqt.exe", openssl / "bin/openssl.exe", openssl / "LICENSE.txt",
                 openssl / "bin/libssl-3-x64.dll", openssl / "bin/libcrypto-3-x64.dll"):
        if not path.is_file():
            parser.error(f"Missing dependency: {path}")
    for tool in ("cl.exe", "cmake.exe", "ninja.exe"):
        if not shutil.which(tool):
            parser.error(f"{tool} is unavailable in this shell.")
    temp = WORK / "tmp"
    temp.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, TEMP=str(temp), TMP=str(temp),
               PATH=os.pathsep.join([str(qt / "bin"), str(openssl / "bin"), os.environ["PATH"]]))
    runtime = BUILD / "private-python"
    if not runtime.exists():
        subprocess.run([sys.executable, "scripts/packaging/build_private_python.py",
                        "--cache", BUILD / "runtime-cache", "--output", runtime], cwd=ROOT, env=env, check=True)
    lock = ROOT / "scripts/packaging/python-runtime/runtime-win-amd64.lock.json"
    runtime_lock = json.loads((runtime / "runtime-lock.json").read_text(encoding="utf-8"))
    if runtime_lock != json.loads(lock.read_text(encoding="utf-8")):
        raise SystemExit(f"Runtime lock changed. Move {runtime} aside and run again.")
    configure = ["cmake", "-S", "src", "-B", BUILD, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                 "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl", "-DRANGE_BUILD_TESTS=OFF",
                 "-DRANGE_ENABLE_AGENT=ON", "-DRANGE_INSTALL_COURSEWORK_DEMO=ON",
                 f"-DCMAKE_PREFIX_PATH={qt}", f"-DOPENSSL_ROOT={openssl}", f"-DOPENSSL_ROOT_DIR={openssl}",
                 f"-DRANGE_PRIVATE_PYTHON_DIRECTORY={runtime}",
                 f"-DRANGE_GMSH_ROOT={args.gmsh.resolve() if args.gmsh else ''}"]
    subprocess.run(configure, cwd=ROOT, env=env, check=True)
    subprocess.run(["cmake", "--build", BUILD, "--parallel", str(args.jobs)], cwd=ROOT, env=env, check=True)
    subprocess.run(["cmake", "--build", BUILD, "--target", "package"], cwd=ROOT, env=env, check=True)
    # Read the name generated for this configure, even if older ZIPs are still present.
    config = (BUILD / "CPackConfig.cmake").read_text(encoding="utf-8")
    name = re.search(r'^set\(CPACK_PACKAGE_FILE_NAME "([^"]+)"\)', config, re.MULTILINE).group(1)
    archive = BUILD / f"{name}.zip"
    verify_zip(archive, gmsh_enabled=args.gmsh is not None)
    print(f"Verified ZIP: {archive}")


if __name__ == "__main__":
    main()
