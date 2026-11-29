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

#include <stdlib.h>
#include "SPWebServer.h"
#include "SPString.h"
#include "SPDbSimpleServer.h"
#include <sprt/c/__sprt_stdlib.h>
#include <sprt/c/__sprt_unistd.h>
#include <sprt/cxx/cmath>
#include <sprt/cxx/cstdio>
#include <sprt/runtime/dispatch/thread.h>
#include <sprt/cxx/mutex>
#include <sprt/cxx/condition_variable>

namespace STAPPLER_VERSIONIZED stappler::webserver {
#include "../../../stappler/webserver/SPWebHttpParse.cc"
}

using namespace stappler;
using namespace stappler::webserver;

struct Results {
	int checks = 0;
	int failures = 0;
	void check(bool value, const char *name) {
		++checks;
		if (!value) {
			++failures;
			sprt::printf("FAIL %s\n", name);
		}
	}
};

static void httpParser(Results &results) {
	using Event = HttpRequestParser::Event;
	HttpLimits limits;
	constexpr StringView wire = "POST /some HTTP/1.1\r\nHost: localhost\r\n"
			"Transfer-Encoding: chunked\r\n\r\n3;name=token\r\nabc\r\n"
			"0\r\nX-Check: ok\r\n\r\n";
	Vector<String> allowed{"x-check"};
	for (size_t stride = 1; stride <= wire.size(); ++stride) {
		HttpRequestParser parser(limits);
		parser.allowedTrailers = &allowed;
		size_t offset = 0, headers = 0;
		Bytes decoded;
		Event event = Event::More;
		while (offset < wire.size() && event != Event::Error) {
			size_t used = 0;
			auto size = sprt::min(stride, wire.size() - offset);
			BytesView view(reinterpret_cast<const uint8_t *>(wire.data()) + offset, size);
			do {
				event = parser.parse(view, used);
				if (event == Event::Headers) {
					++headers;
				}
				if (event == Event::Body) {
					decoded.insert(decoded.end(), parser.body.data(),
							parser.body.data() + parser.body.size());
				}
			} while (event == Event::Headers || event == Event::Body);
			offset += used;
			if (event == Event::Complete || !used) {
				break;
			}
		}
		results.check(event == Event::Complete && offset == wire.size() && headers == 1
						&& decoded == Bytes{'a', 'b', 'c'} && parser.trailers.size() == 1
						&& parser.trailers.front().value == "ok",
				"HTTP parser is independent of read boundaries");
	}

	for (StringView input : {"[1,]", "[,1]", "{\"x\":null,\"x\":true}", "1e", "01", "1e9999",
			 "\"\\uD800\"", "true false"}) {
		Request request;
		request.bodyMode = BodyMode::Json;
		request.body.assign(input.data(), input.data() + input.size());
		results.check(!httpDecodeBody(request), "invalid JSON is rejected");
	}
	for (StringView input : {"null", "1", "-2.5e+1", "[true,false,{}]", "\"\\uD83D\\uDE00\""}) {
		Request request;
		request.bodyMode = BodyMode::Json;
		request.body.assign(input.data(), input.data() + input.size());
		results.check(httpDecodeBody(request), "valid JSON is accepted");
	}
}

struct History {
	Vector<int> events;
	bool scoped = true;
};

class Component final : public HostComponent {
public:
	bool init(History *history, int id, bool fail) {
		_history = history;
		_id = id;
		_fail = fail;
		return true;
	}
	Status handleStart(Host &host) override {
		_history->events.emplace_back(_id);
		auto scope = ScopedContext::getCurrent();
		_history->scoped &=
				scope && scope->getHost() == &host && sprt::memory::pool::info().ptr == scope;
		return _fail ? Status::ErrorUnknown : Status::Ok;
	}
	void handleStop(Host &host) override {
		_history->events.emplace_back(-_id);
		auto scope = ScopedContext::getCurrent();
		_history->scoped &= scope && scope->getHost() == &host;
	}

private:
	History *_history = nullptr;
	int _id = 0;
	bool _fail = false;
};

static ServerConfig makeConfig(History *history = nullptr, bool failSecond = false) {
	ServerConfig config;
	HostConfig host;
	host.id = "main";
	if (history) {
		host.components.emplace_back(ComponentConfig{"first",
			[history] { return Rc<Component>::create(history, 1, false); }});
		host.components.emplace_back(ComponentConfig{"second",
			[history, failSecond] { return Rc<Component>::create(history, 2, failSecond); }});
	} else {
		host.components.emplace_back(
				ComponentConfig{"first", [] { return Rc<HostComponent>::create(); }});
	}
	config.hosts.emplace_back(sprt::move(host));
	EndpointConfig endpoint;
	endpoint.id = "tcp";
	endpoint.host = "main";
	endpoint.component = "first";
	config.endpoints.emplace_back(sprt::move(endpoint));
	return config;
}

static void run(Looper *loop, Results &results,
		const char *scenario = __builtin_FUNCTION()) {
	if (getenv("WS_TRACE_TESTS")) {
		sprt::printf("scenario %s\n", scenario);
		sprt::fflush(stdout);
	}
	auto watchdog =
			loop->schedule(TimeInterval::seconds(10), [&](sprt::dispatch::Handle *, bool ok) {
		if (ok) {
			sprt::printf("FAIL %s timed out\n", scenario);
			results.check(false, "scenario completion deadline");
			loop->wakeup();
		}
	});
	loop->run();
	watchdog->cancel();
}

