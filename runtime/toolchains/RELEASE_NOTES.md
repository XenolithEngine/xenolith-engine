# Xenolith Toolchains — `sdk-v0rc3`

Universal, self-contained C/C++ toolchains for building **Xenolith Runtime** and
projects based on it, on **Linux, Windows and macOS**, cross-compiling to every
supported platform. The standalone Windows, Android and macOS `+open` targets
can be used without the corresponding vendor SDK. Other Apple targets require
the matching Apple SDK, and the Android NDK bridge requires an installed NDK.

This release publishes two sets of binary packages:

* **Hosts** — a complete clang/LLVM toolchain (compiler, linkers, debugger,
  shader tooling) that *runs* on a given platform.
* **Targets** — a complete sysroot (system headers, libc where the target has
  one, compiler-rt, bundled libraries) that you *build for*.

You pick one host (matching the machine you compile on) and one or more targets
(the platforms you ship to). The release contains 39 `.tar.xz` archives, each
with a detached GnuPG signature (`.tar.xz.sig`), and the signed
`SHA256SUMS-sdk-v0rc3` manifest (`SHA256SUMS-sdk-v0rc3.sig`). Every package
carries a `release` file holding the SDK tag (`sdk-v0rc3`).

Release assets are named `host_<id>.tar.xz` and `target_<id>.tar.xz`. The prefix
is not cosmetic: a GitHub release has one flat asset namespace, and the host and
the target for the same triplet are otherwise both called `<triplet>.tar.xz`.
Inside the archive the top-level directory is still the bare `<id>`.

---

## What changed since `sdk-v0rc2`

### Target libraries and trusted certificates

The refreshed dependencies include XZ 5.8.5, Zstandard 1.6.0, libjpeg-turbo
3.2.2, HarfBuzz 15.2.0, SheenBidi 3.1.0, SQLite 3.55.0, libffi 3.8.3,
Expat 2.11.0, curl 8.24.0, WAMR 2.4.6 and a new SIMDe pin (`6d38a12`).
E2K retains its MCST libffi 3.3 port. All Khronos Vulkan SDK repositories,
including ValidationLayers, move to version 1.4.370.0. glslang is now 16.7.0.

OpenSSL 3.5.10 LTS and Expat 2.11.0 incorporate the security fixes carried as
backports in `sdk-v0rc2`. The GOST engine is updated to 3.0.5, including its
upstream fallback for the optional TLS tree control in the stock OpenSSL build.
GOST TLS 1.3 remains unsupported.

Both the toolchain curl bundle and the runtime's embedded CA bundle use the
2026-12-03 Mozilla snapshot (113 certificates). The three Russian Trusted CA
certificates retain their DER fingerprints, bringing the bundle to 116 certificates.

The compiler and GNU bootstrap retain LLVM 22.1.8 and GCC 15.2.0.

### Xenolith OS targets

Three Xenolith OS sysroots join the published SDK, for x86-64, ARM64 and RISC-V
64. They use glibc 2.39 and Linux 5.10 LTS UAPI headers, with the standard
Linux target libraries, a Vulkan loader configured for `VK_KHR_display`, and
Meson and CMake cross-toolchain descriptions.

Each includes a device base root filesystem in `runtime/rootfs`, containing
BusyBox, Dropbear, vulkaninfo and their runtime libraries. Board configuration,
the application and GPU drivers are supplied by the Xenolith OS image builder.

### Mesa and RTOS ports

The source tree updates Mesa to 26.3.2, including the Embox lavapipe and Venus
ports and the Tau Vulkan drivers (lavapipe, Venus, Broadcom V3DV, PanVK and
PowerVR). The Tau PowerVR port adds GE8300 support, queued submissions, command
buffer and BO suballocation reuse, and isolated DMA-BUF exports. The Tau WSI
changes scope imported buffers to their display session.

Mesa's build now shares a source tree across the Embox and Tau patch series.
The PowerVR host build produces `pdsc_precomp` alongside `pco_clc`. These ports
and native Linux lavapipe are available as source build targets outside the
published SDK package set.

### Build, runtime and packaging fixes

* Both Windows host packages now include `llvm-objdump.exe` for inspecting
  object files and firmware binaries. The release checker validates the PE
  architecture of each required Windows host executable and DLL.
