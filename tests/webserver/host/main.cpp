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

#include "SPWebServer.h"
#include "SPWebQuic.h"
#include "SPData.h"
#include "SPDbUser.h"
#include "sql/SPSqlHandle.h"
#include "SPString.h"
#include <sprt/runtime/dispatch/thread.h>
#include <sprt/cxx/cstdio>
#include <sprt/c/__sprt_unistd.h>

using namespace stappler;
using namespace stappler::webserver;
using Json = data::ValueTemplate<memory::StandardInterface>;

static void emit(const Json &value) {
	auto text = data::toString(value);
	sprt::printf("%s\n", text.c_str());
	sprt::fflush(stdout);
}

static Json runtimeStats(Server &server) {
	const auto stats = server.getRuntimeStats();
	Json data;
	data.setInteger(int64_t(stats.connections), "connections");
	data.setInteger(int64_t(stats.requests), "requests");
	data.setInteger(int64_t(stats.handshakes), "handshakes");
	data.setInteger(int64_t(stats.handoffs), "handoffs");
	data.setInteger(int64_t(stats.logicJobs), "logicJobs");
	data.setInteger(int64_t(stats.logicBytes), "logicBytes");
	data.setInteger(int64_t(stats.databaseJobs), "databaseJobs");
	data.setInteger(int64_t(stats.databaseBytes), "databaseBytes");
	data.setInteger(int64_t(stats.datagramsIn), "datagramsIn");
	data.setInteger(int64_t(stats.datagramBytesIn), "datagramBytesIn");
	data.setInteger(int64_t(stats.datagramsOut), "datagramsOut");
	data.setInteger(int64_t(stats.datagramBytesOut), "datagramBytesOut");
	data.setInteger(int64_t(stats.outputBytes), "outputBytes");
	data.setInteger(int64_t(stats.bufferedBodyBytes), "bufferedBodyBytes");
	data.setInteger(int64_t(stats.codecBytes), "codecBytes");
	return data;
}

struct EchoStream : Ref {
	Rc<TcpConnection> client;
	memory::StandardInterface::BytesType remaining;

	void flush() {
		auto result = client->write(BytesView(remaining));
		if (result.status != Status::Ok && result.status != Status::ErrorBusy) {
			client->cancel();
			return;
		}
		remaining.erase(remaining.begin(), remaining.begin() + result.acceptedBytes);
		if (remaining.empty()) {
			client->resumeRead();
		} else {
			client->whenWritable([self = Rc<EchoStream>(this)](Status status) {
				if (status == Status::Ok) {
					self->flush();
				}
			});
		}
	}
};

class EchoComponent final : public HostComponent {
public:
	bool init(ExecutionMode mode) {
		_mode = mode;
		return true;
	}
	void handleAccept(Rc<TcpConnection> &&connection) override {
		auto context = connection->getContext();
		auto owner = context->getOwnerThreadId();
		if (owner != sprt::dispatch::Thread::getCurrentThreadId()
				|| (owner != context->getAcceptThreadId())
						!= (_mode == ExecutionMode::ConnectionWorker)) {
			connection->cancel();
			return;
		}
		auto echo = Rc<EchoStream>::alloc();
		echo->client = sprt::move(connection);
		echo->client->read([echo, owner, mode = _mode](BytesView bytes) {
			if (bytes.empty()) {
				return echo->client->shutdownWrite();
			}
			echo->client->pauseRead();
			LogicJob job;
			job.input.assign(bytes.data(), bytes.data() + bytes.size());
			job.maxResultBytes = bytes.size();
			job.execute = [owner, mode](const Bytes &data, const CancellationToken &) {
				auto current = sprt::dispatch::Thread::getCurrentThreadId();
				if ((current != owner) != (mode == ExecutionMode::LogicWorker)) {
					return LogicResult{Status::ErrorNotPermitted, {}};
				}
				return LogicResult{Status::Ok, data};
			};
			job.complete = [echo, owner](LogicResult result) {
				if (result.status != Status::Ok
						|| owner != sprt::dispatch::Thread::getCurrentThreadId()) {
					echo->client->cancel();
					return;
				}
				echo->remaining = sprt::move(result.bytes);
				echo->flush();
			};
			auto status = echo->client->submitLogic(sprt::move(job));
			if (status != Status::Ok) {
				echo->client->cancel();
			}
			return status;
		});
	}
	void handleDatagram(DatagramEndpoint &endpoint,
			const sprt::dispatch::DatagramPacket &packet) override {
		if (!packet.truncated && !packet.ancillaryTruncated) {
			endpoint.reply(packet, packet.payload);
		}
	}
	void handleDatagramWorker(const DatagramWork &packet, DatagramSender &sender) override {
		if (packet.ingressThread != sprt::dispatch::Thread::getCurrentThreadId()
				&& !packet.truncated && !packet.ancillaryTruncated) {
			sender.reply(BytesView(packet.payload));
		}
	}

private:
	ExecutionMode _mode = ExecutionMode::Inline;
};

class TestRequest final : public RequestHandler {
public:
	bool init(ExecutionMode mode) {
		_mode = mode;
		return true;
	}

	RequestDecision handleHeaders(const RequestHead &head) override {
		if (!contextValid() || head.path == "/denied") {
			return {};
		}
		if (head.path == "/stream") {
			return {0, BodyMode::Stream};
		}
		if (head.path == "/json") {
			return {0, BodyMode::Json};
		}
		if (head.path == "/form") {
			return {0, BodyMode::Form};
		}
		return {0, BodyMode::Bytes};
	}