static void lifecycle(Looper *loop, Results &results, bool borrowed) {
	History history;
	auto server = Rc<Server>::create(makeConfig(&history), loop, borrowed ? loop : nullptr);
	bool returned = false, stopReturned = false, repeatReturned = false;
	int starts = 0, stops = 0, drains = 0;
	results.check(server->getState() == ServerState::Created, "initial state");
	results.check(!server->acquireOperation(), "lease before Ready rejected");
	server->whenDrained([&] {
		++drains;
		results.check(stops == 2, "all stop callbacks precede drain");
		results.check(history.events == Vector<int>({1, 2, -2, -1}),
				"component start and reverse stop order");
		results.check(history.scoped, "component hooks enter host scope");
		results.check(ScopedContext::getCurrent() == nullptr, "control scope restored");
		server->stopAsync(TimeInterval::seconds(1), [&](StopResult result) {
			results.check(repeatReturned && result.drained,
					"repeated stop is deferred and drained");
			++stops;
			server->whenDrained([&] {
				++drains;
				loop->wakeup();
			});
		});
		repeatReturned = true;
	});
	auto status = server->startAsync([&](StartResult result) {
		++starts;
		results.check(returned && loop->isOnThisThread(), "start completion deferred on Control");
		results.check(result.status == Status::Ok, "TCP startup succeeds");
		results.check(server->getState() == ServerState::Ready,
				"Ready published before completion");
		results.check(result.endpoints.size() == 1 && result.endpoints[0].port != 0,
				"actual bound ephemeral port");
		results.check(result.capabilities.tcp && !result.capabilities.http
						&& !result.capabilities.tls,
				"honest protocol capabilities");
		results.check(server->startAsync([](StartResult) { }) == Status::ErrorAlreadyPerformed,
				"repeat start rejected");
		auto stopped = [&](StopResult result) {
			++stops;
			results.check(stopReturned && loop->isOnThisThread(),
					"stop completion deferred on Control");
			results.check(result.drained && result.status == Status::Ok, "normal stop drains");
			results.check(server->getState() == ServerState::Stopped,
					"Stopped published after teardown");
		};
		server->stopAsync(TimeInterval::seconds(2), stopped);
		server->stopAsync(TimeInterval::seconds(1), stopped);
		stopReturned = true;
	});
	returned = true;
	results.check(status == Status::Ok, "start command accepted");
	run(loop, results);
	results.check(starts == 1 && stops == 3 && drains == 2, "exactly-once lifecycle completions");
	results.check(server->startAsync([](StartResult) { }) == Status::ErrorAlreadyPerformed,
			"restart of stopped object rejected");
	bool applicationTurn = false;
	loop->performOnThread([&] {
		applicationTurn = true;
		loop->wakeup();
	}, nullptr, false);
	run(loop, results);
	results.check(applicationTurn, "application Looper still usable after server stop");
}

static void cancelledStart(Looper *loop, Results &results, bool borrowed,
		ExecutionMode mode = ExecutionMode::Inline) {
	auto config = makeConfig();
	config.execution = mode;
	if (mode == ExecutionMode::ConnectionWorker) {
		config.connectionWorkers.ownedCount = 2;
	}
	if (mode == ExecutionMode::LogicWorker) {
		config.logicWorkers.ownedCount = 2;
	}
	auto server = Rc<Server>::create(sprt::move(config), loop, borrowed ? loop : nullptr);
	int starts = 0, stops = 0;
	server->startAsync([&](StartResult result) {
		++starts;
		results.check(result.error == Error::Cancelled, "stop during Starting cancels startup");
		results.check(result.endpoints.empty(), "cancelled startup publishes no endpoints");
	});
	server->stopAsync(TimeInterval::seconds(2), [&](StopResult result) {
		++stops;
		results.check(result.drained, "cancelled startup drains");
		loop->wakeup();
	});
	run(loop, results);
	results.check(starts == 1 && stops == 1, "cancelled startup completes exactly once");
}

static void failedStart(Looper *loop, Results &results, ServerConfig &&config, Error expected) {
	auto server = Rc<Server>::create(sprt::move(config), loop);
	int starts = 0, stops = 0;
	server->startAsync([&](StartResult result) {
		++starts;
		results.check(result.error == expected && result.status != Status::Ok,
				"typed startup error");
		results.check(result.endpoints.empty(), "failed startup hides partial endpoints");
		results.check(server->getState() == ServerState::Failed,
				"startup error cleans resources before Failed");
		server->stopAsync(TimeInterval::seconds(1), [&](StopResult stop) {
			++stops;
			results.check(stop.drained, "stop after Failed succeeds");
			loop->wakeup();
		});
	});
	run(loop, results);
	results.check(starts == 1 && stops == 1 && server->getState() == ServerState::Stopped,
			"failed server reaches Stopped without self-retain");
}

static void leases(Looper *loop, Results &results, bool borrowed) {
	auto server = Rc<Server>::create(makeConfig(), loop, borrowed ? loop : nullptr);
	Rc<OperationLease> lease;
	bool timeout = false, drained = false;
	server->startAsync([&](StartResult result) {
		results.check(result.status == Status::Ok, "lease test startup");
		lease = server->acquireOperation();
		results.check(bool(lease), "lease accepted in Ready");
		server->whenDrained([&] {
			drained = true;
			results.check(timeout && !lease, "drain waits for started operation after timeout");
			loop->wakeup();
		});
		server->stopAsync(TimeInterval(), [&](StopResult stop) {
			timeout = true;
			results.check(stop.status == Status::ErrorTimeout && !stop.drained,
					"active lease produces incomplete timeout");
			results.check(server->getState() == ServerState::Draining, "timeout keeps Draining");
			results.check(!server->acquireOperation(), "new leases refused while Draining");
			results.check(!drained, "whenDrained not published early");
			loop->performOnThread([&] { lease = nullptr; }, nullptr, false);
		});
	});
	run(loop, results);
	results.check(timeout && drained, "late lease release drains safely");
}