* Windows host bootstrap rules explicitly order zlib and libxml2 before LLVM,
  and generate `host.mk` after the export directory is recreated. Windows
  `xlmake` uses the common application path policy, including under Wine.
* Clean parallel library builds create their installation directories before
  installing bzip2 and giflib, and serialize WAMR debug and release builds
  that share an intermediate directory.
* Apple sysroots track the Vulkan and SPIR-V source headers and propagate
  SPIR-V header changes into SPIRV-Tools builds.
* Xenolith OS BusyBox builds use the bootstrapped host GCC for configuration,
  compilation and installation, so they work with the bundled clang toolchain
  on the build machine.

## Packages

### Hosts (12)

Each host package ships clang 22 with the LLVM tool suite (`clang`, `clang++`,
`clang-cl`, `lld`/`ld.lld`/`ld64.lld`/`lld-link`/`wasm-ld`, `lldb`, `llvm-ar`,
`llvm-objcopy`, `llvm-objdump`, `llvm-nm`, `clang-format`, …), the bundled shader tools
`glslang` and the `spirv-*` suite, and the **`xlmake`** build driver
(`xlmake.exe` on Windows). The `lldb` builds carry patches for debugging
Wine-hosted binaries.

| Package | Runs on |
|---|---|
| `x86_64-unknown-linux-gnu`   | Linux / glibc, x86-64 |
| `aarch64-unknown-linux-gnu`  | Linux / glibc, ARM64 |
| `riscv64-unknown-linux-gnu`  | Linux / glibc, RISC-V 64 |
| `loongarch64-unknown-linux-gnu` | Linux / glibc 2.36+, LoongArch 64 |
| `x86_64-unknown-linux-musl`  | Linux / musl, x86-64 |
| `aarch64-unknown-linux-musl` | Linux / musl, ARM64 |
| `riscv64-unknown-linux-musl` | Linux / musl, RISC-V 64 |
| `loongarch64-unknown-linux-musl` | Linux / musl, LoongArch 64 |
| `x86_64-pc-windows-msvc`     | Windows, x86-64 |
| `aarch64-pc-windows-msvc`    | Windows, ARM64 |
| `x86_64-apple-macosx`        | macOS, Intel |
| `aarch64-apple-macosx`       | macOS, Apple Silicon |

Notes:

* Linux and macOS hosts also ship **GNU Make 4.3** as `bin/make`. The Windows
  hosts do not (use `xlmake.exe`), and carry a reduced tool set overall — the
  compiler, the linkers, `lldb`, `glslang`, `spirv-link`, `xlmake` and the
  `llvm-*` tools the build needs.
* The Windows hosts require **`sprt.dll` to sit next to the executables** —
  Windows resolves imports from the directory of the running image and has no
  rpath equivalent. It is inside `bin/`; keep it there.
* The macOS `lldb` is built with `LLDB_USE_SYSTEM_DEBUGSERVER` — `debugserver`
  needs `task_for_pid` entitlements and Apple code signing, so it is not shipped.

### Targets (27)

| Package | Builds for |
|---|---|
| `x86_64-unknown-linux-gnu`            | Linux / glibc, x86-64 |
| `aarch64-unknown-linux-gnu`           | Linux / glibc, ARM64 |
| `riscv64-unknown-linux-gnu`           | Linux / glibc, RISC-V 64 |
| `loongarch64-unknown-linux-gnu`       | Linux / glibc 2.36+, LoongArch 64 |
| `x86_64-unknown-linux-musl`           | Linux / musl, x86-64 |
| `aarch64-unknown-linux-musl`          | Linux / musl, ARM64 |
| `riscv64-unknown-linux-musl`          | Linux / musl, RISC-V 64 |
| `loongarch64-unknown-linux-musl`      | Linux / musl, LoongArch 64 |
| `x86_64-xenolithos-linux-gnu`          | Xenolith OS, x86-64 |
| `aarch64-xenolithos-linux-gnu`         | Xenolith OS, ARM64 |
| `riscv64-xenolithos-linux-gnu`         | Xenolith OS, RISC-V 64 |
| `aarch64-unknown-linux-android`       | Android, arm64-v8a |
| `armv7a-unknown-linux-androideabi`    | Android, armeabi-v7a |
| `i686-unknown-linux-android`          | Android, x86 |
| `x86_64-unknown-linux-android`        | Android, x86-64 |
| `unknown-ndk-linux-android`           | Android, bridge sysroot for use with an installed Android NDK |
| `x86_64-apple-macosx`                 | macOS, Intel (against a real Apple SDK) |
| `aarch64-apple-macosx`                | macOS, Apple Silicon (against a real Apple SDK) |
| `x86_64-apple-macosx+open`            | macOS, Intel — Xcode-SDK-free sysroot |
| `aarch64-apple-macosx+open`           | macOS, Apple Silicon — Xcode-SDK-free sysroot |
| `aarch64-apple-ios`                   | iOS device, ARM64 |
| `aarch64-apple-ios-simulator`         | iOS Simulator, Apple Silicon |
| `x86_64-apple-ios-simulator`          | iOS Simulator, Intel |
| `x86_64-pc-windows-msvc`              | Windows, x86-64 |
| `aarch64-pc-windows-msvc`             | Windows, ARM64 |
| `wasm32-unknown-unknown`              | WebAssembly, 32-bit |
| `wasm64-unknown-unknown`              | WebAssembly, 64-bit (memory64) |

