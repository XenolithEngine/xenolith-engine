# Copyright (c) 2025 Stappler Team <admin@stappler.org>
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
# THE SOFTWARE.
#
# Where every third-party source comes from, and what it has to match before it
# is allowed into src/.
#
# Each dependency is a block of variables named after it plus a one-line recipe.
# The download machinery - retries, hash and signature checking, unpacking,
# atomic install - lives in common/utils/fetch.mk and fetch.sh/fetch.ps1; see the
# header of fetch.mk for the full list of variables a block may set.
#
# Three things are checked for every dependency, and any of them failing stops
# the build rather than leaving a broken tree in src/:
#
#   * the transfer succeeded - a 404 page or a truncated file no longer reaches
#     tar, which used to fail several steps later with an unrelated message;
#   * _SHA256 matches. This is the check that protects an everyday build: the
#     expected value is in our git history, not on the server we downloaded from;
#   * _SIG verifies against keys/<_KEY>.asc, for the fourteen upstreams that
#     publish a detached OpenPGP signature. That is what makes a _SHA256 pin
#     trustworthy at the one moment it is written down - when somebody bumps a
#     version - so re-pin from a host with gpg installed.
#
# Sources fetched with git are pinned by _COMMIT as well as by _TAG, because a
# tag is a mutable pointer: if upstream re-tags, the clone is refused instead of
# silently building something else. `make src-pins` re-resolves every tag to the
# commit it points at today, which is how a version bump is prepared.
#
# Where an upstream publishes neither a signature nor anything else to verify
# against, the block says so and why it is acceptable.

ifeq ($(findstring Windows,$(OS)),Windows)
SHELL = powershell.exe
endif

include $(LIBS_MAKE_ROOT)common/utils/llvm-version.mk
include $(LIBS_MAKE_ROOT)common/utils/fetch.mk

LIBS = \
	bzip2 \
	xz \
	zstd \
	libjpeg-turbo \
	libpng \
	giflib \
	libwebp \
	tiff \
	brotli \
	curl \
	freetype \
	harfbuzz \
	sheenbidi \
	sqlite \
	nghttp3 \
	ngtcp2 \
	zlib \
	openssl \
	openssl-gost-engine \
	wasm-micro-runtime \
	vulkan-headers \
	vulkan-loader \
	vulkan-validationlayers \
	vulkan-utility \
	vulkan-tools \
	moltenvk \
	spirv-headers \
	glslang \
	spirv-tools \
	icu4c \
	ffi \
	expat \
	libbacktrace \
	simde \
	llvm-project \
	libxml2 \
	wayland \
	wayland-protocols \
	plasma-wayland-protocols \
	libdrm

# Keep all Khronos repositories on the same SDK release.
VULKAN_SDK_VER := 1.4.370.0


# https://www.zlib.net/ # revised: 16 nov 2026
zlib_URL    := https://www.zlib.net/zlib-1.4.tar.gz
zlib_SHA256 := 02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584
zlib_SIG    := .asc
zlib_KEY    := zlib

$(SRC_ROOT)/zlib: | prepare
	$(call sp_fetch_tar,zlib)
	$(call sp_patch,zlib,zlib/0001-stable-static-archive-name.patch)

# https://sourceware.org/bzip2/downloads.html # revised: 25 sep 2026
bzip2_URL    := https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz
bzip2_SHA256 := ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269
bzip2_SIG    := .sig
bzip2_KEY    := bzip2

$(SRC_ROOT)/bzip2: | prepare
	$(call sp_fetch_tar,bzip2)

# https://tukaani.org/xz/#_source_packages # revised: 18 dec 2026
# Security: 5.8.4 fixes GHSA-5qpq-xqfv-j9pg (High; CVE pending at the time of the bump) -
#  an invalid memory write in the .lzma/.lz/auto/microlzma decoders when a stream is
#  re-initialised after LZMA_MEM_ERROR. Affects every liblzma from 5.0.0 through 5.8.3.
xz_URL    := https://github.com/tukaani-project/xz/releases/download/v5.8.5/xz-5.8.5.tar.xz
xz_SHA256 := 753b33d20371fc0765e202763ef7771000b255fcb0b73951cf8c2baa86be47d2
xz_SIG    := .sig
xz_KEY    := xz

$(SRC_ROOT)/xz: | prepare
	$(call sp_fetch_tar,xz)

# https://github.com/facebook/zstd/releases # revised: 18 dec 2026
zstd_URL    := https://github.com/facebook/zstd/releases/download/v1.6.0/zstd-1.6.0.tar.gz
zstd_SHA256 := 2ba599ae2a257976278e7e71e998433a387bfd18aa7b78678229fd5d84f5e9b8
zstd_SIG    := .sig
zstd_KEY    := zstd

$(SRC_ROOT)/zstd: | prepare
	$(call sp_fetch_tar,zstd)

# https://github.com/libjpeg-turbo/libjpeg-turbo/releases # revised: 18 dec 2026
libjpeg-turbo_URL    := https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/3.2.2/libjpeg-turbo-3.2.2.tar.gz
libjpeg-turbo_SHA256 := 6d47c2b56790451c118a7a5d6a905c7a0f0ca51ba7adeaf5321f576d95ed385a
libjpeg-turbo_SIG    := .sig
libjpeg-turbo_KEY    := libjpeg-turbo

$(SRC_ROOT)/libjpeg-turbo: | prepare
	$(call sp_fetch_tar,libjpeg-turbo)

# Move to github source releases; sourceforge distribution can block downloads from Russia
# https://github.com/pnggroup/libpng # revised: 16 nov 2026
libpng_REPO       := https://github.com/pnggroup/libpng.git
libpng_TAG        := v1.6.59
libpng_COMMIT     := cd952f49f95bb27154ae77dbb103032d95f6e580
libpng_DEPTH      := 1
libpng_SUBMODULES := 1

$(SRC_ROOT)/libpng: | prepare
	$(call sp_fetch_clone,libpng)