static void independent(Looper *loop, Results &results) {
	auto a = Rc<Server>::create(makeConfig(), loop, loop);
	auto b = Rc<Server>::create(makeConfig(), loop, loop);
	uint16_t port = 0;
	a->startAsync([&](StartResult result) { port = result.endpoints[0].port; });
	b->startAsync([&](StartResult result) {
		results.check(port && result.endpoints[0].port != port, "two servers bind independently");
		a->stopAsync(TimeInterval::seconds(1), [&](StopResult stopped) {
			results.check(stopped.drained && b->getState() == ServerState::Ready,
					"stopping one server preserves another");
			b->stopAsync(TimeInterval::seconds(1), [&](StopResult stop) {
				results.check(stop.drained, "second server drains");
				loop->wakeup();
			});
		});
	});
	run(loop, results);
}

class DatabaseProbe final : public RequestHandler {
public:
	RequestDecision handleHeaders(const RequestHead &) override { return {0, BodyMode::Bytes}; }
	RequestAction handleRequestStep(const Request &) override {
		DbStep step;
		step.execute = [](const db::Transaction &tx, const DatabaseRegistry &, const Bytes &,
							 const CancellationToken &) {
			return LogicResult{tx && tx.isInTransaction() ? Status::Ok : Status::ErrorUnknown, {}};
		};
		step.resume = [](const Request &, DbResult &&result) -> RequestAction {
			ResponsePlan out;
			out.head.status = result.committed ? 204 : 500;
			return out;
		};
		return step;
	}
};

static void independentDatabases(Looper *loop, Results &results) {
	char temp[] = "/tmp/xl-db-XXXXXX";
	if (!::__sprt_mkdtemp(temp)) {
		results.check(false, "temporary database directory");
		return;
	}
	auto firstPath = mem_std::toString(temp, "/first.sqlite");
	auto secondPath = mem_std::toString(temp, "/second.sqlite");
	auto legacyPath = mem_std::toString(temp, "/legacy.sqlite");
	auto make = [](StringView path) {
		ServerConfig config;
		DatabaseConfig database;
		database.id = "db";
		database.path.assign(path.data(), path.size());
		config.databases.emplace_back(sprt::move(database));
		HostConfig host;
		host.id = "unit";
		host.database = "db";
		host.authorities.emplace_back("unit.test");
		RouteConfig route;
		route.path = "/";
		route.methods.emplace_back("GET");
		route.factory = [] { return Rc<DatabaseProbe>::create(); };
		host.routes.emplace_back(sprt::move(route));
		config.hosts.emplace_back(sprt::move(host));
		EndpointConfig endpoint;
		endpoint.id = "http";
		endpoint.protocol = EndpointProtocol::Http;
		endpoint.httpHosts.emplace_back("unit");
		config.endpoints.emplace_back(sprt::move(endpoint));
		return config;
	};
	db::Value params;
	params.setString(StringView(legacyPath), "dbname");
	auto legacy = Rc<db::SimpleServer>::create(params, StringView(temp), db::AccessRoleId::System,
			SpanView<const db::Scheme *>());
	results.check(bool(legacy), "SimpleServer shares the SQLite provider");
	auto first = Rc<Server>::create(make(firstPath), loop, loop);
	auto second = Rc<Server>::create(make(secondPath), loop, loop);
	Rc<sprt::dispatch::StreamHandle> peer;
	String received;
	first->startAsync([&](StartResult started) {
		results.check(started.status == Status::Ok, "first database starts");
		second->startAsync([&](StartResult other) {
			results.check(other.status == Status::Ok && other.endpoints.size() == 1,
					"second database starts");
			if (other.endpoints.empty()) {
				loop->wakeup();
				return;
			}
			sprt::dispatch::SocketAddress address;
			address.family = sprt::dispatch::SocketAddress::Family::IPv4;
			address.host = other.endpoints[0].address;
			address.port = other.endpoints[0].port;
			first->stopAsync(TimeInterval::seconds(1), [&, address](StopResult stopped) {
				results.check(stopped.drained && second->getState() == ServerState::Ready,
						"first database stops independently");
				if (legacy) {
					legacy->perform([&](const db::Transaction &tx) {
						results.check(tx.isInTransaction(),
								"legacy connection survives server stop");
						return true;
					});
				}
				peer = loop->connectSocket(address,
						[](sprt::dispatch::StreamHandle *stream, Status status) {
					constexpr StringView request = "GET / HTTP/1.1\r\nHost: unit.test\r\n\r\n";
					if (status == Status::Ok) {
						stream->write(BytesView(reinterpret_cast<const uint8_t *>(request.data()),
								request.size()));
					}
				});
				if (!peer) {
					loop->wakeup();
					return;
				}
				peer->read([&](BytesView data) {
					if (!data.empty()) {
						received.append(reinterpret_cast<const char *>(data.data()), data.size());
					}
					if (received.find("\r\n\r\n") != String::npos || data.empty()) {
						results.check(StringView(received).starts_with("HTTP/1.1 204 "),
								"second database executes after the first server stops");
						peer->cancel();
						second->stopAsync(TimeInterval::seconds(1),
								[&](StopResult) { loop->wakeup(); });
					}
					return Status::Ok;
				});
			});
		});
	});
	run(loop, results);
	legacy = nullptr;
	for (const auto &path : {firstPath, secondPath, legacyPath}) {
		::__sprt_unlink(path.c_str());
		::__sprt_unlink(mem_std::toString(path, "-wal").c_str());
		::__sprt_unlink(mem_std::toString(path, "-shm").c_str());
	}
	::__sprt_rmdir(temp);
}

class ExitComponent final : public HostComponent {
public:
	bool init(Looper **owner, bool *stopped) {
		_owner = owner;
		_stopped = stopped;
		return true;
	}
	Status handleStart(Host &) override {
		*_owner = Looper::getIfExists();
		return Status::Ok;
	}
	void handleStop(Host &) override { *_stopped = true; }

private:
	Looper **_owner = nullptr;
	bool *_stopped = nullptr;
};

