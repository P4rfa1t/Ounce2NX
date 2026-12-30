#!/usr/bin/env python3
"""Puts the licence texts of what a build contains into a folder, with an
index (README.txt) of each part: its version, licence and source.
docs/licences.md says where each build carries the folder.

usage: scripts/collect-licenses.py PART... --out DIR [--gui-build DIR] [--python-dir DIR]
       scripts/collect-licenses.py --check-runtime-map MAP

  settings   the settings app (Ounce2NX.nro)
  runtime    the game runtime (o2n-game.nso)
  tools      the prebuilt tools: hacBrewPack, npdmtool, nacptool, uam, the
             shader translator, ffmpeg and ffprobe, o2n-astc
  gui        the desktop app
  zbic           the standalone ZBIC decoder
  windows-mingw  the statically linked MinGW-w64 and GCC runtimes
  bundled-sdl2   SDL2 built into the Windows desktop app
  windows-switch-tools   the pinned Windows npdmtool and nacptool
  windows-mtp    the Windows USB transfer helper
  windows-bundle   the portable bundle's Python (--python-dir DIR)
  appimage   what the AppImage adds: SDL2 built into the app (--gui-build:
             the app's build folder, for SDL2's Wayland code), Python and
             the AppImage runtime
  windows    what the Windows zip adds: SDL2 built into the app, Python and
             MinGW-w64's runtime
  windows-tools
             what a Windows toolkit adds: libusb-1.0.dll and MinGW-w64's
             runtime
  macapp     what the macOS app adds: SDL2 built into the app, and Python
  macos-tools
             what a macOS toolkit adds: libusb-1.0.dylib

Fails when a text is missing. --check-runtime-map fails when the runtime's
link map holds a library this table does not list.
"""
import glob
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LIC = "third_party/licenses/"
BOREALIS = "external/borealis/"
EXTERN = BOREALIS + "library/lib/extern/"
SDL = EXTERN + "SDL/"
HBP = "external/hacBrewPack-src/"
MBED = "external/mbedtls-src/"
FF = "external/ffmpeg-src/ffmpeg/"
RYU = "third_party/ryujinx-shader/"