#  Move to Void Linux source archives; sourceforge distribution can block downloads from Russia
# https://sources.voidlinux.org # revised: 25 sep 2026
# On the 6.x line since 6.1.3. The 6.x API/ABI break (EGifSpew() changed signature,
#  the E_GIF_ERR values were renumbered) does not reach us: stappler_bitmap only uses
#  the decoder (DGifOpen/DGifSlurp/DGifCloseFile and the GCB helpers), whose
#  signatures are unchanged since 5.0, and the library is linked statically.
# Security: 6.1.2 carries the CVE-2026-23868 fix (double free in GifMakeSavedImage),
#  so the local backport of it is gone. The patches below are the three fixes on
#  upstream master after 6.1.3 (SourceForge giflib/code), taken verbatim:
#   0001 = 0616050, CVE-2026-26740 - heap OOB write in EGifGCBToSavedExtension;
#          still unfixed in any release;
#   0002 = 4a731ea, integer overflows in the pixel-count/dimension arithmetic of
#          dgif_lib.c, egif_lib.c and gifalloc.c (heap overflows on 32-bit targets);
#   0003 = 8abe475, NULL dereference in GifUnionColorMap (ticket #203).
#  Drop them when a release carries them.
# Both CVE-2024-45993 and CVE-2025-31344 are gif2rgb-only; common/gif.mk builds just
#  the library sources, so neither is reachable here.
# Supply chain: giflib publishes no signature anywhere, and this is a redistribution
#  mirror rather than an upstream release host, so the pinned SHA-256 is the only
#  thing tying this tarball to the one that was reviewed. It is byte-identical to
#  the SourceForge giflib-6.x/giflib-6.1.3.tar.gz (compared at the bump).
giflib_URL    := https://sources.voidlinux.org/giflib-6.1.3/giflib-6.1.3.tar.gz
giflib_SHA256 := b65b66b99f0424b93525f987386f22fc5efb9da2bfc92ad4a532249aaffbab0e

$(SRC_ROOT)/giflib: | prepare
	$(call sp_fetch_tar,giflib)
	$(call sp_patch,giflib,giflib/0001-CVE-2026-26740-egif_lib-GCE-bounds-check.patch)
	$(call sp_patch,giflib,giflib/0002-integer-overflow-and-type-safety.patch)
	$(call sp_patch,giflib,giflib/0003-GifUnionColorMap-NULL-deref-203.patch)

# https://storage.googleapis.com/downloads.webmproject.org/releases/webp/index.html # revised: 25 sep 2026
libwebp_URL    := https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-1.6.0.tar.gz
libwebp_SHA256 := e4ab7009bf0629fd11982d4c2aa83964cf244cffba7347ecd39019a9e38c4564
libwebp_SIG    := .asc
libwebp_KEY    := libwebp

$(SRC_ROOT)/libwebp: | prepare
	$(call sp_fetch_tar,libwebp)

# https://download.osgeo.org/libtiff/?C=M&O=D # revised: 25 sep 2026
# Security: 4.7.2 fixes CVE-2026-12912 (heap overflow in PixarLogDecode) and carries the
#  CVE-2026-4775 (tif_getimage signed-int overflow) fix upstream - the local backport patch
#  is no longer needed (would conflict against 4.7.2).
#  CVE-2025-61143 / CVE-2025-61144 affect only the tiffcrop/tiffdither tools (built with tiff-tools=OFF) - N/A.
tiff_URL    := https://download.osgeo.org/libtiff/tiff-4.7.2.tar.xz
tiff_SHA256 := 4996f0c4f93094719b1ca5c6279b20e588773ba8a247533e486416fb662ddb88
tiff_SIG    := .sig
tiff_KEY    := tiff

$(SRC_ROOT)/tiff: | prepare
	$(call sp_fetch_tar,tiff)

# https://github.com/google/brotli/releases # revised: 16 nov 2026
# TODO: Move to git release
# Supply chain: this is a GitHub-generated tag archive, which upstream neither signs
#  nor publishes a checksum for; the SHA-256 pin is the whole of the verification.
#  Moving to a git clone with a _COMMIT pin would be strictly better - see the TODO.
brotli_URL    := https://github.com/google/brotli/archive/refs/tags/v1.2.1.tar.gz
brotli_SHA256 := 98d35d11a78dc453aebb7d10c3748f3f73ff78c8267c0dc697b8631f67bf7e8f

$(SRC_ROOT)/brotli: | prepare
	$(call sp_fetch_tar,brotli)
	$(call sp_patch,brotli,brotli/0001-no-model-small-on-loongarch.patch)

# https://github.com/ngtcp2/nghttp3/releases # revised: 16 nov 2026
nghttp3_URL    := https://github.com/ngtcp2/nghttp3/releases/download/v1.19.0/nghttp3-1.19.0.tar.xz
nghttp3_SHA256 := 228e17f5cc3d4de7bfced9912bd09de30e7f45741cc47503cf88d3fa9209e155
nghttp3_SIG    := .asc
nghttp3_KEY    := tatsuhiro-t

$(SRC_ROOT)/nghttp3: | prepare
	$(call sp_fetch_tar,nghttp3)

# https://github.com/ngtcp2/ngtcp2/releases # revised: 16 nov 2026
ngtcp2_URL    := https://github.com/ngtcp2/ngtcp2/releases/download/v1.26.0/ngtcp2-1.26.0.tar.xz
ngtcp2_SHA256 := 7804aa0fa1c39942ba322a90805824c37231f7675b08d0c3cc4332858a7b085e
ngtcp2_SIG    := .asc
ngtcp2_KEY    := tatsuhiro-t

$(SRC_ROOT)/ngtcp2: | prepare
	$(call sp_fetch_tar,ngtcp2)

# https://curl.se/download.html # revised: 18 dec 2026
# Security: 8.23.0 fixes the October advisory, including CVE-2026-86414
#  (proxy credentials), cookie/HSTS and connection-reuse issues. CVE-2026-92392
#  requires HTTP/2; common/curl.mk disables nghttp2.
curl_URL    := https://curl.se/download/curl-8.24.0.tar.xz
curl_SHA256 := fc2186817a3966cc99567da5d7284bcd5ed0538d654a634f666ebeeeebe4b174
curl_SIG    := .asc
curl_KEY    := curl

$(SRC_ROOT)/curl: | prepare
	$(call sp_fetch_tar,curl)

# https://deac-fra.dl.sourceforge.net/project/freetype/freetype2/2.15.0/freetype-2.15.0.tar.xz # revised: 16 nov 2026
# Security: 2.15.0 includes CVE-2026-50811 (TT_Get_Var_Design bounds;
#  the local backport is retired) and CVE-2026-95512 (CID resource exhaustion).
# The URL names one SourceForge mirror rather than the redirector, which hands out
#  hosts that are unreachable from some networks. The mirror only serves bytes: the
#  signature is Werner Lemberg's, so a substituted mirror copy fails verification.
freetype_URL    := https://deac-fra.dl.sourceforge.net/project/freetype/freetype2/2.15.0/freetype-2.15.0.tar.xz
freetype_SHA256 := 93cd47eb719c325107f2d3cf087d06299e944c3b48a40b55537302304dea1dd5
freetype_SIG    := .sig
freetype_KEY    := freetype