Notes:

* **`unknown-ndk-linux-android`** is a thin bridge sysroot: it ships the Xenolith
  libc shim/headers for all four ABIs but compiles through an externally
  installed Android NDK (`ndk-build` / `$NDK`), rather than the bundled clang.
  The four concrete `*-linux-android(eabi)` targets are self-contained, use the
  bundled clang and target **API level 24**.
* **Apple targets other than `+open`** require the matching Apple SDKs. On a
  macOS host they are located automatically via `xcrun`; when cross-building they
  must be supplied as `MacOSX.sdk` / `iPhoneOS.sdk` / `iPhoneSimulator.sdk`
  (Apple SDK license applies — these are **not** redistributed here).
* On iOS the Vulkan validation layer is shipped as
  `VkLayer_khronos_validation.framework` (upstream forces a framework there)
  instead of a flat `.dylib`.
* The Windows `+dll` sysroot variants (`*-pc-windows-msvc+dll`, built around
  `sprt.dll` instead of the static runtime archive) exist as build targets and
  are what the Windows host toolchain is produced from, but they are **not
  published** as packages. E2K sysroots and RTOS targets (Embox, Tau and NuttX)
  are also outside the published package set.

### What a target sysroot actually contains

| Target family | libc in the sysroot | C++ runtime bits | Vulkan runtime |
|---|---|---|---|
| `*-unknown-linux-gnu` | glibc **2.33** (riscv64: **2.35**, loongarch64: **2.36**) + Linux 5.10 LTS UAPI headers (loongarch64: 6.1 LTS) | `include_libc/c++/v1`, `libc++abi.a`, `libunwind.a` | headers only — system loader |
| `*-unknown-linux-musl` | musl **1.2.6** (pinned upstream) | same | headers only — system loader |
| `*-xenolithos-linux-gnu` | glibc **2.39** + Linux 5.10 LTS UAPI headers | same | Vulkan loader bundled for `VK_KHR_display` |
| `*-linux-android(eabi)` | bionic stubs + headers, API 24 | same | headers only — system loader |
| `*-apple-macosx`, `*-apple-ios*` | the Apple SDK's (not redistributed) | provided by the platform | **`libvulkan.dylib` + MoltenVK + validation layer** bundled |
| `*-apple-macosx+open` | apple-oss headers in `include_libc` + generated `.tbd` link stubs, `System/Library/Frameworks/` | `libc++.tbd`/`libc++abi.tbd` stubs, apple-oss headers | same as above |
| `*-pc-windows-msvc` | **none** — sprt is built from the engine sources; the sysroot supplies the Win32 import libraries (`usr/lib/import.lib`) | none — sprt provides libc++ | headers only — system loader |
| `wasm32/64-unknown-unknown` | **none** — `libsprt.a` ships prebuilt; the engine build system rebuilds sprt from source | `libc++abi.a`, `libunwind.a`, `c++` headers | n/a |

Not every target carries every bundled library. The full dependency suite —
libxml2, expat, libffi, WAMR, libbacktrace, wayland, libdrm — is a Linux-target
thing (the LoongArch targets lack WAMR). Apple targets ship libxml2, WAMR and libbacktrace but no
expat/libffi/wayland/libdrm. Android targets ship WAMR and libbacktrace.
**Windows and wasm carry the smallest set**: no libxml2, expat, libffi, WAMR or
libbacktrace. Every target's `libcurl` is the OpenSSL build
(`libcurl-openssl.a`), with HTTP/3.