# Each part a build contains: (name, version, licence, source, builds,
# {text in the folder: its file}, note). A version "git:DIR" is that
# checkout's commit, "pacman:PKG" devkitPro's package, "built:NAME" the
# version a build script wrote to external/bin/NAME.version, "newlib" the
# toolchain's newlib, "mingw" the MinGW-w64 compiler's runtime.
PARTS = [
    ("Ounce2NX", "git:.", "MIT", "", ("settings", "runtime", "tools", "gui", "appimage", "macapp"),
     {"Ounce2NX.txt": "LICENSE"}, ""),

    # --- the settings app and the desktop app: borealis and what it carries
    ("borealis", "git:external/borealis", "Apache-2.0", "https://github.com/xfangfang/borealis",
     ("settings", "gui"),
     {"borealis.txt": BOREALIS + "LICENSE", "borealis-NOTICE.txt": BOREALIS + "NOTICE"},
     "Its notification manager (GPL-3.0) is not built in: the apps carry their own "
     "(src/borealis_notify, MIT)."),
    ("nanovg (with fontstash)", "borealis's copy", "Zlib", "https://github.com/memononen/nanovg",
     ("settings", "gui"), {"nanovg.txt": EXTERN + "nanovg/LICENSE"}, ""),
    ("nanovg-deko3d (renderer and fincs' deko3d framework)", "borealis's copy", "Zlib",
     "https://github.com/Adubbz/nanovg-deko3d", ("settings",),
     {"nanovg-deko3d.txt": LIC + "nanovg-deko3d.txt",
      "nanovg-deko3d-framework.txt": LIC + "nanovg-deko3d-framework.txt"}, ""),
    ("stb_image, stb_truetype", "borealis's copy", "MIT or public domain",
     "https://github.com/nothings/stb", ("settings", "gui"), {"stb.txt": LIC + "stb.txt"}, ""),
    ("stb_image 2.34, stb_image_write 1.19 (the icon converter)", "commit 6b5799bae8a1",
     "MIT or public domain", "https://github.com/nothings/stb", ("gui",),
     {"stb.txt": LIC + "stb.txt"}, "Unmodified copies in third_party/stb."),
    ("stb_truetype 1.28 (a packed title's start screen)", "commit 6b5799bae8a1",
     "MIT or public domain", "https://github.com/nothings/stb", ("runtime",),
     {"stb.txt": LIC + "stb.txt"}, "Unmodified copy in third_party/stb."),
    ("yoga", "borealis's copy", "MIT", "https://github.com/facebook/yoga", ("settings", "gui"),
     {"yoga.txt": EXTERN + "yoga/LICENSE"}, ""),
    ("{fmt}", "borealis's copy", "MIT", "https://github.com/fmtlib/fmt", ("settings", "gui"),
     {"fmt.txt": EXTERN + "fmt/LICENSE"}, ""),
    ("tweeny", "borealis's copy", "MIT", "https://github.com/mobius3/tweeny", ("settings", "gui"),
     {"tweeny.txt": EXTERN + "tweeny/LICENSE"}, ""),
    ("TinyXML-2", "9.0.0", "Zlib", "https://github.com/leethomason/tinyxml2", ("settings", "gui"),
     {"tinyxml2.txt": LIC + "tinyxml2.txt"}, ""),
    ("libretro-common (compat_strl, encoding_utf, features_cpu)", "borealis's copy", "MIT",
     "https://github.com/libretro/libretro-common", ("settings", "gui"),
     {"libretro-common.txt": LIC + "libretro-common.txt"}, ""),
    ("glad (generated OpenGL loader)", "0.1.27", "public domain", "https://github.com/Dav1dde/glad",
     ("settings", "gui"), {}, "glad's README: its generated code is public domain, WTFPL or CC0."),
    ("Material Icons font", "borealis's copy", "Apache-2.0", "https://github.com/google/material-design-icons",
     ("settings", "gui"), {"Material-Icons.txt": BOREALIS + "resources/material/LICENSE.txt"}, ""),
    ("switch-libpulsar", "borealis's copy", "MIT", "https://github.com/p-sam/switch-libpulsar",
     ("settings",), {"libpulsar.txt": EXTERN + "switch-libpulsar/LICENSE.md"}, ""),
    ("GLM", "0.9.9.7 (devkitPro's switch-glm)", "MIT", "https://github.com/g-truc/glm", ("settings",),
     {"glm.txt": LIC + "glm.txt"}, ""),
    ("IBM Plex fonts", "IBM/plex ba3013d72a84", "OFL-1.1", "https://github.com/IBM/plex", ("gui",),
     {"IBM-Plex.txt": "external/fonts/OFL.txt"}, ""),
    ("portable-file-dialogs", "c12ea8c9a727", "WTFPL", "https://github.com/samhocevar/portable-file-dialogs",
     ("gui",), {"portable-file-dialogs.txt": "external/portable-file-dialogs/COPYING"}, ""),

    # --- devkitPro's libraries, in both Switch programs
    ("libnx", "pacman:libnx", "ISC", "https://github.com/switchbrew/libnx", ("settings", "runtime"),
     {"libnx.txt": LIC + "libnx.txt"}, ""),
    ("deko3d", "pacman:deko3d", "Zlib", "https://github.com/devkitPro/deko3d", ("settings", "runtime"),
     {"deko3d.txt": "third_party/deko3d/LICENSE"},
     "The runtime builds dk_cmdbuf.cpp, maxwell/gpu_3d_zcull.cpp and maxwell/tic_generate.cpp "
     "with the corresponding patches in third_party/deko3d (o2n-deko3d.patch, "
     "o2n-deko3d-zcull.patch and o2n-deko3d-tic.patch)."),
    ("newlib with devkitPro's libsysbase", "newlib", "BSD-style (see the texts)",
     "https://sourceware.org/newlib/ and https://github.com/devkitPro/buildscripts",
     ("settings", "runtime"),
     {"newlib.txt": LIC + "newlib.txt", "newlib-libgloss.txt": LIC + "newlib-libgloss.txt"},
     "The copyleft parts these texts name are for other targets (linux, sparc, crx, cr16)."),
    ("GCC's runtime libraries (libgcc, libstdc++)", "devkitA64's GCC", "GPL-3.0 with the GCC Runtime Library Exception",
     "https://gcc.gnu.org/", ("settings", "runtime"), {},
     "The exception lets programs built with them carry any licence."),
    ("GCC's runtime libraries (libgcc, libstdc++)", "MinGW-w64 GCC", "GPL-3.0 with the GCC Runtime Library Exception",
     "https://gcc.gnu.org/", ("windows-mingw",),
     {"GCC-GPL-3.0.txt": LIC + "GCC-GPL-3.0.txt", "GCC-Runtime-Exception.txt": LIC + "GCC-Runtime-Exception.txt"}, ""),
    ("MinGW-w64 runtime", "MSYS2 toolchain", "see the text",
     "https://www.mingw-w64.org/", ("windows-mingw",),
     {"MinGW-w64-runtime.txt": LIC + "MinGW-w64-runtime.txt"}, ""),
    ("winpthreads", "MSYS2 toolchain", "MIT and BSD-3-Clause",
     "https://www.mingw-w64.org/", ("windows-mingw",),
     {"winpthreads.txt": LIC + "winpthreads.txt"}, ""),

    # --- the runtime
    ("FFmpeg (H.264 decoder and libavutil)", "7.1.3", "LGPL-2.1-or-later",
     "https://ffmpeg.org/releases/ffmpeg-7.1.3.tar.xz", ("runtime",),
     {"ffmpeg-lgpl.txt": LIC + "ffmpeg-lgpl.txt", "build-avc.sh": "scripts/build-avc.sh"},
     "The verified source archive is build/runtime-source/ffmpeg-7.1.3.tar.xz in the toolkit. "
     "Use scripts/build-avc.sh and the matching runtime sources to rebuild and relink the decoder."),
    ("libdeflate", "1.24", "MIT", "https://github.com/ebiggers/libdeflate", ("runtime",),
     {"libdeflate.txt": LIC + "libdeflate.txt"}, "Generic DEFLATE and zlib decoder, Adler-32 and allocation helpers. CPU dispatch disabled."),
    ("LZ4", "pacman:switch-lz4", "BSD-2-Clause", "https://github.com/lz4/lz4", ("runtime",),
     {"lz4-library.txt": LIC + "lz4-library.txt"}, ""),
    ("libvpx (VP8 and VP9 decoders)", "v1.17.0", "BSD-3-Clause, with Google's patent grant",
     "https://chromium.googlesource.com/webm/libvpx", ("runtime",),
     {"libvpx.txt": "third_party/libvpx/LICENSE", "libvpx-PATENTS.txt": "third_party/libvpx/PATENTS",
      "libvpx-AUTHORS.txt": "third_party/libvpx/AUTHORS"}, ""),
    ("limitlessNX (frame generation)", "2026-12-22", "MIT", "",
     ("runtime",), {"limitlessNX.txt": "third_party/limitlessnx/LICENSE"},
     "Its network is in no build: each player makes it from their own Lossless.dll."),
    ("AMD FidelityFX Super Resolution 1 (shaders ported to GLSL)", "", "MIT",
     "https://github.com/GPUOpen-Effects/FidelityFX-FSR", ("runtime",),
     {"FSR1.txt": "src/runtime/shaders/LICENSE-FSR1.txt"}, ""),
    ("nxnative (the runtime's video decoder protocol; the shader translator's Ampere decoder "
     "and fixes)", "", "MIT", "",
     ("runtime", "tools"), {"nxnative.txt": RYU + "LICENSE-nxnative.txt"}, ""),

    # --- the prebuilt tools
    ("o2n-mtp", "git:.", "MIT", "", ("windows-mtp",),
     {"Ounce2NX.txt": "LICENSE"},
     "Windows USB transfer helper (src/mtp). Uses Windows Portable Devices and links "
     "the runtimes listed under windows-mingw."),
    ("hacBrewPack", "git:external/hacBrewPack-src", "GPL-2.0", "https://github.com/gayhearts/hacBrewPack",
     ("tools",),
     {"hacBrewPack.txt": HBP + "LICENSE", "hacBrewPack-hactool.txt": HBP + "LICENSES/hactool.LICENSE",
      "hacBrewPack-switch-tools.txt": HBP + "LICENSES/switch-tools.LICENSE",
      "hacBrewPack-ConvertUTF.txt": LIC + "hacBrewPack-ConvertUTF.txt"},
     "Its source: hacbrewpack-source-<commit>.zip, beside the toolkit and in the desktop bundles."),
    ("Mbed TLS (inside hacBrewPack)", "2.16.12", "Apache-2.0 OR GPL-2.0-or-later",
     "https://github.com/Mbed-TLS/mbedtls", ("tools",),
     {"mbedtls.txt": MBED + "LICENSE", "mbedtls-apache-2.0.txt": MBED + "apache-2.0.txt",
      "mbedtls-gpl-2.0.txt": MBED + "gpl-2.0.txt"},
     "hacBrewPack is built against this release, not against the Apache-2.0-only Mbed TLS 2.6.1 "
     "in its own checkout (scripts/build-hacbrewpack.sh); it is in the same source zip."),
    ("oozextract and Rust dependencies", "0.5.7", "MIT, Zlib, Unicode-3.0",
     "https://github.com/lvlvllvlvllvlvl/oozextract", ("ooz",),
     {"ooz.txt": LIC + "ooz.txt"}, "Optional Windows o2n_ooz.dll decoder."),
    ("ZBIC host decoder", "third_party/zbic/PROVENANCE.md", "GPL-2.0",
     "https://github.com/kinnay/zbic", ("tools", "zbic"),
     {"zbic.txt": "third_party/zbic/LICENSE"},
     "Standalone o2n-zbic executable. Its complete source accompanies the binary in "
     "the toolkit's build/zbic-source/ directory."),
    ("libusb (libusb-1.0.dll, libusb-1.0.dylib: the USB cable)", "built:libusb", "LGPL-2.1",
     "https://github.com/libusb/libusb", ("windows-tools", "macos-tools"),
     {"libusb.txt": "external/libusb-src/COPYING"},
     "Its source: libusb-source-<version>.zip, beside the toolkit (scripts/build-libusb.sh "
     "builds it). A separate file: another build of it can take its place."),
    ("switch-tools (npdmtool, nacptool)", "pacman:switch-tools", "ISC",
     "https://github.com/switchbrew/switch-tools", ("tools",),
     {"switch-tools.txt": LIC + "switch-tools.txt"}, ""),
    ("cJSON (inside npdmtool)", "switch-tools' copy", "MIT", "https://github.com/DaveGamble/cJSON",
     ("tools",), {"cJSON.txt": LIC + "cJSON.txt"}, ""),
    ("Windows switch-tools", "git:external/switch-tools-src", "ISC",
     "https://github.com/switchbrew/switch-tools", ("windows-switch-tools",),
     {"switch-tools.txt": "external/switch-tools-src/COPYING"}, "Also carries cJSON in npdmtool."),
    ("uam, with Mesa's code (Ounce2NX's build: tools/shaders/uam/o2n-uam.patch)", "git:external/uam-src",
     "Zlib (uam), MIT (Mesa)", "https://github.com/devkitPro/uam", ("tools",),
     {"uam.txt": "external/uam-src/LICENSE"}, ""),
    ("mimalloc (inside uam)", "git:external/mimalloc-src", "MIT",
     "https://github.com/microsoft/mimalloc", ("tools",),
     {"mimalloc.txt": "external/mimalloc-src/LICENSE"}, ""),
    ("Ryujinx shader translator (Ryujinx.Graphics.Shader, Ryujinx.Common, Spv.Generator)",
     "1.3.2, as nxnative 4258c22a carries it", "MIT", "", ("tools",),
     {"Ryujinx.txt": RYU + "LICENSE.txt", "Spv.Generator.txt": RYU + "src/Spv.Generator/LICENSE"}, ""),
    ("SPIR-V headers and grammar (inside Spv.Generator)", "Ryujinx's copy", "Khronos' MIT-style notice",
     "https://github.com/KhronosGroup/SPIRV-Headers", ("tools",),
     {"SPIRV-Khronos.txt": LIC + "SPIRV-Khronos.txt"}, ""),
    ("Gommon", "2.8.1.2", "MIT", "https://github.com/GreemDev/Gommon", ("tools",),
     {"Gommon.txt": LIC + "Gommon.txt"}, ""),
    ("Humanizer", "3.0.10", "MIT", "https://github.com/Humanizr/Humanizer", ("tools",),
     {"Humanizer.txt": LIC + "Humanizer.txt"}, ""),
    ("MessagePack for CLI", "1.0.1", "Apache-2.0", "https://github.com/msgpack/msgpack-cli", ("tools",),
     {"MsgPack-Cli.txt": LIC + "MsgPack-Cli.txt"}, ""),
    ("Microsoft.IO.RecyclableMemoryStream", "3.0.1", "MIT",
     "https://github.com/microsoft/Microsoft.IO.RecyclableMemoryStream", ("tools",),
     {"Microsoft.IO.RecyclableMemoryStream.txt": LIC + "Microsoft.IO.RecyclableMemoryStream.txt"}, ""),
    (".NET runtime (inside the shader translator)", "the .NET 10 runtime", "MIT, and the notices of its parts",
     "https://github.com/dotnet/runtime", ("tools",),
     {"dotnet.txt": "external/xlate/licenses/dotnet-LICENSE.txt",
      "dotnet-ThirdPartyNotices.txt": "external/xlate/licenses/dotnet-ThirdPartyNotices.txt"}, ""),

    ("FFmpeg (ffmpeg and ffprobe, for the movies)", "built:ffmpeg", "LGPL-2.1-or-later",
     "https://ffmpeg.org/", ("tools",),
     {"FFmpeg.txt": FF + "LICENSE.md", "FFmpeg-LGPL-2.1.txt": FF + "COPYING.LGPLv2.1"},
     "Two programs of their own, without FFmpeg's GPL and non-free parts (scripts/build-ffmpeg.sh). "
     "Their source: ffmpeg-source-<version>.zip, beside the toolkit and in the AppImage and the "
     "Windows zip. Other builds of them can take their place in external/bin."),
    ("Code in FFmpeg under licences of its own (Adler-32, sscanf, the Vorbis header reader, x86inc)",
     "FFmpeg's copies", "Zlib, MIT, MIT, ISC", "https://ffmpeg.org/", ("tools",),
     {"FFmpeg-%s.txt" % n: LIC + "FFmpeg-%s.txt" % n
      for n in ("adler32", "avsscanf", "oggparsevorbis", "x86inc")}, ""),
    ("libvpx (the VP9 encoder in ffmpeg and ffprobe)", "v1.17.0",
     "BSD-3-Clause, with Google's patent grant", "https://chromium.googlesource.com/webm/libvpx",
     ("tools",),
     {"libvpx.txt": "third_party/libvpx/LICENSE", "libvpx-PATENTS.txt": "third_party/libvpx/PATENTS",
      "libvpx-AUTHORS.txt": "third_party/libvpx/AUTHORS"},
     "Its x86inc.asm has the notice of FFmpeg-x86inc.txt. In the same source zip."),
    ("Arm's astc-encoder (inside o2n-astc, for the menu pictures)", "git:external/astcenc-src",
     "Apache-2.0", "https://github.com/ARM-software/astc-encoder", ("tools",),
     {"astc-encoder.txt": "external/astcenc-src/LICENSE.txt"}, ""),

    # --- the AppImage, the Windows zip and the macOS app: SDL2 built into the app
    ("SDL2", "git:" + SDL, "Zlib", "https://github.com/libsdl-org/SDL", ("appimage", "windows", "macapp", "bundled-sdl2"),
     {"SDL2.txt": SDL + "LICENSE.txt"}, ""),
    ("HIDAPI (inside SDL2)", "SDL2's copy", "BSD-3-Clause (one of its three licences)",
     "https://github.com/libusb/hidapi", ("appimage", "windows", "macapp", "bundled-sdl2"),
     {"SDL2-hidapi.txt": SDL + "src/hidapi/LICENSE.txt",
      "SDL2-hidapi-bsd.txt": SDL + "src/hidapi/LICENSE-bsd.txt"}, ""),
    ("SDL2's math functions (Sun Microsystems' fdlibm)", "SDL2's copy", "fdlibm's notice", "",
     ("appimage", "windows", "macapp", "bundled-sdl2"), {"SDL2-libm.txt": LIC + "SDL2-libm.txt"}, ""),
    ("yuv2rgb (inside SDL2)", "SDL2's copy", "BSD-3-Clause", "https://github.com/descampsa/yuv2rgb",
     ("appimage", "windows", "macapp", "bundled-sdl2"), {"SDL2-yuv2rgb.txt": SDL + "src/video/yuv2rgb/LICENSE"}, ""),
    ("SDL2's qsort (Gareth McCaughan)", "SDL2's copy", "Zlib", "", ("appimage", "windows", "macapp", "bundled-sdl2"),
     {"SDL2-qsort.txt": LIC + "SDL2-qsort.txt"}, ""),
    ("dlmalloc (inside SDL2)", "2.8.3", "public domain", "", ("appimage", "windows", "macapp", "bundled-sdl2"), {},
     "Doug Lea released it to the public domain."),
    ("Wayland protocol code (generated into SDL2)", "SDL2's copies", "MIT", "https://gitlab.freedesktop.org/wayland",
     ("appimage",), {"SDL2-wayland-protocols.txt": "{wayland}"}, ""),

    # --- the AppImage, the Windows zip and the macOS app: Python
    ("Python", "3.12.16 (python-build-standalone 20261026)", "PSF-2.0",
     "https://github.com/astral-sh/python-build-standalone", ("appimage", "windows", "macapp", "bundled-sdl2"),
     {"python/LICENSE.cpython.txt": LIC + "python/LICENSE.cpython.txt"},
     "Without Berkeley DB's dbm module and without tkinter (Tcl/Tk)."),
    ("The libraries built into Python: bzip2, expat, libedit, libffi, liblzma, libuuid, mpdecimal, "
     "ncurses, OpenSSL 3, SQLite, zlib, zlib-ng", "python-build-standalone 20261026's", "see the texts",
     "https://github.com/astral-sh/python-build-standalone", ("appimage",),
     {"python/LICENSE.%s.txt" % n: LIC + "python/LICENSE.%s.txt" % n
      for n in ("bzip2", "expat", "libedit", "libffi", "liblzma", "libuuid", "mpdecimal", "ncurses",
                "openssl-3", "sqlite", "zlib", "zlib-ng")}, ""),
    ("The libraries built into Python: bzip2, expat, libffi, liblzma, mpdecimal, OpenSSL 3, SQLite, "
     "zlib", "python-build-standalone 20261026's", "see the texts",
     "https://github.com/astral-sh/python-build-standalone", ("windows",),
     {"python/LICENSE.%s.txt" % n: LIC + "python/LICENSE.%s.txt" % n
      for n in ("bzip2", "expat", "libffi", "liblzma", "mpdecimal", "openssl-3", "sqlite", "zlib")},
     ""),
    # macOS has its own libedit, ncurses and zlib.
    ("The libraries built into Python: bzip2, expat, libffi, liblzma, libuuid, mpdecimal, "
     "OpenSSL 3, SQLite", "python-build-standalone 20261026's", "see the texts",
     "https://github.com/astral-sh/python-build-standalone", ("macapp",),
     {"python/LICENSE.%s.txt" % n: LIC + "python/LICENSE.%s.txt" % n
      for n in ("bzip2", "expat", "libffi", "liblzma", "libuuid", "mpdecimal", "openssl-3",
                "sqlite")}, ""),
    ("Microsoft's C runtime (vcruntime140.dll and vcruntime140_1.dll, beside Python)",
     "python-build-standalone 20261026's", "Microsoft's terms for its Distributable Code",
     "https://github.com/astral-sh/python-build-standalone", ("windows",), {},
     "Its terms: at the end of LICENSE.txt in the bundled Python."),
    ("pip", "Python's", "MIT, and the notices of its parts", "https://github.com/pypa/pip",
     ("appimage", "windows", "macapp", "bundled-sdl2"),
     {}, "Its texts: pip-*.dist-info/licenses in the bundled Python's site-packages."),
    ("lz4 for Python, with the LZ4 library", "4.4.5", "BSD-3-Clause (the module), BSD-2-Clause (LZ4)",
     "https://github.com/python-lz4/python-lz4", ("appimage", "windows", "windows-bundle", "macapp"),
     {"lz4-library.txt": LIC + "lz4-library.txt"},
     "The module's notice is in the bundled Python's site-packages directory."),
    ("backports.zstd, with Zstandard", "1.8.1", "PSF-2.0, BSD-3-Clause (Zstandard)",
     "https://github.com/rogdham/backports.zstd", ("appimage", "windows", "macapp", "bundled-sdl2"), {},
     "Its texts: backports_zstd-1.8.1.dist-info/licenses in the bundled Python's site-packages."),

    # --- Windows: what the MinGW-w64 compiler links into every program
    ("MinGW-w64's C runtime", "mingw", "MinGW-w64's runtime licence (see the text)",
     "https://www.mingw-w64.org/", ("windows", "windows-tools"),
     {"mingw-w64-runtime.txt": LIC + "mingw-w64-runtime-cross.txt"}, ""),
    ("winpthreads (MinGW-w64)", "mingw", "MIT and BSD-3-Clause", "https://www.mingw-w64.org/",
     ("windows", "windows-tools"), {"winpthreads.txt": LIC + "winpthreads.txt"}, ""),
    ("GCC's runtime libraries (libgcc, libstdc++)", "the MinGW-w64 compiler's",
     "GPL-3.0 with the GCC Runtime Library Exception", "https://gcc.gnu.org/",
     ("windows", "windows-tools"), {},
     "The exception lets programs built with them carry any licence."),

    # --- the AppImage runtime (the program in front of the AppImage)
    ("AppImage type2-runtime", "20251108", "MIT", "https://github.com/AppImage/type2-runtime",
     ("appimage",), {"type2-runtime.txt": LIC + "type2-runtime.txt"}, ""),
    ("libfuse (linked into the AppImage runtime, with type2-runtime's patch)", "3.15.0", "LGPL-2.1",
     "https://github.com/libfuse/libfuse", ("appimage",), {"libfuse.txt": LIC + "libfuse-LGPL-2.1.txt"},
     "Its source and the AppImage runtime's, to rebuild it: usr/share/ounce2nx/source in the AppImage."),
    ("squashfuse (inside the AppImage runtime)", "0.5.2", "BSD-2-Clause", "https://github.com/vasi/squashfuse",
     ("appimage",), {"squashfuse.txt": LIC + "squashfuse.txt"}, ""),
    ("musl (inside the AppImage runtime)", "Alpine 3.21's", "MIT", "https://musl.libc.org/", ("appimage",),
     {"musl.txt": LIC + "musl.txt"}, ""),
    ("Zstandard (inside the AppImage runtime)", "1.5.6", "BSD-3-Clause", "https://github.com/facebook/zstd",
     ("appimage",), {"zstd.txt": LIC + "zstd.txt"}, ""),
    ("zlib (inside the AppImage runtime)", "1.3.1", "Zlib", "https://zlib.net/", ("appimage",),
     {"zlib.txt": LIC + "zlib.txt"}, ""),
]

