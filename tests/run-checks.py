#!/usr/bin/env python3
"""The test protocol of the engine, as a program: what a change owes, and how much of it at once.

    tests/run-checks.py                  # FAST - what the working tree's diff can break
    tests/run-checks.py console          # the console harnesses alone, no window at all
    tests/run-checks.py suite window     # every headless window check
    tests/run-checks.py suite generated  # every generated file against its generator
    tests/run-checks.py full             # THE GATE: every console harness, generator check and
                                         # window check
    tests/run-checks.py --list           # print the plan and run nothing

WHY THIS EXISTS, AND WHAT IT COSTS. Measured on a 16-core Linux host on 2026-09-13, debug builds,
nothing else running:

    runtimetest 12 s, stapplertest 4 s, libctest / localetest / uilayouttest under a second
    gittest 19 s
    the 29 window checks   761 s at -j1, 226 s at -j4, 136 s at -j8 (1631 checks)

So the console harnesses are a coffee-free twenty seconds and the window suite is thirteen minutes
sequentially - which is why nobody runs it after an edit, and why a stand rots. What the tiers do is
name the middle: the checks whose subject the diff touched.

HOW A CHANGE IS MAPPED. The console harnesses go by directory (`OWES` below - the same table
`docs/agents/test-projects.md` states in prose). The window checks go by NAME: this repository names
each script after the widget it drives, so `XLUiSlider.cc` selects `slider-check.py`. The file name
is split on camel case rather than searched as a string, because a substring search answers
`text-input-check` for `XLContext.cc`. It is a heuristic and it is declared as one: a `xenolith/`
change that names no widget still gets `WINDOW_SMOKE` - five cheap scripts that between them touch
layout, style, hit-testing, the canvas and hotkeys - and a path that matches nothing at all widens
the plan to everything. `full` is what a commit is gated on regardless.

A WINDOW CHECK WITH ITS OWN BINARY. `particles-check.py` drives `examples/window/particles`,
`filesystem-explorer-check.py` drives `examples/window/fileexplorer`, `pass3d-check.py` drives
`tests/pass3d` and `basic3d-check.py` drives `examples/window/basic3d`, not `testapp`
(`WINDOW_BINARIES`): each is selected by name like the rest
(`XL2dParticleSystem.cc`, `XLUiFilesystemModel.cc`; `pass3d-check.py` through `WINDOW_ALSO`), and
also by a change under its own example (`EXAMPLE_CHECKS`), which is otherwise outside the plan. An
unbuilt example skips it the way an unbuilt harness is skipped.

PARALLELISM. Every window check starts its own `testapp` on its own unix socket (`/tmp/xl-*.sock`,
overridable through `XENOLITH_INSPECTOR_SOCK`), so two of them share nothing but the machine.
Measured: 761 s at `-j1`, 226 s at `-j4`, 136 s at `-j8`, GREEN in all three - contention costs job
time (761 s of it becomes 932 s at `-j8`) and no correctness. `-j4` is the default and `-j8` is what
the gate can be run at on an idle machine; `-j1` is what a suspicious failure is re-run at.

WHAT IS NOT HERE. `tests/window/xcb-side-check.py` drives a REAL X11 session with XTEST and takes
the keyboard focus, so it fails whenever another window holds it: run it by hand
(`XL_TEST_DISPLAY=:1 tests/window/xcb-side-check.py`) after touching XcbWindow's key handling.
`xdnd-check.py` needs a live X server too (it takes no focus): run it by hand after touching the
XDND target or XcbSupportWindow's selection reads.
`markdown-perf-check.py` MEASURES rather than checks, and cannot run at all as things stand - it
regenerates its corpus with a `gen-big-md.py` that is not in the repository. `tests/com`,
`tests/wwin`, `tests/wthread`, `tests/mtl`, `tests/auxui` and `tests/wasm` are cross-target harnesses
(Windows under wine, macOS, wasm) and belong to `docs/agents/cross-target.md`, not to an iteration
loop on Linux.

GENERATED FILES. What `utils/xlkdl` writes is committed - the ABI and API headers of the runtime,
the records of basic3d - and `xlkdl <command> --check` proves the commit is what the descriptions
generate (`GENERATED`). A `fast` run owes the check when a description, the generated files or the
tool changed; `full` runs every one. Like a harness, the tool is not built by the runner: an unbuilt
`xlkdl` skips them.

`computetest` needs a Vulkan device and is not in the `console` tier; `xenolith/core` and
`xenolith/backend/vk` owe it. On a host with no loader or no device it prints SKIP, counts 0 checks
and exits 0 - a skip is not a pass, so read the `device` line before calling the GPU path covered.

The exit status is the number of RED jobs, and every FAIL line of every harness is reprinted at the
end: a runner that reports the count and throws away which check failed is worse than no runner.
"""

import argparse
import os
import re
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def host_triple():
    """The triple of this machine, spelled the way make/utils/init-sh.mk spells it."""
    arch = os.uname().machine
    arch = {"arm64": "aarch64", "amd64": "x86_64"}.get(arch, arch)
    system = os.uname().sysname
    if system == "Darwin":
        return arch + "-apple-macosx"
    if system == "Linux":
        # The distribution's libc is the one its shell is linked to (as xenolith-cli decides).
        try:
            with open("/bin/sh", "rb") as f:
                head = f.read(4096)
            libc = "musl" if b"ld-musl-" in head else "gnu"
        except OSError:
            libc = "gnu"
        return arch + "-unknown-linux-" + libc
    return "x86_64-unknown-linux-gnu"