Every packaged target ships `share/licenses`, and every target except the
`unknown-ndk-linux-android` bridge ships `lib/clang` — the compiler-rt resource
dir, with sanitizers where the platform supports them.

The Windows target export deliberately **drops `sprt.lib`**: consumers rebuild
the runtime from source and would otherwise link a stale copy by accident.

---

## Bundled component versions

The compiler and common third-party libraries use pinned upstream sources in
`src.mk`. Archive downloads are checked against SHA-256 pins and pinned OpenPGP
keys where configured. Git downloads are checked against commit pins. The
following tables describe the bundled components and related build-time sources.

### Compiler & toolchain
| Component | Version |
|---|---|
| LLVM / Clang / LLD / LLDB | 22.1.8 (`llvmorg-22.1.8`, with the existing platform patches) |
| libc++ / libc++abi / libunwind / compiler-rt | 22.1.8 (from LLVM) |
| GNU Make | 4.3 (not present on Windows hosts) |
| xlmake (build driver) | 1.2 |
| SIMDe | pinned `6d38a12` |
| libbacktrace | pinned `0b9b49c` |
| binutils / GCC (glibc bootstrap only, not shipped) | 2.46.0 / 15.2.0 |

### System libc sources
| Component | Version |
|---|---|
| glibc (Linux targets) | 2.33 — riscv64: 2.35, loongarch64: 2.36 |
| glibc (Xenolith OS targets) | 2.39 |
| musl | 1.2.6 (`runtime/musl-libc` submodule, `v1.2.6-62`: v1.2.6 + upstream fixes) |
| Linux UAPI headers | 5.10.258 (LTS) — loongarch64: 6.1.189 (LTS) |
| Android API level | 24 |
| macOS / iOS deployment target | 14.5 / 17.4 |

### Vulkan / shaders (Vulkan SDK 1.4.370.0)
| Component | Version |
|---|---|
| Vulkan-Headers | `vulkan-sdk-1.4.370.0` |
| Vulkan-Loader | `vulkan-sdk-1.4.370.0` |
| Vulkan-ValidationLayers | `vulkan-sdk-1.4.370.0` |
| Vulkan-Utility-Libraries | `vulkan-sdk-1.4.370.0` |
| SPIRV-Headers | `vulkan-sdk-1.4.370.0` |
| SPIRV-Tools | `vulkan-sdk-1.4.370.0` |
| glslang | `vulkan-sdk-1.4.370.0` (16.7.0) |
| Vulkan-Tools (Xenolith OS vulkaninfo) | `vulkan-sdk-1.4.370.0` |
| MoltenVK (Apple) | 1.4.2 |
| Mesa (Embox, Tau and native Linux lavapipe source builds) | 26.3.2 |

### Compression & archive
| Component | Version |
|---|---|
| zlib | 1.4 |
| bzip2 | 1.0.8 |
| xz / liblzma | 5.8.5 |
| zstd | 1.6.0 |
| brotli | 1.2.1 (+ LoongArch build fix) |

### Image
| Component | Version |
|---|---|
| libjpeg-turbo | 3.2.2 (no SIMD on LoongArch) |
| libpng | 1.6.59 |
| giflib | 6.1.3 (+ upstream fixes: CVE-2026-26740, integer overflows, `GifUnionColorMap` NULL dereference) |
| libwebp | 1.6.0 |
| libtiff | 4.7.2 (CVE-2026-12912 + CVE-2026-4775 fixed upstream) |

### Text, fonts & i18n
| Component | Version |
|---|---|
| FreeType | 2.15.0 |
| HarfBuzz | 15.2.0 |
| SheenBidi | 3.1.0 (Unicode 17.0) |
| libxml2 | 2.15.4 |
| expat | 2.11.0 |
| ICU4C (build-time only — UCD & conformance data, not shipped) | 78.3 |

### Crypto & network
| Component | Version |
|---|---|
| OpenSSL (LTS) | 3.5.10 |
| openssl-gost-engine | 3.0.5 |
| nghttp3 | 1.19.0 |
| ngtcp2 | 1.26.0 |
| libcurl | 8.24.0 (OpenSSL, with HTTP/3) |
| CA bundle | `cacert-2026-12-03.pem` + Russian Trusted CA (Root / Sub / Sub-2024) |

