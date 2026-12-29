#!/usr/bin/env python3
"""Install and smoke-test a Windows portable ZIP with only System32 on PATH."""

import argparse
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "scripts"), str(ROOT / "tools/engine")]
import o2n_fetch
import o2n_pe


def check_files(folder, names):
    for name in names:
        path = folder / name
        if not path.is_file() or not path.stat().st_size:
            raise ValueError(f"missing or empty {path}")


def result(output):
    events = [json.loads(line) for line in output.splitlines()]
    if not events or events[-1].get("t") != "end" or not events[-1].get("ok"):
        raise ValueError("command did not finish successfully")
    return next(event["data"] for event in events if event["t"] == "result")


def test(archive):
    with tempfile.TemporaryDirectory(prefix="o2n win ") as work:
        tmp = Path(work)
        root, home = tmp / "Pr\u00fcfung \u65e5\u672c" / "app folder", tmp / "home"
        root.mkdir(parents=True)
        home.mkdir()
        with zipfile.ZipFile(archive) as z:
            o2n_fetch.unpack(z, o2n_fetch.check_entries(z), root)

        app = root / "bin"
        payload = root / "share/ounce2nx/payload"
        runtime = payload / "python"
        py = runtime / "python.exe"
        fetch = app / "engine/o2n_fetch.py"
        check_files(app, ["ounce2nx-gui.exe", "engine/o2n_fetch.py", "resources/licenses/README.txt"])
        licenses = app / "resources/licenses"
        check_files(licenses, ["Ounce2NX.txt", "borealis-NOTICE.txt", "SDL2.txt", "IBM-Plex.txt",
                               "stb.txt", "portable-file-dialogs.txt", "MinGW-w64-runtime.txt",
                               "GCC-Runtime-Exception.txt", "winpthreads.txt", "mingw-w64-runtime-cross.txt", "hacBrewPack.txt",
                               "mbedtls.txt", "switch-tools.txt", "cJSON.txt", "lz4-library.txt",
                               "libusb.txt", "astc-encoder.txt",
                               "python/LICENSE.cpython.txt", "python/LICENSE.openssl-3.txt"])
        for name in ("SDL2-wayland-protocols.txt", "type2-runtime.txt", "libfuse.txt"):
            if (licenses / name).exists():
                raise ValueError(f"unexpected Linux licence in Windows bundle: {name}")
        count = o2n_pe.validate(o2n_pe.tree_files(root), (runtime.relative_to(root).as_posix(),))
        print(f"test-windows-bundle: PE imports verified for {count} app and Python files")

        doc = json.loads((payload / "payload.json").read_text(encoding="utf-8"))
        for key in ("source", "toolkit", "hacbrewpack_source", "ffmpeg_source", "libusb_source"):
            name = doc[key]
            o2n_fetch.safe_name(name)
            if not re.fullmatch(r"[\w.+-]+\.zip", name, re.ASCII):
                raise ValueError(f"invalid payload ZIP filename: {name}")
            if o2n_fetch.file_sha256(payload / name) != doc[key + "_sha256"]:
                raise ValueError(f"payload checksum mismatch for {name}")

        env = {key: val for key, val in os.environ.items()
               if not key.upper().startswith(("O2N_", "PYTHON", "DOTNET_", "MSYSTEM", "MSYS",
                                              "DEVKIT"))}
        env.update(PATH=str(Path(os.environ["SystemRoot"]) / "System32"),
                   USERPROFILE=str(home), HOME=str(home), APPDATA=str(home / "roaming"),
                   LOCALAPPDATA=str(home / "local"), TEMP=str(tmp), TMP=str(tmp))

        def run(*argv, expected=0):
            p = subprocess.run(argv, cwd=tmp, env=env, stdin=subprocess.DEVNULL,
                               capture_output=True, encoding="utf-8", errors="replace", timeout=120)
            if p.returncode != expected:
                raise ValueError(f"{Path(argv[0]).name} exited {p.returncode}\n{p.stdout}{p.stderr}")
            return p.stdout, p.stderr

        data_dir = home / "local" / "Ounce2NX"
        installed = result(run(py, "-I", "-B", "-X", "utf8", fetch, "bundled", payload, data_dir)[0])
        checkout, python = Path(installed["dir"]), Path(installed["python"])
        if (installed["commit"] != doc["commit"] or installed["existing"]
                or not checkout.is_relative_to(data_dir) or not python.is_relative_to(data_dir)):
            raise ValueError("the first-run installer did not create an independent checkout")
        check_files(checkout / "build/licenses", [
            "README.txt", "libusb.txt", "astc-encoder.txt", "libnx.txt", "newlib.txt", "libvpx-PATENTS.txt", "hacBrewPack.txt",
            "mbedtls.txt", "zbic.txt", "switch-tools.txt", "cJSON.txt", "uam.txt", "Ryujinx.txt",
            "dotnet.txt", "dotnet-ThirdPartyNotices.txt", "MinGW-w64-runtime.txt"])
        for notice in ("libusb.txt", "astc-encoder.txt"):
            if (licenses / notice).read_bytes() != (checkout / "build/licenses" / notice).read_bytes():
                raise ValueError(f"toolkit licence differs from the app: {notice}")
        import o2n_avc_source
        o2n_avc_source.verify(checkout / "build/runtime-source" / o2n_avc_source.NAME)
        count = o2n_pe.validate(o2n_pe.tree_files(checkout))
        print(f"test-windows-bundle: PE imports verified for {count} installed toolkit files")

        run(python, "-I", "-B", "-c", """
import importlib, pathlib, sys
import lz4.block
from backports import zstd
data = b"Ounce2NX " * 999
assert lz4.block.decompress(lz4.block.compress(data)) == data
assert zstd.decompress(zstd.compress(data)) == data
for module in (pathlib.Path(sys.base_prefix) / "DLLs").glob("*.pyd"):
    if "test" not in module.stem:
        importlib.import_module(module.stem)
""")
        env["O2N_SHADER_PYTHON"] = str(python)
        doctor = checkout / "tools/engine/o2n_engine.py"
        if doc.get("source_tree") and doctor.read_bytes() != (app / "engine/o2n_engine.py").read_bytes():
            raise ValueError("local engine differs from the installed source snapshot")
        decoder = checkout / "external/bin/o2n_ooz.dll"
        if decoder.is_file():
            check_files(licenses, ["ooz.txt"])
            check_files(checkout / "build/licenses", ["ooz.txt"])
            extractor = "tools/shaders/o2n_shextract.py"
            if (checkout / extractor).read_bytes() != (checkout / "build/ooz-source" / extractor).read_bytes():
                raise ValueError("the toolkit extractor differs from the installed source")
            run(python, "-I", "-B", "-c", "import ctypes, sys; ctypes.CDLL(sys.argv[1]).o2n_ooz", decoder)
        checks = {c["id"]: c for c in result(
            run(python, "-I", "-B", "-X", "utf8", doctor, "--repo", checkout, "doctor")[0])["checks"]}
        for name in ("python", "runtime", "settings_app", "hacbrewpack", "switch_tools",
                     "shader_tools", "shader_python", "dotnet", "usb", "ffmpeg", "astc"):
            if checks.get(name, {}).get("status") != "ok":
                raise ValueError(f"doctor: {name}: {checks.get(name, {})}")
        if checks["dotnet"]["detail"] != "bundled":
            raise ValueError("doctor did not find the bundled .NET runtime")

        if ", 0 wrong" not in "".join(run(checkout / "external/xlate/o2n_xlate.exe", "selftest")):
            raise ValueError("the translator selftest did not report zero errors")
        bin_dir = checkout / "external/bin"
        check_files(bin_dir, ["o2n-mtp.exe", "ffmpeg.exe", "ffprobe.exe", "libusb-1.0.dll", "o2n-astc.exe"])
        if Path(checks["ffmpeg"]["detail"]) != bin_dir / "ffmpeg.exe":
            raise ValueError("doctor did not find the bundled ffmpeg")
        if "libvpx-vp9" not in "".join(run(bin_dir / "ffmpeg.exe", "-hide_banner", "-encoders")):
            raise ValueError("ffmpeg has no VP9 encoder")
        run(bin_dir / "ffprobe.exe", "-version")
        # One 8x8 solid red ASTC texture in a 512-byte GOB, resized to 4x4.
        red = bytes.fromhex("fcfdffffffffffff ffff00000000ffff")
        job = struct.pack("<11I", 1, 4, 4, 8, 8, 0, 4, 4, 0, 0, 512) + red * 32
        converted = subprocess.run([bin_dir / "o2n-astc.exe"], cwd=tmp, env=env, input=job,
                                   capture_output=True, check=True, timeout=30).stdout
        if len(converted) != 520 or struct.unpack_from("<I", converted)[0] != 512 or converted[8:24] != red:
            raise ValueError("ASTC resize failed to preserve the solid red block")
        run(python, "-I", "-B", "-c", "import ctypes,sys; ctypes.CDLL(sys.argv[1]).libusb_init",
            bin_dir / "libusb-1.0.dll")
        o2n_pe.validate([("external/bin/o2n-mtp.exe", bin_dir / "o2n-mtp.exe")])
        run(bin_dir / "o2n-mtp.exe", "storages")
        print("test-windows-bundle: Windows USB helper initialized WPD")
        check_files(bin_dir, ["o2n-zbic.exe"])
        o2n_pe.validate([("external/bin/o2n-zbic.exe", bin_dir / "o2n-zbic.exe")])
        run(python, "-I", "-B", "-c",
            "import sys; sys.path.insert(0, sys.argv[1]); import o2n_zbic; "
            "assert o2n_zbic.decompress(bytes.fromhex('5a424943200109000078'), 1) == b'x'",
            checkout / "tools/host")
        uam = bin_dir / "o2n-uam.exe"
        changes = json.loads((checkout / "tools/shaders/uam/changes.json").read_text(encoding="utf-8"))
        if run(uam, "--o2n-id")[0].strip() != changes["changes"][-1]["id"]:
            raise ValueError("o2n-uam source ID differs from changes.json")
        env["MIMALLOC_VERBOSE"] = "1"
        try:
            if "".join(run(uam, "--o2n-id")).count("mimalloc: v") != 1:
                raise ValueError("o2n-uam did not initialize mimalloc exactly once")
        finally:
            del env["MIMALLOC_VERBOSE"]
        run(python, "-I", "-B", "-c", """
import sys
sys.path.insert(0, sys.argv[1])
from lsfg_convert import convert, known
assert convert.uam_code(sys.argv[2]) == known.UAM_CODE
""", checkout / "third_party/limitlessnx/tools", uam)
        shader = tmp / "test.comp"
        shader.write_text("#version 460\nlayout(local_size_x = 64) in;\n"
                          "layout(std430, binding = 0) buffer B { float v[]; };\n"
                          "void main() { v[gl_GlobalInvocationID.x] *= 2.0; }\n", encoding="utf-8")
        dksh = tmp / "test.dksh"
        run(uam, "-s", "comp", "-o", dksh, shader)
        if dksh.read_bytes()[:4] != b"DKSH":
            raise ValueError("o2n-uam did not produce a DKSH module")

        help_text = "".join(run(bin_dir / "hacbrewpack.exe", "--help", expected=1))
        if "hacBrewPack v" not in help_text or "Usage:" not in help_text:
            raise ValueError("hacBrewPack help output is missing")
        npdm = tmp / "main.npdm"
        run(bin_dir / "npdmtool.exe", checkout / "config/game.npdm.json", npdm)
        if npdm.read_bytes()[:4] != b"META":
            raise ValueError("npdmtool did not produce an NPDM")
        nacp = tmp / "control.nacp"
        run(bin_dir / "nacptool.exe", "--create", "Ounce2NX smoke test", "Ounce2NX", "1.0", nacp)
        if nacp.stat().st_size != 0x4000 or not nacp.read_bytes().startswith(b"Ounce2NX smoke test\0"):
            raise ValueError("nacptool did not produce the requested NACP")
        with zipfile.ZipFile(payload / doc["source"]) as archive:
            longest_source = max(len(name.split("/", 1)[1]) for name in archive.namelist())
        longest_python = max(len(str(path.relative_to(runtime))) for path in runtime.rglob("*"))
        longest = 51 + max(len(r"\checkouts\.o2n-app-12345678\tree" "\\") + longest_source,
                           len(r"\python\.o2n-python-12345678\python" "\\") + longest_python)
        if longest >= 256:
            raise ValueError(f"a path of {longest} characters at first start")
    print("test-windows-bundle: install, licences, Python, doctor and native tool smoke tests passed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    args = parser.parse_args()
    if os.name != "nt":
        parser.error("run on Windows")
    try:
        test(args.archive.resolve())
    except (OSError, ValueError, KeyError, StopIteration, subprocess.SubprocessError,
            zipfile.BadZipFile, o2n_fetch.Failure) as e:
        sys.exit(f"test-windows-bundle: {e}")


if __name__ == "__main__":
    main()