$(SRC_ROOT)/freetype: | prepare
	$(call sp_fetch_tar,freetype)

# https://github.com/harfbuzz/harfbuzz/releases/ # revised: 18 dec 2026
# TODO: Move to git release
# Supply chain: harfbuzz release assets are unsigned; pinned by SHA-256 only.
harfbuzz_URL    := https://github.com/harfbuzz/harfbuzz/releases/download/15.2.0/harfbuzz-15.2.0.tar.xz
harfbuzz_SHA256 := e2ec49090744383cdbe7df808c1cedaafba06a97be8dc4211fe546ba585f12cb

$(SRC_ROOT)/harfbuzz: | prepare
	$(call sp_fetch_tar,harfbuzz)
	$(call sp_patch,harfbuzz,harfbuzz/0001-e2k128-allow-overriding-HB_NULL_POOL_SIZE.patch)

# https://github.com/Tehreer/SheenBidi # revised: 18 dec 2026
# Pinned to release tag v3.1.0, Apache-2.0, used bundled as the
# Unicode Bidirectional Algorithm resolver.
sheenbidi_REPO   := https://github.com/Tehreer/SheenBidi.git
sheenbidi_TAG    := v3.1.0
sheenbidi_COMMIT := ad1e91b4fc0f70480bd817931c05699837b1b7fb
sheenbidi_DEPTH  := 1

$(SRC_ROOT)/sheenbidi: | prepare
	$(call sp_fetch_clone,sheenbidi)

# https://www.sqlite.org/download.html # revised: 18 dec 2026
# Weak supply chain validation: only sha3 provided upstream, so the SHA-256 pinned
#  here is ours - computed once from a reviewed download and kept in git.
# Security: CVE-2026-50812 / CVE-2026-50813 are both in the Session Extension; common/sqlite.mk
#  compiles the amalgamation with no -D at all, so SQLITE_ENABLE_SESSION is off - N/A.
# The versioned directory inside the zip (sqlite-amalgamation-NNNNNNN) is stripped by
#  the fetcher, so the release number appears in one place only - the URL.
sqlite_URL    := https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip
sqlite_SHA256 := c3408626159420e3096ff78825648787eb92e3e1250ecbae1ea096cfeb1fd782

$(SRC_ROOT)/sqlite: | prepare
	$(call sp_fetch_zip,sqlite)

# Use 3.5 LTS until new LTS
# https://openssl-library.org/source/index.html # revised: 18 dec 2026
# OpenSSL 4.0 removed ENGINE support, which openssl-gost-engine below depends on; the
#  next LTS move needs the gost provider instead.
openssl_URL    := https://github.com/openssl/openssl/releases/download/openssl-3.5.10/openssl-3.5.10.tar.gz
openssl_SHA256 := 809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03
openssl_SIG    := .asc
openssl_KEY    := openssl

$(SRC_ROOT)/openssl: | prepare
	$(call sp_fetch_tar,openssl)
	$(call rule_cp,replacements/openssl/async_posix.c,$(SRC_ROOT)/openssl/crypto/async/arch/async_posix.c)
	$(call rule_cp,replacements/openssl/49-xwin-clang.conf,$(SRC_ROOT)/openssl/Configurations)
	$(call rule_cp,replacements/openssl/50-wasm-sprt-clang.conf,$(SRC_ROOT)/openssl/Configurations)
	$(call rule_cp,replacements/openssl/51-embox-user-sprt-clang.conf,$(SRC_ROOT)/openssl/Configurations)

# https://github.com/gost-engine/engine # revised: 18 dec 2026
openssl-gost-engine_REPO       := https://github.com/gost-engine/engine.git
openssl-gost-engine_TAG        := v3.0.5
openssl-gost-engine_COMMIT     := 09fdd535fae018815651f34af6462fc280c3002e
openssl-gost-engine_DEPTH      := 1
openssl-gost-engine_SUBMODULES := 1

$(SRC_ROOT)/openssl-gost-engine: | prepare
	$(call sp_fetch_clone,openssl-gost-engine)

# https://github.com/wasm-micro-runtime/wasm-micro-runtime # revised: 18 dec 2026
# The project moved out of bytecodealliance; the old URL only redirects.
wasm-micro-runtime_REPO       := https://github.com/wasm-micro-runtime/wasm-micro-runtime.git
wasm-micro-runtime_TAG        := WAMR-2.4.6
wasm-micro-runtime_COMMIT     := 0fa421193212b3fb45c7f59ec53662cc2851fcc7
wasm-micro-runtime_DEPTH      := 1
wasm-micro-runtime_SUBMODULES := 1

$(SRC_ROOT)/wasm-micro-runtime: | prepare
	$(call sp_fetch_clone,wasm-micro-runtime)

# The Khronos repositories below are cut from the same SDK release. Khronos does not
# sign the tags, so each one carries the commit that tag pointed at when the SDK was
# adopted; `make src-pins` re-resolves them all when VULKAN_SDK_VER moves.

# https://github.com/KhronosGroup/Vulkan-Headers # revised: 18 dec 2026
vulkan-headers_REPO       := https://github.com/KhronosGroup/Vulkan-Headers.git
vulkan-headers_TAG        := vulkan-sdk-$(VULKAN_SDK_VER)
vulkan-headers_COMMIT     := ca4ece43971296ea761ab4d80425b2bdc142db71
vulkan-headers_DEPTH      := 1
vulkan-headers_SUBMODULES := 1

$(SRC_ROOT)/vulkan-headers: | prepare
	$(call sp_fetch_clone,vulkan-headers)

# https://github.com/KhronosGroup/SPIRV-Headers # revised: 18 dec 2026
spirv-headers_REPO       := https://github.com/KhronosGroup/SPIRV-Headers.git
spirv-headers_TAG        := vulkan-sdk-$(VULKAN_SDK_VER)
spirv-headers_COMMIT     := fb1379425b16e58dcbdda7be0f8604a7f5cdce78
spirv-headers_DEPTH      := 1
spirv-headers_SUBMODULES := 1

