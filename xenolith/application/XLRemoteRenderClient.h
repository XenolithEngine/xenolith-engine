/**
 Copyright (c) 2026 Xenolith Team <admin@xenolith.studio>

 Permission is hereby granted, free of charge, to any person obtaining a copy
 of this software and associated documentation files (the "Software"), to deal
 in the Software without restriction, including without limitation the rights
 to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 copies of the Software, and to permit persons to whom the Software is
 furnished to do so, subject to the following conditions:

 The above copyright notice and this permission notice shall be included in
 all copies or substantial portions of the Software.

 THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 THE SOFTWARE.
 **/

#ifndef XENOLITH_APPLICATION_XLREMOTERENDERCLIENT_H_
#define XENOLITH_APPLICATION_XLREMOTERENDERCLIENT_H_

#include "XLCoreRenderSession.h"
#include "XLRemoteListener.h" // remote::ServerConnection
#include "XLRemoteObject.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith {

class ServerAppThread;
class RemoteSession;

// Server-side proxy for a connected remote client: implements core::RenderClientChannel by
// serializing the calls over the connection to the real client.
class SP_PUBLIC RemoteRenderClient : public core::RenderClientChannel {
public:
	virtual ~RemoteRenderClient();

	// `host` provides the shared-object registry and the GPU loop; `session` (which owns this
	// client) the connection, the replies and the font endpoint. Both are raw back-refs.
	bool init(NotNull<ServerAppThread> host, NotNull<RemoteSession> session);

	// True once the underlying connection has begun terminating (client disconnected).
	bool isClosed();

	// The session is closing: forget it and every frame in flight. A window may still hold the
	// client until it is switched back; everything it asks is refused from here on.
	void detach();

	remote::ServerConnection *getConnection() const;

	// Send the windows this client's session can see.
	void announce(NotNull<remote::ObjectRegistry>);

	virtual void acquireFrame(uint64_t windowId, NotNull<core::FrameRequestProxy> proxy,
			Function<void(bool)> &&) override;

	virtual void handleRenderQueueAttached(const Rc<core::Queue> &) override;
	virtual void handleConstraintsChanged(const core::FrameConstraints &) override;
	virtual void handleWindowGeometryChanged(uint64_t windowId,
			const sprt::window::WindowGeometry &) override;
	virtual void handleInputEvents(uint64_t windowId, Vector<core::InputEventData> &&) override;
	virtual void handleTextInput(uint64_t windowId, const core::TextInputState &) override;
	virtual void handleTextInputOcclusion(uint64_t, uint64_t,
			const core::TextInputOcclusion &) override;
	void flushTextInputOcclusion(bool peerKnown = false);
	virtual void handleFramePresented(uint64_t frameOrder) override;

	virtual void pushDrawStat(uint64_t windowId, const core::DrawStat &) override;

	// Frames served by this client are tagged remote, so the server's PresentationEngine can
	// invalidate them if the connection is reset.
	virtual bool isRemote() const override { return true; }

	// Push a MaterialSet update for an already-shared queue to the client. `registry` mints (and
	// keeps alive) ids for newly referenced gAPI objects.
	void handleMaterialsUpdated(uint64_t queue, NotNull<core::MaterialSet>,
			NotNull<remote::ObjectRegistry>);

	/* One streamed input for one or more attachments of an in-flight frame: reconstruct it once and
	feed it to each attachment of the armed FrameRequest on the gapi loop thread.

	`frameData` is the client's frame data cache operations for this input (FrameInput[3]); they
	are applied first, even when the frame is gone, because the client's mirror has already changed.
	`messageSize` is what the message cost on the wire, for the counters. */
	void handleFrameInput(uint64_t frameId, SpanView<StringView> attachmentKeys, BytesView bytes,
			const Value &frameData, size_t messageSize, const Value &inputTrace);

	// All inputs for a frame were submitted; stop routing further input for it.
	void handleFrameCommit(uint64_t frameId);
	void requestVideoReplay(uint64_t windowId);
	void invalidateVideoReplay(uint64_t windowId);

	/* Cancel every frame this client is too late with, and tell the caller whether it has been late
	once too often.

	A late frame is a slow scene, not a dead client: the frame is dropped, the window keeps showing
	what it last presented, and the session lives on -- liveness is the keepalive's question. But a
	client that is late again and again is serving nothing, so after kMaxConsecutiveLateFrames in a
	row it is dropped after all. */
	bool checkFrameDeadlines(uint64_t nowUs);

	// How many frames this client was late with, in total and in a row. Reported by the inspector,
	// which is how a test sees a cancelled frame at all.
	uint32_t getLateFrameCount() const { return _lateFrames; }
	uint32_t getConsecutiveLateFrames() const { return _consecutiveLateFrames; }

