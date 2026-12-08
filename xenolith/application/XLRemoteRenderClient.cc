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

#include "XLRemoteRenderClient.h"
#include "XLRemoteSerialize.h"
#include "XLRemoteProtocol.h"
#include "XLRemoteObject.h" // shared queue / window resolution
#include "XLServerAppThread.h"
#include "XLRemoteSession.h"
#include "XLRemoteFontServer.h" // reconcile remote font dependency ids + resolve the atlas image
#include "XLAppWindow.h" // window->compileMaterials
#include "XLCoreFrameRequestProxy.h"
#include "XLCoreAttachment.h" // complete core::Attachment for makeInputData()
#include "XLCoreMaterial.h" // reconstruct forwarded materials
#include "XLCoreDynamicImage.h" // DynamicImageInstance for the atlas material image
#include "XLCoreQueue.h" // getGraphicPipeline
#include "XLCoreLoop.h" // gapi loop performOnThread for frame-input submission
#include "XLCoreFrameCapture.h" // FrameCaptureAttachmentName + FrameCaptureInput
#include "XLCoreFrameDataCache.h"
#include "XLApplicationConfig.h"

#include "SPData.h"
#include <sprt/c/__sprt_stdio.h>
#include <sprt/c/__sprt_stdlib.h>
#if MODULE_XENOLITH_RENDERER_BASIC2D
#include "XL2d.h"
#include "XL2dCommandList.h"
#endif