$(SRC_ROOT)/spirv-headers: | prepare
	$(call sp_fetch_clone,spirv-headers)

# https://github.com/KhronosGroup/glslang # revised: 18 dec 2026
glslang_REPO       := https://github.com/KhronosGroup/glslang.git
glslang_TAG        := vulkan-sdk-$(VULKAN_SDK_VER)
glslang_COMMIT     := d1af4663be4afac702c852479b233a93272165b9
glslang_DEPTH      := 1
glslang_SUBMODULES := 1

$(SRC_ROOT)/glslang: | prepare
	$(call sp_fetch_clone,glslang)

# https://github.com/KhronosGroup/SPIRV-Tools # revised: 18 dec 2026
spirv-tools_REPO       := https://github.com/KhronosGroup/SPIRV-Tools.git
spirv-tools_TAG        := vulkan-sdk-$(VULKAN_SDK_VER)
spirv-tools_COMMIT     := 340b4c41f92610d914abbf3754ba2354856a580f
spirv-tools_DEPTH      := 1
spirv-tools_SUBMODULES := 1

$(SRC_ROOT)/spirv-tools: | prepare
	$(call sp_fetch_clone,spirv-tools)

# https://github.com/KhronosGroup/Vulkan-Loader # revised: 18 dec 2026
vulkan-loader_REPO       := https://github.com/KhronosGroup/Vulkan-Loader.git
vulkan-loader_TAG        := vulkan-sdk-$(VULKAN_SDK_VER)
vulkan-loader_COMMIT     := 664d675319b3b59671709f9af46563ac65a51e6b
vulkan-loader_DEPTH      := 1
vulkan-loader_SUBMODULES := 1

$(SRC_ROOT)/vulkan-loader: | prepare
	$(call sp_fetch_clone,vulkan-loader)
	$(call sp_patch,vulkan-loader,vulkan-loader/$(VULKAN_SDK_VER)-tau/0001-tau-a-unix-platform.patch)

# https://github.com/KhronosGroup/Vulkan-ValidationLayers # revised: 18 dec 2026
vulkan-validationlayers_REPO       := https://github.com/KhronosGroup/Vulkan-ValidationLayers.git
vulkan-validationlayers_TAG        := vulkan-sdk-$(VULKAN_SDK_VER)
vulkan-validationlayers_COMMIT     := 8f746234a8b4db6e0f1f2c24124b9135d7a4b81f
vulkan-validationlayers_DEPTH      := 1
vulkan-validationlayers_SUBMODULES := 1

$(SRC_ROOT)/vulkan-validationlayers: | prepare
	$(call sp_fetch_clone,vulkan-validationlayers)

# https://github.com/KhronosGroup/Vulkan-Utility-Libraries # revised: 18 dec 2026
vulkan-utility_REPO       := https://github.com/KhronosGroup/Vulkan-Utility-Libraries.git
vulkan-utility_TAG        := vulkan-sdk-$(VULKAN_SDK_VER)
vulkan-utility_COMMIT     := b4017aa3e6fed086b9147825265bd9e5616e5148
vulkan-utility_DEPTH      := 1
vulkan-utility_SUBMODULES := 1

$(SRC_ROOT)/vulkan-utility: | prepare
	$(call sp_fetch_clone,vulkan-utility)

# https://github.com/KhronosGroup/Vulkan-Tools # revised: 18 dec 2026
vulkan-tools_REPO       := https://github.com/KhronosGroup/Vulkan-Tools.git
vulkan-tools_TAG        := vulkan-sdk-$(VULKAN_SDK_VER)
vulkan-tools_COMMIT     := 3013c784b9227d953e405510c176fe6145c01da4
vulkan-tools_DEPTH      := 1
vulkan-tools_SUBMODULES := 1

$(SRC_ROOT)/vulkan-tools: | prepare
	$(call sp_fetch_clone,vulkan-tools)

# https://github.com/KhronosGroup/MoltenVK/releases # revised: 25 sep 2026
# 1.4.2 needs IOSurfaceGetID(), which the +open sysroot did not declare; the getter was
#  added to target-apple/open/sysroot/.../IOSurface.framework/Headers/IOSurfaceRef.h.
# Supply chain: a GitHub-generated tag archive, unsigned; pinned by SHA-256 only.
moltenvk_URL    := https://github.com/KhronosGroup/MoltenVK/archive/refs/tags/v1.4.2.tar.gz
moltenvk_SHA256 := 6864db532f1dbbdb621a8d0ec13f24edae318fd9269dd3dd0cdff791334bb1cb

$(SRC_ROOT)/moltenvk: | prepare
	$(call sp_fetch_tar,moltenvk)

# https://github.com/unicode-org/icu/releases # revised: 25 sep 2026
# Kept as the Unicode reference, NOT as a runtime dependency. Nothing links ICU any
#  more - the runtime does its own case mapping, collation and IDN - but this
#  checkout is what the generators and conformance suites read: the UCD under
#  source/data/unidata, the UCA and UTS-46 test files under source/test/testdata,
#  and the collation data the tables in runtime/src/unicode are generated from
#  (see tests/runtime/tools/gen_*.py and docs/design/unicode-and-idn.adoc).
#  So it stays downloaded, and the version here is the Unicode version we are
#  claiming to support: bumping it is a deliberate Unicode-support decision, and
#  the generated tables and the conformance suites have to be regenerated with it.
#  It is no longer built for any target - see target-linux/icu.mk for the
#  on-demand build if a real libicuuc is ever needed for comparison.
icu4c_URL    := https://github.com/unicode-org/icu/releases/download/release-78.3/icu4c-78.3-sources.tgz
icu4c_SHA256 := 3a2e7a47604ba702f345878308e6fefeca612ee895cf4a5f222e7955fabfe0c0
icu4c_SIG    := .asc
icu4c_KEY    := icu4c

$(SRC_ROOT)/icu4c: | prepare
	$(call sp_fetch_tar,icu4c)

# https://github.com/libffi/libffi/releases # revised: 18 dec 2026
# TODO: move to git releases
# Supply chain: libffi release assets are unsigned; pinned by SHA-256 only.
ffi_URL    := https://github.com/libffi/libffi/releases/download/v3.8.3/libffi-3.8.3.tar.gz
ffi_SHA256 := ec4eced49619165c5a18a66b00a0a501250e74eb1b0e7b6547c8beabf95a98e2

$(SRC_ROOT)/ffi: | prepare
	$(call sp_fetch_tar,ffi)