BUILDS = ("settings", "runtime", "tools", "gui", "appimage", "zbic", "windows-mingw", "bundled-sdl2",
          "windows-switch-tools", "windows-mtp", "windows-bundle", "ooz")
BUILDS += ("windows", "windows-tools",
          "macapp", "macos-tools")

# The libraries the runtime links (app/build/game/o2n-game.map): each one a
# part above.
RUNTIME_LIBS = {
    "liblz4.a": "LZ4",
    "libavcodec.a": "FFmpeg", "libavutil.a": "FFmpeg",
    "libo2nvpx.a": "libvpx", "libo2nlfg.a": "limitlessNX (frame generation)",
    "libdeko3d.a": "deko3d", "libnx.a": "libnx",
    "libg.a": "newlib", "libc.a": "newlib", "libm.a": "newlib", "libsysbase.a": "newlib",
    "libgcc.a": "GCC", "libstdc++.a": "GCC", "libsupc++.a": "GCC",
}


# The translator's files (external/xlate): its own and its packages' (parts
# above), and .NET's, which dotnet-ThirdPartyNotices.txt covers.
XLATE_OWN = {"o2n_xlate", "o2n_xlate.exe", "o2n_xlate.dll", "o2n_xlate.deps.json",
             "o2n_xlate.runtimeconfig.json", "Ryujinx.Graphics.Shader.dll", "Ryujinx.Common.dll",
             "Spv.Generator.dll", "Gommon.dll", "Humanizer.dll", "Humanizer.resources.dll",
             "MsgPack.dll", "Microsoft.IO.RecyclableMemoryStream.dll", "dotnet-LICENSE.txt",
             "dotnet-ThirdPartyNotices.txt"}