### Database & runtime
| Component | Version |
|---|---|
| SQLite | 3.55.0 (amalgamation 3550000) |
| WAMR (wasm-micro-runtime) | 2.4.6 |
| libffi | 3.8.3 (E2K: MCST 3.3) |

### Linux windowing / system
| Component | Version |
|---|---|
| wayland (client/cursor/egl, built) | 1.26.0 |
| wayland-protocols | 1.49 |
| plasma-wayland-protocols | 1.23.0 |
| libdrm | 2.4.134 |
| DBus / XCB / XKB / X11 | essential headers only (libraries not bundled) |

### Xenolith OS device userland
| Component | Version |
|---|---|
| BusyBox | 1.38.0 |
| Dropbear | 2025.88 |
| libxcrypt | 4.4.38 |

### Windows
| Component | Version |
|---|---|
| xwin (legacy Windows-native bootstrap only) | 0.10.0 |

> The published Windows host and target packages contain **no MSVC CRT and no
> Windows SDK**: the toolchain runs on sprt and the Win32 surface is described by
> the runtime's own `.def` files. `xwin` remains in the tree for the legacy
> Windows-native bootstrap; nothing Microsoft-licensed is redistributed.

---

## How to use

### 1. Download & verify

```sh
# Pick a host matching your machine and the target(s) you ship to:
#   host_<host-id>.tar.xz       + .sig
#   target_<target-id>.tar.xz   + .sig

# Verify the checksum manifest and the selected archive signature, then extract
gpg --verify SHA256SUMS-sdk-v0rc3.sig SHA256SUMS-sdk-v0rc3
gpg --verify host_x86_64-unknown-linux-gnu.tar.xz.sig host_x86_64-unknown-linux-gnu.tar.xz
tar xJf host_x86_64-unknown-linux-gnu.tar.xz     # unpacks into x86_64-unknown-linux-gnu/
```

The `host_` / `target_` prefix is part of the asset name only — the directory
inside the archive is the bare toolchain id, which is what the build system
looks for.

Each host package extracts to `bin/ lib/ share/ host.mk release`; each target to
`usr/ lib/ share/ target.mk release` plus `include_libc/` where the target
carries libc headers. The Xenolith OS targets also include `runtime/rootfs/`,
`target.ini` and `toolchain.cmake`.

### 2. Use with the Xenolith / Stappler build system (recommended)

Place the extracted packages where the build system looks for them:

```
<root>/toolchains/hosts/<host-id>/      # contains host.mk
<root>/toolchains/targets/<target-id>/  # contains target.mk
```

(`<root>/runtime/toolchains/...` is also searched.) Then select host and target on the
make command line — using either GNU `make` or the bundled `xlmake` (see below),
which is a drop-in replacement:

```sh
make    STAPPLER_HOST=x86_64-unknown-linux-gnu   # GNU make
xlmake  STAPPLER_HOST=x86_64-unknown-linux-gnu   # bundled driver, same makefiles
```

The build system auto-includes `hosts/$(STAPPLER_HOST)/host.mk` and
`targets/$(STAPPLER_TARGET)/target.mk`. `host.mk` exports `HOST_CC`/`HOST_CXX`/
`HOST_AR`/`HOST_GLSLANG`/`HOST_SPIRV_LINK` and host include flags; `target.mk`
exports `TARGET_SYSROOT`/`TARGET_NAME`/`TARGET_SYSTEM` and the
`--target`/`--sysroot`/`-resource-dir` flags. If `STAPPLER_TARGET` is omitted it
defaults to `STAPPLER_HOST` (native build). Use custom locations with
`STAPPLER_HOST_FILE` / `STAPPLER_TARGET_FILE`.

### 3. Use clang directly (any build system)

The toolchain is a standard clang cross-compiler: the **host** provides clang
and its own resource headers, the **target** provides the sysroot and
compiler-rt resource dir. For example, compiling on x86-64 glibc for the
x86-64 musl target:

```sh
HOST=/path/to/hosts/x86_64-unknown-linux-gnu
SYSROOT=/path/to/targets/x86_64-unknown-linux-musl

$HOST/bin/clang \
    --target=x86_64-unknown-linux-musl \
    --sysroot=$SYSROOT \
    -resource-dir $SYSROOT/lib/clang \
    -idirafter $HOST/lib/clang/22/include \
    main.c -o main
```