# Fork of libffi 3.3 from MCST with the e2k port (src/e2k) — upstream 3.8.0 has
# no e2k backend and its configure refuses the triplet outright. Consumed by
# ffi.mk when SP_ARCH is e2k64.
# Supply chain: unsigned release; pinned by SHA-256 only. dev.mcst.ru serves a
# Russian TCI-issued certificate, so machines without that root in the trust
# store will need to bootstrap src/ffi-e2k from the tarball manually.
ffi-e2k_URL    := https://dev.mcst.ru/downloads/2026-05-27/libffi-3.3-29.023.tar.gz
ffi-e2k_SHA256 := ee222c17d022520d40a17986b511acfe6cb67ef890e12a897a5d6f7bb4f12936

$(SRC_ROOT)/ffi-e2k: | prepare
	$(call sp_fetch_tar,ffi-e2k)

# https://github.com/libexpat/libexpat/releases # revised: 18 dec 2026
expat_URL    := https://github.com/libexpat/libexpat/releases/download/R_2_11_0/expat-2.11.0.tar.xz
expat_SHA256 := 61e7614b602201c28a189dafee78f5bceaee192bbde46a930752ff09cf5542fa
expat_SIG    := .asc
expat_KEY    := expat

$(SRC_ROOT)/expat: | prepare
	$(call sp_fetch_tar,expat)

# Use upstream - releases bound with GCC
# https://github.com/ianlancetaylor/libbacktrace.git # revised: 25 sep 2026
# Moved up from 549b81b4 (3 commits): two fixes in the built-in zstd decoder for
#  ELFCOMPRESS_ZSTD .debug_* sections (a compressed block that does not set the
#  single-segment flag, and the missing table field on an RLE sequence), plus DWARF
#  discriminator support behind a new moredata flag.
#  That last one redefines the second parameter of backtrace_create_state() from
#  "threaded" to a flag word - bit 0 is threaded, bit 1 is moredata, anything above
#  0x3 is now rejected. backtrace.h still spells the parameter "threaded" and our only
#  caller (runtime/libc_wrapper/runtime/SPRuntimeBacktrace.cpp) passes 1, i.e. bit 0,
#  so this stays source- and ABI-compatible for us.
# Then to 0b9b49cf (4 commits): moredata follow-ups - decl_lineno, and handling of
#  objects without debug info.
libbacktrace_REPO   := https://github.com/ianlancetaylor/libbacktrace.git
libbacktrace_COMMIT := 0b9b49cf4a2c9229fc052d6716e1528b2f23e91a

$(SRC_ROOT)/libbacktrace: | prepare
	$(call sp_fetch_clone,libbacktrace)

# Use upstream - releases are too old
# https://github.com/simd-everywhere/simde.git # revised: 18 dec 2026
simde_REPO   := https://github.com/simd-everywhere/simde.git
simde_COMMIT := 6d38a121f22760860d2afa8dd9a41f1c84e3f9f2

$(SRC_ROOT)/simde: | prepare
	$(call sp_fetch_clone,simde)

# The version itself lives in common/utils/llvm-version.mk (SP_LLVM_TAG / SP_LLVM_V);
# the patch directories under replacements/llvm are named after SP_LLVM_V.
# Next version will be 23.1.X when 24.1.0 will be released
# llvm-project_COMMIT belongs next to the tag rather than in llvm-version.mk: it is
#  not a version, it is the assertion that llvmorg-$(SP_LLVM_V) still points where it
#  did when the patch series below was rebased onto it. Re-resolve it with
#  `make src-pins` whenever SP_LLVM_PATCH moves.
llvm-project_REPO       := https://github.com/llvm/llvm-project.git
llvm-project_TAG        := $(SP_LLVM_TAG)
llvm-project_COMMIT     := ca7933e47d3a3451d81e72ac174dcb5aa28b59d1
llvm-project_DEPTH      := 1
llvm-project_SUBMODULES := 1

$(SRC_ROOT)/llvm-project: | prepare
	$(call sp_fetch_clone,llvm-project)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-lldb-wine/0001-Fix-incorrect-L1-inferior-memory-cache-flushing.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-lldb-wine/0002-lldb-Add-DYLD-plugin-for-debugging-Wine.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-lldb-wine/0003-lldb-Fix-Wine-preloader-name-in-POSIX-Wine-DYLD.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-lldb-wine/0004-lldb-Adapt-POSIX-Wine-DYLD-to-the-22.1-CreateBreakpoint-API.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-noulock/0001-replaced-__ulock-with-os_sync_wait_on_address.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-libunwind-wasm/0001-libunwind-tolerate-wasm-target-in-assembly.h.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-wasm64/0001-compiler-rt-int-comparison-results-on-wasm.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-no-delayload/0001-Support-disable-shell32-ole32-delay-load-no-delayimp.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-windows/0001-lldb-Defer-to-sprt-libc-in-PosixApi.h.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-windows/0002-lldb-Use-real-terminal-interface-on-sprt-libc.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-windows/0003-compiler-rt-Build-ORC-runtime-as-C-20.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-windows/0004-lit-Make-the-suites-usable-when-cross-testing-under-wine.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-windows/0005-clang-Do-not-require-clang-repl-for-the-test-suites.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-windows/0006-compiler-rt-Include-the-POSIX-locking-headers-on-a-Windows-target.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-wasm-host/0001-support-no-signals-no-crash-recovery.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-wasm-host/0002-support-no-process-control.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-wasm-host/0003-support-filesystem-gaps.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-wasm-host/0004-support-no-sockets.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-wasm-host/0005-support-memory-and-exit-codes.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-wasm-host/0006-abi-visibility-on-wasm.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-wasm-host/0007-driver-and-lockfile-no-pid.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-embox/0001-support-embox-like-wasi.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-embox/0002-orc-no-shared-memory-on-embox.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-embox/0003-host-cpu-from-id-registers-on-embox.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-embox/0004-process-handle-without-dlopen-on-embox.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-tau/0001-support-tau-like-embox.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-tau/0002-orc-no-shared-memory-on-tau.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-tau/0003-memory-map-jit-on-tau.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-tau/0004-host-cpu-from-id-registers-on-tau.patch)
	$(call sp_patch,llvm-project,llvm/$(SP_LLVM_V)-sprt-tau/0005-support-headers-tau-has-not.patch)