XLATE_DOTNET_WINDOWS = {"clretwrc.dll", "mscorrc.dll", "msquic.dll"}
XLATE_DOTNET = re.compile(r"^(lib)?(System\.|Microsoft\.|mscorlib\.|netstandard\.|WindowsBase\.|"
                          r"coreclr\.|clrjit\.|clrgc|hostfxr\.|hostpolicy\.|mscordaccore|mscordbi\.|"
                          r"createdump|clretwrc\.|mscorrc\.)")


# Texts in third_party/licenses cut from lines of a file the build has
# (third_party/licenses/README.md): they must still be those lines wherever
# that file is there, since a new pin can move or change them. A list: the
# same lines in each of several files.
EXTRACTS = {
    "libretro-common.txt": (EXTERN + "libretro-common/compat/compat_strl.c", 1, 21),
    "stb.txt": [(BOREALIS + "library/include/borealis/extern/nanovg/stb_image.h", 7945, 7984),
                ("third_party/stb/stb_image.h", 7772, 7811),
                ("third_party/stb/stb_image_write.h", 1892, 1931),
                ("third_party/stb/stb_truetype.h", 5281, 5320)],
    "SDL2-libm.txt": (SDL + "src/libm/e_pow.c", 1, 9),
    "SDL2-qsort.txt": (SDL + "src/stdlib/SDL_qsort.c", 112, 133),
    "hacBrewPack-ConvertUTF.txt": (HBP + "src/ConvertUTF.c", 1, 21),
    "SPIRV-Khronos.txt": (RYU + "src/Spv.Generator/spirv.cs", 1, 23),
    "FFmpeg-adler32.txt": (FF + "libavutil/adler32.c", 1, 22),
    "FFmpeg-avsscanf.txt": (FF + "libavutil/avsscanf.c", 1, 22),
    "FFmpeg-oggparsevorbis.txt": (FF + "libavformat/oggparsevorbis.c", 1, 23),
    "FFmpeg-x86inc.txt": (FF + "libavutil/x86/x86inc.asm", 1, 22),
}


