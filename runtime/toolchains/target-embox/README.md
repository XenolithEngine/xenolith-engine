# Upstream Embox profiles

The default target keeps the existing Embox fork ABI. An SDK assembled from
upstream Embox can set `EMBOX_UPSTREAM=1` when generating `target.mk`. That
descriptor defines `SPRT_EMBOX_UPSTREAM` for the runtime and application and
selects the native header and constant adapters. Rebuild the runtime, builtins,
libc++abi and unwinder together when the export ABI changes. The importer keys
its stamp by the export digest; the builtins cache also includes the compiler,
LLVM revision, emutls source and architecture flags.

The upstream profile requires thread-local errno, usable pthread once and TSD
destructors, joinable native threads, native stack-size validation, and the
AArch64 22-word setjmp ABI. Managed thread exit runs C++ TLS destructors before
runtime pools and emutls storage are released. A native join waits for the
kernel thread to exit before its handle is discarded. These requirements are
provided by the ELTAY SC upstream patch series in xenolith-os.

`EMBOX_NATIVE_FB=1` independently selects the native Embox fbdev layout:
`fb_var_screeninfo` contains 17 32-bit fields and `FBIO_UPDATE` completes the
staged presentation. The window validates BGR888 with a 32-bit pixel, stride and
mapping bounds. It renders into private CPU images, copies damage into the
staging mapping, and propagates update errors. This profile omits RGA and direct
scanout hooks and leaves UART input with the system console. Teardown releases
the mapping and descriptor.

An application may define the weak C callbacks
`xenolith_embox_present_observed(int status, uint64_t copy_us, uint64_t present_us)`
and `xenolith_embox_raster_observed(uint64_t elapsed_us, unsigned workers)` to
collect cumulative acceptance statistics. Timing uses the platform monotonic
clock; a millisecond native clock cannot resolve shorter copies. Raster timing
includes completion of asynchronous work. These observations do not change
presentation or error handling.

The ELTAY example uses a separate `aarch64-embox-none-elf+eltay-sc` descriptor.
Its software-only scene needs libc++/libc++abi/libunwind, compiler-rt, font and
image libraries, and `crypto_none`. QUIC is registered only with OpenSSL enabled.
It does not need Vulkan, LLVM libraries, RGA, a network stack or external assets.
The example supplies explicit UTF-8 and unavailable-operation adapters; this
profile does not claim a complete POSIX environment. Reproduction and the pinned
engine/export revisions belong to `board/embox-eltay-sc` in xenolith-os.