	uint16_t handleBody(BytesView bytes) override {
		if (!contextValid()) {
			return 500;
		}
		for (size_t i = 0; i < bytes.size(); ++i) { _sum += bytes[i]; }
		_received += bytes.size();
		return 0;
	}

	ResponsePlan handleRequest(const Request &request) override {
		ResponsePlan plan;
		if (!contextValid()) {
			plan.head.status = 500;
			return plan;
		}
		auto &path = request.getHead().path;
		if (path == "/204" || path == "/205" || path == "/304") {
			plan.head.status = path == "/204" ? 204 : (path == "/205" ? 205 : 304);
			plan.head.contentLength = 3;
			plan.next = [](size_t, const CancellationToken &) {
				BodyPart out;
				out.status = Status::ErrorNotPermitted;
				return out;
			};
			return plan;
		}
		if (path == "/slow") {
			plan.head.contentLength = 2;
			plan.next = [first = true](size_t, const CancellationToken &token) mutable {
				BodyPart part;
				if (first) {
					first = false;
					part.bytes.emplace_back('a');
				} else {
					for (size_t i = 0; i < 100 && !token.isCancelled(); ++i) {
						sprt::this_thread::sleep_for(10'000'000);
					}
					// Simulate a callback that completes after its cancellation.
					part.bytes.emplace_back('b');
					part.eof = true;
				}
				return part;
			};
			return plan;
		}
		if (path == "/large" || path == "/compressed" || path == "/flush") {
			if (path != "/large") {
				plan.compression = CompressionPolicy::Auto;
			}
			if (path == "/flush") {
				plan.head.contentLength = 6;
				plan.next = [first = true](size_t, const CancellationToken &) mutable {
					BodyPart part;
					part.bytes = first ? Bytes{'a', 'b', 'c'} : Bytes{'d', 'e', 'f'};
					part.flush = first;
					part.eof = !first;
					if (!first) {
						sprt::this_thread::sleep_for(150'000'000);
					}
					first = false;
					return part;
				};
				return plan;
			}
			plan.head.contentLength = 256 * 1'024;
			plan.next = [this, left = size_t(*plan.head.contentLength)](size_t n,
								const CancellationToken &) mutable {
				BodyPart out;
				if (!contextValid()) {
					out.status = Status::ErrorNotPermitted;
					return out;
				}
				n = sprt::min(n, left);
				out.bytes.resize(n, 'x');
				left -= n;
				out.eof = left == 0;
				return out;
			};
			return plan;
		}
		String result;
		if (path == "/stream") {
			result = mem_std::toString(_received, ":", _sum);
		} else if (path == "/json") {
			result = data::toString(request.json);
		} else if (path == "/form") {
			Json values(Json::Type::ARRAY);
			for (const auto &f : request.form) {
				Json pair(Json::Type::ARRAY);
				pair.addValue(Json(f.name));
				pair.addValue(Json(f.value));
				values.addValue(sprt::move(pair));
			}
			result = data::toString(values);
		} else if (path == "/trailers") {
			plan.compression = CompressionPolicy::Auto;
			for (const auto &f : request.trailers) { result.append(f.value); }
			if (request.getHead().acceptsTrailers) {
				plan.head.trailerNames.emplace_back("x-result");
			}
		} else if (path == "/bytes" && !request.body.empty()) {
			result.assign(reinterpret_cast<const char *>(request.body.data()), request.body.size());
		} else {
			auto host = request.context->getHost()->getId();
			result.assign(host.data(), host.size());
		}
		bool trailers = !plan.head.trailerNames.empty();
		if (!trailers) {
			plan.head.contentLength = result.size();
		}
		plan.next = [this, text = sprt::move(result), pos = size_t(0), trailers](size_t max,
							const CancellationToken &) mutable {
			BodyPart out;
			if (!contextValid()) {
				out.status = Status::ErrorNotPermitted;
				return out;
			}
			auto n = sprt::min(max, text.size() - pos);
			out.bytes.assign(text.data() + pos, text.data() + pos + n);
			pos += n;
			out.eof = pos == text.size();
			if (out.eof && trailers) {
				out.trailers.emplace_back(HttpField{"x-result", "done"});
			}
			return out;
		};
		return plan;
	}