# https://download.gnome.org/sources/libxml2  # revised: 25 sep 2026
# Supply chain: GNOME publishes a .sha256sum next to the tarball but no signature;
#  a checksum served by the same host it guards adds nothing, so the pin below - which
#  lives in our git history - is what does the work.
# Security: 2.15.4 fixes CVE-2026-86140 (High, stack overflow in xmlSnprintfElements),
#  CVE-2026-86138/86139/86142/86143/86144, CVE-2026-76781 and CVE-2026-86137/86141.
#  Upstream support is best-effort and README advises against parsing untrusted data.
libxml2_URL    := https://download.gnome.org/sources/libxml2/2.15/libxml2-2.15.4.tar.xz
libxml2_SHA256 := 98087fd181d9070724f3fbc65c7377db03038eb92bd882374daff44940138821

$(SRC_ROOT)/libxml2: | prepare
	$(call sp_fetch_tar,libxml2)

# https://wayland.freedesktop.org/releases.html # revised: 25 sep 2026
# Pinned to whatever wayland-scanner the BUILD HOST ships, not to the newest release.
#  target-linux/wayland.mk cross-builds with -Dscanner=false and drives protocol
#  generation through the system wayland-scanner, and src/meson.build demands an exact
#  version match ("Invalid version, need 'wayland-scanner' ['X'] found 'Y'").
#  Moved to 1.26.0 once the build host did; 1.26.0 also fixes a use-after-free in
#  for_each_helper. Building wayland-scanner for the build machine first would lift
#  the coupling.
wayland_URL    := https://gitlab.freedesktop.org/wayland/wayland/-/releases/1.26.0/downloads/wayland-1.26.0.tar.xz
wayland_SHA256 := 64176eaa46e4969903e286f8e5ef8331affc17fdf03ac9b58381d2b23162b7a3

$(SRC_ROOT)/wayland: | prepare
	$(call sp_fetch_tar,wayland)

# https://wayland.freedesktop.org/releases.html # revised: 25 sep 2026
# Supply chain: as wayland above - unsigned GitLab release, SHA-256 pin only.
wayland-protocols_URL    := https://gitlab.freedesktop.org/wayland/wayland-protocols/-/releases/1.49/downloads/wayland-protocols-1.49.tar.xz
wayland-protocols_SHA256 := ec4c8f74942d6dff7ace8b4ce4764f0ef9ff618a935d974ea77edee2ad240b14

$(SRC_ROOT)/wayland-protocols: | prepare
	$(call sp_fetch_tar,wayland-protocols)

# https://github.com/KDE/plasma-wayland-protocols # revised: 25 sep 2026
plasma-wayland-protocols_REPO   := https://github.com/KDE/plasma-wayland-protocols.git
plasma-wayland-protocols_TAG    := v1.23.0
plasma-wayland-protocols_COMMIT := c5ac4db818f4a575a6ccfe0065b73ecfaba6e93e
plasma-wayland-protocols_DEPTH  := 1

$(SRC_ROOT)/plasma-wayland-protocols: | prepare
	$(call sp_fetch_clone,plasma-wayland-protocols)

# Keep the version within 2.4.x: patch_ver feeds the SONAME version
# (libdrm.so.2.<minor>.0), so moving to 2.5 would roll it backwards — see the
# note at the top of libdrm's own meson.build.
# https://dri.freedesktop.org/libdrm/ # revised: 25 sep 2026
libdrm_URL    := https://dri.freedesktop.org/libdrm/libdrm-2.4.134.tar.xz
libdrm_SHA256 := ac5e74d157830eb8bee44c6a6bf3ad49774ef0dd2a72bdad74a8f20308b52a95
libdrm_SIG    := .sig
libdrm_KEY    := libdrm

$(SRC_ROOT)/libdrm: | prepare
	$(call sp_fetch_tar,libdrm)

# Mesa, for lavapipe (llvmpipe's Vulkan driver) on the Embox target: the software
# Vulkan the flat EL1 image links in (xenolith-os docs/EMBOX-LAVAPIPE.md), on Tau
# (target-tau/vulkan.mk, a shared library of user modules), and for
# Venus, Vulkan on the host's GPU through virtio-gpu (docs/EMBOX-VENUS.md). Not in
# LIBS, so `make download` does not fetch 80 MB for every other target; the Embox
# target asks for it by name.
# https://docs.mesa3d.org/relnotes/26.3.2.html # revised: 18 dec 2026
# Supply chain: the tarball has a detached signature (.sig) by the release
#  manager's key, which is not in keys/ yet; pinned by the SHA-256 the release
#  notes publish.
mesa_URL    := https://archive.mesa3d.org/mesa-26.3.2.tar.xz
mesa_SHA256 := a517285df253e605b5f5cb3ed600c2b2d44540e32ce46aa118d244bec89b103d