Swap `--target` / `--sysroot` / `-resource-dir` to retarget. Android
`*-linux-android` targets work the same way with the bundled clang; the
`unknown-ndk-linux-android` sysroot is meant to be driven through an installed
Android NDK instead.

The Windows and wasm targets are the exception: they carry no system libc, so a
plain `clang hello.c` will not link against them. They are meant to be consumed
together with the engine's `runtime` module, which builds sprt from source; the
link line names `sprt.lib` (Windows) with `/NODEFAULTLIB`, and the MSVC default
libraries must be suppressed. The wasm targets do ship a prebuilt `libsprt.a`
for consumers outside the engine build system.

### 4. `xlmake` — bundled build driver

Every host package includes **`xlmake`** (version 1.2; `xlmake.exe` on Windows)
in `bin/` — a GNU-make-compatible makefile engine and build driver. *"It's like
Ninja, but it's make."* It reads GNU-make-style makefiles and runs recipes as
child processes multiplexed through a single-threaded, non-blocking build
reactor, so no external `make` is required to build Xenolith or your own
projects.

* **Build and inspect.** The first argument selects the mode: *build* (default — resolve
  the dependency graph and run recipes) or *inspect* (`-i`/`--inspect` — print
  variables, recipes and prerequisites without running anything; also `-p`
  `--print-data-base`).
* **Watch mode.** `--watch <project-dir>` reports source changes and fingerprints
  without building.
* **Drop-in for GNU make.** It is 4.1-compatible and supports the usual flags
  (`-f`, `-C`, `-j[N]`, `-k`, `-n`, `-s`, `-B`, `-w`, …); GNU-make-oriented
  tooling such as the VSCode *Makefile Tools* extension works against it
  unmodified. It exposes `XLMAKE_VERSION` so makefiles can detect the engine.

```sh
xlmake -j8                 # build the default goal with 8 parallel recipes
xlmake -C path/to/project  # change directory first, like make -C
xlmake -i -V STAPPLER_HOST # inspect: print one variable's expanded value
```

---

## Russian CA & GOST support

`libcurl` in these toolchains ships a CA bundle that additionally includes the
Russian national CA authorities (Ministry of Digital Development Root / Sub /
Sub-2024). GOST ciphers can be loaded statically through the
`stappler_crypto` module via the bundled `openssl-gost-engine`.

## Known limitations

* **The `+open` framework headers are not complete framework headers.** They
  declare only what real code in this repository and the host projects use, with
  every constant and symbol validated against the real SDK.
* **sprt does not implement the MSVC C++ exception ABI**, so the Windows host
  toolchain is built with exceptions off; `throw` terminates.
* **The Windows host clang cannot link an ad-hoc program on its own**
  (`clang hello.c -o hello.exe` fails on `libcmt.lib`): the driver emits the MSVC
  default libraries and there is no `.cfg` in `bin/` redirecting the target to
  sprt. Builds driven by the engine's `target.mk` or a CMake toolchain file are
  unaffected.
* **The Windows and wasm targets omit libxml2, expat, libffi, WAMR and
  libbacktrace**; Android targets omit libxml2, expat and libffi; the LoongArch
  targets omit WAMR, so `stappler_wasm` is not available there.
* **The Vulkan backend does not build for wasm** (there is no Vulkan there); wasm
  applications use the WebGPU backend. The Metal backend does not build on the
  `+open` sysroots, which carry no Metal stub.
* **No target ships ICU or libidn2 any more.** Code that linked `-licuuc` or
  `-lidn2` from these toolchains must either build ICU itself
  (`make -C target-linux icu`) or move to the runtime's own Unicode API.
* **RTOS targets and Mesa drivers are source builds.** The SDK archives ship
  the Xenolith OS base rootfs and Vulkan loader. The image builder supplies
  the board-specific GPU driver.

## License

All build scripts and the distribution itself are licensed under **MIT** — no
GPL restrictions are implied on software that uses these toolchains. The bundled
DBus headers are licensed under `AFL-2.1 OR GPL-2.0`. The Microsoft Windows SDK
and Apple SDKs are subject to their respective vendor licenses and are not
redistributed here.
