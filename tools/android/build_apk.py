"""The Android test build: libGHR.so for ARM64 handhelds, packed into an installable APK.

    python -I tools/android/build_apk.py [configure|build|package|all] [-DOPTION=... ...]

`all` (the default) runs the three in order. The game code is the desktop build's (python -I build.py generate, modules
and vu first; docs/BUILDING.md); -DKAMITE_GENERATED_DIR=<folder> written by tools/linux/stub_game_code.py builds without a
disc (the APK is then named -stub and cannot play).

Needs the Android SDK (ANDROID_HOME) with an NDK, build-tools and the Android 35 platform, a JDK (JAVA_HOME, or javac on
the PATH), CMake, Ninja and a compiler for this machine (gpu_shaderc runs here while the game builds). SDL3 is the
platform layer: its Java (SDLActivity) and tools/android/java are compiled by javac and dexed by d8, no Gradle; aapt2 links
the manifest and the assets, zipalign and apksigner finish the APK. The debug key it is signed with is made once in
build/android/ and never leaves it.

Output: build/android/GHR-<version>-android-test.apk. It installs beside any other build (its own package name); its
first screen (TestActivity) says what it needs and has a button for each run.

After the build script of Chizuui's Android fork (github.com/Chizuui/God-Hand-Rearmed, GPL-3.0).
"""

import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BUILD = Path(os.environ.get("KAMITE_ANDROID_BUILD") or ROOT / "build" / "android").resolve()
BIN = BUILD / "bin"
SHADERC = BUILD / "host-shaderc"
ABI = "arm64-v8a"
MIN_SDK = 30  # Android 11: All files access; the handhelds this is for run 13
TARGET_SDK = 35
PACKAGE = "io.github.god_hand_rearmed.test"  # not a release's name: a test build never takes its place
EXE = ".exe" if os.name == "nt" else ""

MANIFEST = """<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="{package}">
    <uses-feature android:glEsVersion="0x00030000" android:required="true" />
    <uses-feature android:name="android.hardware.touchscreen" android:required="false" />
    <uses-feature android:name="android.hardware.gamepad" android:required="false" />
    <!-- controller rumble (SDL) -->
    <uses-permission android:name="android.permission.VIBRATE" />
    <!-- the play folder /sdcard/GHR (TestActivity) -->
    <uses-permission android:name="android.permission.MANAGE_EXTERNAL_STORAGE" />
    <application android:label="GHR test" android:icon="@mipmap/ic_launcher" android:hasCode="true" android:isGame="true"
                 android:appCategory="game" android:extractNativeLibs="true" android:allowBackup="false">
        <!-- simpleperf over adb on this build without root -->
        <profileable android:shell="true" />
        <activity android:name=".TestActivity" android:exported="true"
                  android:screenOrientation="sensorLandscape"
                  android:theme="@android:style/Theme.DeviceDefault.NoActionBar"
                  android:configChanges="{changes}">
            <intent-filter>
                <action android:name="android.intent.action.MAIN" />
                <category android:name="android.intent.category.LAUNCHER" />
            </intent-filter>
        </activity>
        <activity android:name=".GHRActivity" android:exported="false" android:process=":game"
                  android:screenOrientation="sensorLandscape" android:resizeableActivity="false"
                  android:preferMinimalPostProcessing="true"
                  android:theme="@android:style/Theme.NoTitleBar.Fullscreen"
                  android:configChanges="{changes}">
        </activity>
    </application>
</manifest>
"""
CHANGES = "layoutDirection|locale|fontScale|orientation|uiMode|screenLayout|screenSize|smallestScreenSize|keyboard|keyboardHidden|navigation|density"


def fail(message):
    raise SystemExit(message)


def run(cmd, **kwargs):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    if subprocess.run([str(c) for c in cmd], check=False, **kwargs).returncode:
        fail(f"failed: {cmd[0]}")


def sdk():
    home = os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT")
    if not home or not Path(home).is_dir():
        fail("Set ANDROID_HOME to the Android SDK.")
    return Path(home)


def newest(folder, what):
    entries = [p for p in folder.iterdir() if p.is_dir()] if folder.is_dir() else []
    if not entries:
        fail(f"No {what} in {folder}.")
    return max(entries, key=lambda p: [int(x) for x in re.findall(r"\d+", p.name)])


def ndk():
    return Path(os.environ["ANDROID_NDK_HOME"]) if os.environ.get("ANDROID_NDK_HOME") else newest(sdk() / "ndk", "NDK")


def java(name):
    home = os.environ.get("JAVA_HOME")
    found = Path(home) / "bin" / (name + EXE) if home else shutil.which(name)
    if not found or not Path(found).exists():
        fail(f"No {name}: set JAVA_HOME to a JDK.")
    return Path(found)


