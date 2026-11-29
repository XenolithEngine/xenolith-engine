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
#include <nghttp3/nghttp3.h>
#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_ossl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "SPString.h"
#include "SPUrl.h"
#include "SPData.h"
#include "SPDbUser.h"
#include "SPBitmap.h"
#include <openssl/rand.h>
#include <openssl/sha.h>
#include "sqlite/SPSqliteHandle.h"
#include <sqlite3.h>
#include <sprt/c/__sprt_stdlib.h>
#include <sprt/c/sys/__sprt_stat.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <openssl/pem.h>
#include <openssl/err.h>
#include <brotli/encode.h>
#include <brotli/decode.h>
#include <zlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <dirent.h>
#include <errno.h>
#include <sprt/cxx/cstdlib>
#include <sprt/runtime/dispatch/thread.h>
#include <sprt/runtime/platform.h>
#include <sprt/cxx/mutex>
#include <sprt/cxx/cmath>
#include <sprt/cxx/list>
#include <sprt/cxx/condition_variable>

#include "SPWebResource.cc"
#include "SPWebResourceResolver.cc"

namespace STAPPLER_VERSIONIZED stappler::webserver {

namespace {

thread_local const ScopedContext *s_context = nullptr;

class NetworkThread final : public sprt::dispatch::Thread {
public:
	bool init(Function<void(Looper *)> &&ready, Function<void(Status)> &&broken,
			Function<void()> &&dispose, sprt::dispatch::QueueEngine backends) {
		_ready = sprt::move(ready);
		_broken = sprt::move(broken);
		_dispose = sprt::move(dispose);
		_backends = backends;
		return true;
	}
	void activate() {
		sprt::unique_lock lock(_mutex);
		_activated = true;
		_condition.notify_all();
	}
	void disposeAfterFailure() {
		sprt::unique_lock lock(_mutex);
		_canDispose = true;
		_condition.notify_all();
	}
	void expectExit() { _expectedExit.store(true); }
	bool worker() override {
		sprt::dispatch::LooperInfo info;
		info.name = "WebserverIngress";
		info.workersCount = 0;
#if SPRT_LINUX
		info.engineMask = sprt::dispatch::QueueEngine::URing | sprt::dispatch::QueueEngine::EPoll;
#else
		info.engineMask = sprt::dispatch::QueueEngine::KQueue;
#endif
		info.engineMask &= _backends;
		auto loop = Looper::acquire(sprt::move(info));
		_ready(loop);
		_ready = nullptr;
		if (loop) {
			{
				sprt::unique_lock lock(_mutex);
				_condition.wait(lock, [&] { return _activated; });
			}
			auto status = loop->run();
			if (!_expectedExit.load()) {
				_broken(status);
				{
					sprt::unique_lock lock(_mutex);
					_condition.wait(lock, [&] { return _canDispose; });
				}
				_dispose();
			}
		}
		_broken = nullptr;
		_dispose = nullptr;
		return false;
	}

private:
	sprt::dispatch::QueueEngine _backends;
	Function<void(Looper *)> _ready;
	Function<void(Status)> _broken;
	Function<void()> _dispose;
	sprt::mutex _mutex;
	sprt::condition_variable _condition;
	sprt::atomic<bool> _expectedExit = false;
	bool _activated = false;
	bool _canDispose = false;
};

class JoinThread final : public sprt::dispatch::Thread {
public:
	bool init(Rc<NetworkThread> thread, Function<void()> &&cb) {
		_network = sprt::move(thread);
		_done = sprt::move(cb);
		return true;
	}
	void launched(bool value) {
		sprt::unique_lock lock(_mutex);
		_started = value;
		_decided = true;
		_condition.notify_all();
	}
	bool worker() override {
		{
			sprt::unique_lock lock(_mutex);
			_condition.wait(lock, [&] { return _decided; });
		}
		if (_started) {
			_network->waitStopped();
		}
		_network = nullptr;
		_done();
		_done = nullptr;
		return false;
	}

private:
	Rc<NetworkThread> _network;
	Function<void()> _done;
	sprt::mutex _mutex;
	sprt::condition_variable _condition;
	bool _decided = false;
	bool _started = false;
};

uint64_t nowMicros() { return sprt::platform::clock(sprt::platform::ClockType::Monotonic); }

StartResult failure(Error error, StringView message, StringView endpoint = StringView()) {
	StartResult ret;
	ret.error = error;
	ret.message.assign(message.data(), message.size());
	ret.endpoint.assign(endpoint.data(), endpoint.size());
	switch (error) {
	case Error::InvalidConfig: ret.status = Status::ErrorInvalidArguemnt; break;
	case Error::Cancelled: ret.status = Status::ErrorCancelled; break;
	case Error::BindFailed: ret.status = Status::ErrorBusy; break;
	case Error::DatabaseFailed:
	case Error::IoError: ret.status = Status::ErrorUnknown; break;
	default: ret.status = Status::ErrorNotSupported; break;
	}
	return ret;
}

} // namespace

struct WorkerActor final : Ref {
	sprt::mutex mutex;
	Looper *loop = nullptr; // protected against thread exit by mutex
	sprt::thread::id threadId;
	bool signalled = false;
	sprt::__malloc_list<Function<void()>> queue;
	Vector<Rc<TcpConnection>> clients; // owner only
	mem_std::Map<const void *, Function<void()>> quicShutdown;
	mem_std::Map<const void *, Function<void()>> http3Writable;

	void closeQuic() {
		auto pending = sprt::move(quicShutdown);
		for (auto &entry : pending) { entry.second(); }
	}
	size_t writableWaiters = 0;
	sprt::atomic<bool> writablePending = false;
	Rc<NetworkThread> thread;
	Rc<JoinThread> reaper;

	void attach(Looper *target) {
		sprt::unique_lock lock(mutex);
		loop = target;
		threadId = sprt::dispatch::Thread::getCurrentThreadId();
	}
	bool post(Function<void()> &&fn) {
		sprt::unique_lock lock(mutex);
		if (!loop) {
			return false;
		}
		queue.emplace_back(sprt::move(fn));
		if (!signalled) {
			signalled = true;
			if (loop->performOnThread([this] { run(); }, this, false) != Status::Ok) {
				signalled = false;
				auto rejected = sprt::move(queue.back());
				queue.pop_back();
				lock.unlock();
				return false;
			}
		}
		return true;
	}
	void run() {
		for (size_t i = 0; i < 32; ++i) {
			Function<void()> fn;
			{
				sprt::unique_lock lock(mutex);
				if (queue.empty()) {
					signalled = false;
					return;
				}
				fn = sprt::move(queue.front());
				queue.pop_front();
			}
			fn();
		}
		sprt::unique_lock lock(mutex);
		if (!loop || queue.empty()) {
			signalled = false;
			return;
		}
		auto timer = loop->schedule(TimeInterval::milliseconds(1),
				[this](sprt::dispatch::Handle *, bool ok) {
			if (ok) {
				run();
			}
		}, this);
		if (!timer && loop->performOnThread([this] { run(); }, this, false) != Status::Ok) {
			signalled = false;
		}
	}
	void close() {
		sprt::__malloc_list<Function<void()>> discarded;
		{
			sprt::unique_lock lock(mutex);
			loop = nullptr;
			queue.swap(discarded);
			signalled = false;
		}
	}
};

struct WorkCredit final : Ref {
	Rc<OperationLease> lease;
	Function<void()> release;
	~WorkCredit() override {
		if (release) {
			release();
		}
	}
};

struct Handoff final : Ref {
	// Close an unadopted descriptor before releasing its server admission.
	Rc<WorkCredit> admission;
	sprt::dispatch::AcceptedSocket socket;
	sprt::atomic<size_t> *counter = nullptr;
	void delivered() {
		if (auto c = sprt::exchange(counter, nullptr)) {
			--*c;
		}
	}
	~Handoff() override {
		socket = sprt::dispatch::AcceptedSocket();
		delivered();
	}
};

#include "SPWebHttpParse.cc"
#include "SPWebTls.cc"
#include "SPWebHttpCodec.cc"
#include "SPWebSessions.cc"
#include "SPWebFileStore.cc"
#include "SPWebDatabase.cc"

struct QuicEndpoint;

struct ServerData {
	struct Component {
		Rc<Host> host;
		String id;
		Rc<HostComponent> object;
	};
	struct Listener : Ref {
		bool init(ServerData *d, size_t i) {
			data = d;
			index = i;
			return true;
		}
		ServerData *data = nullptr;
		size_t index = 0;
		Rc<sprt::dispatch::Handle> handle;
		Rc<DatagramEndpoint> datagram;
		Rc<QuicEndpoint> quic;
		Status status = Status::Pending;
		void completed(Status);
		bool terminal = false;
		bool armed = false;
		WorkerActor *worker = nullptr;
		Rc<CancellationToken> cancellation;
		using Destination = sprt::dispatch::DatagramDestination;
		struct Output {
			Bytes bytes;
			Destination destination;
			Rc<WorkCredit> credit;
		};
		sprt::__malloc_list<Output> output;
		bool waitingOutput = false;
	};

	Server *owner;
	ServerConfig config;
	Rc<Looper> control;
	Rc<Looper> ingress;
	bool borrowed;
	sprt::atomic<ServerState> state = ServerState::Created;
	sprt::atomic<bool> ingressFault = false;
	sprt::mutex commands;
	size_t leases = 0;
	Rc<Server> keepAlive;
	Function<void(StartResult)> started;
	Vector<Function<void(StopResult)>> stopped;
	Vector<Function<void()>> drained;
	Rc<NetworkThread> network;
	Rc<JoinThread> joiner;
	Rc<sprt::dispatch::Handle> deadlineTimer;
	uint64_t deadline = ~uint64_t(0);
	bool stopAccepted = false;
	bool stopRequested = false;
	bool expired = false;
	bool ingressReady = false;
	bool networkEmpty = false;
	bool joining = false;
	bool joined = false;
	bool emergency = false;
	bool faultSent = false;
	Status terminalStatus = Status::Ok;
	bool failed = false;
	size_t cancelled = 0;
	StartResult startResult;