TARGET = os.environ.get("STAPPLER_TARGET") or host_triple()
BUILD = os.environ.get("XL_CHECK_BUILD", "debug")

# The console harnesses: (project, binary, arguments, is it in the `console` tier?).
# `tesstest` is two goldens and neither alone is the check - geometry can move without the digest
# moving and the other way round (docs/agents/test-projects.md) - so both are listed.
CLI = [
    ("tests/uigen/navigation", "uigen-navigation-check", [], True),
    ("tests/uigen/render", "uigen-render-check", [], True),
    ("tests/uigen/controls", "uigen-controls-check", [], True),
    ("tests/uigen", "uigen-parse-check", [os.path.join(ROOT, "utils/xluigen/fixtures/minimal")], True),
    ("tests/tau-wsi", "tauwsitest", [], False),
    ("tests/runtime", "runtimetest", [], True),
    ("tests/crash", "crashtest", [], True),
    ("tests/libc", "libctest", [], True),
    ("tests/libc-freestanding", "lfstest", [], True),
    ("tests/locale", "localetest", [], True),
    ("tests/uilayout", "uilayouttest", [], True),
    ("tests/basic3d", "basic3dtest", [], True),
    ("tests/stappler", "stapplertest", [], True),
    ("tests/webserver/unit", "webservertest", [], True),
    ("tests/particles", "particlestest", [], True),
    ("tests/vstore", "vstoretest", [], True),
    ("tests/flow", "flowtest", [], True),
    ("tests/tess", "tesstest", ["golden"], False),
    ("tests/tess", "tesstest", ["raster-golden"], False),
    ("tests/tess", "tesstest", ["strokes"], False),
    ("tests/sprite", "spritetest", [], True),
    ("tests/git", "gittest", [], False),
    ("tests/thirdparty", "thirdpartytest", [], False),
    ("tests/remote", "remotetest", [], False),
    ("tests/compute", "computetest", [], False),
    ("tests/wgpu", "wgpucompute", [], False),
    ("tests/flowwgpu", "flowwgpu", [], False),
]

# Arguments a harness takes only in the `full` tier: without them it runs a reduced arm sized for
# iteration, with them the complete sweeps (minutes rather than seconds).
GATE_ARGS = {
    "vstoretest": ["--full"],
    "flowtest": ["--full"],
    "lfstest": ["--full"],
}

# Files the repository commits as a generator wrote them, and the check that proves they still are:
# (name, the generator's arguments, the directories a change under which owes it). `--check` writes
# nothing, and its exit code is the number of files that are not what would be written. Every match
# counts, not the first; `full` runs them all, a `fast` run those its paths owe.
XLKDL = ("utils/xlkdl", "xlkdl")
GENERATED = [
    ("xlkdl abi sprt", ["abi", "--map", "runtime/kdl/abi/sprt.kdl", "--out", "runtime/include",
                        "--check"],
     ["runtime/kdl/abi", "runtime/include/sprt/gen", "utils/xlkdl"]),
    ("xlkdl abi apple-open", ["abi", "--map", "runtime/kdl/abi/apple-open.kdl", "--check", "--out",
                              "runtime/toolchains/target-apple/open/sysroot/include_libc"],
     ["runtime/kdl/abi", "runtime/toolchains/target-apple/open/sysroot/include_libc/__sprt_abi",
      "utils/xlkdl"]),
    ("xlkdl api", ["api", "--map", "runtime/kdl/api/sprt-api.kdl", "--root", "runtime", "--check"],
     ["runtime/kdl", "runtime/include/sprt/gen", "runtime/libc_impl/src/windows/dll/gen",
      "utils/xlkdl"]),
    ("xlkdl gpu basic3d", ["gpu", "xenolith/renderer/basic3d/glsl/basic3d.kdl", "--check"],
     ["xenolith/renderer/basic3d/glsl", "utils/xlkdl"]),
    ("xlkdl gpu basic3d-test", ["gpu", "tests/basic3d/glsl/basic3d-test.kdl", "--check"],
     ["tests/basic3d/glsl", "xenolith/renderer/basic3d/glsl", "utils/xlkdl"]),
]