def die(msg):
    sys.exit("collect-licenses: " + msg)


def check_extracts():
    """The texts of EXTRACTS whose file is there; their names."""
    checked = []
    for name, where in EXTRACTS.items():
        seen = False
        for src, first, last in where if isinstance(where, list) else [where]:
            full = os.path.join(ROOT, *src.split("/"))
            if not os.path.isfile(full):
                continue
            with open(full, "rb") as f:
                lines = f.read().splitlines(keepends=True)
            with open(os.path.join(ROOT, *LIC.split("/"), name), "rb") as f:
                text = f.read()
            if b"".join(lines[first - 1:last]) != text:
                die("third_party/licenses/%s is no longer lines %d-%d of %s: copy them again"
                    % (name, first, last, src))
            seen = True
        if seen:
            checked.append(name)
    return checked


def check_xlate():
    unknown = []
    for _, _, names in os.walk(os.path.join(ROOT, "external", "xlate")):
        unknown += [n for n in names if n not in XLATE_OWN and n not in XLATE_DOTNET_WINDOWS
                    and not XLATE_DOTNET.match(n) and n != ".o2n-stamp" and not n.endswith(".pdb")]
    if unknown:
        die("the shader translator carries %s, which this table does not list"
            % ", ".join(sorted(set(unknown))[:8]))


