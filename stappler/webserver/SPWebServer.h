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

#ifndef XENOLITH_STAPPLER_WEBSERVER_SPWEBSERVER_H_
#define XENOLITH_STAPPLER_WEBSERVER_SPWEBSERVER_H_

#include "SPCommon.h"
#include "SPDataValue.h"
#include "SPDbTransaction.h"
#include "SPDbScheme.h"
#include <sprt/runtime/dispatch/looper.h>
#include <sprt/runtime/dispatch/handle.h>
#include <sprt/runtime/mem/context.h>
#include <sprt/cxx/atomic>
#include <sprt/cxx/thread>
#include <sprt/cxx/optional>

namespace STAPPLER_VERSIONIZED stappler::webserver {

using Bytes = memory::StandardInterface::BytesType;
using String = memory::StandardInterface::StringType;
template <typename T>
using Vector = memory::StandardInterface::VectorType<T>;
template <typename T>
using Function = memory::StandardInterface::FunctionType<T>;
using JsonValue = data::ValueTemplate<memory::StandardInterface>;
using sprt::Status;
using sprt::dispatch::Looper;

class Server;
class Host;
class HostComponent;
class RequestHandler;
class HttpConnection;
class TcpConnection;
class DatagramEndpoint;
class DatagramSender;
struct WorkerActor;
struct LogicJob;
struct DatagramWork;
class OperationLease;
struct ServerData;

enum class ServerState {
	Created,
	Starting,
	Ready,
	Draining,
	Stopped,
	Failed
};
enum class Error {
	None,
	InvalidConfig,
	UnsupportedPlatform,
	UnsupportedBackend,
	MissingCapability,
	BindFailed,
	TlsIdentityInvalid,
	DatabaseFailed,
	QueueFull,
	Cancelled,
	Timeout,
	IoError
};
enum class EndpointProtocol {
	Tcp,
	Http,
	Https,
	Http3,
	Datagram
};
enum class ExecutionMode {
	Inline,
	ConnectionWorker,
	LogicWorker
};

struct ComponentConfig {
	String id;
	Function<Rc<HostComponent>()> factory;
};
enum class SessionAccess { Ignore, Optional, Required };
struct ResourceScheme {
	String alias;
	String scheme;
};
struct ResourceRoute {
	String path;
	String scheme;
	Vector<ResourceScheme> schemes;
	JsonValue filter;
	SessionAccess session = SessionAccess::Ignore;
	Vector<db::AccessRoleId> roles;
	bool legacyMethods = false;
};
struct RouteConfig {
	String path;
	Vector<String> methods;
	Function<Rc<RequestHandler>()> factory;
	Vector<String> requestTrailers;
	bool prefix = false;
	SessionAccess session = SessionAccess::Ignore;
	bool basic = false;
	Vector<db::AccessRoleId> roles;
	bool resourceLegacyMethods = false;
	bool resourceRoute = false;
};
struct HttpLimits {
	size_t expansionRatio = 64;
	size_t codecMemory = 128 * 1'024 * 1'024;
	size_t target = 8 * 1'024;
	size_t headers = 64 * 1'024;
	size_t wireBody = 64 * 1'024 * 1'024;
	size_t body = 64 * 1'024 * 1'024;
	size_t bufferedBody = 1'024 * 1'024;
	size_t serverBufferedBody = 16 * 1'024 * 1'024;
	TimeInterval headersTimeout = TimeInterval::seconds(15);
	TimeInterval progressTimeout = TimeInterval::seconds(30);
};
class SP_PUBLIC DatabaseRegistry : public memory::AllocPool {
public:
	db::Scheme *add(StringView, db::Scheme::Options = db::Scheme::Options::None,
			uint32_t version = 0);
	const db::Scheme *find(StringView) const;

private:
	friend struct DatabaseStore;
	db::Map<StringView, const db::Scheme *> _schemes;
};
struct DatabaseMigration {
	uint32_t version = 0;
	String sql;
};
struct StorageConfig {
	String root;
	String stagingRoot;
	size_t maxFileBytes = 64 * 1024 * 1024;
};
struct DatabaseConfig {
	String id;
	String path;
	Function<Status(DatabaseRegistry &)> registerSchemes;
	Vector<DatabaseMigration> migrations;
	sprt::optional<StorageConfig> storage;
};
struct DatabaseLimits {
	size_t jobs = 256;
	size_t bytes = 4 * 1'024 * 1'024;
	TimeInterval queueTimeout = TimeInterval::seconds(5);
	TimeInterval executionTimeout = TimeInterval::seconds(5);
};
struct SessionConfig {
	String prefix = "/auth";
	bool allowHttp = false;
	TimeInterval idleTimeout = TimeInterval::seconds(1'800);
	TimeInterval absoluteTimeout = TimeInterval::seconds(86'400);
	TimeInterval cleanupInterval = TimeInterval::seconds(60);
	Function<db::AccessRoleId(const db::User &)> resolveRole;
};
struct HostConfig {
	String id;
	Vector<ComponentConfig> components;
	Vector<String> authorities;
	Vector<RouteConfig> routes;
	String database;
	String documentRoot;
	sprt::optional<SessionConfig> sessions;
	Vector<ResourceRoute> resources;
};
enum class DatagramDelivery {
	Inline,
	Worker
};
struct WorkerConfig {
	size_t ownedCount = 0;
	Vector<Rc<Looper>> borrowed;
};
struct TlsIdentity {
	String id;
	Bytes chain;
	Bytes key;
};
struct TlsBinding {
	String host;
	String identity;
};
struct TlsName {
	String name;
	TlsBinding binding;
};
struct TlsEndpointConfig {
	TlsBinding fallback;
	Vector<TlsName> names;
};
struct Http3Limits {
	size_t requestStreams = 64;
	size_t qpackCapacity = 4 * 1024;
	size_t qpackBlockedStreams = 8;
};
struct EndpointConfig {
	String id;
	String address = "127.0.0.1";
	uint16_t port = 0;
	EndpointProtocol protocol = EndpointProtocol::Tcp;
	String host;
	String component;
	uint32_t backlog = 128;
	Vector<String> httpHosts;
	TlsEndpointConfig tls;
	String advertiseHttp3Endpoint;
	String sharePortWithHttps;
	DatagramDelivery datagramDelivery = DatagramDelivery::Inline;
	size_t datagramMaxPayload = 65'507;
	size_t datagramQueuePackets = 1'024;
	size_t datagramQueueBytes = 4 * 1'024 * 1'024;
};
struct RequestCompletion {
	uint64_t connectionId = 0;
	uint64_t requestId = 0;
	StringView endpoint;
	EndpointProtocol protocol = EndpointProtocol::Http;
	uint16_t responseStatus = 0;
	bool cancelled = false;
};

struct ServerConfig {
	ExecutionMode execution = ExecutionMode::Inline;
	WorkerConfig connectionWorkers;
	WorkerConfig logicWorkers;
	sprt::dispatch::QueueEngine ownedBackends = sprt::dispatch::QueueEngine::Any;
	size_t maxPendingHandoffs = 256;
	size_t maxLogicJobs = 256;
	size_t maxLogicBytes = 4 * 1'024 * 1'024;
	size_t maxDatagramPackets = 1'024;
	size_t maxDatagramBytes = 4 * 1'024 * 1'024;
	Function<void(Error, Status)> errorCallback;
	Vector<HostConfig> hosts;
	Vector<EndpointConfig> endpoints;
	HttpLimits http;
	Http3Limits http3;
	Vector<DatabaseConfig> databases;
	DatabaseLimits databaseLimits;
	Vector<TlsIdentity> tlsIdentities;
	size_t maxHandshakes = 128;
	TimeInterval handshakeTimeout = TimeInterval::seconds(10);
	size_t maxConnections = 1'024;
	// Limits for TCP bytes queued in user space.
	size_t connectionOutputLimit = 1'024 * 1'024;
	size_t serverOutputLimit = 64 * 1'024 * 1'024;
	// Invoked on the request's network owner after response submission or cancellation.
	// Connection workers can invoke it concurrently. The endpoint view is scoped to the call.
	Function<void(const RequestCompletion &)> requestCompleted;
};
struct ServerCapabilities {
	sprt::dispatch::QueueEngine backend = sprt::dispatch::QueueEngine::None;
	bool tcp = true;
	bool http = false;
	bool tls = false;
	bool http3 = false;
	bool datagram = false;
	bool compression = false;
	bool connectionWorker = false;
	bool logicWorker = false;
};
struct BoundEndpoint {
	String id;
	String address;
	uint16_t port = 0;
	EndpointProtocol protocol = EndpointProtocol::Tcp;
	sprt::dispatch::DatagramCapabilities datagram;
};
struct StartResult {
	Status status = Status::Ok;
	Error error = Error::None;
	String message;
	String endpoint;
	Vector<BoundEndpoint> endpoints;
	ServerCapabilities capabilities;
};
struct StopResult {
	Status status = Status::Ok;
	bool drained = true;
	size_t cancelledConnections = 0;
	size_t cancelledJobs = 0;
};
struct ExecutionStats {
	size_t rejectedHandoffs = 0;
	size_t rejectedLogic = 0;
	size_t droppedDatagrams = 0;
};
struct RuntimeStats {
	size_t connections = 0, requests = 0, handshakes = 0, handoffs = 0;
	size_t logicJobs = 0, logicBytes = 0, databaseJobs = 0, databaseBytes = 0;
	size_t datagramsIn = 0, datagramBytesIn = 0, datagramsOut = 0, datagramBytesOut = 0;
	size_t outputBytes = 0, bufferedBodyBytes = 0, codecBytes = 0;
};

struct WriteResult {
	Status status = Status::Ok;
	size_t acceptedBytes = 0;
};

class SP_PUBLIC CancellationToken : public Ref {
public:
	bool init(CancellationToken *parent = nullptr, CancellationToken *request = nullptr) {
		_parent = parent;
		_request = request;
		return true;
	}
	void cancel() { _cancelled.store(true); }
	bool isCancelled() const {
		return _cancelled.load() || (_parent && _parent->isCancelled())
				|| (_request && _request->isCancelled());
	}

private:
	sprt::atomic<bool> _cancelled = false;
	Rc<CancellationToken> _parent;
	Rc<CancellationToken> _request;
};

class SP_PUBLIC ClientContext : public Ref {
public:
	bool init(Host *, uint64_t);
	sprt::thread::id getAcceptThreadId() const { return _acceptThread; }
	sprt::thread::id getOwnerThreadId() const { return _ownerThread; }
	Host *getHost() const { return _host; }
	uint64_t getId() const { return _id; }
	const sprt::dispatch::SocketAddress &getPeerAddress() const { return _peer; }
	CancellationToken *getCancellation() const { return _cancellation; }

private:
	friend struct ServerData;
	sprt::thread::id _acceptThread;
	sprt::thread::id _ownerThread;
	sprt::dispatch::SocketAddress _peer;
	Rc<Host> _host;
	Rc<CancellationToken> _cancellation;
	uint64_t _id = 0;
};

// HTTP field names in parsed requests are lowercase. Duplicates retain their wire order.
struct HttpField {
	String name;
	String value;
};
enum class ContentCoding { Identity, Gzip, Brotli };
struct RequestHead {
	String method;
	String rawTarget;
	String path;
	String query;
	String authority;
	Vector<HttpField> headers;
	bool acceptsTrailers = false;
	bool secure = false;
	ContentCoding contentCoding = ContentCoding::Identity;
};
struct DbPrincipal {
	int64_t userId = 0;
	db::AccessRoleId role = db::AccessRoleId::Nobody;
};
enum class Authentication { Anonymous, Session, Basic };
struct SessionSnapshot {
	uint64_t version = 0;
	uint64_t expiresAt = 0;
	uint64_t absoluteExpiresAt = 0;
	JsonValue data;
};
enum class SessionChange { Save, Touch, Revoke };

class SP_PUBLIC RequestContext : public Ref {
public:
	bool init(ClientContext *, uint64_t, Host * = nullptr,
			sprt::optional<RequestHead> = sprt::nullopt);
	const RequestHead *getHead() const { return _head ? &*_head : nullptr; }
	Host *getHost() const { return _host; }
	ClientContext *getClient() const { return _client; }
	uint64_t getId() const { return _id; }
	CancellationToken *getCancellation() const { return _cancellation; }

	Authentication getAuthentication() const { return _authentication; }
	const DbPrincipal &getPrincipal() const { return _principal; }
	const SessionSnapshot *getSession() const { return _session ? &*_session : nullptr; }
	Status saveSession(const db::Transaction &, JsonValue) const;
	Status touchSession(const db::Transaction &) const;
	Status revokeSession(const db::Transaction &) const;

private:
	Rc<ClientContext> _client;
	Rc<Host> _host;
	friend class HttpConnection;
	friend struct DatabaseStore;
	Status changeSession(const db::Transaction &, SessionChange, JsonValue) const;
	sprt::optional<RequestHead> _head;
	Authentication _authentication = Authentication::Anonymous;
	DbPrincipal _principal;
	sprt::optional<SessionSnapshot> _session;
	Bytes _sessionDigest;
	Bytes _csrf;
	Rc<CancellationToken> _cancellation;
	uint64_t _id = 0;
};

enum class BodyMode {
	Stream,
	Bytes,
	Json,
	Form
};
struct RequestDecision {
	uint16_t rejectStatus = 403; // Zero permits the request.
	BodyMode body = BodyMode::Bytes;
};
struct Request {
	Rc<RequestContext> context;
	const RequestHead &getHead() const { return *context->getHead(); }
	BodyMode bodyMode = BodyMode::Bytes;
	Bytes body;
	JsonValue json;
	Vector<HttpField> form;
	Vector<HttpField> trailers;
};
struct ResponseHead {
	uint16_t status = 200;
	Vector<HttpField> headers;
	sprt::optional<uint64_t> contentLength;
	Vector<String> trailerNames;
};
struct BodyPart {
	Bytes bytes;
	Vector<HttpField> trailers;
	bool eof = false;
	Status status = Status::Ok;
	bool flush = false;
};
// Called in the request executor. Return at most maxBytes and make progress or set eof.
enum class CompressionPolicy { Disabled, Auto };
struct ResponsePlan {
	ResponseHead head;
	Function<BodyPart(size_t, const CancellationToken &)> next;
	CompressionPolicy compression = CompressionPolicy::Disabled;
};

struct LogicResult {
	Status status = Status::Ok;
	Bytes bytes;
};
struct DbResult {
	Status status = Status::Ok;
	Bytes bytes;
	bool committed = false;
};
struct RequestAction;
struct DbStep {
	Bytes input;
	size_t maxResultBytes = 0;
	DbPrincipal principal;
	bool useRequestPrincipal = true;
	// Error status rolls back. Use owned input and do not keep pool objects or the transaction.
	Function<LogicResult(const db::Transaction &, const DatabaseRegistry &, const Bytes &,
			const CancellationToken &)> execute;
	Function<RequestAction(const Request &, DbResult &&)> resume;
	// Runs on the database executor after execution. The second argument confirms autocommit.
	Function<void(bool committed, bool clean)> resolved;
};

struct RequestAction {
	ResponsePlan response;
	sprt::optional<DbStep> database;
	RequestAction() = default;
	RequestAction(ResponsePlan value) : response(sprt::move(value)) { }
	RequestAction(DbStep step) : database(sprt::move(step)) { }
};

// The connection owner drives the writer. Request handlers return a ResponsePlan.
// write reports consumed payload bytes. ErrorBusy requires waiting for credit before retrying.
class SP_PUBLIC ResponseWriter {
public:
	virtual ~ResponseWriter() = default;
	virtual Status start(const ResponseHead &) = 0;
	virtual WriteResult write(BytesView) = 0;
	virtual Status whenWritable(Function<void(Status)> &&) = 0;
	virtual Status finish(const Vector<HttpField> &) = 0;
	virtual void cancel() = 0;
};

class SP_PUBLIC RequestHandler : public Ref {
public:
	bool init() { return true; }
	virtual RequestDecision handleHeaders(const RequestHead &) { return {}; }
	// The view is valid for this callback. A nonzero return rejects the request.
	virtual uint16_t handleBody(BytesView) { return 0; }
	virtual ResponsePlan handleRequest(const Request &) {
		ResponsePlan response;
		response.head.status = 500;
		return response;
	}
	virtual RequestAction handleRequestStep(const Request &request) { return handleRequest(request); }
};

struct LogicJob {
	Bytes input;
	size_t maxResultBytes = 0;
	Rc<RequestContext> request;
	Function<LogicResult(const Bytes &, const CancellationToken &)> execute;
	Function<void(LogicResult)> complete;
};
struct DatagramWork {
	Bytes payload;
	sprt::dispatch::SocketAddress peer;
	sprt::dispatch::SocketAddress local;
	uint32_t interfaceIndex = 0;
	int8_t ecn = -1;
	bool truncated = false;
	bool ancillaryTruncated = false;
	sprt::thread::id ingressThread;
	Rc<CancellationToken> cancellation;
};

// Usable only during handleDatagramWorker, on that worker.
class SP_PUBLIC DatagramSender {
public:
	Status send(BytesView, const sprt::dispatch::DatagramDestination &);
	Status reply(BytesView);
	DatagramSender(const DatagramSender &) = delete;
	DatagramSender &operator=(const DatagramSender &) = delete;

private:
	friend struct ServerData;
	DatagramSender(const DatagramWork &, bool,
			Function<Status(BytesView, const sprt::dispatch::DatagramDestination &)> &&);
	const DatagramWork &_packet;
	bool _packetInfo = false;
	Function<Status(BytesView, const sprt::dispatch::DatagramDestination &)> _send;
};

// Stack-only. Uses the calling executor's pool; never carries a transaction across awaits.
class SP_PUBLIC ScopedContext {
public:
	static const ScopedContext *getCurrent();
	explicit ScopedContext(Host *, ClientContext * = nullptr, RequestContext * = nullptr);
	~ScopedContext();
	ScopedContext(const ScopedContext &) = delete;
	ScopedContext &operator=(const ScopedContext &) = delete;
	Host *getHost() const { return _host; }
	ClientContext *getClient() const { return _client; }
	RequestContext *getRequest() const { return _request; }

private:
	const ScopedContext *_previous;
	Host *_host;
	ClientContext *_client;
	RequestContext *_request;
	sprt::memory::context<sprt::memory::pool_t *> _pool;
};

class SP_PUBLIC HostComponent : public Ref {
public:
	virtual bool init() { return true; }
	virtual Status handleStart(Host &) { return Status::Ok; }
	virtual void handleStop(Host &) { }
	virtual void handleAccept(Rc<TcpConnection> &&);
	virtual void handleDatagramWorker(const DatagramWork &, DatagramSender &) { }
	virtual void handleDatagram(DatagramEndpoint &, const sprt::dispatch::DatagramPacket &) { }
};

class SP_PUBLIC Host : public Ref {
public:
	bool init(Server *, StringView);
	StringView getId() const { return _id; }
	Server *getServer() const { return _server; }

private:
	friend struct ServerData;
	Rc<Server> _server;
	String _id;
};

// All operations belong to ingress. A retained endpoint returns ErrorCancelled after stop.
class SP_PUBLIC DatagramEndpoint : public Ref {
public:
	Status send(BytesView, const sprt::dispatch::DatagramDestination &,
			Function<void(Status)> && = {});
	Status reply(const sprt::dispatch::DatagramPacket &, BytesView, Function<void(Status)> && = {});
	Status whenWritable(size_t bytes, Function<void(Status)> &&);
	sprt::dispatch::DatagramCapabilities getCapabilities() const { return _capabilities; }
	const sprt::dispatch::SocketAddress &getAddress() const { return _address; }

private:
	friend struct ServerData;
	Rc<sprt::dispatch::DatagramHandle> _handle;
	sprt::dispatch::SocketAddress _address;
	sprt::dispatch::DatagramCapabilities _capabilities;
};

// All I/O methods and callbacks belong to the connection owner. The runtime handle is private.
class SP_PUBLIC TcpConnection : public Ref {
public:
	virtual ~TcpConnection();
	ClientContext *getContext() const { return _context; }
	bool isClosed() const { return !_stream; }
	Status read(Function<Status(BytesView)> &&);
	Status submitLogic(LogicJob &&);
	WriteResult write(BytesView);
	size_t getPendingWriteBytes() const { return _reserved; }
	Status whenWritable(Function<void(Status)> &&);
	Status pauseRead();
	Status resumeRead();
	Status shutdownWrite();
	void cancel();
	void setCloseCallback(Function<void(Status)> &&);

private:
	friend struct ServerData;
	friend class Rc<TcpConnection>;
	friend class HttpConnection;
	Status submitWork(size_t, Rc<RequestContext>, Function<void(const CancellationToken &)> &&,
			Function<void()> &&, bool http = false, WorkerActor *worker = nullptr);
	bool init(Server *, Host *, uint64_t, Rc<sprt::dispatch::StreamHandle> &&);
	Server *_server = nullptr;
	WorkerActor *_actor = nullptr;
	WorkerActor *_httpWorker = nullptr;
	Function<void()> _drain;
	Rc<Ref> _admission;
	Rc<CancellationToken> _logicToken;
	uint64_t _logicGeneration = 0;
	size_t _provisional = 0;
	Rc<ClientContext> _context;
	Rc<sprt::dispatch::StreamHandle> _stream;
	Function<void(Status)> _close;
	Function<void(Status)> _writable;
	size_t _reserved = 0;
	Status _terminalStatus = Status::Ok;
	bool _writeShutdown = false;
};

// Pins started work. Its owner must release it on an executor that survives ingress failure;
// do not make final release depend solely on a queued ingress callback.
class SP_PUBLIC OperationLease : public Ref {
public:
	virtual ~OperationLease();

private:
	friend class Server;
	friend class Rc<OperationLease>;
	bool init(Server *);
	Rc<Server> _server;
};

class SP_PUBLIC Server : public Ref {
public:
	virtual ~Server();
	// A null ingress creates a dedicated runtime thread. Borrowed loops remain application-owned.
	bool init(ServerConfig &&, Looper *control, Looper *borrowedIngress = nullptr);
	Status startAsync(Function<void(StartResult)> &&);
	Status stopAsync(TimeInterval, Function<void(StopResult)> &&);
	Status whenDrained(Function<void()> &&);
	ServerState getState() const;
	ExecutionStats getExecutionStats() const;
	// Independent gauges sampled during this call. All gauges are zero after drain.
	RuntimeStats getRuntimeStats() const;
	Rc<OperationLease> acquireOperation();

private:
	friend struct ServerData;
	friend struct QuicServerAccess;
	friend class TcpConnection;
	friend class OperationLease;
	ServerData *_data = nullptr;
};

} // namespace stappler::webserver
#endif