# Which console harnesses a directory owes. First match wins, so the specific paths lead.
OWES = [
    ("xenolith/tools/uigen", ["uigen-parse-check", "uigen-render-check", "uigen-controls-check", "uigen-navigation-check"]),
    ("utils/xluigen", ["uigen-parse-check", "uigen-render-check", "uigen-controls-check", "uigen-navigation-check"]),
    ("tests/uigen", ["uigen-parse-check", "uigen-render-check", "uigen-controls-check", "uigen-navigation-check"]),
    ("runtime/toolchains/replacements/mesa/26.2.3-tau", ["tauwsitest"]),
    ("tests/tau-wsi", ["tauwsitest"]),
    ("stappler/webserver", ["webservertest"]),
    ("tests/webserver", ["webservertest"]),
    ("stappler/git", ["gittest"]),
    ("tests/git", ["gittest"]),
    ("stappler/tess", ["tesstest"]),
    ("stappler/vg", ["tesstest", "stapplertest"]),
    ("stappler/vstore", ["vstoretest", "flowtest"]),
    ("stappler/flow", ["flowtest"]),
    ("stappler/crash", ["crashtest"]),
    ("tests/crash", ["crashtest"]),
    ("utils/xldump", ["crashtest"]),
    ("runtime/src/crash", ["crashtest", "runtimetest", "libctest"]),
    ("runtime/include/sprt/runtime/minidump.h", ["crashtest", "runtimetest", "libctest"]),
    ("runtime/libc_freestanding", ["lfstest", "libctest", "runtimetest"]),
    ("runtime/musl-adapters", ["lfstest", "libctest", "runtimetest"]),
    ("tests/libc-freestanding", ["lfstest"]),
    ("runtime/libc_impl", ["libctest", "runtimetest"]),
    ("runtime", ["runtimetest", "libctest"]),
    ("stappler", ["stapplertest"]),
    ("xenolith/font", ["localetest", "stapplertest"]),
    ("xenolith/renderer/ui/layout", ["uilayouttest"]),
    ("xenolith/renderer/basic3d", ["basic3dtest"]),
    ("xenolith/renderer/basic2d/particle", ["particlestest"]),
    ("xenolith/renderer/basic2d/glsl", ["particlestest"]),
    ("xenolith/renderer/basic2d", ["spritetest"]),
    ("xenolith/backend/vk", ["computetest"]),
    ("xenolith/backend/webgpu", ["wgpucompute"]),
    ("stappler/flow/executors", ["flowwgpu"]),
    ("xenolith/flow/webgpu", ["flowwgpu"]),
    ("xenolith/core", ["computetest", "remotetest"]),
    ("xenolith/remote", ["remotetest"]),
    ("xenolith", []),
]

# What a `xenolith/` change gets when it names no widget: five scripts that are cheap and between
# them touch the layout, the stylesheet, hit-testing, the canvas and the hotkey registry.
# 39 s of job time, ~250 assertions.
WINDOW_SMOKE = ["style-check.py", "geometry-check.py", "scale9-check.py", "canvas-check.py",
                "hotkey-check.py"]

# Measured at -j1 (2026-09-13). ORDER ONLY - longest first, so the tail of a parallel run is not one
# 66-second script everybody else waits for. A name missing from it is scheduled as an average one.
COST = {
    "uigen-navigation-check": 1, "uigen-preview-check": 2, "window/uigen-navigation-check.py": 15,
    "uigen-parse-check": 1, "uigen-render-check": 1, "uigen-controls-check": 1,
    "uigen-cli-check": 1, "uigen-generate-check": 2, "window/uigen-render-check.py": 8,
    "window/slider-check.py": 66, "window/menu-check.py": 66, "window/inline-edit-check.py": 61,
    "window/chip-check.py": 58, "window/picker-check.py": 51, "window/scrollbar-check.py": 40,
    "window/context-menu-check.py": 36, "window/vector-check.py": 34, "window/color-check.py": 34,
    "window/table-reorder-check.py": 33, "window/select-check.py": 32,
    "window/selection-check.py": 32, "window/remote-check.py": 31, "window/text-input-check.py": 31,
    "window/number-check.py": 29, "window/tooltip-check.py": 27, "window/markdown-check.py": 25,
    "window/floating-check.py": 12,
    "window/hit-test-check.py": 20, "window/accordion-check.py": 17, "window/form-check.py": 15,
    "window/drag-check.py": 12, "window/canvas-check.py": 11, "window/text-undo-check.py": 11,
    "window/hotkey-check.py": 9, "window/style-check.py": 8, "window/geometry-check.py": 8,
    "window/panel-check.py": 4, "window/clipboard-check.py": 4, "window/scale9-check.py": 3,
    "window/render-level-check.py": 4, "window/overflow-check.py": 8,
    "window/particles-check.py": 42, "window/filesystem-explorer-check.py": 15,
    "window/remote-example-check.py": 24,
    "window/remote-window-check.py": 20, "window/virtual-window-check.py": 88,
    "window/damage-check.py": 21, "window/remote-render-check.py": 33,
    "window/wm-compositor-check.py": 100, "window/remote-cache-check.py": 162,
    "window/remote-multi-check.py": 30, "remotetest": 3,
    "window/frame-request-check.py": 34, "window/label-bounds-check.py": 27,
    "window/pass3d-check.py": 12, "window/basic3d-check.py": 10,
    "gittest": 19, "computetest": 6, "wgpucompute": 2, "flowwgpu": 8, "runtimetest": 12, "stapplertest": 4, "libctest": 1, "lfstest": 7, "lfstest --full": 80, "localetest": 1,
    "uilayouttest": 1, "basic3dtest": 1, "particlestest": 1, "vstoretest": 5, "vstoretest --full": 200,
    "spritetest": 8,
    "flowtest": 13, "flowtest --full": 36,
    "xlkdl abi sprt": 12, "xlkdl abi apple-open": 1, "xlkdl api": 2, "xlkdl gpu basic3d": 1,
    "xlkdl gpu basic3d-test": 1,
}