$(SRC_ROOT)/mesa: | prepare
	$(call sp_fetch_tar,mesa)
	$(call sp_patch,mesa,mesa/26.3.2-embox/0001-util-embox-is-posix.patch)
	$(call sp_patch,mesa,mesa/26.3.2-embox/0002-c11-no-weak-mutexattr-on-embox.patch)
	$(call sp_patch,mesa,mesa/26.3.2-embox/0003-meson-embox-probes-through-the-libc-layer.patch)
	$(call sp_patch,mesa,mesa/26.3.2-embox/0004-lavapipe-a-static-driver-for-embox.patch)
	$(call sp_patch,mesa,mesa/26.3.2-embox/0005-no-bsd-ioccom-no-hud-signals-on-embox.patch)
	$(call sp_patch,mesa,mesa/26.3.2-embox/0006-c11-thread-stacks-of-4-mib-on-embox.patch)
	$(call sp_patch,mesa,mesa/26.3.2-embox/0007-gallivm-name-the-libcalls-for-mcjit-on-embox.patch)
	$(call sp_patch,mesa,mesa/26.3.2-embox/0008-lavapipe-heap-size-fallback-no-memory-fd-on-embox.patch)
	$(call sp_patch,mesa,mesa/26.3.2-embox/0009-wsi-vk-khr-display-over-fbdev-on-embox.patch)
	$(call sp_patch,mesa,mesa/26.3.2-embox/0010-venus-a-renderer-over-the-embox-virtio-gpu-driver.patch)
	$(call sp_patch,mesa,mesa/26.3.2-embox/0011-venus-a-static-driver-for-embox.patch)
	$(call sp_patch,mesa,mesa/26.3.2-embox/0012-venus-no-fds-no-drm-a-sw-device-for-wsi-on-embox.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0001-util-tau-is-posix.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0002-c11-no-weak-mutexattr-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0003-meson-tau-probes-through-the-libc-layer.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0004-no-bsd-ioccom-no-hud-signals-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0005-c11-thread-stacks-of-4-mib-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0006-lavapipe-no-memory-fd-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0007-gallivm-host-features-and-x18-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0009-wsi-display-over-dev-display-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0010-venus-a-renderer-over-dev-gpu-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0011-venus-no-fds-no-drm-a-sw-device-for-wsi-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0012-venus-dma-buf-and-sync-file-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0013-wsi-planes-of-dev-display2-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0014-wsi-copy-through-revocation-aware-libtau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0015-venus-retire-rings-when-the-tau-session-is-lost.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0016-broadcom-v3dv-over-dev-gpu-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0017-broadcom-tau-scanout-allocation.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0018-tau-libdrm-stand-in-shared-by-the-drivers.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0019-panfrost-panvk-over-dev-gpu-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0020-powervr-ge8300-hwrt-and-tau-bda.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0021-powervr-device-discovery-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0022-powervr-bo-and-vm-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0023-powervr-uncached-bo-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0024-powervr-compute-context-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0025-powervr-compute-fence-probe-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0026-powervr-probe-direct-and-indirect-cdm-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0027-powervr-vulkan-sync-runtime-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0028-powervr-transfer-probe-through-tau-winsys.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0029-powervr-hwrt-and-render-probe-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0030-powervr-production-device-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0031-powervr-combined-render-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0032-powervr-device-runtime-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0033-powervr-sync-diagnostics-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0034-powervr-queue-diagnostics-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0035-powervr-transfer-diagnostics-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0036-powervr-sync-create-diagnostics-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0037-powervr-transfer-path-diagnostics-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0038-powervr-custom-mapping-diagnostics-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0039-powervr-transfer-core-diagnostics-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0040-powervr-shader-compile-diagnostics-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0041-powervr-doutu-diagnostics-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0042-powervr-bo-vm-diagnostics-on-tau.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0043-powervr-tau-wsi-diagnostics.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0044-powervr-tau-wsi-init-diagnostics.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0045-powervr-tau-vtn-direct-jumps.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0046-powervr-tau-spirv-errors.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0047-powervr-tau-pipeline-errors.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0048-powervr-tau-pipeline-progress.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0049-powervr-tau-verbose-diagnostics.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0050-powervr-tau-submit-errors.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0051-powervr-tau-submit-progress.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0052-powervr-tau-allocation-progress.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0053-powervr-tau-sync-progress.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0054-tau-wsi-presentation-progress.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0055-tau-submit-timeout.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0056-powervr-tau-quiet-submit.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0057-powervr-tau-submit-bo-lifetime.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0058-powervr-tau-bo-destroy-order.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0059-powervr-tau-scanout-dmabuf.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0060-tau-wsi-first-plane-present.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0061-powervr-tau-bound-submit-references.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0062-powervr-tau-isolate-shader-scratch.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0063-tau-wsi-scope-imports-to-display-session.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0064-powervr-ge8300-terminate-clip.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0065-powervr-tau-reuse-bo-suballocations.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0066-powervr-tau-threaded-submit-and-reuse-streams.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0067-powervr-tau-advertise-dmabuf-buffer-export.patch)
	$(call sp_patch,mesa,mesa/26.3.2-tau/0068-powervr-tau-isolate-dmabuf-backing.patch)


#
# CA bundle
#
# Inject Russia Ministry of Digital Development certificates
# https://curl.se/ca # revised: 18 dec 2026
# https://www.gosuslugi.ru/crt # revised: 25 sep 2026
#
# curl.se serves a dated, immutable file, so its pin is stable until CERT_NAME
# moves. The gu-st.ru certificates sit at unversioned URLs and are replaced in
# place when they are reissued; pinning them means a reissue shows up as a loud
# SHA-256 mismatch here rather than as a silently changed trust store. When that
# happens, look at the new certificate before updating the pin.

CERT_NAME := cacert-2026-12-03.pem

cacert_URL    := https://curl.se/ca/$(CERT_NAME)
cacert_SHA256 := e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12

ru-ca-root_URL    := https://gu-st.ru/content/lending/russian_trusted_root_ca_pem.crt
ru-ca-root_SHA256 := 936a43fea6e8e525bcc0f81acd9c3d21b4fc4b9b68acea7906d698005afc6504

ru-ca-sub_URL    := https://gu-st.ru/content/lending/russian_trusted_sub_ca_pem.crt
ru-ca-sub_SHA256 := f0ae589f36774f29ef3648f7984b08d42fcce6f1ffeeb6236d773daeb2744ea6

ru-ca-sub-2024_URL    := https://gu-st.ru/content/lending/russian_trusted_sub_ca_2024_pem.crt
ru-ca-sub-2024_SHA256 := 6f9d829c8e6712444fce3624658d8788672849c5d5b7b53fd9cf7e83eac4193e

CERT_TMP := $(TMP_DIR)/cacert

ifeq ($(findstring Windows,$(OS)),Windows)
replacements/curl/cacert.pem: $(LIBS_MAKE_FILE) | prepare
	$(MKDIR) replacements/curl | Out-Null
	$(call sp_fetch_file,cacert,$(CERT_TMP)/cacert.pem)
	$(call sp_fetch_file,ru-ca-root,$(CERT_TMP)/root.crt)
	$(call sp_fetch_file,ru-ca-sub,$(CERT_TMP)/sub.crt)
	$(call sp_fetch_file,ru-ca-sub-2024,$(CERT_TMP)/sub2024.crt)
	Get-Content "$(CERT_TMP)/cacert.pem" | Set-Content "$@";
	Add-Content "$@" "`nhttps://www.gosuslugi.ru/crt - Root`n====================";
	Get-Content "$(CERT_TMP)/root.crt" | Add-Content "$@";
	Add-Content "$@" "`nhttps://www.gosuslugi.ru/crt - Sub`n====================";
	Get-Content "$(CERT_TMP)/sub.crt" | Add-Content "$@";
	Add-Content "$@" "`nhttps://www.gosuslugi.ru/crt - Sub 2024`n====================";
	Get-Content "$(CERT_TMP)/sub2024.crt" | Add-Content "$@";
	$(RM) $(CERT_TMP)
