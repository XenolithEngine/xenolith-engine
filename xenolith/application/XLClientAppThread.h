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

#ifndef XENOLITH_APPLICATION_XLCLIENTAPPTHREAD_H_
#define XENOLITH_APPLICATION_XLCLIENTAPPTHREAD_H_

#include "XLAppThread.h"
#include "XLRemoteConnector.h"
#include "XLCoreRenderSession.h"
#include "XLRemoteObject.h"
#include "XLRemoteWindow.h"
#include "XLCoreFrameDataCache.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith {

class ClientContext;

// Client-side application thread: runs the scene graph and produces draw data for a remote server.
// Owns a standalone ClientContext (not a Context) and no native windows. Platform services
// (clipboard / screen-info / URL) are stubbed.
class SP_PUBLIC ClientAppThread : public AppThread {
public:
	struct AppQueueInfo {
		uint64_t id;
		String name;
	};

	virtual ~ClientAppThread();

	virtual bool init(NotNull<ClientContext>);

	virtual void run() override;

	// Connect and handshake with the server, then run the looper until the thread stops. Returns
	// false when the connection fails, ending the client.
	virtual bool worker() override;

	ClientContext *getClientContext() const { return _clientContext; }

	remote::ClientConnection *getConnection() const { return _connection; }
	BlockTransferManager *getBlockTransfer() const { return _blockTransfer; }

	remote::ObjectFactory *getSharedObjects() const { return _sharedObjects; }

	// The server compiles a resource for a session with a window of its own: `windowId`, or, when
	// it is 0, the first window this client created or attached (see resourceWindow()).
	void compileRemoteResource(Rc<core::Resource> &&, Function<void(bool)> &&,
			uint64_t windowId = 0);

	// A window the server holds this session's own - one it created on request or handed over by
	// AttachQueue - or 0 while there is none and a resource can not be compiled yet.
	uint64_t resourceWindow() const;

	// AppThread platform-services interface (TODO: route to the remote server). The transport
	// carries no clipboard, so every call below is a stub and hasClipboard() reports it.
	virtual bool hasClipboard() const override { return false; }

	virtual void readFromClipboard(Function<void(Status, BytesView, StringView)> &&dataCallback,
			Function<StringView(SpanView<StringView>)> &&selectCallback,
			Ref *ref = nullptr) override;
	virtual void probeClipboard(Function<void(Status, SpanView<StringView>)> &&cb,
			Ref *ref = nullptr) override;
	virtual void writeToClipboard(BytesView data, StringView contentType = StringView("text/plain"),
			Ref *ref = nullptr, StringView label = StringView()) override;
	virtual void writeToClipboard(
			sprt::window::Function<sprt::window::Bytes(StringView)> &&dataCallback,
			SpanView<StringView> types, Ref *ref = nullptr,
			StringView label = StringView()) override;
	virtual void writeToClipboard(Rc<sprt::window::ClipboardData> &&data) override;
	virtual void acquireScreenInfo(Function<void(NotNull<ScreenInfo>)> &&,
			Ref * = nullptr) override;
	virtual void openUrl(StringView) override;

	virtual const ContextInfo *getContextInfo() const override;

	// The server's identity, not this process's: the scene runs here, the window and GPU are on the
	// server. Null until the ServerInfo exchange completes, and for the whole session against a
	// version-1 server.
	virtual const remote::PeerInfo *getServerInfo() const override {
		return _hasServerInfo ? &_serverInfo : nullptr;
	}

	// `timeoutUs` is this request's reply deadline (relative us; 0 == none) -- see waitForReply.
	bool sendMessageWithReply(remote::Domain, uint8_t message, const Value &,
			Function<void(const remote::MessageHeader &, BytesView payload)> &&, uint64_t timeoutUs);
	bool sendRawMessageWithReply(remote::Domain, uint8_t message, BytesView,
			Function<void(const remote::MessageHeader &, BytesView payload)> &&, uint64_t timeoutUs);

	/* Ask the server for a window. The mirror of Context::createWindow, deliberately: the scene and
	the close behaviour travel in WindowInfo::appData as a WindowSceneInfo, so application code that
	opens a window reads the same locally and remotely. The payload never leaves this process -- the
	server builds its own handle for its own side.

	`complete` runs on the app thread with the server's verdict and the final id it assigned (the
	server may rename, resize or refuse). It says the server accepted the window, not that the
	window is drawable: the scene is built when the window is announced. */
	void createWindow(Rc<sprt::window::WindowInfo> &&,
			Function<void(Status, StringView id)> && = nullptr);

	// Whether this server opens windows on request: it must implement the message and have an
	// application handler installed for it.
	bool isWindowCreationSupported() const;

	/* Application messages from the server (GlobalCode::AppRequest/AppNotify), on the app thread.
	`reply` is null for a notification; a request left unanswered is refused with NotImplemented
	when the last reference to its reply goes away. */
	using AppMessageHandler = Function<void(Value &&, Rc<AppReply> &&reply)>;
	void setAppMessageHandler(AppMessageHandler &&);

	// Whether the server takes application messages: it must implement them and have a handler.
	bool isAppMessagingSupported() const;