# Window checks with a dedicated binary: (project, binary, optional output directory). The runner
# passes the binary as the script's argument and skips the script when it is not built.
WINDOW_BINARIES = {
    "uigen-navigation-check.py": ("tests/window", "testapp", "stappler-build-navigation"),
    "particles-check.py": ("examples/window/particles", "particles"),
    "filesystem-explorer-check.py": ("examples/window/fileexplorer", "fileexplorer"),
    "wm-compositor-check.py": ("examples/os/server", "wmserver"),
    "pass3d-check.py": ("tests/pass3d", "pass3d"),
    "basic3d-check.py": ("examples/window/basic3d", "basic3d"),
}

# `examples/` is outside the plan, except the examples a window check drives
EXAMPLE_CHECKS = [
    ("examples/window/particles", ["particles-check.py"]),
    ("examples/window/fileexplorer", ["filesystem-explorer-check.py"]),
    ("examples/window/dndtree", ["remote-example-check.py"]),
    ("examples/window/form", ["remote-example-check.py"]),
    ("examples/window/dock", ["remote-example-check.py"]),
    ("examples/os/server", ["wm-compositor-check.py"]),
    ("examples/os/shell", ["wm-compositor-check.py"]),
    ("examples/os/shade", ["wm-compositor-check.py"]),
    ("examples/os/common", ["wm-compositor-check.py"]),
    ("tests/pass3d", ["pass3d-check.py"]),
    ("examples/window/basic3d", ["basic3d-check.py"]),
]

# Clients a window check's server launches itself. They run without --headless, and a server that
# died leaves them behind holding its session.
CLIENT_BINARIES = [
    ("examples/os/shell", "wmshell"),
    ("examples/os/shade", "wmshade"),
]

# Scripts that are not checks, or cannot be part of an automated run - see the docstring.
NOT_CHECKS = {"markdown-perf-check.py"}
MANUAL = {"xcb-side-check.py", "xdnd-check.py"}


def window_scripts():
    d = os.path.join(ROOT, "tests/window")
    return sorted(f for f in os.listdir(d)
                  if f.endswith("-check.py") and f not in NOT_CHECKS and f not in MANUAL)


def binary(proj, name, output="stappler-build"):
    return os.path.join(ROOT, proj, output, TARGET, BUILD, "cc", name)


def changed_paths(rev=None):
    if rev:
        out = subprocess.run(["git", "diff", "--name-only", rev], cwd=ROOT,
                             capture_output=True, text=True).stdout.splitlines()
        return [l.strip() for l in out if l.strip()]
    out = subprocess.run(["git", "status", "--porcelain=1"], cwd=ROOT,
                         capture_output=True, text=True).stdout.splitlines()
    return [l[3:].strip().split(" -> ")[-1] for l in out if l.strip()]


# Files a name can not lead to: the wire of a remote client's frame is written in a 2d command list
# and a frame request proxy, and read against a client's frame data cache. (stem, scripts)
WINDOW_ALSO = [
    ("UiNavigationHost", ["uigen-navigation-check.py"]),
    ("UiGenerated", ["uigen-render-check.py", "uigen-navigation-check.py"]),
    ("UiSourceStyle", ["uigen-render-check.py", "style-check.py"]),
    ("XL2dCommandList", ["remote-cache-check.py", "remote-render-check.py"]),
    ("XLCoreFrameRequestProxy", ["remote-cache-check.py"]),
    ("XLClientAppThread", ["remote-cache-check.py", "remote-check.py"]),
    # the load/store ops of an attachment shared by passes, and the 2d pass loading a 3d one's output
    ("XLCoreQueue", ["pass3d-check.py"]),
    ("XL2dVkShadowPass", ["pass3d-check.py"]),
    # the rasterization state of a material, and the Vulkan pipeline that applies it
    ("XLCorePipelineInfo", ["pass3d-check.py"]),
    ("XLVkPipeline", ["pass3d-check.py"]),
    # the 3d layer: its camera, meshes, frame context, view and pass
    ("XL3d", ["basic3d-check.py"]),
]


def select_window(paths):
    """Window checks whose NAME matches a changed file's name - the declared heuristic.

    A file name is split on camel case rather than searched as a string: a substring search answers
    `text-input-check.py` for `XLContext.cc` ("context" contains "text"), and a plan with four wrong
    scripts in it is one nobody reads. Tokens match by PREFIX either way, so `inline-edit` still
    catches `XLUiInlineEditor`; a two-word name also matches the joined form, because the source is
    `XLUiContextMenu.cc` and not `XLUiContext_Menu.cc`."""
    tokens, joined = set(), []
    for p in paths:
        stem = os.path.splitext(os.path.basename(p))[0]
        tokens |= {t.lower() for t in re.findall(r"[A-Z]+(?![a-z])|[A-Z][a-z]+|[a-z]+|\d+", stem)}
        joined.append(stem.lower())
    out = []
    for s in window_scripts():
        subject = s[:-len("-check.py")]
        parts = [p for p in subject.split("-") if len(p) > 3]
        if subject.replace("-", "") in " ".join(joined):
            out.append(s)
        elif any(t.startswith(p) or p.startswith(t) for p in parts for t in tokens if len(t) > 3):
            out.append(s)
    for stem, scripts in WINDOW_ALSO:
        if any(os.path.basename(p).startswith(stem) for p in paths):
            out += [s for s in scripts if s not in out]
    return out