else
replacements/curl/cacert.pem: $(LIBS_MAKE_FILE) | prepare
	@$(MKDIR) replacements/curl
	$(call sp_fetch_file,cacert,$(CERT_TMP)/cacert.pem)
	$(call sp_fetch_file,ru-ca-root,$(CERT_TMP)/root.crt)
	$(call sp_fetch_file,ru-ca-sub,$(CERT_TMP)/sub.crt)
	$(call sp_fetch_file,ru-ca-sub-2024,$(CERT_TMP)/sub2024.crt)
	printf "\nhttps://www.gosuslugi.ru/crt - Root\n====================\n" > $(CERT_TMP)/root.hdr
	printf "\nhttps://www.gosuslugi.ru/crt - Sub\n====================\n" > $(CERT_TMP)/sub.hdr
	printf "\nhttps://www.gosuslugi.ru/crt - Sub 2024\n====================\n" > $(CERT_TMP)/sub2024.hdr
	cat $(CERT_TMP)/cacert.pem \
		$(CERT_TMP)/root.hdr $(CERT_TMP)/root.crt \
		$(CERT_TMP)/sub.hdr $(CERT_TMP)/sub.crt \
		$(CERT_TMP)/sub2024.hdr $(CERT_TMP)/sub2024.crt > $@
	@rm -rf $(CERT_TMP)
endif


#
# Windows SDK splatter, used by the target-windows sysroots only
#
# https://github.com/Jake-Shadle/xwin/releases
# Supply chain: a prebuilt binary. Upstream publishes a .sha256 next to it, which
#  only guards against corruption; the pin below is what makes this reproducible.
xwin_URL    := https://github.com/Jake-Shadle/xwin/releases/download/0.10.0/xwin-0.10.0-x86_64-unknown-linux-musl.tar.gz
xwin_SHA256 := d870eb4b2f390878af6da1ccd3cf321d22fcb72720984853b4be732ae597fc88

$(SRC_ROOT)/xwin: | prepare
	$(call sp_fetch_tar,xwin)

$(SRC_ROOT)/xwin/splat: $(SRC_ROOT)/xwin
	cd $(SRC_ROOT)/xwin; ./xwin --accept-license  --arch aarch64 --arch x86_64 splat
	cd $(SRC_ROOT)/xwin; ln -s .xwin-cache/splat splat


#
# Declaration sanity checks
#
# A dependency is verified by variables whose names are built from its own name,
# so a typo - zstd_SHA26, libdrm_SIG with no libdrm_KEY - would not be a syntax
# error, it would be a dependency that quietly stops being checked. These run at
# parse time, on every invocation, and turn that class of mistake into a message
# instead of a silently weakened build.

# Fetched by name but not part of LIBS: the CA bundle inputs, the Windows SDK tool,
# and Mesa for the Embox target.
SRC_EXTRA_NAMES := cacert ru-ca-root ru-ca-sub ru-ca-sub-2024 xwin mesa

SRC_ALL_NAMES := $(LIBS) $(SRC_EXTRA_NAMES)

$(foreach l,$(SRC_ALL_NAMES),$(if $($(l)_URL)$($(l)_REPO),,\
	$(error src.mk: $(l) declares neither $(l)_URL nor $(l)_REPO)))

$(foreach l,$(SRC_ALL_NAMES),$(if $($(l)_REPO),,$(if $($(l)_SHA256),,\
	$(error src.mk: $(l) is downloaded but has no $(l)_SHA256 pin))))

$(foreach l,$(SRC_ALL_NAMES),$(if $($(l)_SIG),$(if $($(l)_KEY),,\
	$(error src.mk: $(l) declares $(l)_SIG but no $(l)_KEY to verify it against))))

$(foreach l,$(SRC_ALL_NAMES),$(if $($(l)_KEY),$(if $(wildcard $(SP_KEYS_DIR)/$($(l)_KEY).asc),,\
	$(error src.mk: $(l) names key '$($(l)_KEY)' but $(SP_KEYS_DIR)/$($(l)_KEY).asc does not exist))))


#
# Maintenance helpers
#

# Everything that is fetched with git, so the two helpers below do not have to
# repeat the list. Both helpers assume a POSIX host - they are maintenance tools,
# not part of a build.
SRC_GIT_NAMES := $(sort $(foreach l,$(LIBS),$(if $($(l)_REPO),$(l))))

# An annotated tag resolves to two refs: the tag object and, under "^{}", the
# commit it points at. Prefer the peeled one; git ls-remote lists them in ref
# order rather than in the order the patterns were given, so picking the first
# line would return the tag object for some repositories and the commit for others.
sp_ls_remote = git ls-remote $($(1)_REPO) \
	$(if $($(1)_TAG),"refs/tags/$($(1)_TAG)^{}" "refs/tags/$($(1)_TAG)" "refs/heads/$($(1)_TAG)",HEAD) \
	| awk -F'\t' '$$2 ~ /\^\{\}$$/ {peeled=$$1} $$2 !~ /\^\{\}$$/ && !plain {plain=$$1} END {print (peeled ? peeled : plain)}'

# Re-resolve every pinned tag to the commit it points at today. Run this after
# changing a _TAG (or VULKAN_SDK_VER, or SP_LLVM_PATCH) and paste the output into
# the _COMMIT lines - and if a line comes back changed for a tag you did NOT touch,
# upstream re-tagged and that is worth understanding before you update the pin.
#
# The few sources that have a _COMMIT but no _TAG (libbacktrace, simde) are
# reported at their remote's HEAD, since there is no tag to resolve: for those the
# output is "what upstream is at now", not "what the pin should be".
src-pins:
	@$(foreach l,$(SRC_GIT_NAMES), \
		printf '%-32s := %s\n' '$(l)_COMMIT' "`$(call sp_ls_remote,$(l))`";)

# Show which key each signed dependency is pinned to, and the fingerprint of the
# key file actually sitting in keys/. Cross-check a fingerprint against the
# project's own site before trusting a new or rotated key - keys/README.adoc
# records where each of the current ones was confirmed.
src-keys:
	@$(foreach l,$(LIBS),$(if $($(l)_KEY),echo "$(l): keys/$($(l)_KEY).asc"; \
		gpg --batch --with-colons --import-options show-only --import "$(SP_KEYS_DIR)/$($(l)_KEY).asc" \
		2>/dev/null | awk -F: '/^fpr/{print "    "$$10; exit}';))

.PHONY: src-pins src-keys