static void unexpectedExit(Looper *loop, Results &results) {
	Looper *ingress = nullptr;
	bool stopped = false, notified = false, timedOut = false;
	Rc<OperationLease> lease;
	auto config = makeConfig();
	config.hosts[0].components[0].factory = [&] {
		return Rc<ExitComponent>::create(&ingress, &stopped);
	};
	Rc<Server> server;
	config.errorCallback = [&](Error error, Status status) {
		notified = true;
		results.check(error == Error::IoError && status != Status::Ok,
				"unexpected reactor exit reports failure");
		results.check(loop->isOnThisThread(), "runtime error callback belongs to Control");
		server->stopAsync(TimeInterval(), [&](StopResult stop) {
			timedOut = true;
			results.check(!stop.drained && stop.status == Status::ErrorTimeout,
					"broken reactor still respects active lease");
			lease = nullptr;
		});
	};
	server = Rc<Server>::create(sprt::move(config), loop);
	server->startAsync([&](StartResult start) {
		results.check(start.status == Status::Ok && ingress,
				"failure scenario starts owned reactor");
		lease = server->acquireOperation();
		server->whenDrained([&] {
			results.check(notified && timedOut && stopped,
					"broken reactor cleans components and joins after lease release");
			loop->wakeup();
		});
		ingress->performOnThread([&] { ingress->wakeup(sprt::dispatch::WakeupFlags::Graceful); },
				server, false);
	});
	run(loop, results);
}

struct StartGate {
	sprt::mutex mutex;
	sprt::condition_variable condition;
	bool released = false;
	bool stopped = false;
	Function<void(Server *)> entered;
};

class BlockingStart final : public HostComponent {
public:
	bool init(StartGate *gate, Looper *control) {
		_gate = gate;
		_control = control;
		return true;
	}
	Status handleStart(Host &host) override {
		_control->performOnThread([gate = _gate, server = host.getServer()] {
			gate->entered(server);
		}, host.getServer(), false);
		sprt::unique_lock lock(_gate->mutex);
		_gate->condition.wait(lock, [&] { return _gate->released; });
		return Status::Ok;
	}
	void handleStop(Host &) override { _gate->stopped = true; }

private:
	StartGate *_gate = nullptr;
	Looper *_control = nullptr;
};

static void blockedStartupDeadline(Looper *loop, Results &results) {
	StartGate gate;
	int starts = 0, stops = 0;
	auto config = makeConfig();
	config.hosts[0].components[0].factory = [&] { return Rc<BlockingStart>::create(&gate, loop); };
	auto server = Rc<Server>::create(sprt::move(config), loop);
	gate.entered = [&](Server *target) {
		auto stopped = [&](StopResult stop) {
			++stops;
			results.check(stop.status == Status::ErrorTimeout && !stop.drained,
					"earliest deadline completes without ingress acknowledgement");
			if (stops == 2) {
				sprt::unique_lock lock(gate.mutex);
				gate.released = true;
				gate.condition.notify_all();
			}
		};
		target->stopAsync(TimeInterval::seconds(2), stopped);
		target->stopAsync(TimeInterval(), stopped);
	};
	server->whenDrained([&] {
		results.check(starts == 1 && stops == 2 && gate.stopped,
				"blocked startup drains after callback exits and completes all stops once");
		loop->wakeup();
	});
	server->startAsync([&](StartResult start) {
		++starts;
		results.check(start.error == Error::Cancelled,
				"blocked startup cancellation eventually completes");
	});
	run(loop, results);
}

class ReentrantComponent final : public HostComponent {
public:
	bool init(bool *callbackAlive, bool *emptyRejected, int *closed) {
		_callbackAlive = callbackAlive;
		_emptyRejected = emptyRejected;
		_closed = closed;
		return true;
	}
	void handleAccept(Rc<TcpConnection> &&connection) override {
		*_emptyRejected = connection->read({}) == Status::ErrorInvalidArguemnt;
		connection->setCloseCallback([closed = _closed](Status) { ++*closed; });
		String capture(1'024, 'x');
		auto client = connection;
		connection->read(
				[client, capture = sprt::move(capture), alive = _callbackAlive](BytesView) {
			client->cancel();
			*alive = capture.size() == 1'024 && capture[1'023] == 'x' && client->isClosed();
			client->getContext()->getHost()->getServer()->stopAsync(TimeInterval::seconds(1),
					[](StopResult) { });
			return Status::Done;
		});
	}

private:
	bool *_callbackAlive = nullptr;
	bool *_emptyRejected = nullptr;
	int *_closed = nullptr;
};

static void reentrantRead(Looper *loop, Results &results) {
	bool callbackAlive = false, emptyRejected = false;
	int closes = 0;
	auto config = makeConfig();
	config.hosts[0].components[0].factory = [&] {
		return Rc<ReentrantComponent>::create(&callbackAlive, &emptyRejected, &closes);
	};
	auto server = Rc<Server>::create(sprt::move(config), loop);
	Rc<sprt::dispatch::StreamHandle> peer;
	server->whenDrained([&] {
		results.check(callbackAlive, "reader captures survive synchronous cancel");
		results.check(emptyRejected, "empty TCP reader rejected");
		results.check(closes == 1, "user close callback does not replace server cleanup");
		if (peer) {
			peer->cancel();
			peer = nullptr;
		}
		loop->wakeup();
	});
	server->startAsync([&](StartResult start) {
		results.check(start.status == Status::Ok, "reentrant reader scenario starts");
		sprt::dispatch::SocketAddress address;
		address.family = sprt::dispatch::SocketAddress::Family::IPv4;
		address.host = start.endpoints[0].address;
		address.port = start.endpoints[0].port;
		peer = loop->connectSocket(address,
				[](sprt::dispatch::StreamHandle *stream, Status status) {
			if (status == Status::Ok) {
				stream->write(BytesView(reinterpret_cast<const uint8_t *>("x"), 1));
			}
		});
	});
	run(loop, results);
}