	// What the frame inputs of this client cost on the wire; reported by the inspector.
	struct FrameInputStats {
		uint64_t messages = 0;
		uint64_t bytes = 0; // every FrameInput message, whole
		uint64_t invalidInputTrace = 0;
		uint64_t lastBytes = 0; // the last one
	};

	const FrameInputStats &getFrameInputStats() const { return _frameInputStats; }

	// The data this session's client does not send again (XLCoreFrameDataCache.h); null once the
	// session is gone.
	core::FrameDataCache *getFrameDataCache() const { return _frameData; }

	/* Drop the session's frame data cache and tell the client to start over in the new epoch
	(WindowCode::FrameDataReset). A protocol error: logged as one. */
	void resetFrameData(StringView reason);

	// Feed inputs the client can not produce because they are server state (FrameCapture); an unfed
	// input attachment wedges the frame.
	void submitServerOwnedInputs(uint64_t frameId, uint64_t windowId,
			NotNull<core::LocalFrameRequestProxy>);

	// A client-forwarded runtime material compile (WindowCode::CompileMaterials): resolve image
	// refs, reconstruct the materials, compile into the window's MaterialSet under the
	// client-assigned ids, and register gating deps so frames using them wait.
	void handleCompileMaterials(BytesView payload);

protected:
	// Map a client-minted dependency id to the server-local event gating the frame (material
	// compile or font atlas update). Used by handleFrameInput.
	Rc<core::DependencyEvent> reconcileDependency(uint32_t depId);

	ServerAppThread *_host = nullptr;
	RemoteSession *_session = nullptr;
	Map<uint64_t, Pair<uint64_t, core::TextInputOcclusion>> _textOcclusion;
	bool _occlusionPeerKnown = false;
	uint64_t _nextFrameId = 1; // monotonic wire token correlating an AcquireFrame request/reply

	// In-flight frames the client is still streaming input for, keyed by wire frame id; app thread
	// only. The window is stored because AcquireFrame replies are asynchronous and may interleave
	// between windows.
	struct PendingFrame {
		Rc<core::LocalFrameRequestProxy> proxy;
		uint64_t windowId = 0;
		// Absolute monotonic us by which the client must have committed its input. The engine has
		// its own timer for the same moment (FrameRequest::setDeadline); this one is what lets the
		// server notice, count it and let the window go on.
		uint64_t inputDeadline = 0;
		Vector<const core::AttachmentData *> replayAttachments;
		Rc<core::AttachmentInputData> replayInput;
		unsigned inputMessages = 0;
	};
	Map<uint64_t, PendingFrame> _pendingFrames;
	struct VideoReplay {
		Rc<core::Queue> queue;
		core::FrameConstraints constraints;
		Vector<const core::AttachmentData *> attachments;
		Rc<core::AttachmentInputData> input;
	};
	VideoReplay _videoReplay;
	uint64_t _videoReplayWindow = 0, _videoReplayAfter = 0;
	unsigned _videoReplayFrames = 0;
	bool _videoReplayRequested = false;

	// Client-minted material dependency ids -> server-local events signalled by the forwarded
	// compile. Reconciled in handleFrameInput.
	Map<uint32_t, Rc<core::DependencyEvent>> _materialDeps;

	// The shared window by its id, or null when it is gone.
	AppWindow *resolveWindow(uint64_t windowId) const;

	// Remember to ask this window for another frame; see flushNudges.
	void nudgeWindow(uint64_t windowId);

	// Ask the remembered windows, on a later pump than the cancel that queued them.
	void flushNudges();

	// A frame the client answered too late, or never committed input for. Cancels it, frees the
	// window and counts it.
	void cancelFrame(uint64_t frameId, uint64_t windowId, Rc<core::LocalFrameRequestProxy> &&proxy,
			StringView reason);

	// A frame whose input can not be used: dropped at once rather than left to its deadline, and not
	// counted as late - the client was not.
	void dropFrame(uint64_t frameId, StringView reason);

	Rc<core::FrameDataCache> _frameData;
	FrameInputStats _frameInputStats;

	Vector<uint64_t> _nudgeWindows;
	uint32_t _lateFrames = 0;
	uint32_t _consecutiveLateFrames = 0;

	// The last DrawStat per window, waiting for that window's next frame request; `dirty` prevents
	// re-sending unchanged numbers. App thread only.
	struct WindowDrawStat {
		core::DrawStat stat{};
		bool dirty = false;
	};
	Map<uint64_t, WindowDrawStat> _drawStats;
};

} // namespace stappler::xenolith

#endif /* XENOLITH_APPLICATION_XLREMOTERENDERCLIENT_H_ */