	// Only ingress accesses the fields below.
	Vector<Component> components;
	Vector<Rc<Host>> hosts;
	Vector<Vector<HttpHostBinding>> httpBindings;
	Vector<TlsHosts> tlsBindings;
	mem_std::Map<String, QuicServerAccess::Factory> quicFactories;
	Vector<TlsHosts> quicBindings;
	sprt::atomic<size_t> handshakes = 0;
	sprt::atomic<size_t> codecBytes = 0;
	sprt::atomic<size_t> httpBuffered = 0;
	Vector<Rc<Listener>> listeners;
	Rc<WorkerActor> ingressActor = Rc<WorkerActor>::alloc();
	Vector<Rc<WorkerActor>> connectionActors;
	Vector<Rc<WorkerActor>> logicActors;
	Vector<Rc<WorkerActor>> databaseActors;
	Vector<Rc<WorkerActor>> fileActors;
	Vector<Rc<DatabaseStore>> databases;
	Vector<size_t> hostDatabases;
	size_t databaseJobs = 0, databaseBytes = 0;
	size_t workersPending = 0;
	size_t ownedRemaining = 0;
	size_t borrowedRemaining = 0;
	bool stoppingWorkers = false;
	bool workerStartFailed = false;
	size_t nextWorker = 0;
	size_t nextLogic = 0;
	sprt::atomic<size_t> sessions = 0;
	sprt::atomic<size_t> requests = 0;
	sprt::atomic<size_t> handoffs = 0;
	sprt::atomic<size_t> reserved = 0;
	sprt::atomic<bool> forceStop = false;
	sprt::atomic<size_t> rejectedHandoffs = 0;
	sprt::atomic<size_t> rejectedLogic = 0;
	sprt::atomic<size_t> droppedDatagrams = 0;
	sprt::atomic<size_t> cancelledJobs = 0;
	sprt::mutex workMutex;
	Vector<Rc<CancellationToken>> activeTokens;
	Vector<Rc<CancellationToken>> udpTokens;
	size_t logicCount = 0, logicBytes = 0;
	size_t udpInCount = 0, udpInBytes = 0;
	size_t udpOutCount = 0, udpOutBytes = 0;
	sprt::atomic<bool> quicWritablePending = false;
	uint64_t nextClient = 1;
	Vector<size_t> sharedPorts;
	Vector<size_t> advertisedHttp3;
	Vector<uint16_t> endpointPorts;
	Rc<ClientContext> makeQuicClient(size_t, uint64_t, const sprt::dispatch::SocketAddress &,
			WorkerActor &);
	bool stoppingNetwork = false;
	bool emptySent = false;

	ServerData(Server *s, ServerConfig &&cfg, Looper *c, Looper *i)
	: owner(s), config(sprt::move(cfg)), control(c), ingress(i), borrowed(i != nullptr) { }

	template <typename F>
	void postControl(F &&fn) {
		control->performOnThread(sprt::forward<F>(fn), owner, false);
	}
	template <typename F>
	void postIngress(F &&fn) {
		ingress->performOnThread(sprt::forward<F>(fn), owner, false);
	}