static void bindRollback(Looper *loop, Results &results) {
	auto occupant = Rc<Server>::create(makeConfig(), loop, loop);
	Rc<Server> failing;
	History history;
	occupant->startAsync([&](StartResult start) {
		auto config = makeConfig(&history);
		auto endpoint = config.endpoints[0];
		endpoint.id = "occupied";
		endpoint.port = start.endpoints[0].port;
		config.endpoints.emplace_back(sprt::move(endpoint));
		failing = Rc<Server>::create(sprt::move(config), loop);
		failing->startAsync([&](StartResult failure) {
			results.check(failure.error == Error::BindFailed && failure.endpoint == "occupied",
					"second listener failure identifies endpoint");
			results.check(failure.endpoints.empty() && failing->getState() == ServerState::Failed,
					"partial bind waits for cleanup before failure");
			results.check(history.events == Vector<int>({1, 2, -2, -1}),
					"partial bind rolls back initialized components");
			results.check(occupant->getState() == ServerState::Ready,
					"rollback preserves independent listener");
			occupant->stopAsync(TimeInterval::seconds(1), [&](StopResult stop) {
				results.check(stop.drained, "occupying server drains");
				loop->wakeup();
			});
		});
	});
	run(loop, results);
}

class UdpComponent final : public HostComponent {
public:
	bool init(Function<void(DatagramEndpoint &, const sprt::dispatch::DatagramPacket &)> &&cb) {
		_receive = sprt::move(cb);
		return bool(_receive);
	}
	void handleDatagram(DatagramEndpoint &endpoint,
			const sprt::dispatch::DatagramPacket &packet) override {
		_receive(endpoint, packet);
	}

private:
	Function<void(DatagramEndpoint &, const sprt::dispatch::DatagramPacket &)> _receive;
};

static void datagramLifecycle(Looper *loop, Results &results) {
	using sprt::dispatch::DatagramHandle;
	using sprt::dispatch::DatagramInfo;
	using sprt::dispatch::SocketAddress;
	Rc<DatagramEndpoint> retained;
	Rc<DatagramHandle> sender;
	auto config = makeConfig();
	config.endpoints[0].protocol = EndpointProtocol::Datagram;
	Rc<Server> server;
	config.hosts[0].components[0].factory = [&] {
		return Rc<UdpComponent>::create([&](DatagramEndpoint &endpoint, const auto &packet) {
			retained = &endpoint;
			auto scope = ScopedContext::getCurrent();
			results.check(scope && scope->getHost()->getServer() == server.get()
							&& !scope->getClient() && packet.payload.empty(),
					"empty UDP packet uses host scope");
			server->stopAsync(TimeInterval::seconds(1), [&](StopResult stop) {
				results.check(stop.drained, "UDP listener joins server drain");
				auto st = retained->send({}, {});
				results.check(st == Status::ErrorCancelled,
						"retained UDP endpoint is inert after stop");
				sender->cancel();
				loop->wakeup();
			});
		});
	};
	server = Rc<Server>::create(sprt::move(config), loop, loop);
	server->startAsync([&](StartResult start) {
		results.check(start.status == Status::Ok && start.capabilities.datagram
						&& start.endpoints.size() == 1,
				"UDP endpoint ready");
		if (start.status != Status::Ok) {
			loop->wakeup();
			return;
		}
		DatagramInfo info;
		info.address = SocketAddress::parse("127.0.0.1:0");
		info.onPacket = [](DatagramHandle &, const auto &) { };
		sender = loop->bindDatagram(sprt::move(info));
		sprt::dispatch::DatagramDestination dest;
		dest.peer = SocketAddress::parse("127.0.0.1:0");
		dest.peer.port = start.endpoints[0].port;
		results.check(sender && sender->send({}, dest, [&](Status status) {
			if (status != Status::Ok) {
				sprt::printf("FAIL empty UDP send returned %d\n", int(status));
				results.check(false, "empty UDP send completion");
				server->stopAsync(TimeInterval::seconds(1), [&](StopResult) { loop->wakeup(); });
			}
		}) == Status::Ok, "send empty UDP packet");
	});
	run(loop, results);
}

class WorkerComponent final : public HostComponent {
public:
	bool init(Function<void(Rc<TcpConnection> &&)> &&accept) {
		_accept = sprt::move(accept);
		return bool(_accept);
	}
	void handleAccept(Rc<TcpConnection> &&client) override { _accept(sprt::move(client)); }

private:
	Function<void(Rc<TcpConnection> &&)> _accept;
};