def tool(name):
    folder = newest(sdk() / "build-tools", "build-tools")
    for suffix in (".exe", ".bat", ""):
        if (folder / (name + suffix)).exists():
            return folder / (name + suffix)
    return fail(f"{name} not found in {folder}")


def version():
    text = (ROOT / "src" / "kamite" / "version.h").read_text(encoding="utf-8")
    return re.search(r'#define KAMITE_VERSION "([^"]+)"', text).group(1)


def dependencies(extra):
    """The checkouts another build made, where there are any: no second download."""
    out = []
    for base in (ROOT / "build" / "port" / "_deps", BUILD / "_deps"):
        for name, folder in (("RAYLIB", "raylib"), ("SDL3", "sdl3"), ("IMGUI", "imgui"), ("PS2X_LIBCHDR", "ps2x_libchdr"),
                             ("KAMITE_SHADERC", "kamite_shaderc"), ("KAMITE_GLSLANG", "kamite_glslang"),
                             ("KAMITE_SPIRV_HEADERS", "kamite_spirv_headers"), ("KAMITE_SPIRV_TOOLS", "kamite_spirv_tools"),
                             ("KAMITE_SPIRV_CROSS", "kamite_spirv_cross")):
            source, option = base / f"{folder}-src", f"-DFETCHCONTENT_SOURCE_DIR_{name}="
            if (source / "CMakeLists.txt").exists() and not any(a.startswith(option) for a in [*extra, *out]):
                out.append(option + source.as_posix())
    return out


def configure(extra):
    given = [*dependencies(extra), *extra]
    shaderc = SHADERC / f"gpu_shaderc{EXE}"
    if not any(a.startswith("-DKAMITE_GPU_SHADERC=") for a in extra):
        # this machine's own: the shaders are compiled to SPIR-V and GLSL ES while the game builds
        run(["cmake", "-S", ROOT / "src/kamite/render/gpu/shaderc", "-B", SHADERC, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             *[a for a in given if "FETCHCONTENT_SOURCE_DIR_KAMITE_" in a]])
        run(["cmake", "--build", SHADERC, "--target", "gpu_shaderc"])
        given.append(f"-DKAMITE_GPU_SHADERC={shaderc.as_posix()}")
    run(["cmake", "-S", ROOT, "-B", BUILD, "-G", "Ninja",
         f"-DCMAKE_TOOLCHAIN_FILE={(ndk() / 'build/cmake/android.toolchain.cmake').as_posix()}",
         f"-DANDROID_ABI={ABI}", f"-DANDROID_PLATFORM=android-{MIN_SDK}", "-DANDROID_STL=c++_static",
         # -O2, the desktop's level (the NDK's Release is -O3), and none of the NDK's own -g over the 250 MB of generated C++. bin/libGHR.so
         # keeps its symbol table, so a crash address still reads as a function's name.
         "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_FLAGS_RELEASE=-O2 -g0 -DNDEBUG", "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -g0 -DNDEBUG",
         "-DKAMITE_SALOON=OFF", *given])


def build():
    if not (BUILD / "build.ninja").exists():
        configure([])
    run(["cmake", "--build", BUILD, "--target", "kamite", "--", "-j", os.environ.get("KAMITE_JOBS", str(os.cpu_count() or 4))])


def stage_assets(assets):
    """bin/resources (the kamite_resources target's copy) as assets/resources, with the list the unpacker reads (AAssetDir
    lists no subfolders) and a stamp over everything (android_platform.cpp)."""
    source = BIN / "resources"
    if not source.is_dir():
        fail(f"{source} is missing: build first.")
    shutil.copytree(source, assets / "resources")
    files = sorted(p.relative_to(source).as_posix() for p in source.rglob("*") if p.is_file())
    # aapt leaves out names starting with "." or "_" (its default ignore list): such a file would be missing on the device
    if hidden := [f for f in files if any(part[0] in "._" for part in f.split("/"))]:
        fail(f"aapt2 would drop these resources: {hidden}")
    digest = hashlib.sha256()
    for name in files:
        digest.update(name.encode() + b"\0" + (source / name).read_bytes())
    (assets / "resources.list").write_text("\n".join(files) + "\n", encoding="utf-8", newline="\n")
    (assets / "resources.stamp").write_text(digest.hexdigest(), encoding="utf-8", newline="\n")
    return files