	RequestAction handleRequestStep(const Request &request) override {
		StringView path(request.getHead().path);
		if (!path.starts_with("/db/")) { return handleRequest(request); }
		if (!contextValid() || db::Transaction::acquireIfExists()) {
			ResponsePlan failed;
			failed.head.status = 500;
			return failed;
		}
		return databaseStep(request, path == "/db/chain" ? "chain" : path.sub(4),
				path == "/db/other" ? 29 : 17);
	}

private:
	DbStep databaseStep(const Request &request, StringView operation, int64_t user) {
		DbStep step;
		step.principal = {user, user == 17 ? db::AccessRoleId::Authorized : db::AccessRoleId::Admin};
		step.maxResultBytes = 512;
		step.input.assign(operation.data(), operation.data() + operation.size());
		auto databaseOwner = request.context->getClient()->getOwnerThreadId();
		auto requestId = request.context->getId();
		step.execute = [databaseOwner, requestId, user](const db::Transaction &tx,
				const DatabaseRegistry &registry, const Bytes &input, const CancellationToken &token) {
			StringView op(reinterpret_cast<const char *>(input.data()), input.size());
			auto app = tx.getAdapter().getApplicationInterface();
			auto scope = ScopedContext::getCurrent();
			auto metadata = app->getRequestData();
			if (!scope || !scope->getRequest() || scope->getRequest()->getId() != requestId
					|| sprt::dispatch::Thread::getCurrentThreadId() == databaseOwner
					|| !db::Transaction::acquireIfExists() || !app->getAdapterFromContext()
					|| app->getUserIdFromContext() != user || !metadata.exists
					|| metadata.address != "127.0.0.1" || metadata.hostname.empty()
					|| !metadata.uri.starts_with("/db/") || app->getDocumentRoot().empty()
					|| tx.getRole() != (user == 17 ? db::AccessRoleId::Authorized : db::AccessRoleId::Admin)) {
				return LogicResult{Status::ErrorUnknown, {}};
			}
			auto scheme = registry.find("items");
			if (!scheme) { return LogicResult{Status::ErrorUnknown, {}}; }
			if (op == "add" || op == "chain" || op == "rollback" || op == "wait" || op == "after" || op == "long-query") {
				db::Value row;
				row.setInteger(user, "owner");
				if (!scheme->create(tx, sprt::move(row))) {
					return LogicResult{Status::ErrorUnknown, {}};
				}
			}
			if (op == "long-query") {
				auto handle = static_cast<db::sql::SqlHandle *>(tx.getAdapter().getBackendInterface());
				auto ok = handle->performSimpleSelect(
						"WITH RECURSIVE seq(i) AS (VALUES(1) UNION ALL "
						"SELECT i+1 FROM seq WHERE i < 100000000) SELECT sum(i) FROM seq",
						[](db::sql::Result &) {});
				return LogicResult{ok ? Status::Ok : Status::ErrorUnknown, {}};
			}
			if (op == "wait") {
				for (int i = 0; i < 65 && !token.isCancelled(); ++i) {
					sprt::this_thread::sleep_for(10'000'000);
				}
			}
			if (op == "rollback") { return LogicResult{Status::Declined, {}}; }
			auto text = mem_std::toString(scheme->count(tx, db::Query()), ":", user);
			return LogicResult{Status::Ok, Bytes(text.begin(), text.end())};
		};
		step.resume = [this, chain = operation == "chain", after = operation == "after"](
							  const Request &request, DbResult &&result) -> RequestAction {
			ResponsePlan out;
			if (!contextValid() || db::Transaction::acquireIfExists()) {
				out.head.status = 500;
				return out;
			}
			if (result.status != Status::Ok || !result.committed) {
				out.head.status = result.status == Status::Declined ? 409 : 500;
				return out;
			}
			if (chain) { return databaseStep(request, "count", 29); }
			if (after) { sprt::this_thread::sleep_for(400'000'000); }
			out.head.contentLength = result.bytes.size();
			out.next = [body = sprt::move(result.bytes)](size_t, const CancellationToken &) mutable {
				BodyPart part;
				part.eof = true;
				part.bytes = sprt::move(body);
				return part;
			};
			return out;
		};
		return step;
	}

	bool contextValid() const {
		auto scope = ScopedContext::getCurrent();
		if (!scope || !scope->getRequest() || scope->getHost() != scope->getRequest()->getHost()) {
			return false;
		}
		auto client = scope->getClient();
		auto current = sprt::dispatch::Thread::getCurrentThreadId();
		return (current != client->getOwnerThreadId()) == (_mode == ExecutionMode::LogicWorker)
				&& (client->getOwnerThreadId() != client->getAcceptThreadId())
				== (_mode == ExecutionMode::ConnectionWorker);
	}
	ExecutionMode _mode = ExecutionMode::Inline;
	uint64_t _sum = 0;
	size_t _received = 0;
};

static void addHttpRoutes(HostConfig &host, ExecutionMode mode) {
	for (StringView path : {"/", "/prefix", "/bytes", "/stream", "/json", "/form", "/trailers",
			 "/denied", "/large", "/compressed", "/flush", "/slow", "/204", "/205", "/304"}) {
		RouteConfig route;
		route.path.assign(path.data(), path.size());
		route.methods = (path == "/" || path == "/prefix" || path == "/large" || path == "/slow"
								|| path == "/compressed" || path == "/flush" || path == "/204"
								|| path == "/205" || path == "/304")
				? Vector<String>{"GET"}
				: Vector<String>{"POST"};
		route.prefix = path == "/prefix";
		route.factory = [mode] { return Rc<TestRequest>::create(mode); };
		if (path == "/trailers") {
			route.requestTrailers.emplace_back("x-checksum");
		}
		host.routes.emplace_back(sprt::move(route));
	}
	RouteConfig db;
	db.path = "/db";
	db.prefix = true;
	db.methods.emplace_back("GET");
	db.factory = [mode] { return Rc<TestRequest>::create(mode); };
	host.routes.emplace_back(sprt::move(db));

}

