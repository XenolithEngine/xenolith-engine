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

// Tests for dispatch::Looper::listenSocket / connectSocket: SocketAddress
// parsing, a loopback-TCP echo round-trip (listen on an ephemeral port,
// connect on the same looper, exchange + EOF), a large transfer that forces
// write backpressure, AF_UNIX path sockets with stale-file rebinding, descriptor
// passing over AF_UNIX, and the error paths (connect refused, double bind). Both endpoints run on ONE looper
// thread - the API's target usage shape (the scene inspector).

#include <sprt/runtime/dispatch/looper.h>
#include <sprt/runtime/dispatch/handle.h>

#include <sprt/cxx/thread>
#include <sprt/c/__sprt_unistd.h>
#include <sprt/c/__sprt_fcntl.h>
#include <sprt/c/sys/__sprt_mman.h>
#include "../tests.h"

#if SPRT_LINUX || SPRT_MACOS
#include "../../../runtime/src/dispatch/platform/fd/SPEventDatagramSupport.h"
#include <sprt/cxx/list>
#endif

namespace sprt {

// The whole suite drives real sockets, which the wasm sandbox does not provide;
// performSocketTests() reports a SKIP there instead, so none of the machinery below
// is built.
#if !SPRT_WASM

namespace {

namespace dispatch = sprt::dispatch;

using dispatch::SocketAddress;
using dispatch::StreamHandle;

static bool report(bool ok, StringView name, int &failed) {
	sprt::cout << (ok ? "PASS  " : sprt::test::failed("FAIL  ")) << name << "\n";
	if (!ok) {
		++failed;
	}
	return ok;
}

// Drive the loop until `done` or a wall-clock budget expires (never hangs a CI
// run on a lost event).
static bool drive(dispatch::Looper *looper, const bool &done, uint32_t maxMs = 5'000) {
	uint32_t waited = 0;
	while (!done && waited < maxMs) {
		looper->wait(dispatch::TimeInterval::milliseconds(25));
		waited += 25;
	}
	return done;
}

#if SPRT_LINUX || SPRT_MACOS
static void testSocketTransfer(dispatch::Looper *ingress, int &failed) {
	sprt::atomic<dispatch::Looper *> target = nullptr;
	sprt::atomic<bool> targetReady = false;
	sprt::atomic<bool> targetFailed = false;
	bool done = false;
	bool matched = false;
	bool dropped = false;
	bool rejected = false;
	bool stoppedRejected = false;
	using dispatch::QueueEngine;
	auto engine = ingress->getQueue()->getEngine();
	sprt::thread worker([&] {
		dispatch::LooperInfo info;
		info.workersCount = 0;
		info.engineMask = engine;
		auto loop = dispatch::Looper::acquire(sprt::move(info));
		target.store(loop);
		targetReady.store(true);
		if (loop) {
			loop->run();
		}
	});
	while (!targetReady.load()) { sprt::this_thread::yield(); }
	Rc<dispatch::Looper> owner(target.load());
	if (!owner) {
		worker.join();
		report(false, "handoff creates independent target queue", failed);
		return;
	}

	struct Mail : Ref {
		dispatch::AcceptedSocket socket;
		size_t offset = 0;
	};
	const uint8_t payload[] = {0, 23, 44, 155, 255};
	int accepts = 0;
	dispatch::ListenInfo info;
	info.address = SocketAddress::parse("127.0.0.1:0");
	info.onAcceptToken = [&](dispatch::AcceptedSocket &&incoming) {
		if (++accepts == 1) {
			// Returning without adoption closes the undispatched socket.
			dropped = bool(incoming);
			return;
		}
		if (accepts == 2 || accepts == 4) {
			Status status = Status::Ok;
			auto refused = owner->adoptSocket(sprt::move(incoming), &status);
			bool closed = !refused && !incoming && status == Status::ErrorNotPermitted;
			if (accepts == 2) {
				rejected = closed;
			} else {
				stoppedRejected = closed;
			}
			return;
		}
		auto mail = Rc<Mail>::alloc();
		mail->socket = sprt::move(incoming);
		owner->performOnThread([&, mail] {
			Status result = Status::Pending;
			auto stream = owner->adoptSocket(sprt::move(mail->socket), &result);
			if (!stream || result != Status::Ok || mail->socket || !owner->isOnThisThread()
					|| ingress->isOnThisThread()) {
				targetFailed.store(true);
				ingress->performOnThread([&] { done = true; }, nullptr, false);
				return;
			}
			auto read = [&, stream, mail](BytesView bytes) {
				auto &offset = mail->offset;
				if (bytes.empty()) {
					bool success = offset == sizeof(payload);
					stream->shutdownWrite();
					ingress->performOnThread([&, success] {
						matched = success;
						done = true;
					}, nullptr, false);
				} else {
					if (offset + bytes.size() > sizeof(payload)
							|| __builtin_memcmp(bytes.data(), payload + offset, bytes.size())
									!= 0) {
						targetFailed.store(true);
					}
					offset += bytes.size();
				}
				return Status::Ok;
			};
			owner->schedule(dispatch::TimeInterval::milliseconds(5),
					[stream, read = sprt::move(read)](dispatch::Handle *, bool ok) {
				if (ok) {
					stream->read(read);
				}
			});
		}, mail, false);
	};
	auto listener = ingress->listenSocket(sprt::move(info));
	if (listener) {
		auto address = listener->getAddress();
		for (int i = 0; i < 3; ++i) {
			auto peer =
					ingress->connectSocket(address, [i, &payload](StreamHandle *peer, Status st) {
				if (st == Status::Ok && i == 2) {
					peer->write(BytesView(payload, sizeof(payload)));
					peer->shutdownWrite();
				}
			});
			if (i == 2) {
				drive(ingress, done);
			} else {
				bool closed = false;
				if (peer) {
					peer->read([&](BytesView bytes) {
						if (bytes.empty()) {
							closed = true;
						}
						return Status::Ok;
					});
					drive(ingress, closed);
					peer->cancel();
				}
				report(closed,
						i == 0 ? "dropped handoff token closes fd" : "rejected adoption closes fd",
						failed);
			}
			if (peer) {
				peer->cancel();
			}
		}
	}
	owner->performOnThread([owner] { owner->wakeup(dispatch::WakeupFlags::Graceful); }, nullptr,
			false);
	worker.join();
	if (listener) {
		bool lateClosed = false;
		auto peer = ingress->connectSocket(listener->getAddress(), [](StreamHandle *, Status) { });
		if (peer) {
			peer->read([&](BytesView bytes) {
				if (bytes.empty()) {
					lateClosed = true;
				}
				return Status::Ok;
			});
			drive(ingress, lateClosed);
			peer->cancel();
		}
		listener->cancel();
		stoppedRejected &= lateClosed;
	}
	report(done && matched && dropped && rejected && stoppedRejected && !targetFailed.load(),
			"handoff preserves bytes and EOF on another Looper", failed);
}

static void testAcceptCancellation(dispatch::Looper *loop, int &failed) {
	using namespace dispatch;
	auto openDescriptors = [] {
		int result = 0;
		for (int fd = 0; fd < 256; ++fd) {
			if (::__sprt_fcntl(fd, __SPRT_F_GETFD, 0) >= 0) {
				++result;
			}
		}
		return result;
	};
	auto before = openDescriptors();
	int terminal = 0;
	bool valid = true;
	for (int n = 0; n < 24; ++n) {
		ListenInfo info;
		info.address = SocketAddress::parse("127.0.0.1:0");
		info.onAcceptToken = [](AcceptedSocket &&) { };
		info.completion = CompletionHandle<ListenHandle>::create(&terminal,
				+[](int *count, ListenHandle *, uint32_t, Status) { ++*count; });
		auto listener = loop->listenSocket(sprt::move(info));
		if (!listener) {
			valid = false;
			break;
		}
		auto peer = loop->connectSocket(listener->getAddress(), [](StreamHandle *, Status) { });
		// The kernel can complete ACCEPT before the cancellation CQE is processed.
		listener->cancel();
		if (peer) {
			peer->cancel();
		}
		loop->wait(TimeInterval::milliseconds(1));
	}
	loop->wait(TimeInterval::milliseconds(5));
	report(valid && terminal == 24 && openDescriptors() == before,
			"accept cancellation closes late successful descriptors", failed);
}

static void testBoundedStream(dispatch::Looper *loop, int &failed) {
	using namespace dispatch;
	Vector<uint8_t> payload(96 * 1'024);
	for (size_t i = 0; i < payload.size(); ++i) { payload[i] = uint8_t(i % 251); }
	size_t received = 0, written = 0, notifications = 0;
	bool valid = true, done = false, resumed = false;
	Rc<StreamHandle> peer, remote;
	Rc<Handle> timer;
	Function<void(Status)> pump;
	pump = [&](Status status) {
		if (status != Status::Ok) {
			valid = false;
			done = true;
			return;
		}
		while (written < payload.size()) {
			auto result =
					peer->writeSome(BytesView(payload.data() + written, payload.size() - written));
			valid &= peer->getPendingWriteBytes() <= 4'096 && result.acceptedBytes <= 4'096;
			written += result.acceptedBytes;
			if (result.status == Status::ErrorBusy) {
				valid &= peer->whenWritable([&](Status st) {
					++notifications;
					pump(st);
				}) == Status::Ok;
				return;
			}
			if (result.status != Status::Ok || !result.acceptedBytes) {
				valid = false;
				done = true;
				return;
			}
		}
		peer->shutdownWrite();
	};

	auto listener =
			loop->listenSocket(SocketAddress::parse("127.0.0.1:0"), [&](Rc<StreamHandle> &&stream) {
		remote = sprt::move(stream);
		remote->read([&](BytesView bytes) {
			valid &= resumed;
			if (bytes.empty()) {
				remote->shutdownWrite();
				done = true;
			} else {
				valid &= received + bytes.size() <= payload.size()
						&& __builtin_memcmp(payload.data() + received, bytes.data(), bytes.size())
								== 0;
				received += bytes.size();
			}
			return Status::Ok;
		});
		remote->pauseRead(); // io_uring already has a RECV in flight
		timer = loop->schedule(TimeInterval::milliseconds(5), [&](Handle *, bool ok) {
			if (ok) {
				resumed = true;
				remote->resumeRead();
			}
		});
	});
	if (listener) {
		peer = loop->connectSocket(listener->getAddress(), [&](StreamHandle *, Status status) {
			loop->performOnThread([&, status] {
				if (status != Status::Ok || !peer) {
					valid = false;
					done = true;
					return;
				}
				int smallBuffer = 1'024;
				valid &= ::__sprt_setsockopt(SOCKET(peer->getSocket()), __SPRT_SOL_SOCKET,
								 __SPRT_SO_SNDBUF, &smallBuffer, sizeof(smallBuffer))
						== 0;
				valid &= peer->setWriteWatermarks(4'096, 2'048) == Status::Ok;
				valid &= peer->write(BytesView(payload)) == Status::ErrorBusy;
				pump(Status::Ok);
			}, nullptr, false);
		});
		drive(loop, done);
	}
	if (peer) {
		peer->cancel();
	}
	if (remote) {
		remote->cancel();
	}
	if (listener) {
		listener->cancel();
	}
	if (timer) {
		timer->cancel();
	}
	report(done && valid && resumed && notifications > 0 && received == payload.size()
					&& written == received,
			"bounded TCP write and paused in-flight receive preserve bytes and EOF", failed);
}

static void testDatagramEdges(int &failed) {
	using namespace dispatch;
	struct Packet {
		Vector<uint8_t> bytes;
		Function<void(Status)> completion;
	};
	__malloc_list<Packet> queue;
	size_t pending = 3;
	int complete = 0;
	queue.emplace_back(
			Packet{Vector<uint8_t>(3), [&](Status st) { complete += st == Status::Ok; }});
	auto alive = [] { return true; };
	dispatch::datagram_detail::drainDatagramWrites(queue, pending, 1, [](Packet &) {
		return Status::Pending; // the same result as EAGAIN from sendmsg
	}, alive);
	bool retained = pending == 3 && complete == 0 && queue.size() == 1;
	dispatch::datagram_detail::drainDatagramWrites(queue, pending, 1,
			[](Packet &) { return Status::Ok; }, alive);
	report(retained && pending == 0 && complete == 1 && queue.empty(),
			"UDP EAGAIN preserves packet and credit until writable", failed);

	__SPRT_MSGHDR_NAME control{};
	control.msg_flags = __SPRT_MSG_CTRUNC;
	int visits = 0;
	bool completeControl = dispatch::datagram_detail::visitDatagramControl(control,
			[&](const auto &, const uint8_t *, size_t) { ++visits; });
	report(!completeControl && visits == 0, "UDP ancillary truncation invalidates metadata",
			failed);
}

static void testDatagram(dispatch::Looper *loop, int &failed) {
	using namespace dispatch;
	bool done = false;
	bool valid = true;
	int received = 0, sent = 0, cancelled = 0, terminal = 0, writable = 0;
	bool testEcn = false;
	DatagramInfo rx;
	rx.address = SocketAddress::parse("127.0.0.1:0");
	rx.maxPayload = 3;
	rx.onPacket = [&](DatagramHandle &, const DatagramPacket &packet) {
		valid &= packet.local.port != 0 && packet.peer.port != 0 && !packet.ancillaryTruncated;
		if (++received == 1) {
			valid &= packet.payload.empty() && !packet.truncated;
		}
		if (received == 2) {
			valid &= packet.payload.size() == 3 && packet.truncated && packet.payload[0] == 7;
			valid &= !testEcn || packet.ecn == 2;
			done = true;
		} else if (received == 3) {
			valid &= packet.payload.empty() && !packet.truncated;
			done = true;
		}
	};
	rx.completion = CompletionHandle<DatagramHandle>::create(&terminal,
			+[](int *terminal, DatagramHandle *, uint32_t, Status) { ++*terminal; });
	auto receiver = loop->bindDatagram(sprt::move(rx));
	DatagramInfo tx;
	tx.address = SocketAddress::parse("127.0.0.1:0");
	tx.maxQueuedPackets = 2;
	tx.maxQueuedBytes = 4;
	tx.onPacket = [](DatagramHandle &, const DatagramPacket &) { };
	auto sender = loop->bindDatagram(sprt::move(tx));
	if (!report(receiver && sender, "bind two UDP endpoints", failed)) {
		return;
	}
	DatagramDestination dest;
	dest.peer = receiver->getAddress();
	const uint8_t bytes[] = {7, 8, 9, 10};
	auto completion = [&](Status st) {
		if (st == Status::Ok) {
			++sent;
		} else if (st == Status::ErrorCancelled) {
			++cancelled;
		}
	};
	valid &= sender->send({}, dest, completion) == Status::Ok;
	testEcn = sender->getCapabilities().ecnSend && receiver->getCapabilities().ecnReceive;
	if (testEcn) {
		dest.ecn = 2;
	}
	valid &= sender->send(BytesView(bytes, sizeof(bytes)), dest, completion) == Status::Ok;
	valid &= sender->send({}, dest) == Status::ErrorBusy;
	valid &= sender->getPendingPackets() == 2 && sender->getPendingBytes() == 4;
	valid &= sender->whenWritable(4, [&](Status st) {
		if (st == Status::Ok) {
			++writable;
		}
	}) == Status::Ok;
	drive(loop, done);
	loop->poll();
	report(done && valid && sent == 2 && writable == 1,
			"UDP boundaries, truncation, packet cap and drain", failed);
	done = false;
	bool sendFailed = false;
	auto broadcast = dest;
	broadcast.ecn = -1;
	broadcast.peer.host = "255.255.255.255";
	bool accepted = sender->send({}, broadcast, [&](Status st) {
		sendFailed = st != Status::Ok && st != Status::ErrorCancelled;
	}) == Status::Ok;
	accepted &= sender->send({}, dest) == Status::Ok;
	drive(loop, done);
	report(accepted && sendFailed && done && valid,
			"UDP packet send error leaves the endpoint usable", failed);
	valid = sender->send(BytesView(bytes, 3), dest, completion) == Status::Ok
			&& sender->send(BytesView(bytes, 2), dest) == Status::ErrorBusy;
	sender->cancel();
	receiver->cancel();
	receiver->cancel();
	report(valid && cancelled == 1 && terminal == 1,
			"UDP byte cap, cancelled send and single terminal completion", failed);
}
#endif

static int runSocketSuite(dispatch::Looper *looper) {
	int failed = 0;

	// 1. SocketAddress::parse forms
	{
		auto u = SocketAddress::parse("unix:/tmp/test.sock");
		auto a = SocketAddress::parse("unix:@abstract-name");
		auto hp = SocketAddress::parse("127.0.0.1:4490");
		auto p = SocketAddress::parse(":8080");
		auto v6 = SocketAddress::parse("[::1]:4490");
		auto v6full = SocketAddress::parse("[2001:db8::ff00:42:8329]:80");
		auto v6mapped = SocketAddress::parse("[::ffff:127.0.0.1]:1");
		auto bad1 = SocketAddress::parse("no-colon");
		auto bad2 = SocketAddress::parse("host.example:80"); // DNS names not supported yet
		auto bad3 = SocketAddress::parse("1.2.3.4:99999");
		auto bad4 = SocketAddress::parse("unix:");
		auto bad5 = SocketAddress::parse("[::1]"); // v6 literal requires a port
		auto bad6 = SocketAddress::parse("[:z:]:1");
		auto bad7 = SocketAddress::parse("[1::2::3]:1"); // second '::'
		report(u.isValid() && u.family == SocketAddress::Family::Unix
						&& u.path == "/tmp/test.sock" //
						&& a.isValid() && a.path == "@abstract-name" //
						&& hp.isValid() && hp.family == SocketAddress::Family::IPv4
						&& hp.host == "127.0.0.1" && hp.port == 4'490 //
						&& p.isValid() && p.host.empty() && p.port == 8'080 //
						&& v6.isValid() && v6.family == SocketAddress::Family::IPv6
						&& v6.host == "::1" && v6.port == 4'490 //
						&& v6full.isValid() && v6mapped.isValid() //
						&& !bad1.isValid() && !bad2.isValid() && !bad3.isValid() && !bad4.isValid()
						&& !bad5.isValid() && !bad6.isValid() && !bad7.isValid()
						&& u.description() == "unix:/tmp/test.sock"
						&& hp.description() == "127.0.0.1:4490" && p.description() == "127.0.0.1:8080"
						&& v6.description() == "[::1]:4490",
				"SocketAddress::parse / description", failed);
	}

	// 2. loopback TCP echo round-trip with EOF propagation
	{
		Rc<StreamHandle> serverStream;
		bool clientEof = false;
		bool serverClosed = false, clientClosed = false;
		Status connectSt = Status::Pending;
		char echoBuf[64] = {0};
		size_t echoLen = 0;

		auto listener = looper->listenSocket(SocketAddress::parse(":0"),
				[&](Rc<StreamHandle> &&stream) {
			serverStream = sprt::move(stream);
			serverStream->setCloseCallback([&](Status) { serverClosed = true; });
			auto s = serverStream.get();
			serverStream->read([&, s](BytesView d) {
				if (d.empty()) {
					return Status::Ok;
				}
				s->write(d); // echo
				s->shutdownWrite(); // reply complete -> peer sees EOF
				return Status::Done; // stop reading
			});
		});

		bool ok = listener != nullptr;
		uint16_t port = ok ? listener->getAddress().port : 0;
		ok = ok && port != 0;

		Rc<StreamHandle> client;
		if (ok) {
			client = looper->connectSocket(
					SocketAddress::parse(dispatch::toString("127.0.0.1:", port)),
					[&](StreamHandle *, Status s) { connectSt = s; });
			ok = client != nullptr;
		}
		if (ok) {
			client->setCloseCallback([&](Status) { clientClosed = true; });
			client->read([&](BytesView d) {
				if (d.empty()) {
					clientEof = true;
				} else if (echoLen + d.size() <= sizeof(echoBuf)) {
					sprt::memcpy(echoBuf + echoLen, d.data(), d.size());
					echoLen += d.size();
				}
				return Status::Ok;
			});
			client->write(BytesView(reinterpret_cast<const uint8_t *>("ping"), 4));
			client->shutdownWrite();

			drive(looper, clientEof);
			drive(looper, serverClosed);
			drive(looper, clientClosed);
		}

		report(ok && connectSt == Status::Ok && clientEof && echoLen == 4
						&& sprt::memcmp(echoBuf, "ping", 4) == 0 && serverClosed && clientClosed,
				"TCP loopback echo + EOF round-trip", failed);

		if (listener) {
			listener->cancel();
		}
	}

	// 3. large transfer (1 MiB server -> client) forces partial writes / Out interest
	{
		static constexpr size_t TotalSize = 1'024 * 1'024;
		static uint8_t s_pattern[TotalSize];
		for (size_t i = 0; i < TotalSize; ++i) { s_pattern[i] = uint8_t(i * 131 + 17); }

		Rc<StreamHandle> serverStream;
		bool clientEof = false;
		size_t received = 0;
		bool corrupt = false;

		auto listener = looper->listenSocket(SocketAddress::parse(":0"),
				[&](Rc<StreamHandle> &&stream) {
			serverStream = sprt::move(stream);
			// one bulk write: exceeds any socket buffer -> exercises outBuf + Out
			serverStream->write(BytesView(s_pattern, TotalSize));
			serverStream->shutdownWrite();
		});

		bool ok = listener != nullptr && listener->getAddress().port != 0;
		Rc<StreamHandle> client;
		if (ok) {
			client = looper->connectSocket(SocketAddress::parse(
												   dispatch::toString("127.0.0.1:",
														   listener->getAddress().port)),
					[&](StreamHandle *, Status) { });
			ok = client != nullptr;
		}
		if (ok) {
			client->read([&](BytesView d) {
				if (d.empty()) {
					clientEof = true;
					return Status::Ok;
				}
				for (size_t i = 0; i < d.size(); ++i) {
					if (d[i] != uint8_t((received + i) * 131 + 17)) {
						corrupt = true;
						break;
					}
				}
				received += d.size();
				return Status::Ok;
			});
			client->shutdownWrite(); // nothing to send
			drive(looper, clientEof, 15'000);
		}

		report(ok && clientEof && received == TotalSize && !corrupt,
				"large transfer (1 MiB) with backpressure", failed);

		if (listener) {
			listener->cancel();
		}
	}

	// 4. AF_UNIX path echo + rebind over a stale socket file
	{
		const char *path = "sprt_socket_test.sock";
		::__sprt_unlink(path);

		auto addr = SocketAddress::parse(dispatch::toString("unix:", path));

		bool ok = true;
		bool supported = true;
		for (int round = 0; ok && supported && round < 2; ++round) {
			// round 0 binds fresh; round 1 rebinds over the file the cancelled
			// listener may have left behind (stale-file handling)
			Rc<StreamHandle> serverStream;
			bool clientEof = false;
			char buf[8] = {0};
			size_t len = 0;

			auto listener = looper->listenSocket(addr, [&](Rc<StreamHandle> &&stream) {
				serverStream = sprt::move(stream);
				auto s = serverStream.get();
				serverStream->read([&, s](BytesView d) {
					if (d.empty()) {
						return Status::Ok;
					}
					s->write(d);
					s->shutdownWrite();
					return Status::Done;
				});
			});
#if SPRT_WINDOWS
			// AF_UNIX exists on Windows 10 1803+ (afunix.h) but not under wine -
			// treat a failed first bind as "no AF_UNIX here", not as a test failure
			if (!listener && round == 0) {
				supported = false;
				break;
			}
#endif
			ok = listener != nullptr;

			Rc<StreamHandle> client;
			if (ok) {
				client = looper->connectSocket(addr, [&](StreamHandle *, Status) { });
				ok = client != nullptr;
			}
			if (ok) {
				client->read([&](BytesView d) {
					if (d.empty()) {
						clientEof = true;
					} else if (len + d.size() <= sizeof(buf)) {
						sprt::memcpy(buf + len, d.data(), d.size());
						len += d.size();
					}
					return Status::Ok;
				});
				client->write(BytesView(reinterpret_cast<const uint8_t *>("unix"), 4));
				client->shutdownWrite();
				ok = drive(looper, clientEof) && len == 4 && sprt::memcmp(buf, "unix", 4) == 0;
			}
			if (listener) {
				listener->cancel();
				// let the cancel run so round 1 does not race the teardown
				looper->wait(dispatch::TimeInterval::milliseconds(25));
			}
		}
		if (!supported) {
			sprt::cout << "SKIP  AF_UNIX path echo + stale-file rebind (AF_UNIX unsupported)\n";
			sprt::cout << "SKIP  AF_UNIX cancel unlinks the socket path (AF_UNIX unsupported)\n";
		} else {
			report(ok, "AF_UNIX path echo + stale-file rebind", failed);
			// cancel() owns the bound path: a cancelled listener must not leave the socket file
			// behind (the loop above already drove the cancel to completion)
			report(::__sprt_access(path, __SPRT_F_OK) != 0,
					"AF_UNIX cancel unlinks the socket path", failed);
		}
		::__sprt_unlink(path);
	}

	// 4b. IPv6 loopback echo ([::1]:0 -> ephemeral port)
	{
		Rc<StreamHandle> serverStream;
		bool clientEof = false;
		char buf[8] = {0};
		size_t len = 0;
		bool supported = true;

		auto listener = looper->listenSocket(SocketAddress::parse("[::1]:0"),
				[&](Rc<StreamHandle> &&stream) {
			serverStream = sprt::move(stream);
			auto s = serverStream.get();
			serverStream->read([&, s](BytesView d) {
				if (d.empty()) {
					return Status::Ok;
				}
				s->write(d);
				s->shutdownWrite();
				return Status::Done;
			});
		});
		if (!listener) {
			supported = false; // IPv6 disabled on this host
		}

		bool ok = supported;
		Rc<StreamHandle> client;
		if (ok) {
			ok = listener->getAddress().port != 0;
			client = looper->connectSocket(
					SocketAddress::parse(
							dispatch::toString("[::1]:", listener->getAddress().port)),
					[&](StreamHandle *, Status) { });
			ok = ok && client != nullptr;
		}
		if (ok) {
			client->read([&](BytesView d) {
				if (d.empty()) {
					clientEof = true;
				} else if (len + d.size() <= sizeof(buf)) {
					sprt::memcpy(buf + len, d.data(), d.size());
					len += d.size();
				}
				return Status::Ok;
			});
			client->write(BytesView(reinterpret_cast<const uint8_t *>("six6"), 4));
			client->shutdownWrite();
			ok = drive(looper, clientEof) && len == 4 && sprt::memcmp(buf, "six6", 4) == 0;
		}
		if (!supported) {
			sprt::cout << "SKIP  IPv6 loopback echo (IPv6 unsupported)\n";
		} else {
			report(ok, "IPv6 loopback echo", failed);
		}
		if (listener) {
			listener->cancel();
		}
	}

	// 4c. descriptor passing over AF_UNIX (ListenInfo/ConnectInfo::handles)
	{
		const char *path = "sprt_socket_fd_test.sock";
		auto addr = SocketAddress::parse(dispatch::toString("unix:", path));

		struct Arrival {
			int fd;
			size_t chunkStart;
			size_t chunkEnd;
		};

		Rc<StreamHandle> serverStream;
		dispatch::String data;
		dispatch::Vector<Arrival> received;
		bool serverEof = false;
		bool extraAccepted = false;
#if SPRT_LINUX
		static constexpr const char MemfdText[] = "devbench guest ram";
		static constexpr size_t MemfdSize = sizeof(MemfdText) - 1;
		bool memfdMode = false;
		bool memfdOk = false;
#endif

		auto listener = looper->listenSocket(dispatch::ListenInfo{
			.address = addr,
			.onAccept = [&](Rc<StreamHandle> &&stream) {
			if (serverStream) {
				extraAccepted = true;
				stream->cancel();
				return;
			}
			serverStream = sprt::move(stream);
			serverStream->read([&](BytesView d, SpanView<dispatch::NativeHandle> fds) {
				if (d.empty()) {
					serverEof = true;
					return Status::Ok;
				}
				for (auto fd : fds) {
#if SPRT_LINUX
					if (memfdMode) {
						auto p = ::__sprt_mmap(nullptr, MemfdSize, __SPRT_PROT_READ,
								__SPRT_MAP_SHARED, fd.fd, 0);
						if (p != __SPRT_MAP_FAILED) {
							memfdOk = sprt::memcmp(p, MemfdText, MemfdSize) == 0;
							::__sprt_munmap(p, MemfdSize);
						}
						::__sprt_close(fd.fd);
						continue;
					}
#endif
					char tag = char('0' + received.size());
					::__sprt_write(fd.fd, &tag, 1);
					::__sprt_close(fd.fd);
					received.emplace_back(Arrival{fd.fd, data.size(), data.size() + d.size()});
				}
				data.append(reinterpret_cast<const char *>(d.data()), d.size());
				return Status::Ok;
			});
		},
			.handles = true,
		});

#if SPRT_WINDOWS
		report(listener == nullptr, "descriptor passing unsupported -> nullptr", failed);
#else
		int pipes[3][2] = {{-1, -1}, {-1, -1}, {-1, -1}};
		bool ok = listener != nullptr;
		for (auto &p : pipes) {
			ok = ok && ::__sprt_pipe(p) == 0
					&& ::__sprt_fcntl(p[0], __SPRT_F_SETFL, __SPRT_O_NONBLOCK) == 0;
		}

		dispatch::NativeHandle one[] = {dispatch::NativeHandle(pipes[0][1])};
		dispatch::NativeHandle two[] = {dispatch::NativeHandle(pipes[1][1]),
			dispatch::NativeHandle(pipes[2][1])};
		auto bytes = [](const char *str) {
			return BytesView(reinterpret_cast<const uint8_t *>(str), __builtin_strlen(str));
		};

		Rc<StreamHandle> client;
		dispatch::String reply;
		bool clientEof = false;
		Status tooMany = Status::Ok;
		Status emptyData = Status::Ok;
		if (ok) {
			client = looper->connectSocket(dispatch::ConnectInfo{
				.address = addr,
				.handles = true,
			});
			ok = client != nullptr;
		}
		if (ok) {
			client->read([&](BytesView d) {
				if (d.empty()) {
					clientEof = true;
				} else {
					reply.append(reinterpret_cast<const char *>(d.data()), d.size());
				}
				return Status::Ok;
			});
			dispatch::Vector<dispatch::NativeHandle> many;
			for (size_t i = 0; i <= StreamHandle::MaxPassedHandles; ++i) { many.emplace_back(one[0]); }
			tooMany = client->write(bytes("x"), many);
			emptyData = client->write(BytesView(), SpanView<dispatch::NativeHandle>(one, 1));

			ok = client->write(bytes("hdr:")) == Status::Ok
					&& client->write(bytes("A"), SpanView<dispatch::NativeHandle>(one, 1))
							== Status::Ok
					&& client->write(bytes("BC"), SpanView<dispatch::NativeHandle>(two, 2))
							== Status::Ok;
			// the stream owns duplicates: the caller's copies may go right away
			for (auto &p : pipes) {
				::__sprt_close(p[1]);
				p[1] = -1;
			}
			client->write(bytes("tail"));
			client->shutdownWrite();
			drive(looper, serverEof);
		}

		// each pipe got its tag through the passed descriptor, and every copy of
		// its write end is closed (EOF, not EAGAIN)
		bool tagsOk = ok && received.size() == 3;
		for (int i = 0; tagsOk && i < 3; ++i) {
			char buf[2] = {0, 0};
			tagsOk = ::__sprt_read(pipes[i][0], buf, 2) == 1 && buf[0] == char('0' + i)
					&& ::__sprt_read(pipes[i][0], buf, 1) == 0;
		}
		// descriptors arrive with the chunk holding the first byte they were sent with
		auto carries = [&](size_t i, size_t offset) {
			return i < received.size() && received[i].chunkStart <= offset
					&& offset < received[i].chunkEnd;
		};
		report(ok && serverEof && data == "hdr:ABCtail" && tagsOk && carries(0, 4)
						&& carries(1, 5) && carries(2, 5),
				"AF_UNIX descriptor passing (pipes, several messages)", failed);

		// the half-closed server end still writes after it went idle at EOF
		if (ok) {
			looper->wait(dispatch::TimeInterval::milliseconds(50));
			serverStream->write(bytes("ok"));
			serverStream->shutdownWrite();
			drive(looper, clientEof);
		}
		report(ok && clientEof && reply == "ok", "reply on a half-closed descriptor stream",
				failed);

		// a stream without `handles` rejects descriptor I/O
		Status plainWrite = Status::Ok;
		Status plainRead = Status::Ok;
		if (ok) {
			bool plainConnected = false;
			auto plain = looper->connectSocket(addr,
					[&](StreamHandle *, Status) { plainConnected = true; });
			if (plain) {
				drive(looper, plainConnected);
				plainWrite = plain->write(bytes("x"), SpanView<dispatch::NativeHandle>(one, 1));
				plainRead = plain->read(
						[](BytesView, SpanView<dispatch::NativeHandle>) { return Status::Ok; });
				drive(looper, extraAccepted); // keep its server end off the memfd stage
				plain->cancel();
			}
		}
		report(tooMany == Status::ErrorInvalidArguemnt
						&& emptyData == Status::ErrorInvalidArguemnt
						&& plainWrite == Status::ErrorInvalidArguemnt
						&& plainRead == Status::ErrorInvalidArguemnt,
				"descriptor passing argument errors", failed);
		report(looper->listenSocket(dispatch::ListenInfo{
					   .address = SocketAddress::parse(":0"),
					   .onAccept = [](Rc<StreamHandle> &&stream) { stream->cancel(); },
					   .handles = true,
				   }) == nullptr,
				"descriptor passing on TCP -> nullptr", failed);

		for (auto &p : pipes) {
			for (auto fd : p) {
				if (fd >= 0) {
					::__sprt_close(fd);
				}
			}
		}

#if SPRT_LINUX
		// guest RAM shape: a memfd mapped by the receiver
		if (ok) {
			serverStream->cancel();
			serverStream = nullptr;
			serverEof = false;
			memfdMode = true;
			data.clear();

			auto memfd = ::__sprt_memfd_create("sprt_socket_test", __SPRT_MFD_CLOEXEC);
			auto written = memfd >= 0 ? ::__sprt_write(memfd, MemfdText, MemfdSize) : -1;
			Rc<StreamHandle> mclient;
			if (written > 0 && size_t(written) == MemfdSize) {
				mclient = looper->connectSocket(dispatch::ConnectInfo{
					.address = addr,
					.handles = true,
				});
			}
			if (mclient) {
				dispatch::NativeHandle h[] = {dispatch::NativeHandle(memfd)};
				mclient->write(bytes("mem:"));
				mclient->write(bytes("M"), SpanView<dispatch::NativeHandle>(h, 1));
				mclient->shutdownWrite();
			}
			if (memfd >= 0) {
				::__sprt_close(memfd);
			}
			if (mclient) {
				drive(looper, serverEof);
			}
			report(mclient && serverEof && memfdOk && data == "mem:M",
					"AF_UNIX memfd passing + mmap", failed);
		}
#endif
#endif
		if (listener) {
			listener->cancel();
		}
	}

	// 5. connect refused reports an error exactly once
	{
		// grab an ephemeral port, then close the listener - connecting to it
		// afterwards must be refused
		auto probe = looper->listenSocket(SocketAddress::parse(":0"),
				[](Rc<StreamHandle> &&stream) { stream->cancel(); });
		bool ok = probe != nullptr;
		uint16_t port = ok ? probe->getAddress().port : 0;
		if (probe) {
			probe->cancel();
			looper->wait(dispatch::TimeInterval::milliseconds(25));
		}

		if (ok) {
			int fired = 0;
			Status connectSt = Status::Pending;
			bool done = false;
			auto client = looper->connectSocket(
					SocketAddress::parse(dispatch::toString("127.0.0.1:", port)),
					[&](StreamHandle *, Status s) {
				++fired;
				connectSt = s;
				done = true;
			});
			// the failure may be reported synchronously (client == nullptr) or
			// through the completion once the loop runs
			if (client) {
				drive(looper, done);
			}
			ok = (fired == 1) && !isSuccessful(connectSt) && connectSt != Status::Pending;
		}
		report(ok, "connect refused -> single error completion", failed);
	}

	// 6. double bind on an active port fails cleanly
	{
		auto first = looper->listenSocket(SocketAddress::parse(":0"),
				[](Rc<StreamHandle> &&stream) { stream->cancel(); });
		bool ok = first != nullptr && first->getAddress().port != 0;
		if (ok) {
			auto second = looper->listenSocket(
					SocketAddress::parse(dispatch::toString("127.0.0.1:",
							first->getAddress().port)),
					[](Rc<StreamHandle> &&stream) { stream->cancel(); });
			ok = second == nullptr;
		}
		if (first) {
			first->cancel();
		}
		report(ok, "double bind on active port fails (nullptr)", failed);
	}

#if SPRT_LINUX || SPRT_MACOS
	if (looper->getQueue()->supportsNativeSocketReadiness()) {
		testSocketTransfer(looper, failed);
		testAcceptCancellation(looper, failed);
		testBoundedStream(looper, failed);
		testDatagram(looper, failed);
		testDatagramEdges(failed);
	}
#endif

	return failed;
}

} // namespace

#endif // !SPRT_WASM

void performSocketTests() {
	sprt::cout << "\n== runtime socket tests ==\n";

#if SPRT_WASM
	// There are no sockets inside the wasm sandbox: the module has no fds and no
	// syscall to bind or connect one, so the wasm queue leaves its listen/connect
	// hooks null (SPEvent-wasm.cc) and every handle below would be nullptr. Reaching
	// the network from wasm means a JS-side transport (WebSocket/WebTransport over
	// memory BIOs), which is a different API than the one under test here.
	sprt::cout << "SKIP  socket tests (no socket backend on wasm)\n";
#else
	auto looper = dispatch::Looper::acquire();
	if (!looper) {
		sprt::cout << sprt::test::failed("FAIL  could not acquire looper\n");
		return;
	}

	sprt::cout << "[default engine = " << uint32_t(toInt(looper->getQueue()->getEngine())) << "]\n";
	int failed = runSocketSuite(looper);

#if SPRT_LINUX
	// Re-run against a forced-epoll looper on a worker thread, since only one
	// looper may exist per thread (the default on Linux is io_uring).
	{
		int epollFailed = -1;
		sprt::thread th([&] {
			auto l = dispatch::Looper::acquire(dispatch::LooperInfo{
				.name = StringView("SocketEpoll"),
				.workersCount = 0,
				.engineMask = dispatch::QueueEngine::EPoll,
			});
			if (!l) {
				epollFailed = 1'000;
				return;
			}
			sprt::cout << "[epoll engine = " << uint32_t(toInt(l->getQueue()->getEngine()))
					   << "]\n";
			epollFailed = runSocketSuite(l);
		});
		th.join();
		if (epollFailed > 0) {
			failed += epollFailed;
		}
	}
#elif SPRT_MACOS
	if (looper->getQueue()->getEngine() == dispatch::QueueEngine::RunLoop) {
		report(looper->getQueue()->supportsNativeSocketReadiness(),
				"CFRunLoop installs the native socket bridge", failed);
	}
	if (looper->getQueue()->getEngine() != dispatch::QueueEngine::KQueue) {
		int kqueueFailed = 0;
		sprt::thread th([&] {
			auto loop = dispatch::Looper::acquire(dispatch::LooperInfo{
				.name = StringView("SocketKQueue"),
				.workersCount = 0,
				.engineMask = dispatch::QueueEngine::KQueue,
			});
			if (report(loop && loop->getQueue()->getEngine() == dispatch::QueueEngine::KQueue,
						"acquire KQueue for socket tests", kqueueFailed)) {
				kqueueFailed += runSocketSuite(loop);
			}
		});
		th.join();
		failed += kqueueFailed;
	}
#endif

	sprt::cout << "socket tests: " << (failed == 0 ? "ALL PASS" : sprt::test::failed("FAILURES"))
			   << " (" << failed << " failed)\n";
#endif
}

} // namespace sprt