static void borrowedLogic(Looper *loop, Results &results) {
	using namespace sprt::dispatch;
	sprt::atomic<Looper *> worker = nullptr;
	sprt::atomic<bool> ready = false;
	sprt::thread thread([&] {
		LooperInfo info;
		info.workersCount = 0;
		info.engineMask = loop->getQueue()->getEngine();
		worker.store(Looper::acquire(sprt::move(info)));
		ready.store(true);
		if (auto target = worker.load()) {
			target->run();
		}
	});
	while (!ready.load()) { sprt::this_thread::yield(); }
	auto target = worker.load();
	results.check(target != nullptr, "borrowed worker reactor available");
	if (!target) {
		thread.join();
		return;
	}

	sprt::mutex mutex;
	sprt::condition_variable condition;
	bool release = false;
	sprt::atomic<bool> cancelledInWorker = false;
	sprt::atomic<bool> correctWorker = false;
	sprt::atomic<bool> called = false;
	bool timeout = false;
	bool workerStopScheduled = false;
	int accepted = 0;
	stappler::webserver::Vector<Rc<StreamHandle>> peers;
	SocketAddress address;
	Rc<Server> server;
	auto config = makeConfig();
	config.execution = ExecutionMode::LogicWorker;
	config.logicWorkers.borrowed.emplace_back(target);
	config.maxLogicJobs = 1;
	config.maxLogicBytes = 8;
	auto connectPeer = [&] {
		auto stream = loop->connectSocket(address, [](StreamHandle *, Status) { });
		if (stream) {
			peers.emplace_back(sprt::move(stream));
		}
	};
	config.hosts[0].components[0].factory = [&] {
		return Rc<WorkerComponent>::create([&](Rc<TcpConnection> &&client) {
			results.check(client->getContext()->getAcceptThreadId() == Thread::getCurrentThreadId()
							&& client->getContext()->getOwnerThreadId()
									== Thread::getCurrentThreadId(),
					"LogicWorker keeps transport on ingress");
			if (++accepted == 2) {
				LogicJob job;
				job.input.resize(4);
				job.maxResultBytes = 4;
				job.execute = [](const Bytes &, const CancellationToken &) {
					return LogicResult();
				};
				job.complete = [&](LogicResult) { called.store(true); };
				results.check(client->submitLogic(sprt::move(job)) == Status::ErrorBusy,
						"active logic job consumes bounded queue slot");
				server->stopAsync(TimeInterval(), [&](StopResult stop) {
					timeout = stop.status == Status::ErrorTimeout && !stop.drained;
					sprt::unique_lock lock(mutex);
					release = true;
					condition.notify_all();
				});
				return;
			}
			auto request = Rc<RequestContext>::create(client->getContext(), 7);
			LogicJob job;
			job.input.resize(4);
			job.maxResultBytes = 4;
			job.request = request;
			job.execute = [&](const Bytes &, const CancellationToken &token) {
				auto scope = ScopedContext::getCurrent();
				correctWorker.store(target->isOnThisThread() && scope && scope->getRequest()
						&& scope->getRequest()->getId() == 7);
				loop->performOnThread([&] { connectPeer(); }, nullptr, false);
				sprt::unique_lock lock(mutex);
				condition.wait(lock, [&] { return release; });
				cancelledInWorker.store(token.isCancelled());
				return LogicResult();
			};
			job.complete = [&](LogicResult) { called.store(true); };
			results.check(client->submitLogic(sprt::move(job)) == Status::Ok,
					"logic job admitted on borrowed executor");
		});
	};
	server = Rc<Server>::create(sprt::move(config), loop, loop);
	server->whenDrained([&] {
		results.check(correctWorker.load() && cancelledInWorker.load() && !called.load(),
				"deadline cancels active worker and drops stale completion");
		results.check(timeout && server->getExecutionStats().rejectedLogic == 1,
				"timeout precedes drain and rejected job was counted");
		for (auto &peer : peers) { peer->cancel(); }
		workerStopScheduled = true;
		target->performOnThread([&] {
			target->wakeup();
			loop->performOnThread([&] { loop->wakeup(); }, nullptr, false);
		}, nullptr, false);
	});
	server->startAsync([&](StartResult start) {
		results.check(start.status == Status::Ok, "server confirms borrowed worker readiness");
		if (start.status != Status::Ok) {
			return;
		}
		address = SocketAddress::parse("127.0.0.1:0");
		address.port = start.endpoints[0].port;
		connectPeer();
	});
	run(loop, results);
	{
		sprt::unique_lock lock(mutex);
		release = true;
		condition.notify_all();
	}
	if (!workerStopScheduled) {
		target->performOnThread([target] { target->wakeup(); }, nullptr, false);
	}
	thread.join();
}

static void boundedHandoff(Looper *loop, Results &results) {
	using namespace sprt::dispatch;
	sprt::mutex mutex;
	sprt::condition_variable condition;
	bool release = false;
	sprt::atomic<unsigned> accepted = 0;
	sprt::atomic<bool> correctOwner = false;
	bool timedOut = false;
	Rc<Server> server;
	SocketAddress address;
	stappler::webserver::Vector<Rc<StreamHandle>> peers;
	Rc<Handle> poll;
	stappler::webserver::Function<void()> waitForRejection;
	waitForRejection = [&] {
		if (!server->getExecutionStats().rejectedHandoffs) {
			poll = loop->schedule(TimeInterval::milliseconds(2), [&](Handle *, bool ok) {
				if (ok) {
					waitForRejection();
				}
			});
			return;
		}
		server->stopAsync(TimeInterval(), [&](StopResult stop) {
			timedOut = stop.status == Status::ErrorTimeout;
			sprt::unique_lock lock(mutex);
			release = true;
			condition.notify_all();
		});
	};
	auto connect = [&] {
		peers.emplace_back(loop->connectSocket(address, [](StreamHandle *, Status) { }));
	};
	auto config = makeConfig();
	config.execution = ExecutionMode::ConnectionWorker;
	config.connectionWorkers.ownedCount = 1;
	config.maxPendingHandoffs = 1;
	config.hosts[0].components[0].factory = [&] {
		return Rc<WorkerComponent>::create([&](Rc<TcpConnection> &&client) {
			if (++accepted != 1) {
				return;
			}
			correctOwner.store(
					client->getContext()->getOwnerThreadId() == Thread::getCurrentThreadId()
					&& client->getContext()->getAcceptThreadId() != Thread::getCurrentThreadId());
			loop->performOnThread([&] {
				connect();
				connect();
				waitForRejection();
			}, nullptr, false);
			sprt::unique_lock lock(mutex);
			condition.wait(lock, [&] { return release; });
		});
	};
	server = Rc<Server>::create(sprt::move(config), loop, loop);
	server->whenDrained([&] {
		results.check(accepted.load() == 1 && correctOwner.load(),
				"handoff assigns the transport owner and cancels queued adoption");
		results.check(timedOut && server->getExecutionStats().rejectedHandoffs >= 1,
				"bounded handoff rejects overflow and stop waits for callback");
		for (auto &peer : peers) {
			if (peer) {
				peer->cancel();
			}
		}
		loop->wakeup();
	});
	server->startAsync([&](StartResult start) {
		results.check(start.status == Status::Ok, "start owned connection worker");
		if (start.status != Status::Ok) {
			return;
		}
		address = SocketAddress::parse("127.0.0.1:0");
		address.port = start.endpoints[0].port;
		connect();
	});
	run(loop, results);
	if (poll) {
		poll->cancel();
	}
	{
		sprt::unique_lock lock(mutex);
		release = true;
		condition.notify_all();
	}
}