	// False when there is no connection or the server takes no application messages. A request's
	// callback runs once with the answer, a timeout or a refusal (see getAppReplyStatus), but not
	// when the connection closes first; an unanswered request never costs the connection.
	bool sendAppNotification(const Value &);
	bool sendAppRequest(const Value &, Function<void(Status, Value &&)> &&, uint64_t timeoutUs);

	/* Answer the next `frames` AcquireFrame requests `delayUs` late, the way a scene that took too
	long to draw would. Debug-only seam for the tests: what the server must do with a late frame
	(drop the frame, keep the session) has no other way of being exercised, since a healthy client
	answers at once. */
	void setFrameDelay(uint64_t delayUs, uint32_t frames);

	/* Answer the next `frames` AcquireFrame requests and then say nothing more about them: no
	FrameInput, no FrameCommit. The other half of the same seam -- a scene that started a frame and
	never finished it, which is what the server's input deadline is for.

	`takeSilentFrame` consumes one; it is what RemoteWindow asks per frame. */
	void setSilentFrames(uint32_t frames);
	bool takeSilentFrame();

	/* What the server holds of this client's frame data (XLCoreFrameDataCache.h): the frames of every
	window are serialized against it. Null until the ServerInfo exchange, and when the server keeps
	no frame data. One per session: a reconnect builds a new thread. App thread only. */
	core::FrameDataMirror *getFrameDataMirror() const { return _frameData; }

protected:
	// Block-transfer send facade: route through the server connection.
	virtual bool remoteSendCbor(remote::Domain, uint8_t code, const Value &,
			uint32_t *outSerial) override;
	virtual bool remoteSendRaw(remote::Domain, uint8_t code, BytesView,
			uint32_t *outSerial) override;
	virtual bool remoteSendCborReply(uint32_t serial, remote::Domain, uint8_t code,
			const Value &) override;
	virtual bool remoteSendError(remote::Domain, uint8_t code, uint32_t serial) override;
	virtual bool remoteSendCborWithReply(remote::Domain, uint8_t code, const Value &,
			Function<void(const remote::MessageHeader &, BytesView payload)> &&,
			uint64_t timeoutUs) override;

	virtual void handleThreadInitialized() override;
	virtual void handleThreadDisposed() override;
	virtual void handleThreadUpdated(const UpdateTime &) override;

	// return true to use this window for output
	virtual bool handleWindowConnected(NotNull<RemoteWindow>);
	virtual void handleWindowDisconnected(NotNull<RemoteWindow>);

	virtual void loadExtensions() override;

	virtual void performAppUpdate(const UpdateTime &time, bool wakeup) override;

	void pumpConnection();

	// Parse a received message and route it by (domain, code). Returns true if consumed, false to
	// defer it for a later poll.
	virtual bool dispatchMessage(const remote::MessageHeader &, BytesView payload) override;

	virtual Rc<Director> makeDirector(NotNull<RemoteWindow>, const core::FrameConstraints &);
	virtual Rc<Scene> makeScene(NotNull<RemoteWindow>, const core::FrameConstraints &);

	void handleAnnounce(const Value &);

	// What this client tells the server about itself. Answers the ServerInfo request.
	remote::PeerInfo makeClientInfo() const;

	// Validate the server's PeerInfo and answer with ours, or refuse with IncompatiblePeer and end
	// the session. Runs before anything is announced.
	void handleServerInfo(const remote::MessageHeader &, BytesView payload);

	ClientContext *_clientContext = nullptr;

	Rc<sprt::dispatch::Handle> _listenPoll;
	Rc<remote::ClientConnection> _connection;

	Rc<remote::ObjectFactory> _sharedObjects;
	Vector<Rc<core::Resource>> _remoteResources;

	// The server's identity (GlobalCode::ServerInfo). Kept for the whole session; a reconnect
	// builds a new thread.
	remote::PeerInfo _serverInfo;
	bool _hasServerInfo = false;

	Rc<core::FrameDataMirror> _frameData;

	// Set by a dispatcher that ended the session; acted on in pumpConnection, the only place
	// allowed to drop the connection (a dispatcher runs inside its poll).
	bool _disconnectRequested = false;

	AppMessageHandler _appMessageHandler;

	// See setFrameDelay.
	uint64_t _frameDelayUs = 0;
	uint32_t _frameDelayFrames = 0;
	uint32_t _silentFrames = 0;

	// Keepalive (monotonic us): the server pings us periodically; if no ping arrives within the
	// timeout the server is presumed gone and the client disconnects. Reset on connect and each ping.
	uint64_t _lastPingTime = 0;

	// A window asked for and not yet bound to an announced one. Kept until the window arrives, the
	// request is refused, or the session ends.
	struct PendingWindow {
		uint32_t serial = 0;
		Rc<WindowSceneInfo> handle;
		Function<void(Status, StringView id)> complete;
		String grantedId; // the id the server settled on; empty until it replies
		bool bound = false;
	};

	PendingWindow *findPendingWindow(uint32_t serial, StringView id);
	void dropPendingWindow(uint32_t serial);

	// Answer every request still waiting and release the handles: the windows they were for will
	// never arrive.
	void failPendingWindows(Status);

	Vector<PendingWindow> _pendingWindows;

	Map<uint64_t, Rc<RemoteWindow>> _windows;
	Map<uint64_t, AppQueueInfo> _queues;
};

} // namespace stappler::xenolith

#endif /* XENOLITH_APPLICATION_XLCLIENTAPPTHREAD_H_ */