class Job:
    def __init__(self, name, argv, cwd=ROOT, timeout=1800, requires=None, required=False, env=None):
        self.name, self.argv, self.cwd, self.timeout = name, argv, cwd, timeout
        # the binary the job cannot run without: the harness itself, or a window check's own app
        self.requires = requires if requires else (None if argv[0] == sys.executable else argv[0])
        self.required = required
        self.env = env
        self.cost = COST.get(name, 10)
        self.secs, self.rc, self.checks, self.fails = 0.0, None, None, []

    def run(self):
        t0 = time.time()
        try:
            p = subprocess.run(self.argv, cwd=self.cwd, capture_output=True, text=True,
                               errors="replace", timeout=self.timeout, env=self.env)
            self.rc, text = p.returncode, p.stdout + p.stderr
        except OSError as error:
            self.rc, text = 1, f"FAIL {error}"
        except subprocess.TimeoutExpired:
            self.rc, text = -9, f"TIMEOUT after {self.timeout}s"
        self.secs = time.time() - t0
        for m in re.finditer(r"(\d+) checks?, (\d+) failures?", text):
            self.checks = int(m.group(1))
        if self.checks is None:  # studiotest and the console harnesses count by `[ OK ]` line
            n = text.count("[ OK ]")
            self.checks = n or None
        # a generator check says which file is stale, and nothing else
        fail = r"\bFAIL\b|\[ FAIL|Traceback|SystemExit|TIMEOUT|: not what .* generates$"
        self.fails = [l.rstrip() for l in text.splitlines() if re.search(fail, l)][:20]
        if self.rc != 0 and "Traceback (most recent call last):" in text:
            self.fails = [line.rstrip() for line in text.splitlines()[-30:]]
        if self.rc != 0 and not self.fails:
            # A job can fail without a line that says FAIL - a harness that exits on a signal, a
            # script that raises where nothing prints. The tail is then the only evidence there is.
            self.fails = ["(no FAIL line - the last lines of the output:)"] + \
                         [l.rstrip() for l in text.splitlines()[-15:]]
        tally = "" if self.checks is None else f"{self.checks:>5} checks"
        print(f"  {'ok  ' if self.rc == 0 else 'RED '} {self.name:<40} {self.secs:6.1f}s {tally}",
              flush=True)
        return self


def webserver_supported():
    return re.search(r"-(?:unknown-linux-(?:gnu|musl)|apple-macosx)(?:\+[^ ]+)?$", TARGET) is not None


def cli_jobs(names=None, console_only=False, gate=False, include_webserver=True):
    jobs = []
    include_webserver = include_webserver and webserver_supported()
    for proj, name, args, in_console in CLI:
        if name == "webservertest" and not include_webserver:
            continue
        if console_only and not in_console:
            continue
        if names is not None and name not in names:
            continue
        if gate:
            args = args + GATE_ARGS.get(name, [])
        label = name + (" " + " ".join(args) if args else "")
        executable = binary(proj, name)
        cwd = os.path.join(ROOT, proj)
        if name == "gittest":
            if "-apple-macosx" in TARGET and not os.path.exists(executable):
                executable += ".app/Contents/MacOS/gittest"
            jobs.append(Job(label, [sys.executable, os.path.join(cwd, "local_check.py"), executable],
                            cwd=cwd, requires=executable, timeout=300))
        else:
            jobs.append(Job(label, [executable] + args, cwd=cwd, required=name == "webservertest",
                            timeout=180 if name == "webservertest" else 1800))
        if name == "crashtest" and sys.platform == "linux" and TARGET.endswith("-linux-gnu"):
            jobs.append(Job("crashtest/capture",
                            [sys.executable, os.path.join(cwd, "check-capture.py"), executable],
                            cwd=cwd, requires=executable, timeout=90))
            tool = binary("utils/xldump", "xldump")
            jobs.append(Job("crashtest/full",
                            [sys.executable, os.path.join(cwd, "check-full.py"), executable, tool],
                            cwd=cwd, requires=tool, timeout=120))
    if names is None or any(name in names for name in ("uigen-parse-check", "uigen-render-check", "uigen-controls-check", "uigen-navigation-check")):
        tool = binary("utils/xluigen", "xluigen")
        jobs.append(Job("uigen-cli-check", [sys.executable, os.path.join(ROOT, "tests/uigen/cli-check.py"), tool], requires=tool))
        jobs.append(Job("uigen-generate-check", [sys.executable, os.path.join(ROOT, "tests/uigen/generate-check.py"), tool], requires=tool))
        jobs.append(Job("uigen-preview-check", [sys.executable, os.path.join(ROOT, "tests/uigen/preview-check.py"), tool], requires=tool))
    if include_webserver and not console_only and (names is None or "webservertest" in names):
        host = binary("tests/webserver/host", "webserver-host")
        jobs.append(Job("webserver-functional", [sys.executable,
                        os.path.join(ROOT, "tests/webserver/functional.py"), host],
                        requires=host, required=True))
    return jobs