class AuthFixture final : public RequestHandler {
public:
	RequestDecision handleHeaders(const RequestHead &) override { return {0, BodyMode::Bytes}; }
	RequestAction handleRequestStep(const Request &request) override {
		auto path = request.getHead().path;
		if (path == "/auth-fixture/who" || path == "/auth-fixture/admin") {
			auto scope = ScopedContext::getCurrent();
			if (!scope || scope->getRequest() != request.context.get()) { return response(500, {}); }
			auto principal = request.context->getPrincipal();
			auto session = request.context->getSession();
			return response(200, mem_std::toString(principal.userId, ":", int(principal.role), ":",
					session ? session->version : 0, ":",
					session ? session->data.getInteger("count") : 0));
		}
		DbStep step;
		step.execute = [path, context = request.context](const db::Transaction &tx,
				const DatabaseRegistry &registry, const Bytes &, const CancellationToken &token) {
			if (path == "/auth-fixture/seed") {
				if (db::User::get(tx, 1)) { return LogicResult{}; }
				for (auto name : {"regular", "admin"}) {
					db::Value user;
					user.setString(name, "name");
					user.setString("fixture-password", "password");
					user.setBool(StringView(name) == "admin", "isAdmin");
					auto created = db::User::create(tx, sprt::move(user));
					if (!created || !created->getObjectId()) {
						return LogicResult{Status::ErrorUnknown, {}};
					}
				}
				return LogicResult{};
			}
			auto items = registry.find("items");
			if (!items || tx.getRole() != context->getPrincipal().role
					|| tx.getAdapter().getApplicationInterface()->getUserIdFromContext()
						!= context->getPrincipal().userId) {
				return LogicResult{Status::ErrorUnknown, {}};
			}
			db::Value row;
			row.setInteger(context->getPrincipal().userId, "owner");
			if (!items->create(tx, sprt::move(row))) { return LogicResult{Status::ErrorUnknown, {}}; }
			if (path == "/auth-fixture/wait") {
				auto marker = sprt::fopen("auth-write-active", "wb");
				if (!marker) { return LogicResult{Status::ErrorUnknown, {}}; }
				sprt::fclose(marker);
				for (int i = 0; i < 75 && !token.isCancelled(); ++i) {
					sprt::this_thread::sleep_for(10'000'000);
				}
			}
			JsonValue state;
			state.setInteger(context->getSession()->data.getInteger("count") + 1, "count");
			context->saveSession(tx, sprt::move(state));
			return LogicResult{};
		};
		step.resume = [](const Request &, DbResult &&result) -> RequestAction {
			return response(result.committed ? 204 : 500, {});
		};
		return step;
	}

private:
	static ResponsePlan response(uint16_t code, String text) {
		ResponsePlan plan;
		plan.head.status = code;
		plan.head.contentLength = text.size();
		if (!text.empty()) {
			plan.next = [text = sprt::move(text)](size_t, const CancellationToken &) {
				BodyPart part;
				part.bytes.assign(text.begin(), text.end());
				part.eof = true;
				return part;
			};
		}
		return plan;
	}
};

static void addAuthFixture(HostConfig &host) {
	for (StringView path : {"/auth-fixture/seed", "/auth-fixture/who", "/auth-fixture/admin",
			 "/auth-fixture/save", "/auth-fixture/wait"}) {
		RouteConfig route;
		route.path.assign(path.data(), path.size());
		route.methods.emplace_back((path == "/auth-fixture/save" || path == "/auth-fixture/wait") ? "POST" : "GET");
		route.factory = [] { return Rc<AuthFixture>::create(); };
		if (path != "/auth-fixture/seed") { route.session = SessionAccess::Required; }
		if (path == "/auth-fixture/admin") {
			route.basic = true;
			route.roles.emplace_back(db::AccessRoleId::Admin);
		}
		host.routes.emplace_back(sprt::move(route));
	}
}

