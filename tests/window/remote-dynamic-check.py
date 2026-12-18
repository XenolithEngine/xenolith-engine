#!/usr/bin/env python3
"""Dynamic image pixels, stable handles, bounded uploads and hostile session ownership."""
import importlib.util
import os
from pathlib import Path
import secrets
import sys
import time

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("resource", HERE / "remote-resource-check.py")
res = importlib.util.module_from_spec(spec)
spec.loader.exec_module(res)
rr, rc = res.rr, res.rc


def wait(server, client, predicate, timeout=120):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        server.ok("frame", count=1)
        state = client.invoke("resource-upload.state", settle=0) or {}
        if not state.get("busy") and predicate(state):
            return state
        time.sleep(0.02)
    raise AssertionError(f"dynamic image completion timed out: {state}")


def raw(server, client, **args):
    assert client.invoke("resource-upload.raw", settle=0, **args), "request was not queued"
    return wait(server, client, lambda s: "error" in s.get("reply", {}))["reply"]


def picture(server, window, expected):
    deadline = time.monotonic() + 120
    while time.monotonic() < deadline:
        server.ok("frame", count=1)
        image = res.patch(rr.decode(server, window=window))
        if image == expected:
            return True
        time.sleep(0.03)
    return False


def run(binary, gapi):
    prefix = f"/tmp/xl-dynamic-{os.getpid()}-{gapi}"
    share, token = "shm:" + prefix + ".shm", secrets.token_hex(16)
    procs, inspectors = [], []
    env = {"XL_RESOURCE_UPLOAD_TEST": "1", "XL_DYNAMIC_IMAGE_TEST": "1",
           "XL_RETRO_RAW_UPDATE": "1", "XL_RETRO_RAW_TRACE": "1",
           "XL_HIDE_FPS": "1", "XL_FLAT_QUEUE": "1"}
    os.environ.update(XL_REMOTE_CLIENT_WINDOWS="1", XL_REMOTE_VIRTUAL_WINDOWS="1",
                      XL_REMOTE_SHARE_PRIMARY="0", XL_REMOTE_MAX_CLIENTS="2")
    try:
        server = rc.start_server(binary, prefix + ".sock", share, token, gapi=gapi,
                                 keep_running=True, extra_env={"XL_FLAT_QUEUE": "1"})
        procs.append(server)
        s = rc.Session(prefix + ".sock", timeout=120)
        inspectors.append(s)
        clients, names, images, ids = [], [], [], []
        for variant in range(2):
            before = {w["id"] for w in (s.ok("windows") or {}).get("windows", [])}
            csock = prefix + f"-client{variant}.sock"
            client = rr.spawn_testapp_client(binary, share, token, csock,
                                             dict(env, **({"XL_UPLOAD_VARIANT": "1"} if variant else {"XL_DYNAMIC_DEFAULT_VIEW": "1"})))
            procs.append(client)
            c = rr.open_inspector(csock, timeout=120)
            assert c, "client inspector unavailable"
            inspectors.append(c)
            clients.append(c)
            state = wait(s, c, lambda st: st.get("ok") and st.get("image"))
            ids.append(state["image"])
            window = next(w["id"] for w in s.ok("windows")["windows"]
                          if w.get("virtual") and w["id"] not in before)
            names.append(window)
            deadline = time.monotonic() + 120
            pixels = None
            while time.monotonic() < deadline and pixels is None:
                s.ok("frame", count=1)
                pixels = res.patch(rr.decode(s, window=window))
                time.sleep(0.03)
            assert pixels is not None, "dynamic image was not drawn"
            images.append(pixels)
        rc.check(f"{gapi}: separate sessions retain separate image pixels", images[0] != images[1])
        c = clients[0]
        initial = s.invoke("remote", settle=0) or {}
        baseline = initial.get("sharedObjects", 0)
        for step in range(1, 41):
            c.invoke("resource-upload.update", variant=step % 2, settle=0)
            state = wait(s, c, lambda st: st.get("updates", 0) >= step + 1)
            assert state.get("ok") and state["image"] == ids[0], "image handle changed on update"
        rc.check(f"{gapi}: repeated uploads preserve the handle", state["image"] == ids[0])
        rc.check(f"{gapi}: uploads keep registry objects bounded",
                 (s.invoke("remote", settle=0) or {}).get("sharedObjects", 0) <= baseline + 4)
        c.invoke("resource-upload.update", variant=1, trace=True, settle=0)
        traced = wait(s, c, lambda st: st.get("updates", 0) >= 42)
        rc.check(f"{gapi}: traced raw update changes displayed pixels",
                 traced.get("ok") and picture(s, names[0], images[1]))
        rc.check(f"{gapi}: another session keeps its displayed pixels", picture(s, names[1], images[1]))
        for code in (22, 23):
            reply = raw(s, clients[1], code=code, image=ids[0], width=128, height=128, length=65536)
            rc.check(f"{gapi}: foreign image operation {code} refused", reply["error"])
        for args in ({"width": -1, "height": 1}, {"width": 4097, "height": 1},
                     {"width": 4096, "height": 4096}, {"width": 2, "height": 2},
                     {"width": 1, "height": 1, "window": 0}):
            reply = raw(s, c, code=21, **args)
            rc.check(f"{gapi}: hostile dimensions/owner refused", reply["error"])
        for payload in ({}, {"mats": [{"id": 4096, "pl": "invalid-material-pipeline"}]},
                        {"mats": False, "remove": "invalid", "deps": {}},
                        {"mats": {}, "remove": False, "deps": []},
                        {"mats": [None, {}, {"pl": False}], "remove": [], "deps": False}):
            assert c.invoke("resource-upload.materials", settle=0, **payload)
            # The reply follows the one-way material packet on the same connection.
            reply = raw(s, c, code=22, image=ids[0], width=128, height=128, length=65536)
            rc.check(f"{gapi}: malformed material fields leave the session usable", not reply["error"])
        slots = []
        for _ in range(15):
            reply = raw(s, c, code=21, width=1, height=1)
            assert not reply["error"], reply
            slots.append(reply["image"])
        rc.check(f"{gapi}: image slot ceiling enforced",
                 raw(s, c, code=21, width=1, height=1)["error"])
        for handle in slots:
            assert not raw(s, c, code=23, image=handle)["error"]
        rc.check(f"{gapi}: released image handle cannot be reused",
                 raw(s, c, code=22, image=slots[-1], width=1, height=1)["error"])
        rc.check(f"{gapi}: resident plus staging budget enforced",
                 raw(s, c, code=21, width=2048, height=2048, length=16 * 1024 * 1024)["error"])
        c.invoke("resource-upload.update", variant=0, width=160, height=120, settle=0)
        state = wait(s, c, lambda st: st.get("updates", 0) >= 43)
        rc.check(f"{gapi}: extent change obtains a fresh image", state.get("ok") and state["image"] != ids[0])
        rc.check(f"{gapi}: resized image displays its new pixels", picture(s, names[0], images[0]))
        for step in range(10):
            previous = state["updates"]
            c.invoke("resource-upload.update", variant=0,
                     width=128 if step % 2 else 160,
                     height=128 if step % 2 else 120, settle=0)
            state = wait(s, c, lambda st: st.get("updates", 0) > previous)
            assert picture(s, names[0], images[0]), "replaced texture did not draw"
        inventory = s.invoke("remote", settle=0) or {}
        rc.check(f"{gapi}: repeated extent changes release registry objects",
                 inventory.get("sharedObjects", 0) <= baseline + 4,
                 str({"initial": initial, "current": inventory}) if inventory.get("sharedObjects", 0) > baseline + 4 else "")
        for step in range(5):
            previous = state["updates"]
            c.invoke("resource-upload.update", variant=step % 2, settle=0)
            state = wait(s, c, lambda st: st.get("updates", 0) > previous)
            assert c.invoke("resource-upload.release", settle=0)
        previous = state["updates"]
        c.invoke("resource-upload.update", variant=0, settle=0)
        state = wait(s, c, lambda st: st.get("updates", 0) > previous)
        rc.check(f"{gapi}: release during material binding leaves a drawable image",
                 picture(s, names[0], images[0]))
        # Closing with an upload in flight exercises cancellation and server retirement.
        c.invoke("resource-upload.update", variant=1, settle=0)
        c.ok("quit")
        procs[1].wait(timeout=120)
        rc.check(f"{gapi}: teardown completes during upload", procs[1].returncode == 0)
        rc.check(f"{gapi}: surviving session still draws", picture(s, names[1], images[1]))
        if gapi == "vulkan":
            for step in range(6):
                before = {w["id"] for w in s.ok("windows")["windows"]}
                csock = prefix + f"-reconnect{step}.sock"
                client = rr.spawn_testapp_client(binary, share, token, csock, env)
                procs.append(client)
                current = rr.open_inspector(csock, timeout=120)
                assert current, "replacement client inspector unavailable"
                inspectors.append(current)
                wait(s, current, lambda st: st.get("ok") and st.get("image"))
                window = next(w["id"] for w in s.ok("windows")["windows"]
                              if w.get("virtual") and w["id"] not in before)
                rc.check(f"vulkan: owner draws before upload teardown cycle {step}",
                         picture(s, window, images[0]))
                current.invoke("resource-upload.update", variant=1, settle=0)
                current.ok("quit")
                client.wait(timeout=120)
                rc.check(f"vulkan: upload teardown cycle {step} exits", client.returncode == 0)
                rc.check(f"vulkan: survivor after upload teardown cycle {step}",
                         picture(s, names[1], images[1]))
            inventory = s.invoke("remote", settle=0) or {}
            rc.check("vulkan: repeated upload teardown releases registry objects",
                     inventory.get("sharedObjects", 0) <= baseline + 4)
    finally:
        for inspector in inspectors:
            inspector.close()
        for process in reversed(procs):
            rc.kill(process)
        for path in Path('/tmp').glob(Path(prefix).name + '*.sock'):
            path.unlink(missing_ok=True)


if __name__ == '__main__':
    args = sys.argv[1:]
    backends = ['soft', 'vulkan']
    if '--gapi' in args:
        index = args.index('--gapi')
        backends = [args[index + 1]]
        del args[index:index + 2]
    binary = str(Path(args[0] if args else HERE / 'stappler-build/x86_64-unknown-linux-gnu/debug/cc/testapp').resolve())
    for backend in backends:
        run(binary, backend)
    print(f"{rc.checks} checks, {rc.failures} failures")
    sys.exit(bool(rc.failures))