def resource_jobs():
    host = binary("tests/webserver/host", "webserver-host")
    python = os.environ.get("WS_TLS_PYTHON", os.path.join(
        ROOT, "tests/webserver/stappler-build/tls-venv/bin/python"))
    return [Job("webserver-resource", [python,
                os.path.join(ROOT, "tests/webserver/resource_check.py"), host],
                requires=host, required=True, timeout=120)]


def db_jobs():
    host = binary("tests/webserver/host", "webserver-host")
    return [Job("webserver-db", [sys.executable, os.path.join(ROOT, "tests/webserver/db_check.py"), host],
                requires=host, required=True, timeout=120)]


def auth_jobs():
    host = binary("tests/webserver/host", "webserver-host")
    python = os.environ.get("WS_TLS_PYTHON", os.path.join(
        ROOT, "tests/webserver/stappler-build/tls-venv/bin/python"))
    return [Job("webserver-auth", [python, os.path.join(ROOT, "tests/webserver/auth_check.py"), host],
                requires=python if not os.path.exists(python) else host, required=True, timeout=120)]


def tls_jobs():
    host = binary("tests/webserver/host", "webserver-host")
    python = os.environ.get("WS_TLS_PYTHON", os.path.join(
        ROOT, "tests/webserver/stappler-build/tls-venv/bin/python"))
    return [Job("webserver-tls", [python, os.path.join(ROOT, "tests/webserver/tls_check.py"), host],
                requires=python if not os.path.exists(python) else host, required=True, timeout=120)]


def quic_jobs():
    probe = binary("tests/webserver/quic", "quic-probe")
    python = os.environ.get("WS_QUIC_PYTHON", os.path.join(
        ROOT, "tests/webserver/stappler-build/h3-venv/bin/python"))
    # Missing interpreter and missing probe must both produce an explicit failure.
    host = binary("tests/webserver/host", "webserver-host")
    required = next((path for path in (python, probe, host) if not os.path.exists(path)), probe)
    return [Job("webserver-quic", [python, os.path.join(ROOT, "tests/webserver/quic_check.py"),
                probe, "--host", host], requires=required, required=True, timeout=120)]


def sdk_curl():
    curl = binary("tests/thirdparty", "thirdpartytest")
    if "-apple-macosx" in TARGET and not os.path.exists(curl):
        curl += ".app/Contents/MacOS/thirdpartytest"
    return curl


def h3_jobs():
    host = binary("tests/webserver/host", "webserver-host")
    curl = sdk_curl()
    python = os.environ.get("WS_QUIC_PYTHON", os.path.join(
        ROOT, "tests/webserver/stappler-build/h3-venv/bin/python"))
    required = next((path for path in (python, host, curl) if not os.path.exists(path)), host)
    return [Job("webserver-h3", [python, os.path.join(ROOT, "tests/webserver/h3_check.py"),
                host, "--curl", curl], requires=required, required=True, timeout=160)]


def embedded_webserver_jobs():
    example = binary("examples/window/webserver", "webserver-example")
    return [Job("webserver-embedded", [sys.executable,
                os.path.join(ROOT, "tests/webserver/embedded_check.py"), example],
                requires=example, required=True, timeout=120)]


def webserver_matrix(full, extra=()):
    if not webserver_supported():
        return []
    mac = "-apple-macosx" in TARGET
    supported = ("kqueue", "runloop") if mac else ("epoll", "uring")
    forced = os.environ.get("WS_TEST_BACKEND")
    backends = (forced,) if forced else supported if full else supported[:1]
    if any(backend not in supported for backend in backends):
        sys.exit(f"webserver: invalid backend {forced!r} for {TARGET}")
    jobs = []
    host = binary("tests/webserver/host", "webserver-host")
    unit = binary("tests/webserver/unit", "webservertest")
    probe = binary("tests/webserver/quic", "quic-probe")
    example = binary("examples/window/webserver", "webserver-example")
    h3_python = os.environ.get("WS_QUIC_PYTHON", os.path.join(
        ROOT, "tests/webserver/stappler-build/h3-venv/bin/python"))
    tls_python = os.environ.get("WS_TLS_PYTHON", os.path.join(
        ROOT, "tests/webserver/stappler-build/tls-venv/bin/python"))
    for backend in backends:
        env = dict(os.environ, WS_TEST_BACKEND=backend)
        if TARGET.split("+", 1)[0] != host_triple():
            jobs.append(Job(f"webserver-preflight/{backend}", [sys.executable, "-c",
                f"raise SystemExit('FAIL native execution required for {TARGET}')"]))
            continue
        preflight = Job("webserver-preflight", [h3_python,
            os.path.join(ROOT, "tests/webserver/preflight.py"), host, unit, probe, sdk_curl(),
            example, tls_python], required=True, timeout=60)
        smoke = Job("webserver-smoke", [h3_python,
            os.path.join(ROOT, "tests/webserver/smoke_check.py"), host, sdk_curl()],
            required=True, timeout=100)
        selected = [preflight, smoke] + cli_jobs(names={"webservertest"}, console_only=not full)
        if full:
            selected += tls_jobs() + db_jobs() + auth_jobs() + resource_jobs() + quic_jobs() + h3_jobs()
        else:
            selected += [job for group in extra for job in group()]
        for job in dedup(selected):
            job.name += "/" + backend
            job.env = env
            jobs.append(job)
    if full:
        jobs += embedded_webserver_jobs()
    return jobs