namespace STAPPLER_VERSIONIZED stappler::xenolith {

/* A client must answer AcquireFrame within config::RemoteAcquireFrameReplyTimeout, and must have
committed its input within config::RemoteFrameInputDeadline of answering. Both are about ONE FRAME,
not about the client: missing them cancels the frame (the window keeps showing what it last
presented) and the session lives on -- whether the client is still there is the keepalive's
question, and only its answer drops a session.

A client that misses them again and again is serving nothing, so kMaxConsecutiveLateFrames in a row
does drop it. */
static constexpr uint32_t kMaxConsecutiveLateFrames = 3;

__SPRT_PUSH_ALLOW_CXXABI_ALLOC

RemoteRenderClient::~RemoteRenderClient() = default;

__SPRT_POP_ALLOW_CXXABI_ALLOC

bool RemoteRenderClient::init(NotNull<ServerAppThread> host, NotNull<RemoteSession> session) {
	_host = host;
	_session = session;
	// One cache per session: the identities in it are the client's, and a window that changes its
	// client does so through the reset of its owner's session, whose cache goes with detach().
	_frameData = Rc<core::FrameDataCache>::create(host->getFrameDataBudget());
	return true;
}

bool RemoteRenderClient::isClosed() { return !_session || _session->isClosed(); }

void RemoteRenderClient::detach() {
	_textOcclusion.clear();
	_session = nullptr;
	_videoReplay = {};
	_videoReplayWindow = 0;
	_videoReplayRequested = false;
	_pendingFrames.clear();
	_drawStats.clear();
	_frameData = nullptr;
}

void RemoteRenderClient::resetFrameData(StringView reason) {
	if (!_frameData) {
		return;
	}
	invalidateVideoReplay(_videoReplayWindow);
	auto epoch = _frameData->reset();
	log::source().error("RemoteRenderClient", "frame data cache of session ",
			_session ? _session->getId() : 0, ": ", reason, "; reset to epoch ", epoch);
	if (_session
			&& _session->getPeerInfo().supports(remote::Domain::Window,
					toInt(remote::WindowCode::FrameDataReset))) {
		Value msg;
		msg.addInteger(int64_t(epoch));
		_session->remoteSendCbor(remote::Domain::Window, toInt(remote::WindowCode::FrameDataReset),
				msg);
	}
}

remote::ServerConnection *RemoteRenderClient::getConnection() const {
	return _session ? _session->getConnection() : nullptr;
}

void RemoteRenderClient::announce(NotNull<remote::ObjectRegistry> registry) {
	if (isClosed()) {
		return;
	}

	Value data;
	auto &windows = data.emplace("windows");
	for (auto &it : registry->getWindows()) {
		if (!registry->isWindowVisible(it.first, _session->getId())) {
			continue;
		}
		auto &v = windows.emplace();
		v.addInteger(it.first);
		v.addString(it.second.window->getId());
		v.addInteger(toInt(it.second.window->getWindowState()));
		v.addInteger(toInt(it.second.window->getCapabilities()));
		v.addValue(remote::serializeFrameConstraints(it.second.window->getConstraints()));
		v.addValue(remote::serializeSwapchainConfig(it.second.window->getAppSwapchainConfig()));

		Value &queues = v.emplace();
		for (auto &qIt : it.second.queues) {
			auto q = registry->resolveQueue(qIt);
			if (q) {
				auto &v = queues.emplace();
				v.addInteger(qIt);
				v.addString(q->queue->getName());
				// The queue's API, so the client can select a queue it can drive (see
				// Scene2d::selectServerQueue).
				v.addInteger(toInt(q->queue->getApi()));
				v.addInteger(q->queue->getTypeTag());
				v.addInteger(toInt(q->queue->getDamageFlags()));
			}
		}

		// [7] WindowInfo, always emitted so later indexes are stable; the reader detects absence by
		// the value type.
		if (auto info = it.second.window->getInfo()) {
			v.addValue(remote::serializeWindowInfo(*info));
		} else {
			v.addValue(Value());
		}

		// [8] Geometry at connect time, so the client's mirror is valid before the window first
		// moves.
		v.addValue(remote::serializeWindowGeometry(it.second.window->getWindowGeometry()));

		// [9] The CreateWindow request this window answers, for the session that sent it: the
		// client's own name for the window before the server renamed it, and what lets it bind the
		// scene it built the request with. 0 for every window nobody asked for.
		v.addInteger(it.second.creatorSession == _session->getId()
						? int64_t(it.second.creatorSerial)
						: 0);
	}

	getConnection()->sendCborMessage(remote::Domain::Global,
			toInt(remote::GlobalCode::SharedObjectsAnnounce), data);
}

void RemoteRenderClient::acquireFrame(uint64_t windowId, NotNull<core::FrameRequestProxy> proxy,
		Function<void(bool)> &&cb) {
	auto registry = _host ? _host->getSharedObjects() : nullptr;
	if (!registry || isClosed() || windowId == 0) {
		cb(false);
		return;
	}
	if (windowId == _videoReplayWindow && _videoReplayRequested) {
		_videoReplayRequested = false;
		auto loop = _host->getGlLoop();
		if (loop && _videoReplay.input && _videoReplay.constraints == proxy->getFrameConstraints()
				&& ++_videoReplayFrames % 32 != 0) {
			auto local = static_cast<core::LocalFrameRequestProxy *>(proxy.get());
			auto request = Rc<core::FrameRequest>(local->getRequest());
			request->setContentClock(sp::platform::clock(ClockType::Monotonic));
			local->selectQueue(_videoReplay.queue);
			submitServerOwnedInputs(0, windowId, local);
			loop->performOnThread([request, attachments = _videoReplay.attachments,
								input = _videoReplay.input]() mutable {
				for (auto attachment : attachments) {
					request->addInput(attachment, Rc<core::AttachmentInputData>(input));
				}
			});
			if (_videoReplayFrames == 1) { ::printf("TAU-WM Retro video replay active\n"); }
			cb(true);
			return;
		}
	}

	auto frameId = _nextFrameId++;

	Value req;
	req.addInteger(int64_t(frameId));
	req.addInteger(int64_t(windowId));
	req.addValue(remote::serializeFrameConstraints(proxy->getFrameConstraints()));

	/* [3] Frame timing, [4] the last DrawStat, appended to the per-frame message. getFrameTiming()
	is a synchronous getter, so the remote client needs a pushed mirror. Both describe the previous
	frame, as on the local path (Director::pushDrawStat is asynchronous). */
	if (auto registry = _host->getSharedObjects()) {
		if (auto w = static_cast<AppWindow *>(registry->resolveWindow(windowId))) {
			req.addValue(remote::serializeFrameTiming(w->getFrameTiming()));
		}
	}
	// This window's own statistics, never another's.
	auto statIt = _drawStats.find(windowId);
	if (statIt != _drawStats.end() && statIt->second.dirty) {
		if (!req.hasValue(3)) {
			req.addValue(Value()); // keep [4] at index 4 even when the window went away
		}
		req.addValue(remote::serializeDrawStat(statIt->second.stat));
		statIt->second.dirty = false;
	}

	// Hold the completion across the async reply and fire it exactly once (on reply or send
	// failure).
	struct FrameReply : Ref {
		Function<void(bool)> cb;
	};
	auto pending = Rc<FrameReply>::alloc();
	pending->cb = sp::move(cb);

	// The server always wraps its real FrameRequest in a LocalFrameRequestProxy; keep it alive to
	// route streamed input until the frame commits.
	auto localProxy = Rc<core::LocalFrameRequestProxy>(
			static_cast<core::LocalFrameRequestProxy *>(proxy.get()));

	// The client draws this frame from what it has handled when the request reaches it.
	if (auto request = localProxy->getRequest()) {
		request->setContentClock(sp::platform::clock(ClockType::Monotonic));
	}

	auto sent = _session->sendMessageWithReply(remote::Domain::Window,
			toInt(remote::WindowCode::AcquireFrame), req,
			[this, pending, frameId, windowId, localProxy](const remote::MessageHeader &h,
					BytesView payload) {
		if (remote::isError(h)) {
			// The watchdog synthesizes this header when the deadline passed with no answer; a
			// client that refused outright answers with a real error. Both mean this frame is not
			// coming, and neither means the client is gone.
			log::source().warn("RemoteRenderClient", "AcquireFrame ", frameId, " rejected (code ",
					uint32_t(h.code), ")");
			++_lateFrames;
			++_consecutiveLateFrames;
			// The queue was never selected, so the frame invalidates itself when the engine finds
			// nothing to render; all the window needs is the nudge to start another one.
			pending->cb(false);
			nudgeWindow(windowId);
			return;
		}

		auto val = remote::readMessagePayload<Interface>(payload);
		auto queueId = uint64_t(val.getInteger(1));
		auto sq = _host->getSharedObjects()->resolveQueue(queueId);
		if (!sq) {
			log::source().warn("RemoteRenderClient", "AcquireFrame ", frameId,
					" reply selected unknown queue id ", queueId);
			pending->cb(false);
			return;
		}

		// Arm the request with the client's selected queue and keep it routable for streamed input
		// (FrameInput messages) until the matching FrameCommit.
		//log::source().info("RemoteRenderClient", "AcquireFrame ", frameId, " -> queue '",
		//		sq->queue->getName(), "' (id ", queueId, ")");
		localProxy->selectQueue(sq->queue);

		/* From here the client owes us input, and until it commits, this frame holds the window:
		nothing else can be scheduled for it. The engine's own per-frame timer cancels it at the
		deadline (it is armed from FrameRequest::getDeadline once the frame is submitted); the
		deadline kept here is what lets the server notice, count it and nudge the window. */
		auto deadline =
				sp::platform::clock(ClockType::Monotonic) + config::RemoteFrameInputDeadline;
		if (auto request = localProxy->getRequest()) {
			request->setDeadline(deadline);
		}
		_pendingFrames.emplace(frameId, PendingFrame{localProxy, windowId, deadline});
		_consecutiveLateFrames = 0;
		submitServerOwnedInputs(frameId, windowId, localProxy);
		pending->cb(true);
	},
			config::RemoteAcquireFrameReplyTimeout, /* fatal */ false);

	if (!sent) {
		pending->cb(false);
	}
}

AppWindow *RemoteRenderClient::resolveWindow(uint64_t windowId) const {
	auto registry = _host ? _host->getSharedObjects() : nullptr;
	return static_cast<AppWindow *>(registry ? registry->resolveWindow(windowId) : nullptr);
}

void RemoteRenderClient::nudgeWindow(uint64_t windowId) {
	/* A cancelled frame reschedules nothing by itself: the engine frees the slot and stops there, so
	without a nudge the window waits for the next thing that happens to ask for a frame -- on a
	headless server, possibly nothing.

	It has to be asked LATER, not now: `setReadyForNextFrame` only schedules when no frame is active,
	and the frame being cancelled still is. So the window is remembered and asked on the next pump,
	by which time the cancel has gone through. */
	for (auto it : _nudgeWindows) {
		if (it == windowId) {
			return;
		}
	}
	_nudgeWindows.emplace_back(windowId);
}

void RemoteRenderClient::flushNudges() {
	if (_nudgeWindows.empty()) {
		return;
	}
	auto windows = sp::move(_nudgeWindows);
	_nudgeWindows.clear();
	for (auto windowId : windows) {
		if (auto w = resolveWindow(windowId)) {
			w->setReadyForNextFrame();
		}
	}
}

void RemoteRenderClient::cancelFrame(uint64_t frameId, uint64_t windowId,
		Rc<core::LocalFrameRequestProxy> &&proxy, StringView reason) {
	++_lateFrames;
	++_consecutiveLateFrames;
	log::source().warn("RemoteRenderClient", "frame ", frameId, " of window ", windowId, ": ",
			reason, "; cancelling it (", _consecutiveLateFrames, " in a row)");

	/* Through the window rather than through the frame: invalidating is presentation-thread work,
	and going there by hand would race the nudge below. A window holds at most one frame at a time
	(nothing else is scheduled while one is active), so "the window's remote frames" is this frame. */
	(void)proxy;
	if (auto w = resolveWindow(windowId)) {
		w->invalidateRemoteFrames();
	}

	nudgeWindow(windowId);
}

void RemoteRenderClient::dropFrame(uint64_t frameId, StringView reason) {
	auto it = _pendingFrames.find(frameId);
	if (it == _pendingFrames.end()) {
		return;
	}
	auto windowId = it->second.windowId;
	_pendingFrames.erase(it);
	log::source().warn("RemoteRenderClient", "frame ", frameId, " of window ", windowId, ": ",
			reason, "; dropping it");
	if (auto w = resolveWindow(windowId)) {
		w->invalidateRemoteFrames();
	}
	nudgeWindow(windowId);
}

bool RemoteRenderClient::checkFrameDeadlines(uint64_t nowUs) {
	// Windows whose frame was cancelled since the last pump: by now the cancel has gone through, so
	// asking for another frame takes effect.
	flushNudges();

	if (_pendingFrames.empty()) {
		return _consecutiveLateFrames >= kMaxConsecutiveLateFrames;
	}

	// Collected first: cancelling erases from the map.
	Vector<uint64_t> expired;
	for (auto &it : _pendingFrames) {
		if (it.second.inputDeadline != 0 && nowUs >= it.second.inputDeadline) {
			expired.emplace_back(it.first);
		}
	}

	for (auto frameId : expired) {
		auto it = _pendingFrames.find(frameId);
		if (it == _pendingFrames.end()) {
			continue;
		}
		auto windowId = it->second.windowId;
		auto proxy = sp::move(it->second.proxy);
		_pendingFrames.erase(it);
		cancelFrame(frameId, windowId, sp::move(proxy), "the client never committed its input");
	}

	return _consecutiveLateFrames >= kMaxConsecutiveLateFrames;
}

/* Feeds the inputs a remote client can not produce. `FrameCapture` is server state (armed on the
 * AppWindow), and the client never ships it, but a declared input that is never fed wedges the
 * frame and stops presentation. So an input is submitted every frame, empty when nothing is armed.
 * The capture is taken, not read, and `windowId` must come from the frame, not the latest window,
 * or the capture goes to the wrong window.
 */
void RemoteRenderClient::submitServerOwnedInputs(uint64_t frameId, uint64_t windowId,
		NotNull<core::LocalFrameRequestProxy> proxy) {
	auto req = Rc<core::FrameRequest>(proxy->getRequest());
	if (!req) {
		return;
	}
	auto &queue = req->getQueue();
	if (!queue) {
		return;
	}

	const core::AttachmentData *captureData = nullptr;
	for (auto &a : queue->getAttachments()) {
		if (a->key == core::FrameCaptureAttachmentName
				&& hasFlag(a->usage, core::AttachmentUsage::Input)) {
			captureData = a;
			break;
		}
	}
	if (!captureData) {
		return; // a queue without the capture attachment has nothing to feed
	}

	Rc<core::FrameCaptureInput> capture;
	if (auto reg = _host ? _host->getSharedObjects() : nullptr) {
		if (auto w = static_cast<AppWindow *>(reg->resolveWindow(windowId))) {
			capture = w->takeFrameCaptureInput();
		}
	}
	if (!capture) {
		// Empty is the normal case: nothing armed. It still has to be submitted (see above).
		capture = Rc<core::FrameCaptureInput>::alloc();
	}

	// Inputs are added on the gapi loop thread, like every other input on this path.
	if (auto loop = _host->getGlLoop()) {
		loop->performOnThread([req, captureData, capture = sp::move(capture)]() mutable {
			req->addInput(captureData, sp::move(capture));
		});
	}
}

void RemoteRenderClient::handleFrameInput(uint64_t frameId, SpanView<StringView> attachmentKeys,
		BytesView bytes, const Value &frameData, size_t messageSize, const Value &inputTrace) {
	const auto received = inputTrace.isNull() ? 0 : sp::platform::nanoclock(ClockType::Monotonic);
	++_frameInputStats.messages;
	_frameInputStats.bytes += messageSize;
	_frameInputStats.lastBytes = messageSize;

	// The cache operations before anything else, even for a frame that is gone: the client's mirror
	// changed when it wrote them, and every later input relies on the cache having changed too.
	if (_frameData) {
		auto st = _frameData->apply(frameData);
		if (st == Status::Declined) {
			// written before the client saw the last reset: its references point into the old epoch
			dropFrame(frameId, "the input was written before the frame data reset");
			return;
		} else if (!sprt::status::isSuccessful(st)) {
			resetFrameData(st == Status::ErrorBufferOverflow ? "the client stored past the budget"
															 : "an invalid operation list");
			dropFrame(frameId, "its frame data was refused");
			return;
		}
	}

	auto it = _pendingFrames.find(frameId);
	if (it == _pendingFrames.end()) {
		return;
	}
	auto req = Rc<core::FrameRequest>(it->second.proxy->getRequest());
	if (!req) {
		return;
	}
	if (!inputTrace.isNull() && !req->getInputTrace()) {
		auto trace = remote::deserializeInputTrace(inputTrace);
		if (trace) {
			trace->committed = received;
			req->setInputTrace(sp::move(trace));
		} else {
			++_frameInputStats.invalidInputTrace;
		}
	}
	auto &queue = req->getQueue();
	if (!queue) {
		return;
	}

	// Resolve every target attachment and deserialize the payload once (all keys accept the same
	// input type). Client-minted gating dependency ids go into `remoteWaitDependencyIds` via
	// makeInputData; this local must outlive the deserialize call.
	Vector<const core::AttachmentData *> atts;
	Rc<core::AttachmentInputData> input;
	Vector<uint32_t> remoteWaitDependencyIds;
	for (auto key : attachmentKeys) {
		auto attData = queue->getAttachment(key);
		if (!attData || !attData->attachment) {
			log::source().warn("RemoteRenderClient", "FrameInput ", frameId,
					" for unknown attachment '", key, "'");
			continue;
		}
		if (!input) {
			input = attData->attachment->makeInputData(this, it->second.windowId);
		}
		atts.emplace_back(attData);
	}
	// Report which step failed and for which attachment: unknown key, no input type, or a rejected
	// payload.
	if (atts.empty() || !input) {
		StringStream keys;
		for (auto key : attachmentKeys) { keys << " '" << key << "'"; }
		log::source().warn("RemoteRenderClient", "FrameInput ", frameId,
				": no attachment of queue '", queue->getName(), "' accepts input for", keys.str());
		return;
	}
	// The client's data identities go into this session's namespace: two clients, or a client and
	// the server's own Director, both count from 1.
	if (!input->deserialize(bytes, &remoteWaitDependencyIds, _session->getId(), _frameData)) {
		log::source().warn("RemoteRenderClient", "FrameInput ", frameId, ": attachment '",
				atts.front()->key, "' rejected its ", bytes.size(), "-byte payload");
		// Most likely a reference to data the cache does not hold: whatever the client believes the
		// server has is wrong now, so both start over.
		resetFrameData("a frame input did not deserialize");
		dropFrame(frameId, "its input did not deserialize");
		return;
	}

	// Reconcile the frame's remote dependency ids to server-local DependencyEvents that gate it
	// (font atlas update or forwarded material compile). Unknown ids are skipped.
	for (auto depId : remoteWaitDependencyIds) {
		if (auto dep = reconcileDependency(depId)) {
			input->waitDependencies.emplace_back(sp::move(dep));
		}
	}
	if (it->second.windowId == _videoReplayWindow) {
		++it->second.inputMessages;
#if MODULE_XENOLITH_RENDERER_BASIC2D
		if (it->second.inputMessages == 1 && !atts.empty() && input->waitDependencies.empty()
				&& queue->getTypeTag() == toInt(basic2d::QueueType::Flat)
				&& dynamic_cast<basic2d::FrameContextHandle2d *>(input.get())) {
			it->second.replayAttachments = atts;
			it->second.replayInput = input;
		} else {
			it->second.replayAttachments.clear();
			it->second.replayInput = nullptr;
		}
#endif
	}

	// Submit on the gapi loop thread (where the frame queue runs); the one input object is shared
	// across all its attachments.
	if (auto loop = _host->getGlLoop()) {
		loop->performOnThread([req, atts = sp::move(atts), input = sp::move(input)]() mutable {
			for (auto a : atts) { req->addInput(a, Rc<core::AttachmentInputData>(input)); }
		});
	}
}

void RemoteRenderClient::requestVideoReplay(uint64_t windowId) {
	if (_videoReplayWindow != windowId) {
		_videoReplay = {};
		_videoReplayWindow = windowId;
		_videoReplayAfter = sp::platform::clock(ClockType::Monotonic);
		_videoReplayFrames = 0;
	}
	_videoReplayRequested = true;
}

void RemoteRenderClient::invalidateVideoReplay(uint64_t windowId) {
	if (_videoReplayWindow == windowId) {
		_videoReplay = {};
		_videoReplayAfter = sp::platform::clock(ClockType::Monotonic);
		_videoReplayRequested = false;
	}
}

void RemoteRenderClient::handleFrameCommit(uint64_t frameId) {
	auto it = _pendingFrames.find(frameId);
	if (it != _pendingFrames.end()) {
		if (it->second.windowId == _videoReplayWindow) {
			if (auto request = it->second.proxy->getRequest()) {
				if (request->getContentClock() > _videoReplayAfter) {
					_videoReplay = {request->getQueue(), request->getFrameConstraints(),
							sp::move(it->second.replayAttachments), sp::move(it->second.replayInput)};
				}
			}
		}
		if (_session && (frameId % 64) == 0 && ::getenv("XL_REMOTE_FRAME_PROFILE")) {
			if (auto request = it->second.proxy->getRequest()) {
				auto started = request->getContentClock();
				auto answered = it->second.inputDeadline - config::RemoteFrameInputDeadline;
				auto done = sp::platform::clock(ClockType::Monotonic);
				if (started && started <= answered && answered <= done) {
					::printf("TAU-WM remote frame=%llu peer=%lld us=%llu acquire=%llu input=%llu\n",
							(unsigned long long)frameId, (long long)_session->getPeerPid(),
							(unsigned long long)started, (unsigned long long)(answered - started),
							(unsigned long long)(done - answered));
				}
			}
		}
		_pendingFrames.erase(it);
		// The client delivered a whole frame, so whatever it was late with before is behind it.
		_consecutiveLateFrames = 0;
	}
}

Rc<core::DependencyEvent> RemoteRenderClient::reconcileDependency(uint32_t depId) {
	auto it = _materialDeps.find(depId);
	if (it != _materialDeps.end()) {
		return it->second;
	}
	if (auto fs = _session ? _session->getFontServer() : nullptr) {
		return fs->reconcileDependency(depId);
	}
	return nullptr;
}

void RemoteRenderClient::handleCompileMaterials(BytesView payload) {
	const auto v = remote::readMessagePayload<Interface>(payload);
	auto windowId = uint64_t(v.getInteger("window"));

	auto reg = _host->getSharedObjects();
	auto fontServer = _session ? _session->getFontServer() : nullptr;
	if (!reg || !_session) {
		return;
	}

	// Resolve the window's shared queue + its (single) material attachment.
	const core::MaterialAttachment *att = nullptr;
	core::Queue *queue = nullptr;
	auto &windows = reg->getWindows();
	auto wit = windows.find(windowId);
	if (wit != windows.end()) {
		for (auto qid : wit->second.queues) {
			if (auto qi = reg->resolveQueue(qid)) {
				if (!qi->materials.empty()) {
					att = qi->materials.begin()->first;
					queue = qi->queue.get();
					break;
				}
			}
		}
	}
	auto window = static_cast<AppWindow *>(reg->resolveWindow(windowId));
	if (!att || !queue || !window) {
		log::source().warn("RemoteRenderClient",
				"CompileMaterials: no material attachment / window ", windowId);
		return;
	}

	auto input = Rc<core::MaterialInputData>::alloc();
	input->setAttachment(att);

	// Resolve a material pipeline by key as FrameContext::readMaterials does: material attachment's
	// texture-set layout -> binding pipeline layouts -> families -> graphic pipelines. The
	// top-level table is empty for a dynamically-built queue.
	auto resolvePipeline = [&](StringView key) -> const core::GraphicPipelineData * {
		if (auto tl = att->getTargetLayout()) {
			for (auto bl : tl->bindingLayouts) {
				for (auto fam : bl->families) {
					for (auto p : fam->graphicPipelines) {
						if (p->key == key) {
							return p;
						}
					}
				}
			}
		}
		// Fallback: the top-level table (populated for statically-compiled queues).
		return queue->getGraphicPipeline(key);
	};

	// Resolve a static (non-atlas) image by its gAPI object id through an existing material in this
	// set that references the same ImageObject; the wire carries only the id.
	auto resolveStaticImageData = [&](uint64_t imageId) -> const core::ImageData * {
		if (_session->isDynamicImage(imageId)) { return nullptr; }
		if (auto image = _session->resolveResourceImage(imageId)) {
			return image;
		}
		auto obj = reg->resolveObject(imageId);
		if (!obj) {
			return nullptr;
		}
		if (auto set = att->getMaterials()) {
			for (auto &mit : set->getMaterials()) {
				for (auto &img : mit.second->getImages()) {
					if (img.image && img.image->image.get() == obj) {
						return img.image;
					}
				}
			}
		}
		return nullptr;
	};

	Set<uint64_t> usedDynamicImages;
	struct ResourceOwners : Ref {
		Vector<Rc<core::Resource>> resources;
	};
	for (auto &mn : v.getValue("mats").asArray()) {
		auto id = core::MaterialId(mn.getInteger("id"));
		auto pipeline = resolvePipeline(mn.getString("pl"));
		if (!pipeline) {
			log::source().warn("RemoteRenderClient", "CompileMaterials: unknown pipeline '",
					mn.getString("pl"), "'");
			continue;
		}
		Vector<core::MaterialImage> images;
		Vector<uint64_t> dynamicImages;
		auto owners = Rc<ResourceOwners>::alloc();
		bool ok = true;
		for (auto &in : mn.getValue("imgs").asArray()) {
			uint64_t imageId = 0;
			auto mi = remote::deserializeMaterialImage(in, imageId);

			// The codec carries only the binding and view info. The font atlas image is rebuilt
			// from the font server's current instance; any other image is a static resource image
			// reused from an existing material in this set.
			if (auto inst = _session->resolveDynamicImage(imageId, windowId, mi.info)) {
				mi.dynamic = inst;
				mi.image = &inst->data;
				dynamicImages.emplace_back(imageId);
			} else if (auto inst = fontServer ? fontServer->resolveAtlasInstance(imageId) : nullptr) {
				mi.dynamic = inst;
				mi.image = &inst->data;
			} else if (auto imgData = resolveStaticImageData(imageId)) {
				mi.image = imgData;
				if (imgData->resource) {
					owners->resources.emplace_back(const_cast<core::Resource *>(imgData->resource));
				}
			} else {
				log::source().warn("RemoteRenderClient", "CompileMaterials: unresolved image id ",
						imageId);
				ok = false;
				break;
			}
			images.emplace_back(sp::move(mi));
		}
		if (!ok || images.empty()) {
			continue;
		}
		if (auto mat = Rc<core::Material>::create(id, pipeline, sp::move(images),
					Rc<Ref>(owners))) {
			input->materialsToAddOrUpdate.emplace_back(sp::move(mat));
			for (auto image : dynamicImages) { usedDynamicImages.emplace(image); }
		}
	}

	for (auto &id : v.getValue("remove").asArray()) {
		input->materialsToRemove.emplace_back(core::MaterialId(id.getInteger()));
	}
	if (input->materialsToAddOrUpdate.empty() && input->materialsToRemove.empty()) {
		return;
	}

	// Server-local gating events signalled by the compile, registered for handleFrameInput. A fired
	// dependency is removed, so a later frame referencing its id treats it as satisfied.
	Vector<Rc<core::DependencyEvent>> events;
	for (auto &dn : v.getValue("deps").asArray()) {
		auto depId = uint32_t(dn.getInteger());
		auto ev = Rc<core::DependencyEvent>::alloc(
				core::DependencyEvent::QueueSet{Rc<core::Queue>(att->getCompiler())},
				"RemoteMaterialDep");
		// Drop the dependency from _materialDeps once signalled. The signal fires on the GPU loop
		// thread and may outlive the connection, so capture an Rc and hop to the app thread.
		ev->setSignalCallback(
				[self = Rc<RemoteRenderClient>(this), host = Rc<ServerAppThread>(_host), depId]() {
			host->performOnAppThread([self, depId]() { self->_materialDeps.erase(depId); },
					self.get());
		});
		_materialDeps.emplace(depId, ev);
		events.emplace_back(sp::move(ev));
	}

	//log::source().info("RemoteRenderClient", "CompileMaterials: compiling ",
	//		input->materialsToAddOrUpdate.size(), " material(s) for window ", windowId);
	_session->retainImageMaterials(*input, usedDynamicImages);
	window->compileMaterials(sp::move(input), events);
}

void RemoteRenderClient::handleRenderQueueAttached(const Rc<core::Queue> &) {
	// Not forwarded: the client selects the queue itself and reports it with AttachQueue.
}

void RemoteRenderClient::handleConstraintsChanged(const core::FrameConstraints &) {
	// Not forwarded: constraints reach the client in every AcquireFrame.
}

void RemoteRenderClient::handleWindowGeometryChanged(uint64_t windowId,
		const sprt::window::WindowGeometry &g) {
	// Forwarded: geometry has no other carrier, and AppWindow::notifyWindowGeometry calls this only
	// on a real change. A window that is not shared reports windowId 0 and is dropped.
	if (isClosed() || windowId == 0) {
		return;
	}
	invalidateVideoReplay(windowId);

	Value msg;
	msg.addInteger(int64_t(windowId));
	msg.addValue(remote::serializeWindowGeometry(g));

	getConnection()->sendCborMessage(remote::Domain::Window,
			toInt(remote::WindowCode::WindowGeometryChanged), msg);
}

void RemoteRenderClient::handleInputEvents(uint64_t windowId,
		Vector<core::InputEventData> &&events) {
	// The server's window dispatches platform input here while a remote client is attached. Forward
	// the batch in the typed wire format (see serializeInputEvents).
	if (isClosed() || windowId == 0 || events.empty()) {
		return;
	}
	invalidateVideoReplay(windowId);

	for (auto &event : events) {
		if (event.trace.origin) {
			event.trace.forwarded = sp::platform::nanoclock(ClockType::Monotonic);
		}
	}
	Bytes blob;
	remote::serializeInputEvents(blob, windowId, events);

	getConnection()->sendMessage(remote::Domain::Window, toInt(remote::WindowCode::InputEvents),
			BytesView(blob.data(), blob.size()));
}

void RemoteRenderClient::handleTextInput(uint64_t windowId, const core::TextInputState &state) {
	// Echo of the text input state decided by the window's processor; the client's only source for
	// it.
	if (isClosed() || windowId == 0) {
		return;
	}

	Value msg;
	msg.addInteger(int64_t(windowId));
	msg.addValue(remote::serializeTextInputState(state));

	getConnection()->sendCborMessage(remote::Domain::Window,
			toInt(remote::WindowCode::TextInputState), msg);
}
void RemoteRenderClient::handleTextInputOcclusion(uint64_t windowId, uint64_t serial,
		const core::TextInputOcclusion &coverage) {
	if (isClosed() || !windowId || !serial
			|| (_occlusionPeerKnown && !_session->getPeerInfo().supportsTextInputOcclusion())) {
		return;
	}
	_textOcclusion.insert_or_assign(windowId, pair(serial, coverage));
	flushTextInputOcclusion();
}

void RemoteRenderClient::flushTextInputOcclusion(bool peerKnown) {
	if (isClosed()) {
		_textOcclusion.clear();
		return;
	}
	_occlusionPeerKnown |= peerKnown;
	if (_occlusionPeerKnown && !_session->getPeerInfo().supportsTextInputOcclusion()) {
		_textOcclusion.clear();
		return;
	}
	if (isClosed() || !_session->getPeerInfo().supportsTextInputOcclusion()
			|| !(remote::kSupportedWindowCodes
					& remote::codeBit(remote::WindowCode::TextInputOcclusion))) {
		return;
	}
	for (auto &[window, value] : _textOcclusion) {
		getConnection()->sendCborMessage(remote::Domain::Window,
				toInt(remote::WindowCode::TextInputOcclusion),
				remote::serializeTextInputOcclusion(window, value.first, value.second));
	}
	_textOcclusion.clear();
}

void RemoteRenderClient::handleFramePresented(uint64_t) {
	// Not forwarded: nothing on the receiving side uses it. A presented-frame signal, when needed,
	// is available as FrameTimingInfo::lastFrameOrder in the AcquireFrame piggyback.
}

void RemoteRenderClient::pushDrawStat(uint64_t windowId, const core::DrawStat &stat) {
	// Called on the render thread, where the connection must not be touched: hop to the app thread
	// and hold the value for the next frame request. Captures an Rc, since the push can outlive the
	// connection.
	if (!_host) {
		return;
	}
	_host->performOnAppThread([self = Rc<RemoteRenderClient>(this), windowId, stat] {
		self->_drawStats.insert_or_assign(windowId, WindowDrawStat{stat, true});
	}, this);
}

void RemoteRenderClient::handleMaterialsUpdated(uint64_t queue, NotNull<core::MaterialSet> set,
		NotNull<remote::ObjectRegistry> registry) {
	if (isClosed()) {
		return;
	}

	auto data = remote::QueueCodec::encodeMaterials(queue, *set, *registry);
	if (data.empty()) {
		return;
	}

	getConnection()->sendMessage(remote::Domain::Window, toInt(remote::WindowCode::UpdateMaterials),
			data);
}

} // namespace stappler::xenolith
