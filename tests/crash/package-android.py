#!/usr/bin/env python3
"""Package the Xenolith crash fixture with the installed Android SDK tools."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as xml
import zipfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("native", type=Path, help="NDK obj/local with arm64-v8a and x86_64")
    parser.add_argument("output", type=Path)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--ndk", type=Path, required=True)
    parser.add_argument("--java", type=Path, required=True)
    parser.add_argument("--debuggable", action="store_true")
    args = parser.parse_args()
    engine = Path(__file__).resolve().parents[2]
    runtime = engine / "runtime/android/src/main"
    app_dir = engine / "tests/window/proj.android/app"
    variant = app_dir / "src/crashFixture"
    sdk = args.sdk.resolve()
    build = sdk / "build-tools/36.0.0"
    android = sdk / "platforms/android-36/android.jar"
    java = args.java.resolve()
    strip = args.ndk.resolve() / "toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip"
    signing_env = {**os.environ, "JAVA_HOME": str(java)}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    key = args.output.parent / "crash-fixture.jks"

    def run(*command):
        subprocess.run(command, check=True, env=signing_env)

    if not key.exists():
        run(java / "bin/keytool", "-genkeypair", "-keystore", key, "-alias", "fixture",
            "-storepass", "android", "-keypass", "android", "-dname", "CN=Crash Fixture",
            "-keyalg", "RSA", "-validity", "365")
    namespace = "{http://schemas.android.com/apk/res/android}"
    xml.register_namespace("android", namespace[1:-1])
    manifest = xml.parse(app_dir / "AndroidManifest.xml")
    package = "org.stappler.xenolith.gui.crashfixture"
    manifest.getroot().set("package", package)
    app = manifest.find("application")
    for key_name in ("label", "icon", "theme"):
        app.attrib.pop(namespace + key_name, None)
    app.set(namespace + "label", "SPRT crash fixture")
    app.set(namespace + "extractNativeLibs", "false")
    app.set(namespace + "debuggable", str(args.debuggable).lower())
    for source in (runtime / "AndroidManifest.xml", variant / "AndroidManifest.xml"):
        for node in xml.parse(source).find("application"):
            for name, value in node.attrib.items():
                if value.startswith("."):
                    node.attrib[name] = "org.stappler.xenolith.gui" + value
                node.attrib[name] = node.attrib[name].replace("${applicationId}", package)
            app.append(node)

    with tempfile.TemporaryDirectory(prefix="crash-apk-") as scratch:
        work = Path(scratch)
        classes = work / "classes"
        classes.mkdir()
        source = work / "AndroidManifest.xml"
        manifest.write(source, encoding="utf-8")
        unsigned = work / "unaligned.apk"
        run(build / "aapt2", "link", "-I", android, "--manifest", source,
            "--min-sdk-version", "24", "--target-sdk-version", "36", "-o", unsigned)
        sources = sorted((runtime / "java").rglob("*.java")) + sorted((variant / "java").rglob("*.java"))
        run(java / "bin/javac", "-source", "8", "-target", "8", "-cp", android,
            "-d", classes, *sources)
        run(build / "d8", "--min-api", "24", "--lib", android, "--output", work,
            *sorted(classes.rglob("*.class")))
        with zipfile.ZipFile(unsigned, "a") as apk:
            apk.write(work / "classes.dex", "classes.dex", zipfile.ZIP_DEFLATED)
            for abi in ("x86_64", "arm64-v8a"):
                so = args.native / abi / "libapplication.so"
                if not so.exists():
                    raise FileNotFoundError(so)
                destination = work / "libapplication.so"
                run(strip, "--strip-unneeded", "-o", destination, so)
                apk.write(destination, f"lib/{abi}/libapplication.so", zipfile.ZIP_STORED)
            assets = app_dir / "assets"
            for path in sorted(assets.rglob("*")):
                if path.is_file() and not path.name.startswith("."):
                    apk.write(path, "assets/" + path.relative_to(assets).as_posix(), zipfile.ZIP_DEFLATED)
        aligned = work / "aligned.apk"
        run(build / "zipalign", "-P", "16", "4", unsigned, aligned)
        run(build / "apksigner", "sign", "--ks", key, "--ks-pass", "pass:android",
            "--out", args.output.resolve(), aligned)
        run(build / "zipalign", "-c", "-P", "16", "4", args.output.resolve())


if __name__ == "__main__":
    main()