static bool loadPem(const Json &entry, const char *field, Bytes &out) {
	if (!entry.isString(field)) {
		return false;
	}
	auto file = sprt::fopen(entry.getString(field).c_str(), "rb");
	if (!file) {
		return false;
	}
	uint8_t buffer[4'096];
	while (auto n = sprt::fread(buffer, 1, sizeof(buffer), file)) {
		if (n > 1'024 * 1'024 - out.size()) {
			sprt::fclose(file);
			return false;
		}
		out.insert(out.end(), buffer, buffer + n);
	}
	bool ok = !sprt::ferror(file);
	sprt::fclose(file);
	return ok;
}

static bool tlsBinding(const Json &value, TlsBinding &binding) {
	if (!value.isString("host") || !value.isString("identity")) {
		return false;
	}
	binding.host = value.getString("host");
	binding.identity = value.getString("identity");
	return true;
}

class QuicEcho final : public QuicApplication {
public:
	bool init() { return true; }

	void handleData(QuicStreamTransport &stream, int64_t id, BytesView bytes, bool fin) override {
		Bytes input;
		if (!bytes.empty()) { input.assign(bytes.data(), bytes.data() + bytes.size()); }
		auto status = stream.dispatchLogic(bytes.size(), [id, fin, input = sprt::move(input)] {
			return QuicStreamTransport::Resume([id, fin, input](QuicStreamTransport &transport) {
				if ((id & 2) == 0 && transport.writeStream(id, input, fin) != Status::Ok) {
					transport.resetStream(id, 1);
				}
				transport.consumeStream(id, input.size());
			});
		});
		if (status != Status::Ok) {
			stream.consumeStream(id, bytes.size());
			stream.resetStream(id, 1);
		}
	}
};

static bool decode(const Json &json, ServerConfig &config) {
	if (!json.isDictionary() || !json.isArray("endpoints")) {
		return false;
	}
	auto backend = json.getString("backend");
	using Engine = sprt::dispatch::QueueEngine;
	if (backend == "epoll") {
		config.ownedBackends = Engine::EPoll;
	} else if (backend == "uring") {
		config.ownedBackends = Engine::URing;
	} else if (backend == "kqueue"
#if SPRT_MACOS
			|| backend == "runloop"
#endif
	) {
		config.ownedBackends = Engine::KQueue;
	} else if (!backend.empty()) {
		return false;
	}
	auto execution = json.getString("execution");
	if (execution.empty() || execution == "inline") {
		config.execution = ExecutionMode::Inline;
	} else if (execution == "connection") {
		config.execution = ExecutionMode::ConnectionWorker;
	} else if (execution == "logic") {
		config.execution = ExecutionMode::LogicWorker;
	} else {
		return false;
	}
	auto ingress = json.getString("ingress");
	if (!ingress.empty() && ingress != "owned" && ingress != "borrowed") {
		return false;
	}
	auto &limits = json.getValue("limits");
	if (!limits.isNull() && !limits.isDictionary()) {
		return false;
	}
	auto positive = [&](const char *key, size_t &out) {
		if (!limits.hasValue(key)) {
			return true;
		}
		if (!limits.isInteger(key) || limits.getInteger(key) <= 0) {
			return false;
		}
		out = size_t(limits.getInteger(key));
		return true;
	};
	if (!positive("connections", config.maxConnections)
			|| !positive("connectionOutput", config.connectionOutputLimit)
			|| !positive("serverOutput", config.serverOutputLimit)
			|| !positive("httpBufferedBody", config.http.bufferedBody)
			|| !positive("httpServerBufferedBody", config.http.serverBufferedBody)
			|| !positive("httpWireBody", config.http.wireBody)
			|| !positive("httpBody", config.http.body)
			|| !positive("h3RequestStreams", config.http3.requestStreams)) {
		return false;
	}
	for (auto [key, limit] : {sprt::pair{"h3QpackCapacity", &config.http3.qpackCapacity},
				 sprt::pair{"h3QpackBlockedStreams", &config.http3.qpackBlockedStreams}}) {
		if (limits.hasValue(key)) {
			if (!limits.isInteger(key) || limits.getInteger(key) < 0) { return false; }
			*limit = size_t(limits.getInteger(key));
		}
	}
	auto workers = [&](const char *key, WorkerConfig &group) {
		if (!json.hasValue(key)) {
			return true;
		}
		auto n = json.getInteger(key);
		if (!json.isInteger(key) || n < 0 || n > 64) {
			return false;
		}
		group.ownedCount = size_t(n);
		return true;
	};
	if (!workers("connectionWorkers", config.connectionWorkers)
			|| !workers("logicWorkers", config.logicWorkers)
			|| !positive("handoffs", config.maxPendingHandoffs)
			|| !positive("logicJobs", config.maxLogicJobs)
			|| !positive("logicBytes", config.maxLogicBytes)
			|| !positive("datagramPackets", config.maxDatagramPackets)
			|| !positive("datagramBytes", config.maxDatagramBytes)) {
		return false;
	}
	size_t headerMs = 15'000, progressMs = 30'000, handshakeMs = 10'000;
	if (!positive("tlsHandshakeMs", handshakeMs) || !positive("tlsHandshakes", config.maxHandshakes)
			|| !positive("httpExpansionRatio", config.http.expansionRatio)
			|| !positive("httpCodecMemory", config.http.codecMemory)) {
		return false;
	}
	config.handshakeTimeout = TimeInterval::milliseconds(handshakeMs);
	if (!positive("httpHeaderMs", headerMs) || !positive("httpProgressMs", progressMs)) {
		return false;
	}
	config.http.headersTimeout = TimeInterval::milliseconds(headerMs);
	config.http.progressTimeout = TimeInterval::milliseconds(progressMs);
	size_t dbQueueMs = 5'000, dbExecutionMs = 5'000;
	if (!positive("dbJobs", config.databaseLimits.jobs)
			|| !positive("dbBytes", config.databaseLimits.bytes)
			|| !positive("dbQueueMs", dbQueueMs) || !positive("dbExecutionMs", dbExecutionMs)) {
		return false;
	}
	config.databaseLimits.queueTimeout = TimeInterval::milliseconds(dbQueueMs);
	config.databaseLimits.executionTimeout = TimeInterval::milliseconds(dbExecutionMs);
	if (json.hasValue("databases")) {
		if (!json.isArray("databases")) { return false; }
		for (const auto &entry : json.getArray("databases")) {
			if (!entry.isString("id") || !entry.isString("path")) { return false; }
			DatabaseConfig db;
			db.id = entry.getString("id");
			db.path = entry.getString("path");
			if (entry.isDictionary("storage")) {
				const auto &storage = entry.getValue("storage");
				StorageConfig config;
				config.root = storage.getString("root");
				config.stagingRoot = storage.getString("stagingRoot");
				if (storage.isInteger("maxFileBytes") && storage.getInteger("maxFileBytes") > 0) {
					config.maxFileBytes = size_t(storage.getInteger("maxFileBytes"));
				}
				db.storage = sprt::move(config);
			}
			db.registerSchemes = [extra = entry.getBool("extra"), resourceFixture = entry.getBool("resourceFixture"), crashMarker = String(entry.getString("resourceCrashMarker"))] (DatabaseRegistry &registry) {
				auto items = registry.add("items");
				if (!items) { return Status::ErrorUnknown; }
				items->define({db::Field::Integer("owner",
						resourceFixture ? db::Flags::Indexed : db::Flags::None)});
				if (resourceFixture) {
					items->define(db::AccessRole::Admin(db::AccessRoleId::Nobody,
							db::AccessRoleId::Authorized, db::AccessRoleId::Admin));
					items->define(db::AccessRole::Default(db::AccessRoleId::Default, db::AccessRole::OnPatch(
							[crashMarker] (db::Worker &worker, int64_t, db::Value &patch) {
						if (patch.hasValue("attachment")) {
							if (!crashMarker.empty() && patch.isInteger("attachment")) {
								if (auto signal = fopen(crashMarker.data(), "w")) {
									fclose(signal);
									sprt::this_thread::sleep_for(5'000'000'000ULL);
								}
							}
							auto context = ScopedContext::getCurrent();
							auto request = context ? context->getRequest() : nullptr;
							if (request && request->getSession()) {
								JsonValue state = request->getSession()->data;
								state.setBool(true, "resourceAttachment");
								return request->saveSession(worker.transaction(), sprt::move(state)) == Status::Ok;
							}
						}
						return true;
					})));
					items->define({db::Field::File("attachment"),
						db::Field::Image("picture", db::MaxImageSize(8, 8),
								mem_pool::Vector<db::Thumbnail>{db::Thumbnail("preview", 4, 4)})});
				}
				if (extra) { items->define({db::Field::Text("note")}); }
				return Status::Ok;
			};
			for (const auto &migration : entry.getArray("migrations")) {
				if (!migration.isString()) { return false; }
				db.migrations.emplace_back(DatabaseMigration{
					uint32_t(db.migrations.size() + 1), String(migration.getString())});
			}
			config.databases.emplace_back(sprt::move(db));
		}
	}
	HostConfig host;
	host.id = "main";
	host.components.emplace_back(ComponentConfig{"echo",
		[mode = config.execution] { return Rc<EchoComponent>::create(mode); }});
	config.hosts.emplace_back(sprt::move(host));
	if (json.hasValue("httpHosts")) {
		if (!json.isDictionary("httpHosts")) {
			return false;
		}
		for (const auto &row : json.getDict("httpHosts")) {
			if (!row.second.isArray()) {
				return false;
			}
			HostConfig virtualHost;
			virtualHost.id = row.first;
			virtualHost.database = json.getValue("hostDatabases").getString(virtualHost.id);
			virtualHost.documentRoot = json.getValue("documentRoots").getString(virtualHost.id);
			const auto &auth = json.getValue("sessions");
			if (auth.isDictionary()) {
				SessionConfig sessions;
				sessions.allowHttp = auth.getBool("allowHttp");
				if (auth.isString("prefix")) { sessions.prefix = auth.getString("prefix"); }
				if (auth.isInteger("idleMs") && auth.getInteger("idleMs") > 0) {
					sessions.idleTimeout = TimeInterval::milliseconds(uint64_t(auth.getInteger("idleMs")));
				}
				if (auth.isInteger("absoluteMs") && auth.getInteger("absoluteMs") > 0) {
					sessions.absoluteTimeout = TimeInterval::milliseconds(uint64_t(auth.getInteger("absoluteMs")));
				}
				if (auth.isInteger("cleanupMs") && auth.getInteger("cleanupMs") > 0) {
					sessions.cleanupInterval = TimeInterval::milliseconds(uint64_t(auth.getInteger("cleanupMs")));
				}
				virtualHost.sessions = sprt::move(sessions);
				addAuthFixture(virtualHost);
			}
			for (const auto &name : row.second.getArray()) {
				if (!name.isString()) {
					return false;
				}
				virtualHost.authorities.emplace_back(name.getString());
			}
			for (const auto &item : json.getValue("hostResources").getArray(virtualHost.id)) {
				if (!item.isString("path") || (!item.isString("scheme") && !item.isDictionary("schemes"))) {
					return false;
				}
				ResourceRoute route;
				route.path = item.getString("path");
				route.scheme = item.getString("scheme");
				for (const auto &mapped : item.getDict("schemes")) {
					if (!mapped.second.isString()) { return false; }
					route.schemes.emplace_back(ResourceScheme{mapped.first, mapped.second.getString()});
				}
				route.filter = item.getValue("filter");
				if (item.getBool("required")) { route.session = SessionAccess::Required; }
				route.legacyMethods = item.getBool("legacyMethods");
				if (virtualHost.sessions && route.session == SessionAccess::Ignore) {
					route.session = SessionAccess::Optional;
				}
				virtualHost.resources.emplace_back(sprt::move(route));
			}
			addHttpRoutes(virtualHost, config.execution);
			config.hosts.emplace_back(sprt::move(virtualHost));
		}
	}
	if (json.hasValue("tlsIdentities")) {
		if (!json.isArray("tlsIdentities")) {
			return false;
		}
		for (const auto &item : json.getArray("tlsIdentities")) {
			TlsIdentity identity;
			if (!item.isString("id") || !loadPem(item, "chain", identity.chain)
					|| !loadPem(item, "key", identity.key)) {
				return false;
			}
			identity.id = item.getString("id");
			config.tlsIdentities.emplace_back(sprt::move(identity));
		}
	}
	for (const auto &entry : json.getArray("endpoints")) {
		if (!entry.isDictionary() || !entry.isString("id")) {
			return false;
		}
		EndpointConfig e;
		e.id = entry.getString("id");
		e.host = "main";
		e.component = "echo";
		if (entry.hasValue("address")) {
			if (!entry.isString("address")) {
				return false;
			}
			e.address = entry.getString("address");
		}
		auto port = entry.getInteger("port");
		if (entry.hasValue("port") && (!entry.isInteger("port") || port < 0 || port > 65'535)) {
			return false;
		}
		e.port = uint16_t(port);
		auto protocol = entry.getString("protocol");
		if (protocol.empty() || protocol == "tcp") {
			e.protocol = EndpointProtocol::Tcp;
		} else if (protocol == "http" || protocol == "https" || protocol == "http3" || protocol == "quic-test") {
			e.protocol = protocol == "quic-test" ? EndpointProtocol::Datagram
					: protocol == "http3" ? EndpointProtocol::Http3
					: protocol == "http" ? EndpointProtocol::Http : EndpointProtocol::Https;
			e.advertiseHttp3Endpoint = entry.getString("advertiseHttp3Endpoint");
			e.sharePortWithHttps = entry.getString("sharePortWithHttps");
			if (protocol != "quic-test" && !entry.isArray("hosts")) {
				return false;
			}
			for (const auto &id : entry.getArray("hosts")) {
				if (!id.isString()) {
					return false;
				}
				e.httpHosts.emplace_back(id.getString());
			}
			if (e.protocol == EndpointProtocol::Https || e.protocol == EndpointProtocol::Http3
					|| protocol == "quic-test") {
				auto &tls = entry.getValue("tls");
				if (!tlsBinding(tls.getValue("default"), e.tls.fallback)
						|| (tls.hasValue("sni") && !tls.isDictionary("sni"))) {
					return false;
				}
				for (const auto &[name, value] : tls.getDict("sni")) {
					TlsName named;
					named.name = name;
					if (!tlsBinding(value, named.binding)) {
						return false;
					}
					e.tls.names.emplace_back(sprt::move(named));
				}
			}
				} else if (protocol == "datagram") {
			e.protocol = EndpointProtocol::Datagram;
		} else {
			return false;
		}
		auto delivery = entry.getString("datagramDelivery");
		if (delivery == "worker") {
			e.datagramDelivery = DatagramDelivery::Worker;
		} else if (!delivery.empty() && delivery != "inline") {
			return false;
		}
		auto datagramLimit = [&](const char *key, size_t &out) {
			if (!entry.hasValue(key)) {
				return true;
			}
			if (!entry.isInteger(key) || entry.getInteger(key) <= 0) {
				return false;
			}
			out = size_t(entry.getInteger(key));
			return true;
		};
		if (!datagramLimit("maxPayload", e.datagramMaxPayload)
				|| !datagramLimit("queuePackets", e.datagramQueuePackets)
				|| !datagramLimit("queueBytes", e.datagramQueueBytes)) {
			return false;
		}
		config.endpoints.emplace_back(sprt::move(e));
	}
	return true;
}

int main(int argc, const char **argv) {
	return perform_main(argc, argv, [&]() -> int {
		Json bad;
		bad.setString("error", "event");
		bad.setInteger(int64_t(Error::InvalidConfig), "error");
		if (argc != 3 || StringView(argv[1]) != "--config") {
			bad.setString("Usage: webserver-host --config path.json", "message");
			emit(bad);
			return 2;
		}
		auto file = sprt::fopen(argv[2], "rb");
		String input;
		if (file) {
			char buffer[4'096];
			size_t n;
			while ((n = sprt::fread(buffer, 1, sizeof(buffer), file)) != 0) {
				input.append(buffer, n);
				if (input.size() > 1'024 * 1'024) {
					break;
				}
			}
			sprt::fclose(file);
		}
		const auto json = data::read<memory::StandardInterface>(input);
		ServerConfig config;
		if (!file || input.size() > 1'024 * 1'024 || !decode(json, config)) {
			bad.setString("Invalid JSON server configuration", "message");
			emit(bad);
			return 2;
		}
		sprt::dispatch::LooperInfo info;
		info.workersCount = 0;
#if SPRT_LINUX
		info.engineMask = sprt::dispatch::QueueEngine::URing | sprt::dispatch::QueueEngine::EPoll;
#else
		info.engineMask = sprt::dispatch::QueueEngine::KQueue;
#endif
		info.engineMask &= config.ownedBackends;
#if SPRT_MACOS
		if (json.getString("backend") == "runloop") {
			info.engineMask = sprt::dispatch::QueueEngine::RunLoop;
		}
#endif
		auto loop = Looper::acquire(sprt::move(info));
		if (!loop) {
			bad.setString("Unable to acquire selected reactor", "message");
			emit(bad);
			return 2;
		}
		bool borrowed = json.getString("ingress") == "borrowed";
		Rc<Server> server;
		Rc<sprt::dispatch::PollHandle> commands;
		int exitCode = 0;
		bool stopSent = false;
		auto mode = config.execution;
		if (json.getBool("diagnostics")) {
			config.requestCompleted = [](const RequestCompletion &completion) {
				Json value;
				value.setString("request-completed", "event");
				value.setInteger(int64_t(completion.connectionId), "connectionId");
				value.setInteger(int64_t(completion.requestId), "requestId");
				value.setString(completion.endpoint, "endpoint");
				value.setInteger(int64_t(completion.protocol), "protocol");
				value.setInteger(completion.responseStatus, "responseStatus");
				value.setBool(completion.cancelled, "cancelled");
				emit(value);
			};
		}
		config.errorCallback = [&](Error error, Status status) {
			Json value;
			value.setString("error", "event");
			value.setInteger(int64_t(error), "error");
			value.setInteger(int64_t(status), "status");
			emit(value);
			exitCode = 1;
			if (commands) {
				auto old = sprt::move(commands);
				old->cancel();
			}
			server->whenDrained([&] { loop->wakeup(); });
		};
		server = Rc<Server>::create(sprt::move(config), loop, borrowed ? loop : nullptr);
		for (const auto &entry : json.getArray("endpoints")) {
			if (entry.getString("protocol") == "quic-test"
					&& QuicServerAccess::attach(*server, entry.getString("id"),
							[] { return Rc<QuicEcho>::create(); }) != Status::Ok) {
				bad.setString("Unable to configure QUIC fixture", "message");
				emit(bad);
				return 2;
			}
		}
		auto stop = [&](uint64_t timeout) {
			if (stopSent) {
				return;
			}
			stopSent = true;
			if (commands) {
				auto old = sprt::move(commands);
				old->cancel();
			}
			server->stopAsync(TimeInterval::milliseconds(timeout), [&](StopResult result) {
				if (!result.drained) {
					Json value;
					value.setString("timeout", "event");
					value.setBool(false, "drained");
					emit(value);
				}
			});
			server->whenDrained([&] {
				Json value;
				value.setString("stopped", "event");
				value.setBool(true, "drained");
				value.setValue(runtimeStats(*server), "stats");
				emit(value);
				loop->wakeup();
			});
		};
		String lines;
		server->startAsync([&](StartResult result) {
			if (result.status != sprt::Status::Ok) {
				Json value;
				value.setString("error", "event");
				value.setInteger(int64_t(result.error), "error");
				value.setString(result.message, "message");
				value.setString(result.endpoint, "endpoint");
				emit(value);
				exitCode = 1;
				server->whenDrained([&] { loop->wakeup(); });
				return;
			}
			Json value;
			value.setString("ready", "event");
			value.setBool(borrowed, "borrowed");
			value.setInteger(int64_t(mode), "execution");
			value.setInteger(int64_t(result.capabilities.backend), "backend");
			value.setBool(result.capabilities.tcp, "tcp");
			value.setBool(result.capabilities.http, "http");
			value.setBool(result.capabilities.tls, "tls");
			value.setBool(result.capabilities.compression, "compression");
			value.setBool(result.capabilities.http3, "http3");
			value.setBool(result.capabilities.datagram, "datagram");
			value.setBool(result.capabilities.connectionWorker, "connectionWorker");
			value.setBool(result.capabilities.logicWorker, "logicWorker");
			Json endpoints(Json::Type::ARRAY);
			for (const auto &endpoint : result.endpoints) {
				Json e;
				e.setString(endpoint.id, "id");
				e.setString(endpoint.address, "address");
				e.setInteger(endpoint.port, "port");
				bool udp = endpoint.protocol == EndpointProtocol::Datagram;
				e.setString(endpoint.protocol == EndpointProtocol::Http3 ? "http3" : udp ? "datagram" : (endpoint.protocol == EndpointProtocol::Http ? "http"
						: (endpoint.protocol == EndpointProtocol::Https ? "https" : "tcp")),
						"protocol");
				if (udp || endpoint.protocol == EndpointProtocol::Http3) {
					e.setBool(endpoint.datagram.packetInfo, "packetInfo");
					e.setBool(endpoint.datagram.ecnReceive, "ecnReceive");
					e.setBool(endpoint.datagram.ecnSend, "ecnSend");
				}
				endpoints.addValue(sprt::move(e));
			}
			value.setValue(sprt::move(endpoints), "endpoints");
			emit(value);
			commands = loop->listenPollableHandle(0, sprt::dispatch::PollFlags::In,
					[&](sprt::dispatch::NativeHandle, sprt::dispatch::PollFlags) {
				char buffer[1'024];
				auto n = ::__sprt_read(0, buffer, sizeof(buffer));
				if (n <= 0) {
					stop(1'000);
					return sprt::Status::Done;
				}
				lines.append(buffer, size_t(n));
				if (lines.size() > 4'096) {
					stop(0);
					return sprt::Status::Done;
				}
				size_t end;
				while ((end = lines.find('\n')) != String::npos) {
					const auto command =
							data::read<memory::StandardInterface>(StringView(lines.data(), end));
					lines.erase(0, end + 1);
					if (command.getString("command") == "ping") {
						Json pong;
						pong.setString("pong", "event");
						emit(pong);
					} else if (command.getString("command") == "stats") {
						Json value;
						value.setString("stats", "event");
						value.setValue(runtimeStats(*server), "stats");
						emit(value);
					} else if (command.getString("command") == "stop") {
						auto timeout = command.getInteger("timeoutMs", 1'000);
						stop(timeout < 0 ? 0 : uint64_t(timeout));
						return sprt::Status::Done;
					} else {
						Json error;
						error.setString("command-error", "event");
						emit(error);
					}
				}
				return sprt::Status::Ok;
			});
			if (!commands) {
				exitCode = 1;
				stop(0);
			}
		});
		loop->run();
		return exitCode;
	});
}
