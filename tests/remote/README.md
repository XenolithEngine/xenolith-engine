# Remote protocol checks

`tests/remote` checks codecs, capabilities, framing, reply lifetime and ownership
without a graphics backend. `tests/window/remote-dynamic-check.py` exercises the
dynamic-image path against separate client/server processes on soft and Vulkan.

## Dynamic sampled images

The Window domain adds `CompileImage=21`, `UpdateImage=22` and `ReleaseImage=23`.
A client must negotiate all three explicit code bits in `PeerInfo`; an absent or
partial mask does not enable this path. Existing message layouts are unchanged.

Create/update carry a CBOR map: `window`, `width`, `height`, `pixels`; updates also
carry `image`. Pixels are tightly packed RGBA8, one mip and one 2D layer. Replies
return the stable `image` handle. Release carries `window` and `image`, and replies
with an acknowledgement. Handles belong to one session and one owned window.

The limits are 4096 pixels per axis, 16 MiB per image, 16 live or retiring images
per session and 32 MiB of charged pixel storage per session. Each image reserves
twice its size for resident pixels and upload headroom. There is one pending upload
per image and at most 16 sampled view descriptions per image. Bounds and payload
length are validated before image/staging allocation. Protocol/control allocations
and backend overhead also remain subject to the hosting process's memory quota.

`RenderServerChannel::compileImage` and `updateImage` complete asynchronously.
`updateImageStable` may copy immediately on a remote channel. No pointer supplied
by the client is retained across the transport call. A failed send, rejected
request, timeout or disconnect completes the callback with false. Closing a window
or connection retires its images. Explicit `releaseImage` invalidates the client
image, removes server material bindings and returns its charge after pending
operations finish. An image retains the queues of its material bindings until
those bindings are removed, including after the window leaves the registry.
Rendering already in progress retains its resources.

Image and view handles remain stable across backend image replacements. A scene
that draws mutable pixels with unchanged geometry must set `CommandFlags::AlwaysDirty`
on that sprite and mark the scene changed when its upload completes. This makes
the damage system repaint the image's area.