def generated_jobs(paths=None):
    """The generator checks, all of them or those a change under `paths` owes."""
    return [Job(name, [binary(*XLKDL)] + args) for name, args, owners in GENERATED
            if paths is None or any(p.startswith(o + "/") for p in paths for o in owners)]


def window_jobs(scripts):
    jobs = []
    for s in scripts:
        argv = [sys.executable, os.path.join(ROOT, "tests/window", s)]
        requires = None
        if s in WINDOW_BINARIES:
            requires = binary(*WINDOW_BINARIES[s])
            argv.append(requires)
        jobs.append(Job("window/" + s, argv, requires=requires))
    return jobs


def dedup(jobs):
    seen, out = set(), []
    for j in jobs:
        if j.name not in seen:
            seen.add(j.name)
            out.append(j)
    return out


def plan(args):
    if args.tier == "console":
        return cli_jobs(console_only=True), "the console harnesses, no window"
    if args.tier == "full":
        return (cli_jobs(gate=True, include_webserver=False) + webserver_matrix(True) + generated_jobs() + window_jobs(window_scripts()),
                "the gate")
    if args.tier == "suite":
        jobs = []
        for n in args.names:
            if n in ("window", "gui"):
                jobs += window_jobs(window_scripts())
            elif n in ("cli", "console"):
                jobs += cli_jobs()
            elif n == "webserver-resource":
                jobs += resource_jobs()
            elif n == "webserver-db":
                jobs += db_jobs()
            elif n == "webserver-auth":
                jobs += auth_jobs()
            elif n == "webserver-tls":
                jobs += tls_jobs()
            elif n == "webserver-quic":
                jobs += quic_jobs()
            elif n == "webserver-h3":
                jobs += h3_jobs()
            elif n == "webserver-embedded":
                jobs += embedded_webserver_jobs()
            elif n == "webserver":
                jobs += webserver_matrix(True)
            elif n in ("generated", "xlkdl"):
                jobs += generated_jobs()
            else:
                jobs += cli_jobs(names={n, n + "test"})
        if not jobs:
            sys.exit("suite: name `window`, `cli`, `generated`, or a harness (runtime, libc, "
                     "stappler, tess, ...)")
        return dedup(jobs), " ".join(args.names)

    all_paths = changed_paths(args.since)
    examples = sorted({s for prefix, names in EXAMPLE_CHECKS for s in names
                       if any(p.startswith(prefix + "/") for p in all_paths)})
    # an example's generated files are owed their check like the engine's
    generated = generated_jobs(all_paths)
    def touches(prefixes):
        return any(path.startswith(prefixes) for path in all_paths)

    embedded_changed = touches(("xenolith/application/webserver/", "examples/window/webserver/",
                               "tests/webserver/embedded_check.py"))
    data_changed = touches(("stappler/db/", "stappler/sql/", "runtime/toolchains/common/sqlite",
                            "tests/webserver/db_check", "tests/webserver/auth_check",
                            "tests/webserver/resource_check"))
    transport_changed = touches(("runtime/src/dispatch/", "runtime/include/sprt/runtime/dispatch/",
        "runtime/toolchains/common/ngtcp2", "runtime/toolchains/common/nghttp3",
        "runtime/toolchains/common/curl", "runtime/toolchains/common/brotli",
        "runtime/toolchains/target-linux/openssl", "runtime/toolchains/target-apple/openssl",
        "runtime/toolchains/src.mk", "tests/thirdparty/lib/curl"))
    if webserver_supported() and (embedded_changed or data_changed or transport_changed
            or touches(("stappler/webserver/", "tests/webserver/", "tests/run-checks.py"))):
        extra = []
        if data_changed:
            extra += [db_jobs, auth_jobs, resource_jobs]
        if transport_changed or touches(("tests/webserver/quic", "tests/webserver/h3_check",
                "tests/webserver/tls_check", "tests/webserver/requirements-")):
            extra += [tls_jobs, quic_jobs, h3_jobs]
        generated += webserver_matrix(False, extra)
        if embedded_changed:
            generated += embedded_webserver_jobs()
    paths = [p for p in all_paths
             if not p.startswith(("docs/", "examples/")) and not p.endswith(".md")]
    if not paths:
        if examples:
            return (dedup(cli_jobs(console_only=True) + generated + window_jobs(examples)),
                    f"only examples changed - the console harnesses and {', '.join(examples)}")
        return dedup(cli_jobs(console_only=True, include_webserver=False) + generated), "the console harnesses and affected checks"
    owed, wide = set(), None
    for p in paths:
        for prefix, names in OWES:
            if p == prefix or p.startswith(prefix + "/"):
                owed |= set(names)
                break
        else:
            if not p.startswith(("tests/", "make/", "toolchains/", "utils/")):
                wide = p
    if wide:
        return (dedup(cli_jobs(include_webserver=False) + generated_jobs() + generated + window_jobs(window_scripts())),
                f"{wide} maps to nothing - running everything")
    scripts = select_window(paths)
    if not scripts and any(p.startswith("xenolith/") for p in paths):
        scripts = WINDOW_SMOKE
    scripts = scripts + [s for s in examples if s not in scripts]
    jobs = dedup(cli_jobs(console_only=True, include_webserver=False) + cli_jobs(names=owed, include_webserver=False) + generated
                 + window_jobs(scripts))
    return jobs, f"{len(paths)} changed paths -> {len(jobs)} jobs"


