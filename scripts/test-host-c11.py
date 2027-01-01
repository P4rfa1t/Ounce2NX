#!/usr/bin/env python3
"""Build and run every host C11 test. Dependencies: gcc, ar, LZ4, EGL,
OpenGL, FFmpeg development libraries and the deko3d public header.
Set DEKO3D_INCLUDE and, for a custom FFmpeg build, FFMPEG_ROOT.
"""
import concurrent.futures
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent


def run(command, cwd, env=None):
    try:
        result = subprocess.run([str(x) for x in command], cwd=cwd, env=env,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=120, text=True, errors="replace")
        if result.returncode:
            return f"exit {result.returncode}\n{result.stdout}"
    except (OSError, subprocess.TimeoutExpired) as error:
        return str(error)
    return None


def main():
    deko = os.environ.get("DEKO3D_INCLUDE")
    if not deko or not (Path(deko) / "deko3d.h").is_file():
        print("Set DEKO3D_INCLUDE to the directory containing deko3d.h", file=sys.stderr)
        return 1
    flags = [os.environ.get("CC", "gcc"), "-std=c11", "-Wall", "-Wextra",
             "-Werror", "-ffunction-sections", "-fdata-sections", "-pthread",
             "-I" + deko, "-Iinclude", "-Isrc/runtime", "-Ithird_party/stb"]
    if os.environ.get("LZ4_INCLUDE"):
        flags.append("-I" + os.environ["LZ4_INCLUDE"])
    ffmpeg = os.environ.get("FFMPEG_ROOT")
    if ffmpeg:
        avflags = ["-I" + ffmpeg, "src/runtime/movie_avc.c",
                   str(Path(ffmpeg) / "libavcodec/libavcodec.a"),
                   str(Path(ffmpeg) / "libavutil/libavutil.a")]
    else:
        try:
            avflags = ["src/runtime/movie_avc.c"] + shlex.split(subprocess.check_output(
                ["pkg-config", "--cflags", "--libs", "libavcodec", "libavutil"], text=True))
        except (OSError, subprocess.CalledProcessError) as error:
            print(f"FFmpeg development libraries unavailable: {error}", file=sys.stderr)
            return 1
    files = sorted((ROOT / "tests").glob("test_*.c"))
    selected = set(sys.argv[1:])
    if selected:
        files = [f for f in files if f.stem[5:] in selected]
        missing = selected - {f.stem[5:] for f in files}
        if missing:
            print("Unknown tests: " + ", ".join(sorted(missing)), file=sys.stderr)
            return 1
    if not files:
        print("No C11 tests found", file=sys.stderr)
        return 1
    with tempfile.TemporaryDirectory(prefix="o2n-host-c11-") as tmp:
        out = Path(tmp)
        sources = sorted((ROOT / "src/common").glob("*.c"))
        sources += [ROOT / "src/runtime" / (name + ".c") for name in
                    "layout hook rewrite rewrite_cache video_mem ipc iface s2only nvn_diagnostics".split()]
        objects = []
        for source in sources:
            obj = out / (source.parent.name + "-" + source.stem + ".o")
            extra = ["-D_DEFAULT_SOURCE"] if source.name in (
                "content.c", "remove.c", "config.c", "filecheck.c", "packed.c",
                "splash.c", "nsp_link.c", "mtp.c", "nsp_install.c",
                "patch_file.c", "title_update.c",
            ) else []
            error = run(flags + extra + ["-c", source, "-o", obj], ROOT)
            if error:
                print(f"FAIL compiling {source.relative_to(ROOT)}\n{error}", flush=True)
                return 1
            objects.append(obj)
        archive = out / "libhost.a"
        error = run([os.environ.get("AR", "ar"), "rcs", archive, *objects], ROOT)
        if error:
            print(f"FAIL creating archive\n{error}")
            return 1

        def test(source):
            name = source.stem[5:]
            directory = out / name
            directory.mkdir()
            exe = directory / "run"
            extra = []
            args = []
            if name == "wave1":
                extra += ["src/runtime/mem_calm.c"]
            if name == "fastload":
                extra += ["src/runtime/fastload.c", "src/runtime/fast_aes.c", "-fno-strict-aliasing"]
                extra += sorted((ROOT / "third_party/libdeflate/lib").glob("*.c"))
            if name == "video_mem":
                extra += ["-DO2N_TEST_VIDEO_RETRY", "src/runtime/video_mem.c"]
            if name == "wave3a_rewrite":
                extra += ["-DO2N_TEST_WORKERS", "src/runtime/rewrite.c", "src/runtime/rewrite_cache.c"]
            if name == "upscale_gl":
                extra += ["-lEGL", "-lGL"]
            if name == "movie_avc":
                extra += avflags
            if name in ("config_ext", "upscale", "slotmap_nvn"):
                extra += ["-D_DEFAULT_SOURCE"]
            if name in ("lzram_restore", "oom_reserve", "zram_card"):
                extra += ["-DO2N_TEST_THREADS"]
            if name in "membudget oom_reserve raw_spill_adaptive rewrite_plan_cache wave3a_config wave3b_mem wave4_nvn zram_card".split():
                args = [directory / "trial.ini"]
            if name in ("upscale", "texture_size"):
                args = [directory / "trial.ini", directory / "cfg.ini"]
            env = dict(os.environ, O2N_ROMFS_TEST_TMP=str(directory / "fixtures"),
                       LIBGL_ALWAYS_SOFTWARE="1", EGL_PLATFORM="surfaceless")
            error = run(flags + [source, *extra, "-Wl,--gc-sections", archive,
                                 "-l:liblz4.so.1", "-lm", "-o", exe], ROOT)
            if not error:
                error = run([exe, *args], ROOT if name in ("romfs_runtime", "upscale_gl") else directory, env)
            return name, error

        with concurrent.futures.ThreadPoolExecutor(max_workers=5) as pool:
            results = list(pool.map(test, files))
        failed = [(name, error) for name, error in results if error]
        for name, error in failed:
            print(f"FAIL {name}\n{error}", flush=True)
        print(f"C11: {len(results) - len(failed)}/{len(results)} passed", flush=True)
        return bool(failed)


if __name__ == "__main__":
    sys.exit(main())