def sdl_java():
    cache = (BUILD / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace")
    found = re.search(r"^FETCHCONTENT_SOURCE_DIR_SDL3:\w+=(.+)$", cache, re.MULTILINE)
    source = Path(found.group(1).strip()) if found else BUILD / "_deps" / "sdl3-src"
    files = sorted((source / "android-project/app/src/main/java").rglob("*.java"))
    if not files:
        fail(f"No SDL Java sources under {source}: build first.")
    return files


def dex(work, platform):
    sources = sdl_java() + sorted((ROOT / "tools/android/java").rglob("*.java"))
    classes = work / "classes"
    run([java("javac"), "--release", "11", "-Xlint:-options", "-encoding", "UTF-8", "-classpath", platform, "-d", classes, *sources])
    # as a jar: the class files' names hold '$', and on Windows they are too many for one command line
    run([java("jar"), "cf", work / "classes.jar", "-C", classes, "."])
    run([tool("d8"), "--release", "--min-api", MIN_SDK, "--lib", platform, "--output", work, work / "classes.jar"])
    return work / "classes.dex"


def launcher_icon(work):
    """The PC build's icon (src/kamite/ghr.ico, its largest picture), compiled for aapt2 link -R."""
    ico = (ROOT / "src/kamite/ghr.ico").read_bytes()
    entries = [struct.unpack_from("<BBxxxxxxII", ico, 6 + 16 * i) for i in range(struct.unpack_from("<H", ico, 4)[0])]
    _, _, size, offset = max(entries, key=lambda e: e[0] or 256)
    picture = ico[offset : offset + size]
    if not picture.startswith(b"\x89PNG"):
        fail("ghr.ico's largest picture is not a PNG")
    icon = work / "res/mipmap-xxxhdpi/ic_launcher.png"
    icon.parent.mkdir(parents=True)
    icon.write_bytes(picture)
    run([tool("aapt2"), "compile", "--dir", work / "res", "-o", work / "res.zip"])
    return work / "res.zip"


def package():
    libraries = [BIN / "libGHR.so", BIN / "libSDL3.so"]
    for library in libraries:
        if not library.exists():
            fail(f"{library} is missing: build first.")
    platform = sdk() / "platforms" / f"android-{TARGET_SDK}" / "android.jar"
    if not platform.exists():
        fail(f"{platform} is missing (the Android {TARGET_SDK} platform).")
    work = BUILD / "apk"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    files = stage_assets(work / "assets")
    (work / "AndroidManifest.xml").write_text(MANIFEST.format(package=PACKAGE, changes=CHANGES), encoding="utf-8")
    unaligned = work / "unaligned.apk"
    run([tool("aapt2"), "link", "-o", unaligned, "--manifest", work / "AndroidManifest.xml", "-I", platform,
         "-A", work / "assets", "-R", launcher_icon(work), "--min-sdk-version", MIN_SDK, "--target-sdk-version", TARGET_SDK,
         "--version-code", 1, "--version-name", version() + "-test"])
    classes = dex(work, platform)
    host = "windows-x86_64" if os.name == "nt" else "linux-x86_64"
    strip = ndk() / "toolchains/llvm/prebuilt" / host / "bin" / f"llvm-strip{EXE}"
    with zipfile.ZipFile(unaligned, "a", zipfile.ZIP_DEFLATED) as apk:
        apk.write(classes, "classes.dex")
        for library in libraries: # stripped; bin/ keeps the ones a crash address is read with
            run([strip, "--strip-unneeded", "-o", work / library.name, library])
            apk.write(work / library.name, f"lib/{ABI}/{library.name}")
        packed = set(apk.namelist())
    if missing := [f for f in files if f"assets/resources/{f}" not in packed]:
        fail(f"not in the APK: {missing[:5]} ({len(missing)} in all)")
    aligned = work / "aligned.apk"
    run([tool("zipalign"), "-P", "16", "-f", "4", unaligned, aligned])
    keystore = BUILD / "debug.keystore"
    if not keystore.exists():
        run([java("keytool"), "-genkeypair", "-keystore", keystore, "-storepass", "android", "-keypass", "android", "-alias", "ghr",
             "-keyalg", "RSA", "-keysize", "2048", "-validity", "10000", "-dname", "CN=GHR debug"])
    stub = "-stub" if (BIN / "STUB-GAME-CODE.txt").exists() else ""
    apk = BUILD / f"GHR-{version()}-android-test{stub}.apk"
    run([tool("apksigner"), "sign", "--ks", keystore, "--ks-pass", "pass:android", "--ks-key-alias", "ghr", "--out", apk, aligned])
    run([tool("apksigner"), "verify", "--verbose", apk])
    print(f"{apk} ({apk.stat().st_size >> 20} MB, {len(files)} resource files{', STAND-IN game code' if stub else ''})")


def main(argv):
    steps = [a for a in argv if not a.startswith("-D")] or ["all"]
    if len(steps) != 1 or steps[0] not in ("configure", "build", "package", "all"):
        fail(__doc__)
    if steps[0] in ("configure", "all"):
        configure([a for a in argv if a.startswith("-D")])
    if steps[0] in ("build", "all"):
        build()
    if steps[0] in ("package", "all"):
        package()


if __name__ == "__main__":
    main(sys.argv[1:])