def run(argv):
    try:
        return subprocess.run(argv, capture_output=True, text=True, check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return ""


def version(v):
    if v.startswith("git:"):
        c = run(["git", "-C", os.path.join(ROOT, v[4:]), "rev-parse", "HEAD"])
        return "commit " + c[:12] if c else "its checkout"
    if v.startswith("built:"):
        try:
            with open(os.path.join(ROOT, "external", "bin", v[6:] + ".version")) as f:
                return f.read().strip() or "not built"
        except OSError:
            return "not built"
    if v.startswith("pacman:"):
        # Built from source instead (scripts/build-switch-tools.sh writes
        # external/bin/switch-tools.version).
        try:
            with open(os.path.join(ROOT, "external", "bin", v[7:] + ".version")) as f:
                built = f.read().strip()
            if built:
                return built
        except OSError:
            pass
        for pm in ("dkp-pacman", "pacman"):
            out = run([pm, "-Q", v[7:]])
            if out:
                return out.split()[-1] + " (devkitPro)"
        return "devkitPro's"
    if v == "newlib":
        h = os.path.join(os.environ.get("DEVKITPRO", "/opt/devkitpro"),
                         "devkitA64", "aarch64-none-elf", "include", "_newlib_version.h")
        try:
            m = re.search(r'_NEWLIB_VERSION\s+"([^"]+)"', open(h).read())
        except OSError:
            m = None
        return (m.group(1) if m else "devkitA64's") + " (devkitA64)"
    if v == "mingw":
        # On Linux the cross compiler; on Windows the shell's own.
        for cc in ("x86_64-w64-mingw32-gcc", "gcc"):
            out = run([cc, "-dM", "-E", "-include", "_mingw.h", "-x", "c", os.devnull])
            n = [re.search(r"__MINGW64_VERSION_%s (\d+)" % p, out)
                 for p in ("MAJOR", "MINOR", "BUGFIX")]
            if all(n):
                return ".".join(m.group(1) for m in n)
        return "the compiler's"
    return v


def wayland_notices(gui_build):
    """The notice at the top of each generated Wayland protocol file."""
    files = sorted(glob.glob(os.path.join(gui_build, "**", "wayland-generated-protocols", "*.c"),
                             recursive=True))
    if not files:
        die("no generated Wayland protocol code under " + gui_build)
    out = []
    for f in files:
        lines = open(f, encoding="utf-8").read().split("\n")
        # Line 1 names wayland-scanner; the notice is the next comment.
        start = next((i for i in range(1, len(lines)) if lines[i].startswith("/*")), None)
        end = next((i for i in range(start or 0, len(lines)) if lines[i].rstrip().endswith("*/")), None)
        if start is None or end is None or "Permission" not in "\n".join(lines[start:end]):
            die(f + " starts with no licence notice")
        out.append(os.path.basename(f) + ":\n" + "\n".join(lines[start:end + 1]) + "\n")
    return "\n".join(out)


def windows_python_notices(python_dir, outdir):
    if not python_dir:
        die("the windows-bundle part needs --python-dir")
    from pathlib import Path

    root = Path(python_dir)
    site = root / "Lib" / "site-packages"
    pkg_notices = {"pip", "lz4", "backports_zstd"}
    dst = Path(outdir) / "python"
    dst.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(root / "LICENSE.txt", dst / "LICENSE.cpython.txt")
    for name in ("bzip2", "expat", "libffi", "liblzma", "mpdecimal", "openssl-3", "sqlite", "zlib"):
        filename = "LICENSE.%s.txt" % name
        shutil.copyfile(os.path.join(ROOT, LIC, "python", filename), dst / filename)
    for info in sorted(site.glob("*.dist-info")):
        name = info.name.split("-", 1)[0].lower()
        if name not in pkg_notices:
            die("Windows Python carries an unexpected package: %s" % info.name)
        texts = info / "licenses"
        if not texts.is_dir():
            die("Windows Python is missing the notices for %s" % info.name)
        shutil.copytree(texts, dst / info.name, dirs_exist_ok=True)
        pkg_notices.remove(name)
    if pkg_notices:
        die("Windows Python is missing packages: %s" % ", ".join(sorted(pkg_notices)))
    return ["Windows Python and its packages",
            "  python-build-standalone 20261026, CPython 3.12.16, PSF-2.0",
            "  The CPython licence includes the Microsoft Distributable Code terms.",
            "  See python/ for the library and pip, LZ4 and Zstandard notices.", ""]


def collect(builds, outdir, gui_build, python_dir=None):
    check_extracts()
    if "tools" in builds:
        check_xlate()
    parts = [p for p in PARTS if set(p[4]) & set(builds)
             and not ("windows-switch-tools" in builds and p[1] == "pacman:switch-tools")]
    os.makedirs(outdir, exist_ok=True)
    index = ["The licences of what this build of Ounce2NX contains (" + ", ".join(builds) + ").",
             "Each text named here is in this folder.", ""]
    for name, ver, lic, url, _, texts, note in parts:
        for dst, src in texts.items():
            path = os.path.join(outdir, *dst.split("/"))
            os.makedirs(os.path.dirname(path), exist_ok=True)
            if src == "{wayland}":
                if not gui_build:
                    die("the appimage part needs --gui-build")
                with open(path, "w", encoding="utf-8") as f:
                    f.write(wayland_notices(gui_build))
                continue
            full = os.path.join(ROOT, *src.split("/"))
            if not os.path.isfile(full):
                die("%s: %s is missing" % (name, src))
            shutil.copyfile(full, path)
        index.append(name)
        line = "  " + ", ".join(x for x in (version(ver), lic) if x)
        index.append(line)
        if url:
            index.append("  " + url)
        if texts:
            index.append("  " + ", ".join(texts))
        if note:
            index.append("  " + note)
        index.append("")
    if "windows-bundle" in builds:
        index.extend(windows_python_notices(python_dir, outdir))
    with open(os.path.join(outdir, "README.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(index))


def check_runtime_map(path):
    try:
        text = open(path, encoding="utf-8", errors="replace").read()
    except OSError as e:
        die("%s cannot be read (%s)" % (path, e))
    libs = {os.path.basename(m) for m in re.findall(r"(\S+\.a)\(", text)}
    if not libs:
        die("no archive entries were found in the runtime map %s" % path)
    unknown = sorted(libs - set(RUNTIME_LIBS))
    if unknown:
        die("the runtime links %s, which scripts/collect-licenses.py does not list" % ", ".join(unknown))
    print("collect-licenses: the runtime links " + ", ".join(sorted(libs)))


def main(argv):
    if argv[:1] == ["--check-runtime-map"] and len(argv) == 2:
        check_runtime_map(argv[1])
        return
    builds, outdir, gui_build, python_dir = [], None, None, None
    i = 0
    while i < len(argv):
        a = argv[i]
        if a in ("--out", "--gui-build", "--python-dir") and i + 1 < len(argv):
            if a == "--out":
                outdir = argv[i + 1]
            elif a == "--gui-build":
                gui_build = argv[i + 1]
            else:
                python_dir = argv[i + 1]
            i += 2
        elif a in BUILDS:
            builds.append(a)
            i += 1
        else:
            sys.exit(__doc__)
    if not builds or not outdir:
        sys.exit(__doc__)
    collect(builds, outdir, gui_build, python_dir)


if __name__ == "__main__":
    main(sys.argv[1:])