class BoundedDatagramComponent final : public HostComponent {
public:
	bool init(sprt::atomic<bool> *checked) {
		_checked = checked;
		return true;
	}
	void handleDatagramWorker(const DatagramWork &work, DatagramSender &sender) override {
		const uint8_t oversized[3]{};
		auto scope = ScopedContext::getCurrent();
		auto rejected = sender.reply(BytesView(oversized, sizeof(oversized)));
		auto accepted = sender.reply(BytesView(work.payload));
		_checked->store(rejected == Status::ErrorBusy && accepted == Status::Ok && scope
				&& !scope->getClient()
				&& work.ingressThread != sprt::dispatch::Thread::getCurrentThreadId());
	}

private:
	sprt::atomic<bool> *_checked = nullptr;
};

static void boundedDatagrams(Looper *loop, Results &results) {
	using namespace sprt::dispatch;
	sprt::atomic<bool> checked = false;
	auto config = makeConfig();
	config.endpoints[0].protocol = EndpointProtocol::Datagram;
	config.endpoints[0].datagramDelivery = DatagramDelivery::Worker;
	config.logicWorkers.ownedCount = 1;
	config.maxDatagramBytes = 2;
	config.hosts[0].components[0].factory = [&] {
		return Rc<BoundedDatagramComponent>::create(&checked);
	};
	auto server = Rc<Server>::create(sprt::move(config), loop, loop);
	Rc<DatagramHandle> peer;
	server->startAsync([&](StartResult start) {
		results.check(start.status == Status::Ok, "start UDP worker");
		if (start.status != Status::Ok) {
			loop->wakeup();
			return;
		}
		DatagramInfo info;
		info.address = SocketAddress::parse("127.0.0.1:0");
		info.onPacket = [&](DatagramHandle &, const DatagramPacket &packet) {
			results.check(packet.payload.size() == 2 && packet.payload[0] == 42, "UDP worker echo");
			server->stopAsync(TimeInterval::seconds(1), [&](StopResult stop) {
				results.check(stop.drained && checked.load()
								&& server->getExecutionStats().droppedDatagrams == 1,
						"ingress and egress datagram limits and worker scope");
				peer->cancel();
				loop->wakeup();
			});
		};
		peer = loop->bindDatagram(sprt::move(info));
		DatagramDestination destination;
		destination.peer = SocketAddress::parse("127.0.0.1:0");
		destination.peer.port = start.endpoints[0].port;
		const uint8_t payload[] = {42, 43, 44};
		if (peer) {
			peer->send(BytesView(payload, 3), destination);
			peer->send(BytesView(payload, 2), destination, [&](Status status) {
				if (status != Status::Ok) {
					sprt::printf("FAIL bounded UDP send returned %d\n", int(status));
					results.check(false, "bounded UDP send completion");
					server->stopAsync(TimeInterval::seconds(1), [&](StopResult) { loop->wakeup(); });
				}
			});
		}
	});
	run(loop, results);
}

static void staleLogicResult(Looper *loop, Results &results) {
	Rc<Server> server;
	Rc<TcpConnection> client;
	Rc<sprt::dispatch::StreamHandle> peer;
	Rc<sprt::dispatch::Handle> timer;
	bool staleCalled = false;
	Rc<RequestContext> current;
	Function<void()> submitFresh;
	submitFresh = [&] {
		LogicJob job;
		job.request = current;
		job.maxResultBytes = 1;
		job.execute = [](const Bytes &, const CancellationToken &) {
			LogicResult result;
			result.bytes.push_back(7);
			return result;
		};
		job.complete = [&](LogicResult result) {
			auto scope = ScopedContext::getCurrent();
			results.check(!staleCalled && result.status == Status::Ok && result.bytes.size() == 1
							&& result.bytes[0] == 7,
					"cancelled request has no continuation and a new request completes");
			results.check(scope && scope->getRequest() == current.get(),
					"result uses the new request with the same numeric ID");
			client->cancel();
			server->stopAsync(TimeInterval::seconds(1), [&](StopResult stop) {
				results.check(stop.drained, "logic completion releases operation credit");
				if (peer) {
					peer->cancel();
				}
				loop->wakeup();
			});
		};
		auto status = client->submitLogic(sprt::move(job));
		if (status == Status::ErrorBusy) {
			timer = loop->schedule(TimeInterval::milliseconds(1),
					[&](sprt::dispatch::Handle *, bool ok) {
				if (ok) {
					submitFresh();
				}
			});
		} else {
			results.check(status == Status::Ok, "new request admitted after old slot released");
		}
	};
	auto config = makeConfig();
	config.execution = ExecutionMode::LogicWorker;
	config.logicWorkers.ownedCount = 1;
	config.hosts[0].components[0].factory = [&] {
		return Rc<WorkerComponent>::create([&](Rc<TcpConnection> &&transport) {
			client = sprt::move(transport);
			auto old = Rc<RequestContext>::create(client->getContext(), 42);
			current = Rc<RequestContext>::create(client->getContext(), 42);
			LogicJob job;
			job.request = old;
			job.execute = [&, old](const Bytes &, const CancellationToken &) {
				LogicResult result;
				loop->performOnThread([&, old] {
					old->getCancellation()->cancel();
					submitFresh();
				}, nullptr, false);
				return result;
			};
			job.complete = [&](LogicResult) { staleCalled = true; };
			results.check(client->submitLogic(sprt::move(job)) == Status::Ok,
					"first request generation admitted");
		});
	};
	server = Rc<Server>::create(sprt::move(config), loop, loop);
	server->startAsync([&](StartResult result) {
		if (result.status != Status::Ok) {
			results.check(false, "logic test startup");
			loop->wakeup();
			return;
		}
		auto addr = sprt::dispatch::SocketAddress::parse("127.0.0.1:0");
		addr.port = result.endpoints[0].port;
		peer = loop->connectSocket(addr, [](sprt::dispatch::StreamHandle *, Status) { });
	});
	run(loop, results);
	if (timer) {
		timer->cancel();
	}
}