def stale(kill):
    out = subprocess.run(["ps", "-eo", "pid,args"], capture_output=True, text=True).stdout
    # This checkout's binaries only, by full path: another checkout on the same machine runs its own
    # checks, and a bare "cc/testapp" would kill them in the middle.
    apps = [binary("tests/window", "testapp")] + \
        [binary(*item) for item in WINDOW_BINARIES.values()]
    clients = [binary(proj, name) for proj, name in CLIENT_BINARIES]
    found = [l for l in out.splitlines() if ("--headless" in l and any(a in l for a in apps))
             or any(c in l for c in clients)]
    if kill:
        for l in found:
            try:
                os.kill(int(l.split()[0]), 9)
            except (ValueError, ProcessLookupError, PermissionError):
                pass
    return found


def main():
    # Line-buffered, so the runner's own lines and a subprocess's (`make`, under --build) interleave
    # in the order they happened rather than in the order the pipe flushed them.
    sys.stdout.reconfigure(line_buffering=True)
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("tier", nargs="?", default="fast", choices=["fast", "console", "suite", "full"])
    ap.add_argument("names", nargs="*",
                    help="for `suite`: window, cli, generated, or a harness name")
    ap.add_argument("-j", "--jobs", type=int, default=int(os.environ.get("XL_CHECK_JOBS", 4)))
    ap.add_argument("--since", metavar="REV", help="select from `git diff REV`, not the working tree")
    ap.add_argument("--only", action="append", default=[], metavar="TEXT",
                    help="keep only the jobs whose name contains TEXT")
    ap.add_argument("--list", action="store_true", help="print the plan and run nothing")
    ap.add_argument("--keep-stale", action="store_true", help="do not kill leftover testapps")
    args = ap.parse_args()

    jobs, note = plan(args)
    if args.only:
        selected = [j for j in jobs if any(o in j.name for o in args.only)]
        backends = {j.name.rsplit("/", 1)[1] for j in selected
                    if "/" in j.name and j.name.startswith(("webserver-", "webservertest/"))}
        keep_native_error = not selected and any(
            "webserver" in name or name in ("preflight", "smoke") for name in args.only)
        jobs = [j for j in jobs if j in selected or (
            j.name.startswith("webserver-preflight/")
            and (keep_native_error or j.name.rsplit("/", 1)[1] in backends))]
    print(f"* {note}")
    if args.list:
        for j in sorted(jobs, key=lambda j: -j.cost):
            print(f"  {j.name:<40} ~{j.cost}s")
        print(f"  ({len(jobs)} jobs, ~{sum(j.cost for j in jobs)}s of work)")
        return 0

    missing = [j for j in jobs if j.requires and not os.path.exists(j.requires)]
    mandatory = [j for j in missing if j.required]
    for j in mandatory:
        print(f"RED required binary not built: {j.name} ({os.path.relpath(j.requires, ROOT)})")
    if mandatory:
        return len(mandatory)
    for j in missing:
        print(f"! not built, skipped: {j.name} ({os.path.relpath(j.requires, ROOT)})")
    jobs = [j for j in jobs if j not in missing]
    if not jobs:
        print("nothing to run")
        return 0

    if not args.keep_stale:
        left = stale(kill=True)
        if left:
            print(f"* killed {len(left)} leftover testapp(s)")

    print(f"* {len(jobs)} jobs, -j{args.jobs}")
    t0 = time.time()
    preflight = [j for j in jobs if j.name.startswith("webserver-preflight/")]
    for job in preflight:
        job.run()
    blocked = {j.name.rsplit("/", 1)[1] for j in preflight if j.rc}
    runnable = [j for j in jobs if j not in preflight and not (
        j.name.rsplit("/", 1)[-1] in blocked and j.name.startswith(("webserver-", "webservertest/")))]
    jobs = preflight + runnable
    with ThreadPoolExecutor(max_workers=max(1, args.jobs)) as ex:
        list(ex.map(lambda j: j.run(), sorted(runnable, key=lambda j: -j.cost)))
    wall = time.time() - t0

    red = [j for j in jobs if j.rc != 0]
    print(f"\n{len(jobs)} jobs, {sum(j.checks or 0 for j in jobs)} checks, {len(red)} red, "
          f"{wall:.1f}s wall, {sum(j.secs for j in jobs):.1f}s of job time")
    for j in red:
        print(f"\nRED {j.name} (exit {j.rc})")
        for l in j.fails:
            print("    " + l)
    left = stale(kill=False)
    if left:
        print(f"\n! {len(left)} testapp process(es) still alive - a script died before `quit`")
    if red:
        tier = " ".join([args.tier] + args.names)
        only = red[0].name.split("/")[-1]
        print("\nRe-run a red job alone before believing it:  tests/run-checks.py "
              f"{tier} --only {repr(only) if ' ' in only else only} -j1")
    return len(red)


if __name__ == "__main__":
    sys.exit(main())