	StartResult validate();
	void start();
	void startIngress();
	void launchWorker(WorkerActor &, Looper *);
	void workerReady(WorkerActor &, bool);
	void stopWorkers();
	void prepareDatabases();
	void databaseReady(StartResult);
	Rc<WorkCredit> admission();
	Rc<WorkCredit> credit(size_t &, size_t &, size_t, size_t, size_t, OperationLease * = nullptr);
	void dispatchToken(size_t, sprt::dispatch::AcceptedSocket &&);
	void acceptOn(WorkerActor &, size_t, Rc<sprt::dispatch::StreamHandle> &&, Rc<WorkCredit>,
			sprt::thread::id, uint64_t);
	void forceWorkers();
	void flushUdp(Listener &);
	void notifyQuicWritable();
	void bootstrap(Looper *);
	void open();
	void startupComplete(StartResult);
	void accept(size_t, Rc<sprt::dispatch::StreamHandle> &&);
	void closed(TcpConnection *, Status);
	void packet(Listener &, const sprt::dispatch::DatagramPacket &);
	void scheduleWritable(WorkerActor &);
	void scheduleAllWritable();
	void stop(TimeInterval, Function<void(StopResult)> &&);
	void stopNetwork(bool force);
	void checkNetwork();
	void tryDrain();
	void disposeNetwork();
	void finish();
	void timeout();
	void completeTimeout();
	void transportFailed(Status);
};

#include "SPWebQuic.cc"
#include "SPWebResourceHandler.cc"
#include "SPWebHttp.cc"
#include "SPWebHttp3.cc"

StartResult ServerData::validate() {
#if !(SPRT_LINUX || (SPRT_APPLE && !SPRT_IOS))
	return failure(Error::UnsupportedPlatform, "Only Linux and macOS are supported");
#endif
	using Engine = sprt::dispatch::QueueEngine;
#if SPRT_LINUX
	constexpr auto supported = Engine::EPoll | Engine::URing;
#else
	constexpr auto supported = Engine::KQueue;
#endif
	if ((config.ownedBackends & supported) == Engine::None) {
		return failure(Error::UnsupportedBackend, "No supported reactor was selected");
	}
	bool needLogic = config.execution == ExecutionMode::LogicWorker;
	for (const auto &endpoint : config.endpoints) {
		needLogic |= endpoint.protocol == EndpointProtocol::Datagram
				&& endpoint.datagramDelivery == DatagramDelivery::Worker;
	}
	Vector<Looper *> distinct;
	for (auto group : {&config.connectionWorkers, &config.logicWorkers}) {
		if ((group->ownedCount && !group->borrowed.empty()) || group->ownedCount > 64
				|| group->borrowed.size() > 64) {
			return failure(Error::InvalidConfig, "Invalid worker group");
		}
		for (auto &loop : group->borrowed) {
			if (!loop || loop == control || loop == ingress) {
				return failure(Error::InvalidConfig, "Workers must use distinct Loopers");
			}
			for (auto other : distinct) {
				if (other == loop.get()) {
					return failure(Error::InvalidConfig, "Duplicate worker Looper");
				}
			}
			distinct.emplace_back(loop.get());
		}
	}
	if ((config.execution == ExecutionMode::ConnectionWorker && !config.connectionWorkers.ownedCount
				&& config.connectionWorkers.borrowed.empty())
			|| (needLogic && !config.logicWorkers.ownedCount
					&& config.logicWorkers.borrowed.empty())
			|| !config.maxPendingHandoffs || !config.maxLogicJobs || !config.maxLogicBytes
			|| !config.maxDatagramPackets || !config.maxDatagramBytes) {
		return failure(Error::InvalidConfig,
				"Required workers and positive queue limits are missing");
	}
	if (config.endpoints.empty() || config.hosts.empty() || !config.maxConnections
			|| !config.connectionOutputLimit || !config.serverOutputLimit) {
		return failure(Error::InvalidConfig, "Endpoints, hosts and positive limits are required");
	}
	for (size_t i = 0; i < config.hosts.size(); ++i) {
		auto &h = config.hosts[i];
		for (auto &resource : h.resources) {
			String path;
			if (h.database.empty() || resource.scheme.empty() == resource.schemes.empty()
					|| resource.scheme.starts_with("__") || (!resource.schemes.empty() && resource.legacyMethods)
					|| !httpPath(resource.path, path) || path.empty() || path.front() != '/'
					|| (path.size() > 1 && path.back() == '/')
					|| (resource.legacyMethods && resource.session == SessionAccess::Ignore)) {
				return failure(Error::InvalidConfig, "Invalid resource route");
			}
			resource.path = sprt::move(path);
			RouteConfig route;
			route.path = resource.path;
			route.prefix = true;
			route.methods = resource.schemes.empty()
					? Vector<String>{"GET", "HEAD", "POST", "PUT", "PATCH", "DELETE"}
					: Vector<String>{"GET", "HEAD"};
			route.session = resource.session;
			route.roles = resource.roles;
			route.resourceLegacyMethods = resource.legacyMethods;
			route.resourceRoute = true;
			route.factory = [resource] { return Rc<ResourceHandler>::create(resource); };
			h.routes.emplace_back(sprt::move(route));
		}
		if (h.sessions) {
			auto &auth = *h.sessions;
			String path;
			constexpr auto maxAge = uint64_t(365) * 24 * 3600 * 1'000'000;
			if (h.database.empty() || !StringView(auth.prefix).starts_with('/')
					|| auth.prefix.back() == '/' || !httpPath(auth.prefix, path)
					|| !auth.idleTimeout.toMicros() || !auth.absoluteTimeout.toMicros()
					|| !auth.cleanupInterval.toMicros() || auth.absoluteTimeout.toMicros() > maxAge
					|| auth.idleTimeout > auth.absoluteTimeout) {
				return failure(Error::InvalidConfig, "Invalid session configuration");
			}
			auth.prefix = sprt::move(path);
			for (StringView suffix : {"/login", "/session", "/touch", "/logout"}) {
				auto reserved = mem_std::toString(auth.prefix, suffix);
				for (auto &route : h.routes) {
					String normalized;
					if (httpPath(route.path, normalized) && normalized == reserved) {
						return failure(Error::InvalidConfig, "Session route conflict");
					}
				}
			}
		}
		for (const auto &route : h.routes) {
			if ((!h.sessions && route.session != SessionAccess::Ignore)
					|| (route.session == SessionAccess::Ignore && (route.basic || !route.roles.empty()))) {
				return failure(Error::InvalidConfig, "Invalid route authentication");
			}
			for (auto role : route.roles) {
				if (uint32_t(role) < uint32_t(db::AccessRoleId::Authorized)
						|| uint32_t(role) > uint32_t(db::AccessRoleId::Admin)) {
					return failure(Error::InvalidConfig, "Invalid route role");
				}
			}
		}
		if (h.id.empty() || (h.components.empty() && h.authorities.empty())
				|| !httpValidateRoutes(h)) {
			return failure(Error::InvalidConfig, "Invalid host or route configuration");
		}
		for (size_t j = 0; j < i; ++j) {
			if (config.hosts[j].id == h.id) {
				return failure(Error::InvalidConfig, "Duplicate host");
			}
		}
		for (size_t j = 0; j < h.components.size(); ++j) {
			auto &c = h.components[j];
			if (c.id.empty() || !c.factory) {
				return failure(Error::InvalidConfig, "Invalid component");
			}
			for (size_t k = 0; k < j; ++k) {
				if (h.components[k].id == c.id) {
					return failure(Error::InvalidConfig, "Duplicate component");
				}
			}
		}
	}
	const auto &dbLimits = config.databaseLimits;
	if (!dbLimits.jobs || !dbLimits.bytes || !dbLimits.queueTimeout.toMicros()
			|| !dbLimits.executionTimeout.toMicros()) {
		return failure(Error::InvalidConfig, "Invalid database limits");
	}
	for (size_t i = 0; i < config.databases.size(); ++i) {
		auto &db = config.databases[i];
		if (db.id.empty() || !StringView(db.path).starts_with('/') || db.path.back() == '/'
				|| db.path.find(char(0)) != String::npos) {
			return failure(Error::InvalidConfig, "Database needs an ID and absolute file path");
		}
		// Resolve existing paths and existing parent directories before comparing IDs.
		auto path = ::__sprt_realpath(db.path.c_str(), nullptr);
		if (path) {
			db.path = path;
			::free(path);
		} else {
			auto slash = db.path.rfind('/');
			auto parent = slash ? db.path.substr(0, slash) : String("/");
			if (auto canonical = ::__sprt_realpath(parent.c_str(), nullptr)) {
				db.path = mem_std::toString(canonical, slash ? "/" : "", db.path.substr(slash + 1));
				::free(canonical);
			}
		}
		struct __SPRT_STAT_NAME file{};
		bool exists = ::__sprt_stat(db.path.c_str(), &file) == 0;
		for (size_t j = 0; j < i; ++j) {
			struct __SPRT_STAT_NAME previous{};
			bool alias = exists && ::__sprt_stat(config.databases[j].path.c_str(), &previous) == 0
					&& previous.st_dev == file.st_dev && previous.st_ino == file.st_ino;
			if (alias || db.id == config.databases[j].id || db.path == config.databases[j].path) {
				return failure(Error::InvalidConfig, "Duplicate database ID or file");
			}
		}
		for (size_t j = 0; j < db.migrations.size(); ++j) {
			if (db.migrations[j].version != j + 1 || db.migrations[j].sql.empty()
					|| db.migrations[j].sql.find(char(0)) != String::npos) {
				return failure(Error::InvalidConfig, "Invalid database migration sequence");
			}
		}
	}
	for (auto &host : config.hosts) {
		size_t index = SIZE_MAX;
		if (!host.database.empty()) {
			for (size_t i = 0; i < config.databases.size(); ++i) {
				if (host.database == config.databases[i].id) { index = i; break; }
			}
			if (index == SIZE_MAX) { return failure(Error::InvalidConfig, "Unknown host database"); }
			if (host.documentRoot.empty()) {
				auto &path = config.databases[index].path;
				auto separator = path.rfind('/');
				host.documentRoot = path.substr(0, separator ? separator : 1);
			}
		}
		if (!host.documentRoot.empty() && !StringView(host.documentRoot).starts_with('/')) {
			return failure(Error::InvalidConfig, "Document root must be absolute");
		}
		hostDatabases.emplace_back(index);
	}
	const auto &http = config.http;
	if (!http.target || !http.headers || !http.wireBody || !http.body || !http.bufferedBody
			|| !http.serverBufferedBody || !http.expansionRatio || !http.codecMemory
			|| !config.maxHandshakes || !config.handshakeTimeout.toMicros()
			|| !http.headersTimeout.toMicros()
			|| !http.progressTimeout.toMicros()) {
		return failure(Error::InvalidConfig, "Invalid HTTP limits");
	}
	httpBindings.resize(config.endpoints.size());
	sharedPorts.resize(config.endpoints.size(), SIZE_MAX);
	advertisedHttp3.resize(config.endpoints.size(), SIZE_MAX);
	endpointPorts.resize(config.endpoints.size());
	if (!config.http3.requestStreams || config.http3.requestStreams > 1024
			|| config.http3.qpackCapacity > 4 * 1024 || config.http3.qpackBlockedStreams > 8) {
		return failure(Error::InvalidConfig, "Invalid HTTP/3 limits");
	}
	tlsBindings.resize(config.endpoints.size());
	Vector<Rc<TlsContext>> identities;
	quicBindings.resize(config.endpoints.size());
	for (const auto &identity : config.tlsIdentities) {
		for (size_t i = 0; i < identities.size(); ++i) {
			if (config.tlsIdentities[i].id == identity.id) {
				return failure(Error::InvalidConfig, "Duplicate TLS identity ID");
			}
		}
		if (identity.id.empty()) {
			return failure(Error::InvalidConfig, "Missing TLS identity ID");
		}
		auto context = Rc<TlsContext>::create(identity);
		if (!context) {
			return failure(Error::TlsIdentityInvalid, "Invalid certificate or key");
		}
		SSL_CTX_set_tlsext_servername_callback(context->value, HttpTransport::selectSni);
		SSL_CTX_set_alpn_select_cb(context->value, tlsSelectAlpn, nullptr);
		identities.emplace_back(sprt::move(context));
	}
	for (size_t i = 0; i < config.endpoints.size(); ++i) {
		auto &e = config.endpoints[i];
		auto linked = [&](StringView id, EndpointProtocol protocol) {
			for (size_t j = 0; j < config.endpoints.size(); ++j) {
				const auto &target = config.endpoints[j];
				if (target.id == id && target.protocol == protocol && target.address == e.address) {
					return j;
				}
			}
			return SIZE_MAX;
		};
		if (!e.advertiseHttp3Endpoint.empty()) {
			advertisedHttp3[i] = linked(e.advertiseHttp3Endpoint, EndpointProtocol::Http3);
			if (e.protocol != EndpointProtocol::Https || advertisedHttp3[i] == SIZE_MAX) {
				return failure(Error::InvalidConfig, "Invalid advertised HTTP/3 endpoint", e.id);
			}
		}
		if (!e.sharePortWithHttps.empty()) {
			sharedPorts[i] = linked(e.sharePortWithHttps, EndpointProtocol::Https);
			if (e.protocol != EndpointProtocol::Http3 || sharedPorts[i] == SIZE_MAX || e.port) {
				return failure(Error::InvalidConfig, "Invalid shared HTTPS port", e.id);
			}
		}
		if (e.id.empty() || e.address.empty()
				|| (e.protocol != EndpointProtocol::Datagram && !e.backlog)
				|| (e.protocol == EndpointProtocol::Datagram
						&& (!e.datagramMaxPayload || e.datagramMaxPayload > 65'527
								|| !e.datagramQueuePackets || !e.datagramQueueBytes))) {
			return failure(Error::InvalidConfig, "Invalid endpoint", e.id);
		}
		for (size_t j = 0; j < i; ++j) {
			if (config.endpoints[j].id == e.id) {
				return failure(Error::InvalidConfig, "Duplicate endpoint", e.id);
			}
		}
		bool found = false;
		for (auto &h : config.hosts) {
			if (h.id == e.host) {
				for (auto &c : h.components) {
					if (c.id == e.component) {
						found = true;
					}
				}
			}
		}
		if (e.protocol == EndpointProtocol::Http || e.protocol == EndpointProtocol::Https) {
			if (!httpBindHosts(config, e, httpBindings[i])) {
				return failure(Error::InvalidConfig, "Invalid or overlapping HTTP hosts", e.id);
			}
			if (e.protocol == EndpointProtocol::Https) {
				auto addBinding = [&](String name, const TlsBinding &binding) {
					for (const auto &old : tlsBindings[i]) {
						if (old.name == name) {
							return false;
						}
					}
					for (const auto &host : httpBindings[i]) {
						if (config.hosts[host.host].id != binding.host) {
							continue;
						}
						for (size_t j = 0; j < identities.size(); ++j) {
							if (config.tlsIdentities[j].id == binding.identity) {
								tlsBindings[i].emplace_back(
										TlsHost{sprt::move(name), host.host, identities[j]});
								return true;
							}
						}
					}
					return false;
				};
				if (!addBinding({}, e.tls.fallback)) {
					return failure(Error::InvalidConfig, "Invalid default TLS binding", e.id);
				}
				for (const auto &entry : e.tls.names) {
					String name;
					if (!tlsName(entry.name, name)
							|| !addBinding(sprt::move(name), entry.binding)) {
						return failure(Error::InvalidConfig, "Invalid or duplicate SNI binding",
								e.id);
					}
				}
			}
		} else if (e.protocol == EndpointProtocol::Http3 || quicFactories.find(e.id) != quicFactories.end()) {
			if (e.protocol == EndpointProtocol::Http3 && !httpBindHosts(config, e, httpBindings[i])) {
				return failure(Error::InvalidConfig, "Invalid HTTP/3 hosts", e.id);
			}
			if (e.datagramDelivery != DatagramDelivery::Inline || e.datagramMaxPayload < 1200
					|| e.datagramQueueBytes < 1200 || config.maxDatagramBytes < 1200) {
				return failure(Error::InvalidConfig, "Invalid QUIC UDP limits", e.id);
			}
			if (const auto error = setupQuicTls(*this, i); error != Error::None) {
				return failure(error, "Invalid QUIC TLS bindings or unavailable SDK", e.id);
			}
		} else if (!found) {
			return failure(Error::InvalidConfig, "Unknown host/component", e.id);
		}
		sprt::dispatch::SocketAddress addr;
		addr.family = e.address.find(':') == String::npos
				? sprt::dispatch::SocketAddress::Family::IPv4
				: sprt::dispatch::SocketAddress::Family::IPv6;
		addr.host = e.address;
		addr.port = e.port;
		// Parse the serialized form to reject malformed numeric addresses before opening anything.
		auto text = addr.description();
		auto parsed = sprt::dispatch::SocketAddress::parse(text);
		if (!parsed.isValid()) {
			return failure(Error::InvalidConfig, "Invalid numeric address", e.id);
		}
	}
	if (borrowed && !ingress->getQueue()->supportsNativeSocketReadiness()) {
		return failure(Error::UnsupportedBackend, "A native socket reactor is required");
	}
	return StartResult();
}

void ServerData::start() {
	auto result = validate();
	if (result.error != Error::None) {
		startResult = sprt::move(result);
		failed = true;
		networkEmpty = true;
		joined = true;
		tryDrain();
		return;
	}
	auto prepare = [&](const WorkerConfig &cfg, Vector<Rc<WorkerActor>> &actors) {
		for (size_t i = 0; i < cfg.ownedCount + cfg.borrowed.size(); ++i) {
			actors.emplace_back(Rc<WorkerActor>::alloc());
		}
	};
	prepare(config.connectionWorkers, connectionActors);
	prepare(config.logicWorkers, logicActors);
	if (!config.databases.empty()) { databaseActors.emplace_back(Rc<WorkerActor>::alloc()); }
	for (const auto &db : config.databases) {
		if (db.storage) {
			fileActors.emplace_back(Rc<WorkerActor>::alloc());
			break;
		}
	}
	workersPending = connectionActors.size() + logicActors.size() + databaseActors.size()
			+ fileActors.size();
	if (!workersPending) {
		startIngress();
		return;
	}
	auto launch = [&](const WorkerConfig &cfg, Vector<Rc<WorkerActor>> &actors) {
		for (size_t i = 0; i < actors.size(); ++i) {
			launchWorker(*actors[i], cfg.borrowed.empty() ? nullptr : cfg.borrowed[i].get());
		}
	};
	launch(config.connectionWorkers, connectionActors);
	launch(config.logicWorkers, logicActors);
	if (!databaseActors.empty()) { launchWorker(*databaseActors.front(), nullptr); }
	if (!fileActors.empty()) { launchWorker(*fileActors.front(), nullptr); }
}

void ServerData::launchWorker(WorkerActor &actor, Looper *borrowedLoop) {
	if (borrowedLoop) {
		auto status = borrowedLoop->performOnThread([this, &actor, borrowedLoop] {
			actor.attach(borrowedLoop);
			bool ok = borrowedLoop->getQueue()->supportsNativeSocketReadiness();
			postControl([this, &actor, ok] { workerReady(actor, ok); });
		}, owner, false);
		if (status != Status::Ok) {
			postControl([this, &actor] { workerReady(actor, false); });
		}
		return;
	}
	actor.thread = Rc<NetworkThread>::create([this, &actor](Looper *loop) {
		if (loop) {
			actor.attach(loop);
		}
		postControl([this, &actor, ok = loop != nullptr] { workerReady(actor, ok); });
	}, [this, &actor](Status status) {
		actor.close();
		actor.closeQuic();
		if (!databaseActors.empty() && databaseActors.front().get() == &actor) { databases.clear(); }
		auto clients = actor.clients;
		for (auto &client : clients) { client->cancel(); }
		postControl([this, status] { transportFailed(status); });
		actor.thread->disposeAfterFailure();
	}, [] {}, config.ownedBackends);
	actor.reaper = Rc<JoinThread>::create(actor.thread, [this] {
		postControl([this] {
			--ownedRemaining;
			if (stoppingWorkers) {
				finish();
			}
		});
	});
	if (!actor.reaper->run(sprt::dispatch::ThreadFlags::None)) {
		actor.reaper = nullptr;
		actor.thread = nullptr;
		postControl([this, &actor] { workerReady(actor, false); });
		return;
	}
	++ownedRemaining;
	auto launched = actor.thread->run();
	actor.reaper->launched(launched);
	if (!launched) {
		postControl([this, &actor] { workerReady(actor, false); });
	}
}

void ServerData::workerReady(WorkerActor &actor, bool ok) {
	if (ok && actor.thread) {
		actor.thread->activate();
	}
	workerStartFailed |= !ok;
	if (--workersPending != 0) {
		return;
	}
	if (workerStartFailed || state.load() == ServerState::Draining) {
		startResult = workerStartFailed
				? failure(Error::UnsupportedBackend, "Worker startup failed")
				: failure(Error::Cancelled, "Start cancelled");
		failed = true;
		networkEmpty = true;
		joined = true;
		tryDrain();
	} else if (databaseActors.empty()) {
		startIngress();
	} else {
		prepareDatabases();
	}
}

static bool resourceUsesFiles(const db::Scheme &scheme, Vector<const db::Scheme *> &visited) {
	if (sprt::find(visited.begin(), visited.end(), &scheme) != visited.end()) { return false; }
	visited.emplace_back(&scheme);
	for (const auto &entry : scheme.getFields()) {
		auto &field = entry.second;
		if (field.hasFlag(db::Flags::Protected)) { continue; }
		if (field.isFile()) { return true; }
		if (auto foreign = field.getForeignScheme(); foreign && resourceUsesFiles(*foreign, visited)) {
			return true;
		}
	}
	return false;
}

void ServerData::prepareDatabases() {
	++workersPending;
	if (!databaseActors.front()->post([this] {
		StartResult result;
		auto stagingBudget = Rc<StagingBudget>::alloc();
		for (const auto &cfg : config.databases) {
			TimeInterval cleanup;
			for (const auto &host : config.hosts) {
				if (host.database == cfg.id && host.sessions) {
					auto interval = host.sessions->cleanupInterval;
					if (!cleanup.toMicros() || interval < cleanup) { cleanup = interval; }
				}
			}
			if (state.load() == ServerState::Draining) { break; }
			auto store = Rc<DatabaseStore>::alloc();
			if (!store->bootstrap(cfg, state, cleanup, stagingBudget)) {
				result = failure(Error::DatabaseFailed, mem_std::toString(
						"Database ", cfg.id, " bootstrap failed ", store->lastDiagnostic));
				break;
			}
			for (const auto &host : config.hosts) {
				if (host.database != cfg.id) { continue; }
				for (const auto &resource : host.resources) {
					bool valid = true;
					Vector<const db::Scheme *> visited;
					if (!resource.scheme.empty()) {
						auto scheme = store->registry->find(resource.scheme);
						valid = scheme && (store->fileStore || !resourceUsesFiles(*scheme, visited));
					}
					Vector<StringView> aliases;
					for (const auto &entry : resource.schemes) {
						valid = valid && httpToken(entry.alias) && !entry.scheme.starts_with("__")
								&& bool(store->registry->find(entry.scheme))
								&& sprt::find(aliases.begin(), aliases.end(), StringView(entry.alias))
										== aliases.end();
						aliases.emplace_back(entry.alias);
					}
					if (!valid) {
						result = failure(Error::InvalidConfig, "Invalid resource scheme, aliases or missing file storage");
						break;
					}
				}
			}
			if (result.error != Error::None) { break; }
			if (store->fileStore) {
				store->fileStore->cleanupExecutor = [actor = fileActors.front()](Function<void()> &&job) {
					return actor->post(sprt::move(job));
				};
				store->fileSweep = [actor = fileActors.front(), files = store->fileStore]
						(Vector<String> &&keys) {
					return actor->post([files, keys = sprt::move(keys)]() mutable {
						files->sweep(sprt::move(keys));
					});
				};
				store->scheduleFileCleanup(&state);
			}
			store->scheduleCleanup(&state);
			databases.emplace_back(sprt::move(store));
		}
		postControl([this, result = sprt::move(result)]() mutable { databaseReady(sprt::move(result)); });
	})) {
		databaseReady(failure(Error::DatabaseFailed, "Unable to start database worker"));
	}
}
void ServerData::databaseReady(StartResult result) {
	--workersPending;
	if (state.load() == ServerState::Draining || result.error != Error::None) {
		startResult = result.error != Error::None ? sprt::move(result)
				: failure(Error::Cancelled, "Start cancelled");
		failed = true;
		networkEmpty = true;
		joined = true;
		tryDrain();
	} else {
		startIngress();
	}
}

void ServerData::stopWorkers() {
	stoppingWorkers = true;
	auto stop = [this](Vector<Rc<WorkerActor>> &actors) {
		for (auto &actor : actors) {
			if (actor->thread) {
				actor->post([this, actor] {
					if (!databaseActors.empty() && databaseActors.front() == actor) { databases.clear(); }
					auto loop = Looper::getIfExists();
					actor->thread->expectExit();
					actor->close();
					loop->wakeup(sprt::dispatch::WakeupFlags::Graceful);
				});
			} else {
				++borrowedRemaining;
				if (!actor->post([this, actor] {
					actor->close();
					postControl([this] {
						--borrowedRemaining;
						finish();
					});
				})) {
					actor->close();
					--borrowedRemaining;
				}
			}
		}
	};
	stop(connectionActors);
	stop(logicActors);
	stop(databaseActors);
	stop(fileActors);
}

void ServerData::startIngress() {
	if (borrowed) {
		ingressReady = true;
		postIngress([this] { open(); });
		return;
	}
	network = Rc<NetworkThread>::create([this](Looper *loop) {
		Rc<Looper> saved(loop);
		postControl([this, saved = sprt::move(saved)] { bootstrap(saved); });
	}, [this](Status status) {
		ingressActor->close();
		stopNetwork(true);
		for (auto &slot : listeners) {
			if (slot->quic) { slot->quic->abortIngress(); }
		}
		listeners.clear();
		emptySent = true;
		postControl([this, status] {
			bool disposalQueued = joining;
			emergency = true;
			transportFailed(status);
			networkEmpty = true;
			if (disposalQueued) {
				network->disposeAfterFailure();
			} else {
				tryDrain();
			}
		});
	}, [this] { disposeNetwork(); }, config.ownedBackends);
	joiner = Rc<JoinThread>::create(network, [this] {
		postControl([this] {
			joined = true;
			finish();
		});
	});
	if (!joiner->run(sprt::dispatch::ThreadFlags::None)) {
		network = nullptr;
		joiner = nullptr;
		startResult = failure(Error::IoError, "Unable to start thread reaper");
		failed = true;
		networkEmpty = true;
		joined = true;
		tryDrain();
		return;
	}
	bool launched = network->run();
	joiner->launched(launched);
	if (!launched) {
		startResult = failure(Error::IoError, "Unable to start ingress thread");
		failed = true;
		networkEmpty = true;
		joining = true;
	}
}

void ServerData::bootstrap(Looper *loop) {
	if (!loop) {
		startResult = failure(Error::UnsupportedBackend, "Unable to acquire ingress reactor");
		failed = true;
		networkEmpty = true;
		joining = true;
		return;
	}
	ingress = loop;
	ingressReady = true;
	postIngress([this] { open(); });
	network->activate();
}

void ServerData::open() {
	ingressActor->attach(ingress);
	StartResult result;
	result.capabilities.backend = ingress->getQueue()->getEngine();
	result.capabilities.datagram = true;
	for (const auto &e : config.endpoints) {
		result.capabilities.tls |= e.protocol == EndpointProtocol::Https || e.protocol == EndpointProtocol::Http3;
		result.capabilities.http |= e.protocol == EndpointProtocol::Http || e.protocol == EndpointProtocol::Https
				|| e.protocol == EndpointProtocol::Http3;
	}
	result.capabilities.compression = result.capabilities.http;
	result.capabilities.connectionWorker = true;
	result.capabilities.logicWorker = true;
	if (state.load() == ServerState::Draining) {
		result = failure(Error::Cancelled, "Start cancelled");
	} else {
		for (auto &hc : config.hosts) {
			auto host = Rc<Host>::create(owner, StringView(hc.id));
			hosts.emplace_back(host);
			for (auto &cc : hc.components) {
				auto object = cc.factory();
				Status status = Status::ErrorInvalidArguemnt;
				if (object) {
					ScopedContext scope(host);
					status = object->handleStart(*host);
				}
				if (status != Status::Ok) {
					result = failure(Error::IoError, "Component initialization failed");
					result.status = status;
					break;
				}
				components.emplace_back(Component{host, cc.id, sprt::move(object)});
			}
			if (result.error != Error::None) {
				break;
			}
		}
		if (result.error == Error::None) {
			Vector<size_t> bindOrder;
			for (size_t i = 0; i < config.endpoints.size(); ++i) {
				if (sharedPorts[i] == SIZE_MAX) { bindOrder.emplace_back(i); }
			}
			for (size_t i = 0; i < config.endpoints.size(); ++i) {
				if (sharedPorts[i] != SIZE_MAX) { bindOrder.emplace_back(i); }
			}
			result.endpoints.resize(bindOrder.size());
			for (size_t i : bindOrder) {
				auto &e = config.endpoints[i];
				auto slot = Rc<Listener>::create(this, i);
				listeners.emplace_back(slot);
				sprt::dispatch::ListenInfo info;
				info.address.family = e.address.find(':') == String::npos
						? sprt::dispatch::SocketAddress::Family::IPv4
						: sprt::dispatch::SocketAddress::Family::IPv6;
				info.address.host = e.address;
				info.address.port = sharedPorts[i] == SIZE_MAX ? e.port : endpointPorts[sharedPorts[i]];
				BoundEndpoint bound;
				bound.id = e.id;
				bound.protocol = e.protocol;
				if (e.protocol == EndpointProtocol::Datagram || e.protocol == EndpointProtocol::Http3) {
					sprt::dispatch::DatagramInfo udp;
					udp.address = sprt::move(info.address);
					slot->cancellation = Rc<CancellationToken>::create();
					{
						sprt::unique_lock lock(workMutex);
						if (forceStop.load()) {
							slot->cancellation->cancel();
						}
						udpTokens.emplace_back(slot->cancellation);
					}
					if (e.datagramDelivery == DatagramDelivery::Worker) {
						slot->worker = logicActors[nextLogic++ % logicActors.size()];
					}
					udp.maxPayload = e.datagramMaxPayload;
					udp.maxQueuedPackets = e.datagramQueuePackets;
					udp.maxQueuedBytes = e.datagramQueueBytes;
					udp.onPacket = [slot = slot.get()](sprt::dispatch::DatagramHandle &,
										   const sprt::dispatch::DatagramPacket &packet) {
						slot->data->packet(*slot, packet);
					};
					udp.completion = sprt::dispatch::CompletionHandle<
							sprt::dispatch::DatagramHandle>::create(slot.get(),
							+[](Listener *slot, sprt::dispatch::DatagramHandle *, uint32_t,
									 Status status) { slot->completed(status); });
					auto handle = ingress->bindDatagram(sprt::move(udp));
					slot->handle = handle;
					if (handle && !slot->terminal) {
						slot->datagram = Rc<DatagramEndpoint>::alloc();
						slot->datagram->_handle = handle;
						slot->datagram->_address = handle->getAddress();
						slot->datagram->_capabilities = handle->getCapabilities();
						bound.address = handle->getAddress().host;
						bound.port = handle->getAddress().port;
						bound.datagram = handle->getCapabilities();
					}
				} else {
					info.backlog = e.backlog;
					if (config.execution == ExecutionMode::ConnectionWorker) {
						info.onAcceptToken = [this, i](sprt::dispatch::AcceptedSocket &&socket) {
							dispatchToken(i, sprt::move(socket));
						};
					} else {
						info.onAccept = [this, i](Rc<sprt::dispatch::StreamHandle> &&stream) {
							accept(i, sprt::move(stream));
						};
					}
					info.completion =
							sprt::dispatch::CompletionHandle<sprt::dispatch::ListenHandle>::create(
									slot.get(),
									+[](Listener *slot, sprt::dispatch::ListenHandle *, uint32_t,
											 Status status) { slot->completed(status); });
					auto handle = ingress->listenSocket(sprt::move(info));
					slot->handle = handle;
					if (handle && !slot->terminal) {
						bound.address = handle->getAddress().host;
						bound.port = handle->getAddress().port;
					}
				}
				if (!slot->handle || slot->terminal) {
					slot->terminal = true;
					auto error = slot->status == Status::ErrorNotSupported
							? Error::UnsupportedBackend
							: Error::BindFailed;
					result = failure(error, "Unable to bind socket", e.id);
					break;
				}
				auto factory = quicFactories.find(e.id);
				if (e.protocol == EndpointProtocol::Http3 || factory != quicFactories.end()) {
					slot->quic = Rc<QuicEndpoint>::create(this, slot.get(),
							factory == quicFactories.end() ? QuicServerAccess::Factory{} : factory->second);
					if (!slot->quic) {
						result = failure(Error::IoError, "Unable to initialize QUIC", e.id);
						break;
					}
				}
				slot->armed = true;
				endpointPorts[i] = bound.port;
				result.capabilities.http3 |= e.protocol == EndpointProtocol::Http3;
				result.endpoints[i] = sprt::move(bound);
			}
		}
	}
	bool error = result.error != Error::None;
	postControl(
			[this, result = sprt::move(result)]() mutable { startupComplete(sprt::move(result)); });
	if (error) {
		stopNetwork(true);
	}
}

void ServerData::Listener::completed(Status st) {
	terminal = true;
	status = st;
	if (datagram) {
		datagram->_handle = nullptr;
	}
	if (armed && !data->stoppingNetwork) {
		data->ingressFault.store(true);
		data->postControl([d = data, st] { d->transportFailed(st); });
	}
	data->postIngress([d = data] { d->checkNetwork(); });
}

void ServerData::packet(Listener &slot, const sprt::dispatch::DatagramPacket &packet) {
	if (slot.quic) {
		slot.quic->receive(packet);
		return;
	}
	if (stoppingNetwork || state.load() != ServerState::Ready || !slot.datagram) {
		return;
	}
	const auto &e = config.endpoints[slot.index];
	for (auto &c : components) {
		if (c.host->getId() != StringView(e.host) || c.id != e.component) {
			continue;
		}
		if (!slot.worker) {
			ScopedContext scope(c.host);
			c.object->handleDatagram(*slot.datagram, packet);
			return;
		}
		auto charge = credit(udpInCount, udpInBytes, packet.payload.size(),
				config.maxDatagramPackets, config.maxDatagramBytes);
		if (!charge) {
			++droppedDatagrams;
			return;
		}
		DatagramWork work;
		if (!packet.payload.empty()) {
			work.payload.assign(packet.payload.data(),
					packet.payload.data() + packet.payload.size());
		}
		work.peer = packet.peer;
		work.local = packet.local;
		work.interfaceIndex = packet.interfaceIndex;
		work.ecn = packet.ecn;
		work.truncated = packet.truncated;
		work.ancillaryTruncated = packet.ancillaryTruncated;
		work.ingressThread = ingressActor->threadId;
		work.cancellation = slot.cancellation;
		if (!slot.worker->post([this, slot = Rc<Listener>(&slot), work = sprt::move(work),
									   host = c.host, component = c.object, charge] {
			if (state.load() != ServerState::Ready || work.cancellation->isCancelled()) {
				return;
			}
			DatagramSender sender(work, slot->datagram->_capabilities.packetInfo,
					[this, slot](BytesView bytes, const Listener::Destination &destination) {
				if (slot->cancellation->isCancelled() || state.load() != ServerState::Ready) {
					return Status::ErrorCancelled;
				}
				auto creditOut = credit(udpOutCount, udpOutBytes, bytes.size(),
						config.maxDatagramPackets, config.maxDatagramBytes);
				if (!creditOut) {
					return Status::ErrorBusy;
				}
				Listener::Output output;
				if (!bytes.empty()) {
					output.bytes.assign(bytes.data(), bytes.data() + bytes.size());
				}
				output.destination = destination;
				output.credit = sprt::move(creditOut);
				return ingressActor->post([this, slot, output = sprt::move(output)]() mutable {
					if (slot->terminal || slot->cancellation->isCancelled()) {
						return;
					}
					slot->output.emplace_back(sprt::move(output));
					flushUdp(*slot);
				})
						? Status::Ok
						: Status::ErrorCancelled;
			});
			ScopedContext scope(host);
			component->handleDatagramWorker(work, sender);
		})) {
			++droppedDatagrams;
		}
		return;
	}
}

void ServerData::flushUdp(Listener &slot) {
	if (slot.waitingOutput || slot.terminal || slot.cancellation->isCancelled()) {
		return;
	}
	while (!slot.output.empty()) {
		auto &item = slot.output.front();
		auto status = slot.datagram->send(BytesView(item.bytes), item.destination);
		if (status == Status::ErrorBusy) {
			slot.waitingOutput = true;
			auto result = slot.datagram->whenWritable(item.bytes.size(),
					[this, saved = Rc<Listener>(&slot)](Status st) {
				saved->waitingOutput = false;
				if (st == Status::Ok) {
					flushUdp(*saved);
				} else {
					saved->output.clear();
				}
			});
			if (result == Status::Ok) {
				return;
			}
			slot.waitingOutput = false;
		}
		slot.output.pop_front();
	}
}

DatagramSender::DatagramSender(const DatagramWork &work, bool packetInfo,
		Function<Status(BytesView, const sprt::dispatch::DatagramDestination &)> &&fn)
: _packet(work), _packetInfo(packetInfo), _send(sprt::move(fn)) { }
Status DatagramSender::send(BytesView bytes,
		const sprt::dispatch::DatagramDestination &destination) {
	return _send(bytes, destination);
}
Status DatagramSender::reply(BytesView bytes) {
	if (_packet.ancillaryTruncated || !_packet.local.isValid()) {
		return Status::ErrorInvalidArguemnt;
	}
	sprt::dispatch::DatagramDestination destination;
	destination.peer = _packet.peer;
	if (_packetInfo) {
		destination.source = _packet.local;
		destination.interfaceIndex = _packet.interfaceIndex;
	}
	return send(bytes, destination);
}

void ServerData::scheduleWritable(WorkerActor &actor) {
	if (actor.writablePending.exchange(true)) {
		return;
	}
	if (!actor.post([this, &actor] {
		actor.writablePending.store(false);
		auto h3 = actor.http3Writable;
		for (auto &entry : h3) { entry.second(); }
		if (!actor.writableWaiters) {
			return;
		}
		auto snapshot = actor.clients;
		for (auto &client : snapshot) {
			if (client->_writable
					&& (client->_writeShutdown
							|| (client->_reserved <= config.connectionOutputLimit / 2
									&& reserved.load() < config.serverOutputLimit))) {
				--actor.writableWaiters;
				auto callback = sprt::move(client->_writable);
				ScopedContext scope(client->_context->getHost(), client->_context);
				callback(client->_writeShutdown ? Status::ErrorCancelled : Status::Ok);
			}
		}
	})) {
		actor.writablePending.store(false);
	}
}

void ServerData::scheduleAllWritable() {
	scheduleWritable(*ingressActor);
	for (auto &actor : connectionActors) { scheduleWritable(*actor); }
}

Rc<WorkCredit> ServerData::credit(size_t &count, size_t &bytes, size_t amount, size_t maxCount,
		size_t maxBytes, OperationLease *existing) {
	auto lease = existing ? Rc<OperationLease>(existing) : owner->acquireOperation();
	if (!lease) {
		return nullptr;
	}
	{
		sprt::unique_lock lock(workMutex);
		if (count >= maxCount || amount > maxBytes - bytes) {
			return nullptr;
		}
		++count;
		bytes += amount;
	}
	auto ticket = Rc<WorkCredit>::alloc();
	ticket->lease = sprt::move(lease);
	ticket->release = [this, &count, &bytes, amount] {
		{
			sprt::unique_lock lock(workMutex);
			--count;
			bytes -= amount;
		}
		if (&count == &udpOutCount) { notifyQuicWritable(); }
	};
	return ticket;
}

Rc<WorkCredit> ServerData::admission() {
	if (sessions.load() >= config.maxConnections) {
		return nullptr;
	}
	auto lease = owner->acquireOperation();
	if (!lease) {
		return nullptr;
	}
	++sessions;
	auto ticket = Rc<WorkCredit>::alloc();
	ticket->lease = sprt::move(lease);
	ticket->release = [this] {
		--sessions;
		ingressActor->post([this] { checkNetwork(); });
	};
	return ticket;
}

void ServerData::dispatchToken(size_t i, sprt::dispatch::AcceptedSocket &&socket) {
	if (handoffs.load() >= config.maxPendingHandoffs) {
		++rejectedHandoffs;
		return;
	}
	auto ticket = admission();
	if (!ticket) {
		++rejectedHandoffs;
		return;
	}
	auto &actor = *connectionActors[nextWorker++ % connectionActors.size()];
	auto item = Rc<Handoff>::alloc();
	++handoffs;
	item->counter = &handoffs;
	item->socket = sprt::move(socket);
	item->admission = sprt::move(ticket);
	auto id = nextClient++;
	auto acceptThread = ingressActor->threadId;
	if (!actor.post([this, i, &actor, item, id, acceptThread] {
		if (state.load() != ServerState::Ready) {
			return;
		}
		auto stream = Looper::getIfExists()->adoptSocket(sprt::move(item->socket));
		item->delivered();
		if (!stream) {
			++rejectedHandoffs;
			return;
		}
		acceptOn(actor, i, sprt::move(stream), sprt::move(item->admission), acceptThread, id);
	})) {
		++rejectedHandoffs;
	}
}

void ServerData::startupComplete(StartResult result) {
	if (result.error == Error::None && ingressFault.load()) {
		result = failure(Error::IoError, "Listener terminated during startup");
	}
	if (result.error != Error::None) {
		failed = true;
		startResult = sprt::move(result);
		tryDrain();
		return;
	}
	if (state.load() == ServerState::Draining) {
		startResult = failure(Error::Cancelled, "Start cancelled");
		failed = true;
		postIngress([this, force = expired] { stopNetwork(force); });
		return;
	}
	startResult = sprt::move(result);
	state.store(ServerState::Ready);
	auto cb = sprt::move(started);
	if (cb) {
		cb(sprt::move(startResult));
	}
}

void ServerData::accept(size_t i, Rc<sprt::dispatch::StreamHandle> &&stream) {
	auto ticket = admission();
	if (!ticket) {
		stream->cancel();
		return;
	}
	acceptOn(*ingressActor, i, sprt::move(stream), sprt::move(ticket), ingressActor->threadId,
			nextClient++);
}

Rc<ClientContext> ServerData::makeQuicClient(size_t host, uint64_t id,
		const sprt::dispatch::SocketAddress &peer, WorkerActor &actor) {
	auto client = Rc<ClientContext>::create(hosts[host].get(), id);
	client->_acceptThread = ingressActor->threadId;
	client->_ownerThread = actor.threadId;
	client->_peer = peer;
	return client;
}

void ServerData::acceptOn(WorkerActor &actor, size_t i, Rc<sprt::dispatch::StreamHandle> &&stream,
		Rc<WorkCredit> ticket, sprt::thread::id acceptThread, uint64_t id) {
	if (state.load() != ServerState::Ready) {
		stream->cancel();
		return;
	}
	const auto &e = config.endpoints[i];
	Component *component = nullptr;
	if (e.protocol != EndpointProtocol::Http && e.protocol != EndpointProtocol::Https) {
		for (auto &c : components) {
			if (c.host->getId() == StringView(e.host) && c.id == e.component) {
				component = &c;
				break;
			}
		}
		if (!component) {
			stream->cancel();
			return;
		}
	}
	auto host = component ? component->host.get() : nullptr;
	auto client = Rc<TcpConnection>::alloc();
	client->init(owner, host, id, sprt::move(stream));
	client->_actor = &actor;
	if (!component && config.execution == ExecutionMode::LogicWorker) {
		client->_httpWorker = logicActors[nextLogic++ % logicActors.size()].get();
	}
	client->_admission = sprt::move(ticket);
	client->_context->_acceptThread = acceptThread;
	client->_context->_ownerThread = actor.threadId;
	client->_context->_peer = client->_stream->getPeerAddress();
	actor.clients.emplace_back(client);
	client->_stream->setWriteWatermarks(config.connectionOutputLimit,
			config.connectionOutputLimit / 2);
	client->_stream->setWriteObserver([this, ptr = client.get()](size_t pending) {
		auto previous = ptr->_reserved;
		ptr->_reserved = pending;
		if (!ptr->_provisional && pending < previous) {
			reserved.fetch_sub(previous - pending);
			scheduleAllWritable();
		}
	});
	client->_stream->setCloseCallback([this, client](Status status) { closed(client, status); });
	if (component) {
		ScopedContext scope(host, client->getContext());
		component->object->handleAccept(sprt::move(client));
	} else {
		auto http = Rc<HttpConnection>::create(client, this, i);
		if (http) { http->start(); } else { client->cancel(); }
	}
}

void ServerData::closed(TcpConnection *client, Status status) {
	Rc<TcpConnection> saved(client);
	auto &actor = *client->_actor;
	auto stream = sprt::move(client->_stream);
	auto admission = sprt::move(client->_admission);
	client->_terminalStatus = status;
	client->_context->getCancellation()->cancel();
	if (client->_logicToken) {
		client->_logicToken->cancel();
	}
	client->_server = nullptr;
	for (auto it = actor.clients.begin(); it != actor.clients.end(); ++it) {
		if (it->get() == client) {
			actor.clients.erase(it);
			break;
		}
	}
	auto writable = sprt::move(client->_writable);
	if (writable) {
		--actor.writableWaiters;
		ScopedContext scope(client->_context->getHost(), client->_context);
		writable(Status::ErrorCancelled);
	}
	client->_drain = nullptr;
	auto callback = sprt::move(client->_close);
	if (callback) {
		ScopedContext scope(client->_context->getHost(), client->_context);
		callback(status);
	}
	actor.post([stream = sprt::move(stream), admission = sprt::move(admission)] { });
}

void ServerData::forceWorkers() {
	if (forceStop.exchange(true)) {
		return;
	}
	{
		sprt::unique_lock lock(workMutex);
		for (auto &token : activeTokens) { token->cancel(); }
		for (auto &token : udpTokens) { token->cancel(); }
	}
	for (auto &actor : connectionActors) {
		actor->post([this, actor] {
			auto snapshot = actor->clients;
			for (auto &client : snapshot) { client->cancel(); }
			postControl([this, count = snapshot.size()] { cancelled += count; });
		});
	}
}

void ServerData::stop(TimeInterval timeout, Function<void(StopResult)> &&cb) {
	if (state.load() == ServerState::Stopped || state.load() == ServerState::Failed) {
		state.store(ServerState::Stopped);
		keepAlive = nullptr;
		cb(StopResult());
		return;
	}
	stopped.emplace_back(sprt::move(cb));
	stopRequested = true;
	{
		sprt::unique_lock lock(commands);
		state.store(ServerState::Draining);
	}
	auto micros = timeout.toMicros();
	auto now = nowMicros();
	auto until = micros > ~uint64_t(0) - now ? ~uint64_t(0) : now + micros;
	if (until < deadline) {
		deadline = until;
		if (deadlineTimer) {
			auto old = sprt::move(deadlineTimer);
			old->cancel();
		}
		if (!micros) {
			this->timeout();
		} else {
			deadlineTimer =
					control->schedule(timeout, [this](sprt::dispatch::Handle *, bool success) {
				if (success) {
					this->timeout();
				}
			}, owner);
			if (!deadlineTimer) {
				this->timeout();
			}
		}
	} else if (expired) {
		this->timeout();
	}
	if (ingressReady && !joining && !emergency) {
		postIngress([this, force = expired] { stopNetwork(force); });
	}
	if (!network && !borrowed) {
		networkEmpty = true;
		joined = true;
	}
	if (borrowed && !ingressReady) {
		networkEmpty = true;
		joined = true;
	}
	tryDrain();
}

void ServerData::timeout() {
	expired = true;
	forceWorkers();
	if (ingressReady && !joining && !emergency) {
		postIngress([this] {
			auto count = ingressActor->clients.size();
			stopNetwork(true);
			postControl([this, count] { cancelled += count; });
		});
	}
	completeTimeout();
}

void ServerData::completeTimeout() {
	auto callbacks = sprt::move(stopped);
	StopResult result;
	result.status = Status::ErrorTimeout;
	result.drained = false;
	result.cancelledConnections = cancelled;
	result.cancelledJobs = cancelledJobs.load();
	for (auto &cb : callbacks) { cb(result); }
}

void ServerData::transportFailed(Status status) {
	if (faultSent || (joining && !emergency)) {
		return;
	}
	faultSent = true;
	failed = true;
	terminalStatus = sprt::status::isSuccessful(status) ? Status::ErrorUnknown : status;
	startResult = failure(Error::IoError, "Ingress transport terminated unexpectedly");
	{
		sprt::unique_lock lock(commands);
		state.store(ServerState::Draining);
	}
	if (config.errorCallback) {
		config.errorCallback(Error::IoError, terminalStatus);
	}
	forceWorkers();
	if (!emergency && ingressReady) {
		postIngress([this] { stopNetwork(true); });
	}
}

void ServerData::stopNetwork(bool force) {
	stoppingNetwork = true;
	if (force) {
		forceWorkers();
	}
	auto snapshot = listeners;
	for (auto &l : snapshot) {
		if (l->quic) {
			l->quic->stop(force);
			continue;
		}
		if (l->cancellation) {
			l->cancellation->cancel();
			l->output.clear();
		}
		if (l->handle && !l->terminal) {
			l->handle->cancel();
		}
	}
	auto drainActor = [](WorkerActor &actor, bool cancel) {
		auto clients = actor.clients;
		for (auto &client : clients) {
			if (cancel) {
				client->cancel();
			} else if (client->_drain) {
				auto drain = client->_drain;
				drain();
			}
		}
	};
	drainActor(*ingressActor, force);
	if (!force) {
		for (auto &actor : connectionActors) {
			actor->post([actor, drainActor] { drainActor(*actor, false); });
		}
	}
	// Handle::cancel calls completion before the backend closes its descriptor.
	postIngress([this] { checkNetwork(); });
}

void ServerData::checkNetwork() {
	if (!stoppingNetwork || emptySent || sessions.load()) {
		return;
	}
	for (auto &l : listeners) {
		if (!l->terminal) {
			return;
		}
	}
	listeners.clear();
	emptySent = true;
	postControl([this] {
		networkEmpty = true;
		tryDrain();
	});
}

void ServerData::tryDrain() {
	if (workersPending || !networkEmpty || joining) {
		return;
	}
	{
		sprt::unique_lock lock(commands);
		if (leases) {
			return;
		}
	}
	joining = true;
	if (emergency) {
		network->disposeAfterFailure();
	} else if (ingressReady) {
		postIngress([this] { disposeNetwork(); });
	} else if (joined) {
		finish();
	}
}

void ServerData::disposeNetwork() {
	ingressActor->close();
	for (auto it = components.rbegin(); it != components.rend(); ++it) {
		ScopedContext scope(it->host);
		it->object->handleStop(*it->host);
	}
	components.clear();
	hosts.clear();
	if (borrowed) {
		postControl([this] {
			joined = true;
			finish();
		});
	} else if (!emergency) {
		network->expectExit();
		ingress->wakeup(sprt::dispatch::WakeupFlags::Graceful);
	}
}

void ServerData::finish() {
	if (!joined) {
		return;
	}
	if (!stoppingWorkers) {
		stopWorkers();
	}
	if (ownedRemaining || borrowedRemaining) {
		return;
	}
	connectionActors.clear();
	logicActors.clear();
	databaseActors.clear();
	fileActors.clear();
	config.connectionWorkers.borrowed.clear();
	config.logicWorkers.borrowed.clear();
	udpTokens.clear();
	Rc<Server> saved = sprt::move(keepAlive);
	if (deadlineTimer) {
		auto old = sprt::move(deadlineTimer);
		old->cancel();
	}
	ingress = nullptr;
	network = nullptr;
	joiner = nullptr;
	state.store(failed && !stopRequested ? ServerState::Failed : ServerState::Stopped);
	auto startCallback = sprt::move(started);
	if (startCallback) {
		startCallback(sprt::move(startResult));
	}
	auto stopCallbacks = sprt::move(stopped);
	StopResult result;
	result.status = terminalStatus;
	result.cancelledConnections = cancelled;
	result.cancelledJobs = cancelledJobs.load();
	for (auto &cb : stopCallbacks) { cb(result); }
	auto drainCallbacks = sprt::move(drained);
	for (auto &cb : drainCallbacks) { cb(); }
}

bool ClientContext::init(Host *host, uint64_t id) {
	_host = host;
	_id = id;
	_cancellation = Rc<CancellationToken>::create();
	return true;
}
bool RequestContext::init(ClientContext *client, uint64_t id, Host *host,
		sprt::optional<RequestHead> head) {
	_client = client;
	_host = host ? host : client->getHost();
	_head = sprt::move(head);
	_id = id;
	_cancellation = Rc<CancellationToken>::create(client->getCancellation());
	return true;
}
const ScopedContext *ScopedContext::getCurrent() { return s_context; }
ScopedContext::ScopedContext(Host *host, ClientContext *client, RequestContext *request)
: _previous(s_context)
, _host(host)
, _client(client)
, _request(request)
, _pool(sprt::memory::pool::acquire(), 0x5753'4231, this) {
	s_context = this;
}
ScopedContext::~ScopedContext() { s_context = _previous; }

bool Host::init(Server *server, StringView id) {
	_server = server;
	_id.assign(id.data(), id.size());
	return true;
}
void HostComponent::handleAccept(Rc<TcpConnection> &&client) { client->cancel(); }

TcpConnection::~TcpConnection() = default;
bool TcpConnection::init(Server *server, Host *host, uint64_t id,
		Rc<sprt::dispatch::StreamHandle> &&stream) {
	_server = server;
	_context = Rc<ClientContext>::create(host, id);
	_stream = sprt::move(stream);
	return true;
}
Status TcpConnection::read(Function<Status(BytesView)> &&reader) {
	if (!reader) {
		return Status::ErrorInvalidArguemnt;
	}
	if (!_stream) {
		return Status::ErrorCancelled;
	}
	if (sprt::dispatch::Thread::getCurrentThreadId() != _actor->threadId) {
		return Status::ErrorNotPermitted;
	}
	auto stream = _stream;
	return stream->read([this, reader = sprt::move(reader)](BytesView bytes) {
		Rc<TcpConnection> saved(this);
		ScopedContext scope(saved->_context->getHost(), saved->_context);
		return reader(bytes);
	});
}
Status TcpConnection::submitLogic(LogicJob &&job) {
	if (!job.execute || !job.complete || job.input.size() > SIZE_MAX - job.maxResultBytes) {
		return Status::ErrorInvalidArguemnt;
	}
	struct Result final : Ref { LogicResult value; };
	auto result = Rc<Result>::alloc();
	auto size = job.input.size() + job.maxResultBytes;
	return submitWork(size, sprt::move(job.request),
			[input = sprt::move(job.input), execute = sprt::move(job.execute),
					max = job.maxResultBytes, result](const CancellationToken &token) {
		result->value = execute(input, token);
		if (result->value.bytes.size() > max) {
			result->value = {Status::ErrorBufferOverflow, {}};
		}
	},
			[complete = sprt::move(job.complete), result] { complete(sprt::move(result->value)); });
}

Status TcpConnection::submitWork(size_t size, Rc<RequestContext> request,
		Function<void(const CancellationToken &)> &&execute, Function<void()> &&complete,
		bool http, WorkerActor *workerOverride) {
	if (!_stream) {
		return Status::ErrorCancelled;
	}
	if (sprt::dispatch::Thread::getCurrentThreadId() != _actor->threadId) {
		return Status::ErrorNotPermitted;
	}
	if (request && request->getClient() != _context.get()) {
		return Status::ErrorInvalidArguemnt;
	}
	auto data = _server->_data;
	auto state = data->state.load();
	if ((state != ServerState::Ready && !(http && state == ServerState::Draining))
			|| (request && request->getCancellation()->isCancelled())) {
		return Status::ErrorCancelled;
	}
	if (_logicToken || size > data->config.maxLogicBytes) {
		++data->rejectedLogic;
		return Status::ErrorBusy;
	}
	auto admission = http ? static_cast<WorkCredit *>(_admission.get()) : nullptr;
	auto charge = data->credit(data->logicCount, data->logicBytes, size, data->config.maxLogicJobs,
			data->config.maxLogicBytes, admission ? admission->lease.get() : nullptr);
	if (!charge) {
		++data->rejectedLogic;
		return Status::ErrorBusy;
	}
	auto token = Rc<CancellationToken>::create(_context->getCancellation(),
			request ? request->getCancellation() : nullptr);
	{
		sprt::unique_lock lock(data->workMutex);
		if (data->forceStop.load()) {
			return Status::ErrorCancelled;
		}
		data->activeTokens.emplace_back(token);
	}
	auto release = sprt::move(charge->release);
	charge->release = [data, token, release = sprt::move(release)] {
		release();
		sprt::unique_lock lock(data->workMutex);
		for (auto it = data->activeTokens.begin(); it != data->activeTokens.end(); ++it) {
			if (*it == token) {
				data->activeTokens.erase(it);
				break;
			}
		}
		if (token->isCancelled()) {
			++data->cancelledJobs;
		}
	};
	_logicToken = token;
	auto generation = ++_logicGeneration;
	auto worker = _actor;
	if (workerOverride) {
		worker = workerOverride;
	} else if (data->config.execution == ExecutionMode::LogicWorker) {
		worker = http ? _httpWorker
					  : data->logicActors[data->nextLogic++ % data->logicActors.size()].get();
	}
	if (!worker->post(
				[self = Rc<TcpConnection>(this), actor = Rc<WorkerActor>(_actor),
						request = sprt::move(request), execute = sprt::move(execute),
						complete = sprt::move(complete), token, charge, generation]() mutable {
		auto host = request ? request->getHost() : self->_context->getHost();
		if (!token->isCancelled()) {
			ScopedContext scope(host, self->_context, request);
			execute(*token);
		}
		actor->post([self, request = sprt::move(request), token, charge, generation,
							complete = sprt::move(complete)]() mutable {
			if (self->_logicGeneration != generation) {
				return;
			}
			self->_logicToken = nullptr;
			if (!self->_stream || token->isCancelled()) {
				return;
			}
			ScopedContext scope(request ? request->getHost() : self->_context->getHost(),
					self->_context, request);
			complete();
		});
	})) {
		_logicToken = nullptr;
		++data->rejectedLogic;
		return Status::ErrorCancelled;
	}
	return Status::Ok;
}

WriteResult TcpConnection::write(BytesView bytes) {
	if (!_stream) {
		return {Status::ErrorCancelled, 0};
	}
	auto d = _server->_data;
	if (sprt::dispatch::Thread::getCurrentThreadId() != _actor->threadId) {
		return {Status::ErrorNotPermitted, 0};
	}
	if (_writeShutdown) {
		return {Status::ErrorCancelled, 0};
	}
	if (bytes.empty()) {
		return {Status::Ok, 0};
	}
	auto old = _reserved;
	auto global = d->reserved.load();
	size_t count;
	do {
		count = sprt::min(sprt::min(bytes.size(), d->config.connectionOutputLimit - old),
				d->config.serverOutputLimit - global);
		if (!count) {
			return {Status::ErrorBusy, 0};
		}
	} while (!d->reserved.compare_exchange_weak(global, global + count));
	Rc<TcpConnection> pin(this);
	auto stream = _stream;
	_provisional = count;
	auto result = stream->writeSome(BytesView(bytes.data(), count));
	_provisional = 0;
	auto refund = old + count - _reserved;
	if (refund) {
		d->reserved.fetch_sub(refund);
		d->scheduleAllWritable();
	}
	return {result.status, result.acceptedBytes};
}
Status TcpConnection::whenWritable(Function<void(Status)> &&callback) {
	if (!_stream || _writeShutdown) {
		return Status::ErrorCancelled;
	}
	if (sprt::dispatch::Thread::getCurrentThreadId() != _actor->threadId) {
		return Status::ErrorNotPermitted;
	}
	if (!callback) {
		return Status::ErrorInvalidArguemnt;
	}
	if (_writable) {
		return Status::ErrorBusy;
	}
	_writable = sprt::move(callback);
	++_actor->writableWaiters;
	_server->_data->scheduleWritable(*_actor);
	return Status::Ok;
}
Status TcpConnection::pauseRead() {
	if (!_stream) {
		return Status::ErrorCancelled;
	}
	if (sprt::dispatch::Thread::getCurrentThreadId() != _actor->threadId) {
		return Status::ErrorNotPermitted;
	}
	auto stream = _stream;
	return stream->pauseRead();
}
Status TcpConnection::resumeRead() {
	if (!_stream) {
		return Status::ErrorCancelled;
	}
	if (sprt::dispatch::Thread::getCurrentThreadId() != _actor->threadId) {
		return Status::ErrorNotPermitted;
	}
	auto stream = _stream;
	return stream->resumeRead();
}

Status DatagramEndpoint::send(BytesView bytes, const sprt::dispatch::DatagramDestination &dst,
		Function<void(Status)> &&callback) {
	auto handle = _handle;
	return handle ? handle->send(bytes, dst, sprt::move(callback)) : Status::ErrorCancelled;
}
Status DatagramEndpoint::reply(const sprt::dispatch::DatagramPacket &packet, BytesView bytes,
		Function<void(Status)> &&callback) {
	if (packet.ancillaryTruncated || !packet.local.isValid()) {
		return Status::ErrorInvalidArguemnt;
	}
	sprt::dispatch::DatagramDestination dst;
	dst.peer = packet.peer;
	if (_capabilities.packetInfo) {
		dst.source = packet.local;
		dst.interfaceIndex = packet.interfaceIndex;
	}
	return send(bytes, dst, sprt::move(callback));
}
Status DatagramEndpoint::whenWritable(size_t bytes, Function<void(Status)> &&callback) {
	auto handle = _handle;
	return handle ? handle->whenWritable(bytes, sprt::move(callback)) : Status::ErrorCancelled;
}

Status TcpConnection::shutdownWrite() {
	if (!_stream) {
		return Status::ErrorCancelled;
	}
	if (sprt::dispatch::Thread::getCurrentThreadId() != _actor->threadId) {
		return Status::ErrorNotPermitted;
	}
	Rc<TcpConnection> saved(this);
	auto stream = _stream;
	_writeShutdown = true;
	if (_writable) {
		_server->_data->scheduleWritable(*_actor);
	}
	return stream->shutdownWrite();
}
void TcpConnection::cancel() {
	if (_stream && sprt::dispatch::Thread::getCurrentThreadId() == _actor->threadId) {
		auto stream = _stream;
		stream->cancel();
	}
}
void TcpConnection::setCloseCallback(Function<void(Status)> &&cb) {
	if (_stream) {
		_close = sprt::move(cb);
	}
}

bool OperationLease::init(Server *server) {
	_server = server;
	return true;
}
OperationLease::~OperationLease() {
	if (_server) {
		auto d = _server->_data;
		{
			sprt::unique_lock lock(d->commands);
			--d->leases;
		}
		d->postControl([d] { d->tryDrain(); });
	}
}

Server::~Server() { delete _data; }
bool Server::init(ServerConfig &&config, Looper *control, Looper *borrowed) {
	if (!control) {
		return false;
	}
	_data = new ServerData(this, sprt::move(config), control, borrowed);
	return true;
}
ServerState Server::getState() const { return _data->state.load(); }
Status Server::startAsync(Function<void(StartResult)> &&cb) {
	if (!cb) {
		return Status::ErrorInvalidArguemnt;
	}
	auto d = _data;
	sprt::unique_lock lock(d->commands);
	if (d->stopAccepted || d->state.load() != ServerState::Created) {
		return Status::ErrorAlreadyPerformed;
	}
	d->state.store(ServerState::Starting);
	d->keepAlive = this;
	d->started = sprt::move(cb);
	auto status = d->control->performOnThread([d] { d->start(); }, this, false);
	if (status != Status::Ok) {
		d->state.store(ServerState::Created);
		d->started = nullptr;
		d->keepAlive = nullptr;
	}
	return status;
}
Status Server::stopAsync(TimeInterval timeout, Function<void(StopResult)> &&cb) {
	if (!cb) {
		return Status::ErrorInvalidArguemnt;
	}
	auto d = _data;
	sprt::unique_lock lock(d->commands);
	auto status = d->control->performOnThread([d, timeout, cb = sprt::move(cb)]() mutable {
		if (!d->keepAlive && d->state.load() != ServerState::Stopped) {
			d->keepAlive = d->owner;
		}
		d->stop(timeout, sprt::move(cb));
	}, this, false);
	if (status == Status::Ok) {
		d->stopAccepted = true;
	}
	return status;
}
Status Server::whenDrained(Function<void()> &&cb) {
	if (!cb) {
		return Status::ErrorInvalidArguemnt;
	}
	auto d = _data;
	return d->control->performOnThread([d, cb = sprt::move(cb)]() mutable {
		auto state = d->state.load();
		if (state == ServerState::Stopped || state == ServerState::Failed) {
			cb();
		} else {
			d->drained.emplace_back(sprt::move(cb));
		}
	}, this, false);
}
ExecutionStats Server::getExecutionStats() const {
	return {_data->rejectedHandoffs.load(), _data->rejectedLogic.load(),
		_data->droppedDatagrams.load()};
}

RuntimeStats Server::getRuntimeStats() const {
	auto data = _data;
	sprt::unique_lock lock(data->workMutex);
	return {
		.connections = data->sessions.load(),
		.requests = data->requests.load(),
		.handshakes = data->handshakes.load(),
		.handoffs = data->handoffs.load(),
		.logicJobs = data->logicCount,
		.logicBytes = data->logicBytes,
		.databaseJobs = data->databaseJobs,
		.databaseBytes = data->databaseBytes,
		.datagramsIn = data->udpInCount,
		.datagramBytesIn = data->udpInBytes,
		.datagramsOut = data->udpOutCount,
		.datagramBytesOut = data->udpOutBytes,
		.outputBytes = data->reserved.load(),
		.bufferedBodyBytes = data->httpBuffered.load(),
		.codecBytes = data->codecBytes.load(),
	};
}

Rc<OperationLease> Server::acquireOperation() {
	auto d = _data;
	sprt::unique_lock lock(d->commands);
	if (d->state.load() != ServerState::Ready) {
		return nullptr;
	}
	auto lease = Rc<OperationLease>::alloc();
	lease->init(this);
	if (lease) {
		++d->leases;
	}
	return lease;
}

} // namespace stappler::webserver