static void scopes(Looper *loop, Results &results) {
	auto server = Rc<Server>::create(makeConfig(), loop, loop);
	auto host = Rc<Host>::create(server.get(), "scope");
	auto client = Rc<ClientContext>::create(host.get(), 17);
	auto request = Rc<RequestContext>::create(client.get(), 23);
	auto pool = sprt::memory::pool::acquire();
	auto previous = sprt::memory::pool::info();
	{
		ScopedContext outer(host, client);
		results.check(ScopedContext::getCurrent() == &outer, "outer scope selected");
		{
			ScopedContext inner(host, client, request);
			results.check(ScopedContext::getCurrent()->getRequest() == request.get(),
					"nested request context");
			results.check(sprt::memory::pool::info().ptr == &inner,
					"tagged runtime context selected");
			request->getCancellation()->cancel();
		}
		results.check(ScopedContext::getCurrent() == &outer
						&& sprt::memory::pool::info().ptr == &outer,
				"nested scope restores context and pool tag");
	}
	results.check(ScopedContext::getCurrent() == nullptr && sprt::memory::pool::acquire() == pool,
			"scope restores original executor pool");
	auto after = sprt::memory::pool::info();
	results.check(after.tag == previous.tag && after.ptr == previous.ptr,
			"original tagged context restored");
	results.check(request->getCancellation()->isCancelled()
					&& !client->getCancellation()->isCancelled(),
			"request cancellation isolated from client");
	server = nullptr;
	results.check(host->getServer() != nullptr, "retained context pins server metadata");
}

int main(int argc, const char **argv) {
	return perform_main(argc, argv, [&]() -> int {
		sprt::dispatch::LooperInfo info;
		info.workersCount = 0;
#if SPRT_LINUX
		info.engineMask = sprt::dispatch::QueueEngine::EPoll;
#else
		info.engineMask = sprt::dispatch::QueueEngine::KQueue;
#endif
		if (auto value = getenv("WS_TEST_BACKEND")) {
			using Engine = sprt::dispatch::QueueEngine;
			StringView backend(value);
			if (backend == "uring") { info.engineMask = Engine::URing; }
			if (backend == "epoll") { info.engineMask = Engine::EPoll; }
			if (backend == "kqueue") { info.engineMask = Engine::KQueue; }
			if (backend == "runloop") { info.engineMask = Engine::RunLoop; }
		}
		const auto expectedBackend = info.engineMask;
		auto loop = Looper::acquire(sprt::move(info));
		Results results;
		if (!loop || loop->getQueue()->getEngine() != expectedBackend
				|| !loop->getQueue()->supportsNativeSocketReadiness()) {
			sprt::printf("FAIL selected backend is unavailable\n");
			return 1;
		}
		httpParser(results);
		scopes(loop, results);
		for (bool borrowed : {false, true}) {
			lifecycle(loop, results, borrowed);
			cancelledStart(loop, results, borrowed);
			cancelledStart(loop, results, borrowed, ExecutionMode::ConnectionWorker);
			cancelledStart(loop, results, borrowed, ExecutionMode::LogicWorker);
			leases(loop, results, borrowed);
		}
		independent(loop, results);
		independentDatabases(loop, results);
		unexpectedExit(loop, results);
		blockedStartupDeadline(loop, results);
		reentrantRead(loop, results);
		bindRollback(loop, results);
		datagramLifecycle(loop, results);
		borrowedLogic(loop, results);
		boundedHandoff(loop, results);
		boundedDatagrams(loop, results);
		staleLogicResult(loop, results);
		failedStart(loop, results, ServerConfig(), Error::InvalidConfig);
		auto config = makeConfig();
		config.execution = ExecutionMode::ConnectionWorker;
		failedStart(loop, results, sprt::move(config), Error::InvalidConfig);
		config = makeConfig();
		config.execution = ExecutionMode::LogicWorker;
		failedStart(loop, results, sprt::move(config), Error::InvalidConfig);
		config = makeConfig();
		config.endpoints[0].protocol = EndpointProtocol::Http3;
		failedStart(loop, results, sprt::move(config), Error::InvalidConfig);
		History history;
		failedStart(loop, results, makeConfig(&history, true), Error::IoError);
		results.check(history.events == Vector<int>({1, 2, -1}) && history.scoped,
				"partial component startup rolls back in reverse order");
		auto created = Rc<Server>::create(makeConfig(), loop, loop);
		created->stopAsync(TimeInterval::seconds(1), [&](StopResult stop) {
			results.check(stop.drained, "stop in Created drains without starting");
			loop->wakeup();
		});
		results.check(created->startAsync([](StartResult) { }) == Status::ErrorAlreadyPerformed,
				"accepted stop before start prevents later startup");
		run(loop, results);
		sprt::printf("%d checks, %d failures\n", results.checks, results.failures);
		return results.failures ? 1 : 0;
	});
}
