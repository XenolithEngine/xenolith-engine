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


namespace {

bool httpMethods(const RouteConfig &route, StringView method) {
	return httpHas(route.methods, method) || (method == "HEAD" && httpHas(route.methods, "GET"));
}

String httpAllow(const Vector<const RouteConfig *> &routes, bool options) {
	Vector<String> methods;
	auto add = [&](StringView method) {
		if (!httpHas(methods, method)) {
			methods.emplace_back(httpCopy(method));
		}
	};
	for (auto route : routes) {
		for (const auto &method : route->methods) {
			add(method);
			if (method == "GET") {
				add("HEAD");
			}
		}
	}
	if (options) {
		add("OPTIONS");
	}
	String out;
	for (const auto &method : methods) {
		if (!out.empty()) {
			out.append(", ");
		}
		out.append(method);
	}
	return out;
}

bool httpValidateRoutes(HostConfig &host) {
	for (size_t i = 0; i < host.routes.size(); ++i) {
		auto &route = host.routes[i];
		String path;
		if (!route.factory || route.methods.empty() || !StringView(route.path).starts_with('/')
				|| !httpPath(route.path, path)) {
			return false;
		}
		route.path = sprt::move(path);
		if (route.prefix && route.path.size() > 1 && route.path.back() == '/') {
			return false;
		}
		for (const auto &method : route.methods) {
			if (!httpToken(method) || method == "CONNECT") {
				return false;
			}
			for (size_t j = 0; j < i; ++j) {
				auto &other = host.routes[j];
				if (route.path == other.path && route.prefix == other.prefix
						&& httpHas(other.methods, method)) {
					return false;
				}
			}
		}
		for (auto &name : route.requestTrailers) {
			name = httpLowercase(name);
			if (!httpTrailer(name)) {
				return false;
			}
		}
	}
	return true;
}

bool httpBindHosts(const ServerConfig &config, const EndpointConfig &endpoint,
		Vector<HttpHostBinding> &out) {
	if (endpoint.httpHosts.empty()) {
		return false;
	}
	for (const auto &id : endpoint.httpHosts) {
		size_t index = 0;
		while (index < config.hosts.size() && config.hosts[index].id != id) { ++index; }
		if (index == config.hosts.size() || config.hosts[index].authorities.empty()) {
			return false;
		}
		for (const auto &value : config.hosts[index].authorities) {
			HttpAuthority entry;
			if (!httpAuthority(value, entry)) {
				return false;
			}
			for (const auto &old : out) {
				if (old.authority.name == entry.name
						&& (!old.authority.port || !entry.port
								|| old.authority.port == entry.port)) {
					return false;
				}
			}
			out.emplace_back(HttpHostBinding{sprt::move(entry), index});
		}
	}
	return true;
}

StringView httpReason(uint16_t status) {
	switch (status) {
	case 200: return "OK";
	case 204: return "No Content";
	case 205: return "Reset Content";
	case 304: return "Not Modified";
	case 400: return "Bad Request";
	case 401: return "Unauthorized";
	case 403: return "Forbidden";
	case 409: return "Conflict";
	case 404: return "Not Found";
	case 405: return "Method Not Allowed";
	case 406: return "Not Acceptable";
	case 408: return "Request Timeout";
	case 413: return "Content Too Large";
	case 414: return "URI Too Long";
	case 415: return "Unsupported Media Type";
	case 417: return "Expectation Failed";
	case 421: return "Misdirected Request";
	case 431: return "Request Header Fields Too Large";
	case 500: return "Internal Server Error";
	case 501: return "Not Implemented";
	case 503: return "Service Unavailable";
	case 504: return "Gateway Timeout";
	case 505: return "HTTP Version Not Supported";
	default: return {};
	}
}

struct Http3Output : Ref {
	virtual Status headers(const ResponseHead &, bool suppress) = 0;
	virtual WriteResult data(BytesView) = 0;
	virtual Status whenWritable(Function<void(Status)> &&) = 0;
	virtual Status finish(const Vector<HttpField> &) = 0;
	virtual void sendContinue() = 0;
	virtual void consume(size_t) = 0;
	virtual void cancel() = 0;
};

class HttpWriter final : public ResponseWriter {
public:
	static constexpr size_t maxFields = HttpBlock;
	explicit HttpWriter(HttpTransport *client) : _client(client) { }
	explicit HttpWriter(Http3Output *stream) : _h3(stream) { }

	void reset(bool head, bool close, bool trailers) {
		_head = head;
		_close = close;
		_acceptTrailers = trailers;
		_fixed = _chunked = _started = _finished = _suppressed = false;
		_remaining = 0;
		_names.clear();
	}
	Status start(const ResponseHead &head) override {
		if (_started || busy() || head.status < 200 || head.status > 599) {
			return Status::ErrorInvalidArguemnt;
		}
		bool suppressed = _head || head.status == 204 || head.status == 205 || head.status == 304;
		bool chunked = !suppressed && !head.contentLength;
		Vector<String> names;
		size_t namesBytes = 0;
		for (const auto &name : head.trailerNames) {
			if (name.size() > maxFields - namesBytes) {
				return Status::ErrorBufferOverflow;
			}
			namesBytes += name.size();
			auto lower = httpLowercase(name);
			if ((!chunked && !_h3) || suppressed || !_acceptTrailers || !httpTrailer(lower) || httpHas(names, lower)
					|| names.size() >= 64) {
				return Status::ErrorInvalidArguemnt;
			}
			names.emplace_back(sprt::move(lower));
		}
		_names = sprt::move(names);
		_chunked = chunked && !_h3;
		_suppressed = suppressed;
		_fixed = !suppressed && bool(head.contentLength);
		_remaining = head.contentLength ? *head.contentLength : 0;
		if (_h3) {
			if (!checkHttp3Fields(head.headers, true)) { return Status::ErrorInvalidArguemnt; }
			auto status = _h3->headers(head, suppressed);
			_started = status == Status::Ok;
			return status;
		}
		auto text =
				mem_std::toString("HTTP/1.1 ", head.status, " ", httpReason(head.status), "\r\n");
		for (const auto &field : head.headers) {
			if (!validName(field.name, true) || !appendField(text, field)) {
				return Status::ErrorInvalidArguemnt;
			}
		}
		if (_close) {
			text.append("Connection: close\r\n");
		}
		if (head.status == 205) {
			text.append("Content-Length: 0\r\n");
		} else if (head.status != 204 && head.contentLength) {
			text.append(mem_std::toString("Content-Length: ", *head.contentLength, "\r\n"));
		} else if (chunked) {
			text.append("Transfer-Encoding: chunked\r\n");
		}
		if (!_names.empty()) {
			text.append("Trailer: ");
			for (size_t i = 0; i < _names.size(); ++i) {
				if (i) {
					text.append(", ");
				}
				text.append(_names[i]);
			}
			text.append("\r\n");
		}
		text.append("\r\n");
		if (text.size() > maxFields) {
			return Status::ErrorBufferOverflow;
		}
		_started = true;
		_frame = sprt::move(text);
		return Status::Ok;
	}
	WriteResult write(BytesView bytes) override {
		if (!_started || _finished || _suppressed || (_fixed && bytes.size() > _remaining)) {
			return {Status::ErrorInvalidArguemnt, 0};
		}
		if (busy()) {
			return {Status::ErrorBusy, 0};
		}
		size_t n = sprt::min(bytes.size(), HttpBlock);
		if (!n) {
			return {};
		}
		if (_chunked) {
			constexpr char hex[] = "0123456789abcdef";
			char prefix[16];
			size_t pos = sizeof(prefix);
			for (auto len = n; len; len >>= 4) { prefix[--pos] = hex[len & 15]; }
			_frame.append(prefix + pos, sizeof(prefix) - pos);
			_frame.append("\r\n");
		}
		_frame.append(reinterpret_cast<const char *>(bytes.data()), n);
		if (_chunked) {
			_frame.append("\r\n");
		}
		if (_fixed) {
			_remaining -= n;
		}
		return {n == bytes.size() ? Status::Ok : Status::ErrorBusy, n};
	}
	Status whenWritable(Function<void(Status)> &&callback) override {
		return _h3 ? _h3->whenWritable(sprt::move(callback)) : _client->whenWritable(sprt::move(callback));
	}
	Status finish(const Vector<HttpField> &trailers) override {
		if (!_started || _finished || (_fixed && _remaining) || (!_chunked && !_h3 && !trailers.empty())) {
			return Status::ErrorInvalidArguemnt;
		}
		if (busy()) {
			return Status::ErrorBusy;
		}
		if (_chunked) {
			String text("0\r\n");
			if (trailers.size() > 64) {
				return Status::ErrorBufferOverflow;
			}
			for (const auto &field : trailers) {
				if (field.name.size() > maxFields || !httpHas(_names, httpLowercase(field.name))
						|| !appendField(text, field)) {
					return Status::ErrorInvalidArguemnt;
				}
			}
			text.append("\r\n");
			_frame = sprt::move(text);
		}
		if (_h3) {
			if (trailers.size() > 64 || !checkHttp3Fields(trailers, false)) {
				return Status::ErrorInvalidArguemnt;
			}
			for (const auto &field : trailers) {
				if (!httpHas(_names, httpLowercase(field.name))) {
					return Status::ErrorInvalidArguemnt;
				}
			}
			auto result = _h3->finish(trailers);
			if (result != Status::Ok) { return result; }
		}
		_finished = true;
		return Status::Ok;
	}
	void cancel() override { if (_h3) { _h3->cancel(); } else { _client->cancel(); } }

	bool busy() const { return !_frame.empty(); }
	bool suppressed() const { return _suppressed; }
	bool started() const { return _started; }
	void sendContinue() { if (_h3) { _h3->sendContinue(); } else { _frame = "HTTP/1.1 100 Continue\r\n\r\n"; } }

	WriteResult flush() {
		if (!busy()) {
			return {};
		}
		auto bytes = BytesView(reinterpret_cast<const uint8_t *>(_frame.data()) + _offset,
				_frame.size() - _offset);
		auto result = _h3 ? _h3->data(bytes) : _client->write(bytes);
		_offset += result.acceptedBytes;
		if (_offset == _frame.size()) {
			_frame.clear();
			_offset = 0;
		}
		return result;
	}

private:
	static bool validName(StringView name, bool head) {
		if (!httpToken(name)) { return false; }
		if (head) {
			auto lower = httpLowercase(name);
			for (StringView reserved : {"connection", "content-length", "transfer-encoding",
					 "trailer", "upgrade", "keep-alive", "proxy-connection", "te"}) {
				if (lower == reserved) { return false; }
			}
		}
		return true;
	}

	static bool checkHttp3Fields(const Vector<HttpField> &fields, bool head) {
		// Reserve space for the status and generated Content-Length.
		size_t remaining = maxFields - (head ? 128 : 0);
		for (auto &field : fields) {
			if (remaining < 32 || field.name.size() > remaining - 32
					|| field.value.size() > remaining - 32 - field.name.size()
					|| !validName(field.name, head) || !httpFieldValue(field.value)) {
				return false;
			}
			remaining -= field.name.size() + field.value.size() + 32;
		}
		return true;
	}

	static bool appendField(String &text, const HttpField &field) {
		if (text.size() + 6 > maxFields || field.name.size() > maxFields - text.size() - 6
				|| field.value.size() > maxFields - text.size() - 6 - field.name.size()
				|| !httpToken(field.name) || !httpFieldValue(field.value)) {
			return false;
		}
		text.append(field.name);
		text.append(": ");
		text.append(field.value);
		text.append("\r\n");
		return true;
	}

	HttpTransport *_client = nullptr;
	Http3Output *_h3 = nullptr;
	String _frame;
	size_t _offset = 0;
	Vector<String> _names;
	uint64_t _remaining = 0;
	bool _head = false, _close = false, _acceptTrailers = false;
	bool _fixed = false, _chunked = false, _started = false, _finished = false, _suppressed = false;
};

struct HttpExchange final : Ref {
	Request request;
	Rc<RequestHandler> handler;
	ResponsePlan response;
	RequestAction action;
	RequestDecision decision;
	BodyPart part;
	uint16_t bodyRejection = 0;
	size_t buffered = 0;
	sprt::atomic<size_t> *global = nullptr;

	~HttpExchange() {
		if (buffered) {
			global->fetch_sub(buffered);
		}
	}
};

} // namespace

struct PendingDbStep final : Ref {
	AuthReply auth;
	Function<void(AuthReply &&)> authComplete;
	DbStep step;
	Rc<CancellationToken> token;
	sprt::atomic<uint64_t> executionDeadline = 0;
	uint64_t queueDeadline = 0;
};

static uint64_t httpDeadline(TimeInterval interval) {
	auto now = nowMicros();
	return now + sprt::min(UINT64_MAX - now, interval.toMicros());
}

class HttpConnection final : public Ref {
public:
	bool init(Rc<TcpConnection> client, ServerData *server, size_t endpoint) {
		_client = sprt::move(client);
		_server = server;
		_endpoint = endpoint;
		const auto &bindings = server->tlsBindings[endpoint];
		if (!bindings.empty()) {
			auto count = server->handshakes.load();
			do {
				if (count >= server->config.maxHandshakes) {
					return false;
				}
			} while (!server->handshakes.compare_exchange_weak(count, count + 1));
			_handshakeSlot = true;
		}
		_transport = Rc<HttpTransport>::create(_client.get(), _client->_actor,
				bindings.empty() ? nullptr : &bindings);
		if (!_transport) {
			releaseHandshake();
			return false;
		}
		_parser.emplace(_server->config.http, secureTransport());
		_writer.emplace(_transport.get());
		return true;
	}
	void start() {
		auto self = Rc<HttpConnection>(this);
		_client->setCloseCallback([self](Status) { self->closed(); });
		_client->_drain = [self] { self->drain(); };
		if (!arm(_handshakeSlot ? Timer::Handshake : Timer::Idle)) {
			return;
		}
		if (_transport->start([self](BytesView input) { return self->receive(input); }, [self] {
			self->releaseHandshake();
			self->arm(Timer::Idle);
		}) != Status::Ok) {
			cancelTransport();
		}
	}

	bool init(ServerData *server, size_t endpoint, size_t tlsHost, Rc<ClientContext> client,
			Rc<WorkerActor> owner, Rc<WorkerActor> logic, Rc<WorkCredit> admission,
			Rc<Http3Output> stream, uint64_t requestId) {
		_server = server;
		_endpoint = endpoint;
		_h3Host = tlsHost;
		_h3Client = sprt::move(client);
		_h3Actor = sprt::move(owner);
		_h3Logic = sprt::move(logic);
		_h3Admission = sprt::move(admission);
		_h3 = sprt::move(stream);
		_nextRequest = requestId - 1;
		_parser.emplace(_server->config.http, true);
		_writer.emplace(_h3.get());
		return true;
	}

	void h3Start(StringView method, StringView target, StringView authority, Vector<HttpField> fields,
			bool fin, size_t fieldBytes, uint16_t error) {
		if (_h3Closed || _parser->started()) { return; }
		_parser->headBytes = fieldBytes ? fieldBytes : 1;
		_parser->head.headers = sprt::move(fields);
		_parser->head.headers.emplace_back(HttpField{"host", httpCopy(authority)});
		if (!error) { error = _parser->setTarget(method, target); }
		if (!error) { error = _parser->fieldsDone(true); }
		_h3Fin = fin;
		if (error) { _parser->error = error; fail(error); }
		else { selectRoute(); }
		postPump();
	}

	void h3Receive(Bytes bytes, bool fin) {
		if (_h3Closed) { return; }
		if (_phase != Phase::Reading) {
			_h3->consume(bytes.size());
			return;
		}
		if (bytes.size() > _server->config.http.wireBody - _parser->wireBytes) {
			_h3->consume(bytes.size());
			fail(413);
			return;
		}
		_parser->wireBytes += bytes.size();
		if (!bytes.empty()) { _h3Input.emplace_back(sprt::move(bytes)); }
		_h3Fin |= fin;
		postPump();
	}

	void h3Trailers(Vector<HttpField> fields) {
		if (_h3Closed || _phase != Phase::Reading) { return; }
		for (const auto &field : fields) {
			if (!_route || !httpHas(_route->requestTrailers, field.name)) { fail(400); return; }
		}
		_parser->trailers = sprt::move(fields);
		for (const auto &field : _parser->trailers) {
			_parser->trailerBytes += field.name.size() + field.value.size() + 32;
		}
	}

	void h3Cancel() {
		if (_h3Closed) { return; }
		_h3Closed = true;
		closed();
		_h3Input.clear();
	}

private:
	enum class Timer {
		None,
		Handshake,
		Idle,
		Headers,
		Body,
		Callback,
		Output
	};
	enum class Phase {
		Reading,
		Reply,
		Ending,
		Closing
	};

	WorkerActor *ownerActor() const { return _h3 ? _h3Actor.get() : _client->_actor; }
	ClientContext *clientContext() const { return _h3 ? _h3Client.get() : _client->getContext(); }
	bool transportClosed() const { return _h3 ? _h3Closed : _client->isClosed(); }
	bool secureTransport() const { return _h3 || _transport->secure(); }
	size_t tlsHost() const { return _h3 ? _h3Host : _transport->host(); }
	void resumeTransport() { if (!_h3) { _transport->resumeRead(); } }
	void cancelTransport() { if (_h3) { _h3->cancel(); } else { _client->cancel(); } }

	Status submitWork(size_t bytes, Rc<RequestContext> request,
			Function<void(const CancellationToken &)> &&execute, Function<void()> &&complete,
			bool http, WorkerActor *worker) {
		if (!_h3) {
			return _client->submitWork(bytes, sprt::move(request), sprt::move(execute),
					sprt::move(complete), http, worker);
		}
		auto data = _server;
		auto credit = data->credit(data->logicCount, data->logicBytes, bytes,
				data->config.maxLogicJobs, data->config.maxLogicBytes, _h3Admission->lease);
		if (!credit) { ++data->rejectedLogic; return Status::ErrorBusy; }
		auto actor = worker ? worker : (_h3Logic ? _h3Logic.get() : _h3Actor.get());
		return actor->post([self = Rc<HttpConnection>(this), request = sprt::move(request),
				credit, execute = sprt::move(execute), complete = sprt::move(complete)]() mutable {
			auto token = request->getCancellation();
			if (!token->isCancelled()) {
				ScopedContext scope(request->getHost(), request->getClient(), request);
				execute(*token);
			}
			self->_h3Actor->post([self, request = sprt::move(request), credit,
									 complete = sprt::move(complete)] {
				if (!self->_h3Closed && !request->getCancellation()->isCancelled()) { complete(); }
			});
		}) ? Status::Ok : Status::ErrorCancelled;
	}

	bool arm(Timer type, bool refresh = false) {
		if (transportClosed()) {
			return false;
		}
		if (type == _timerType && !refresh) {
			return true;
		}
		disarm();
		auto &limits = _server->config.http;
		auto interval = type == Timer::Handshake
				? _server->config.handshakeTimeout
				: (type == Timer::Headers ? limits.headersTimeout : limits.progressTimeout);
		if (type == Timer::Callback && _handlerDeadline) {
			auto now = nowMicros();
			auto remaining = _handlerDeadline > now ? _handlerDeadline - now : 1;
			interval = TimeInterval::microseconds(sprt::min(remaining, interval.toMicros()));
		}
		_timerType = type;
		_timer = ownerActor()->loop->schedule(interval, [this, type](auto *, bool ok) {
			if (!ok) {
				return;
			}
			auto old = sprt::move(_timer);
			_timerType = Timer::None;
			if (type == Timer::Headers || type == Timer::Body) {
				fail(408);
				postPump();
			} else if (type == Timer::Callback && _handlerDeadline && _exchange) {
				_exchange->request.context->getCancellation()->cancel();
				_job = false;
				fail(504);
			} else if (type == Timer::Idle && secureTransport()) {
				_close = true;
				endReply();
			} else {
				releaseHandshake();
				cancelTransport();
			}
		}, this);
		if (!_timer) {
			cancelTransport();
		}
		return bool(_timer);
	}
	void disarm() {
		auto old = sprt::move(_timer);
		_timerType = Timer::None;
		if (old) {
			old->cancel();
		}
	}
	void releaseHandshake() {
		if (_handshakeSlot) {
			_handshakeSlot = false;
			--_server->handshakes;
		}
	}
	void closed() {
		finishDiagnostics(true);
		releaseHandshake();
		if (_transport) { _transport->closed(); }
		if (!_sessionToken.empty()) {
			OPENSSL_cleanse(_sessionToken.data(), _sessionToken.size());
		}
		_sessionToken.clear();
		_dbPending = nullptr;
		_codec.reset();
		disarm();
		if (_exchange) {
			_exchange->request.context->getCancellation()->cancel();
			_exchange = nullptr;
		}
		_input.clear();
	}
	void drain() {
		_draining = true;
		if (_handshakeSlot) {
			cancelTransport();
		} else if (_phase == Phase::Reading && !_parser->started() && !_exchange) {
			if (secureTransport()) {
				endReply();
			} else {
				cancelTransport();
			}
		}
	}
	Status receive(BytesView input) {
		if (input.empty()) {
			_eof = true;
			if (_dbPending) {
				_dbPending->token->cancel();
				cancelTransport();
				return Status::ErrorCancelled;
			}
		} else if (_phase != Phase::Closing) {
			_transport->pauseRead();
			compact();
			if (input.size() > HttpReadAhead - _input.size()) {
				cancelTransport();
				return Status::ErrorBufferOverflow;
			}
			_input.insert(_input.end(), input.data(), input.data() + input.size());
			if (_phase == Phase::Reading && !_job
					&& !arm(_exchange ? Timer::Body : Timer::Headers, bool(_exchange))) {
				return Status::ErrorCancelled;
			}
		}
		postPump();
		return Status::Ok;
	}
	void compact() {
		if (_used) {
			_input.erase(_input.begin(), _input.begin() + _used);
			_used = 0;
		}
	}
	void postPump() {
		if (_scheduled || transportClosed()) {
			return;
		}
		_scheduled = true;
		if (!ownerActor()->post([self = Rc<HttpConnection>(this)] {
			self->_scheduled = false;
			self->pump();
		})) {
			cancelTransport();
		}
	}
	template <typename Execute, typename Complete>
	void work(size_t charge, Execute &&execute, Complete &&complete) {
		_job = true;
		if (!arm(Timer::Callback, true)) {
			return;
		}
		auto deadline = _handlerDeadline ? _handlerDeadline
										 : httpDeadline(_server->config.http.progressTimeout);
		WorkerActor *executor = nullptr;
		if (_route && _route->resourceRoute && !_server->fileActors.empty()) {
			executor = _server->fileActors.front().get();
		}
		auto status = submitWork(charge, _exchange->request.context,
				[exchange = _exchange, fn = sprt::forward<Execute>(execute)](
						const CancellationToken &token) mutable { fn(*exchange, token); },
				[self = Rc<HttpConnection>(this), fn = sprt::forward<Complete>(complete),
						deadline] {
			if (nowMicros() >= deadline) {
				self->_job = false;
				self->disarm();
				if (self->_writer->started()) {
					self->cancelTransport();
				} else {
					self->fail(504);
				}
				return;
			}
			self->_job = false;
			self->disarm();
			fn(*self->_exchange);
			self->postPump();
		},
				true, executor);
		if (status != Status::Ok) {
			_job = false;
			disarm();
			if (_writer->started()) {
				cancelTransport();
			} else {
				fail(503);
			}
			postPump();
		}
	}
	void fail(uint16_t code) {
		_close = true;
		reply(code, {});
		postPump();
	}
	void reply(uint16_t code, String allow) {
		if (transportClosed()) {
			return;
		}
		ResponseHead head;
		head.status = code;
		head.contentLength = 0;
		if (code == 415 && _parser->error == 415) {
			head.headers.emplace_back(HttpField{"Accept-Encoding", "gzip, br"});
		}
		if (code == 406) {
			head.headers.emplace_back(HttpField{"Vary", "Accept-Encoding"});
		}
		if (!allow.empty()) {
			head.headers.emplace_back(HttpField{"Allow", sprt::move(allow)});
		}
		startReply(head, false);
	}
	void advertiseHttp3(ResponseHead &head) {
		auto alternative = _server->advertisedHttp3[_endpoint];
		if (alternative == SIZE_MAX || _server->state.load() != ServerState::Ready
				|| !_server->endpointPorts[alternative] || _parser->authority.name.empty()) {
			return;
		}
		const auto &authority = _parser->authority;
		const auto &bindings = _server->httpBindings[alternative];
		auto binding = sprt::find_if(bindings.begin(), bindings.end(), [&](const auto &item) {
			return item.authority.name == authority.name
					&& (!item.authority.port || item.authority.port == authority.port);
		});
		if (binding == bindings.end() || binding->host != tlsHost()) { return; }
		const auto &tls = _server->quicBindings[alternative];
		const TlsHost *identity = &tls.front();
		for (const auto &candidate : tls) {
			if (candidate.name == authority.name) { identity = &candidate; break; }
		}
		if (identity->host != binding->host) { return; }
		auto cert = SSL_CTX_get0_certificate(identity->context->value);
		const auto &name = authority.name;
		auto valid = name.front() == '['
				? X509_check_ip_asc(cert, name.substr(1, name.size() - 2).c_str(), 0)
				: (name.find_first_not_of("0123456789.") == String::npos
						? X509_check_ip_asc(cert, name.c_str(), 0)
						: X509_check_host(cert, name.data(), name.size(), 0, nullptr));
		if (valid == 1) {
			head.headers.emplace_back(HttpField{"Alt-Svc",
				mem_std::toString("h3=\":", _server->endpointPorts[alternative], "\"; ma=3600")});
		}
	}

	void startReply(ResponseHead head, bool producer) {
		advertiseHttp3(head);
		if (_authConfig) {
			head.headers.emplace_back(HttpField{"Cache-Control", "no-store"});
			if (head.status == 401) {
				head.headers.emplace_back(HttpField{"WWW-Authenticate",
					_route && _route->basic && secureTransport()
							? "Basic realm=\"Stappler\", charset=\"UTF-8\""
							: "Session"});
			}
			if (!_responseCookie.empty()) {
				head.headers.emplace_back(HttpField{"Set-Cookie", sprt::move(_responseCookie)});
			}
		}
		if (_h3) {
			for (const auto &part : _h3Input) { _h3Credit += part.size(); }
			_h3Input.clear();
			if (_h3Credit) { _h3->consume(sprt::exchange(_h3Credit, 0)); }
		}
		_phase = Phase::Reply;
		_close |= _eof || _draining || _parser->close;
		_writer->reset(_parser->head.method == "HEAD" || _headRequest, _close, _acceptTrailers);
		if (_writer->start(head) != Status::Ok) {
			_codec.reset();
			if (head.status == 500 || _writer->busy()) {
				cancelTransport();
				return;
			}
			fail(500);
			return;
		}
		_responseStatus = head.status;
		_hasProducer = producer && !_writer->suppressed();
	}
	void selectRoute() {
		_requestActive = true;
		++_server->requests;
		++_nextRequest;
		_quality = {};
		if (!_quality.parse(_parser->head)) {
			fail(400);
			return;
		}
		const auto &binding = _server->httpBindings[_endpoint];
		size_t index = _server->hosts.size();
		for (const auto &entry : binding) {
			if (entry.authority.name == _parser->authority.name
					&& (!entry.authority.port || entry.authority.port == _parser->authority.port)) {
				index = entry.host;
				break;
			}
		}
		if (index == _server->hosts.size()
				|| (secureTransport() && index != tlsHost())) {
			fail(421);
			return;
		}
		_hostConfigIndex = index;
		const auto &host = _server->config.hosts[index];
		const auto &routes = host.routes;
		_authRoute = AuthRoute::None;
		_authConfig = nullptr;
		_route = nullptr;
		Vector<const RouteConfig *> matches;
		auto &path = _parser->head.path;
		if (path == "*") {
			for (const auto &route : routes) { matches.emplace_back(&route); }
			_close |= _parser->hasBody();
			reply(204, httpAllow(matches, true));
			return;
		}
		if (host.sessions) {
			StringView suffix(path);
			StringView prefix(host.sessions->prefix);
			if (suffix.starts_with(prefix)) {
				suffix = suffix.sub(prefix.size());
				if (suffix == "/login") {
					_authRoute = AuthRoute::Login;
				}
				if (suffix == "/session") {
					_authRoute = AuthRoute::Session;
				}
				if (suffix == "/touch") {
					_authRoute = AuthRoute::Touch;
				}
				if (suffix == "/logout") {
					_authRoute = AuthRoute::Logout;
				}
			}
		}
		if (_authRoute != AuthRoute::None) {
			_authConfig = &*host.sessions;
			bool read = _authRoute == AuthRoute::Session;
			if (read ? (_parser->head.method != "GET" && _parser->head.method != "HEAD")
					 : _parser->head.method != "POST") {
				_close |= _parser->hasBody();
				reply(405, read ? String("GET, HEAD") : String("POST"));
				return;
			}
			if (_authRoute != AuthRoute::Login && _parser->hasBody()) {
				fail(400);
				return;
			}
			if (!_parser->declaredTrailers.empty()) {
				fail(400);
				return;
			}
			openRequest(index);
			return;
		}

		for (const auto &route : routes) {
			bool match = route.path == path;
			if (!match && route.prefix && StringView(path).starts_with(StringView(route.path))) {
				match = route.path == "/" || path[route.path.size()] == '/';
			}
			if (!match) {
				continue;
			}
			if (!matches.empty()) {
				const auto &best = *matches.front();
				if (best.path.size() > route.path.size()
						|| (best.path.size() == route.path.size() && !best.prefix
								&& route.prefix)) {
					continue;
				}
				if (best.path.size() < route.path.size() || best.prefix != route.prefix) {
					matches.clear();
				}
			}
			matches.emplace_back(&route);
		}
		_route = nullptr;
		for (auto route : matches) {
			if (httpHas(route->methods, _parser->head.method)) {
				_route = route;
				break;
			}
			if (httpMethods(*route, _parser->head.method)) {
				_route = route;
			}
		}
		if (!_route) {
			_close |= _parser->hasBody();
			reply(matches.empty() ? 404 : 405, httpAllow(matches, false));
			return;
		}
		for (const auto &name : _parser->declaredTrailers) {
			if (!httpHas(_route->requestTrailers, name)) {
				fail(400);
				return;
			}
		}
		_parser->allowedTrailers = &_route->requestTrailers;
		if (_route->session != SessionAccess::Ignore) {
			_authConfig = &*host.sessions;
		}
		openRequest(index);
	}
	void openRequest(size_t index) {
		_headRequest = _parser->head.method == "HEAD";
		_acceptTrailers = _parser->head.acceptsTrailers;
		_exchange = Rc<HttpExchange>::alloc();
		_exchange->global = &_server->httpBuffered;
		_exchange->request.context = Rc<RequestContext>::create(clientContext(),
				_nextRequest, _server->hosts[index].get(), sprt::move(_parser->head));
		if (_authConfig) {
			authorizeHeaders();
		} else {
			beginHeaders();
		}
	}
	void installAuth(AuthReply &&auth) {
		auto context = _exchange->request.context.get();
		context->_authentication = auth.authentication;
		context->_principal = auth.principal;
		context->_session = sprt::move(auth.snapshot);
		context->_sessionDigest = sprt::move(auth.digest);
		context->_csrf = sprt::move(auth.csrf);
		if (!auth.cookie.empty()) {
			_responseCookie = sprt::move(auth.cookie);
		}
		if (auth.touched && context->_session) {
			_responseCookie = makeSessionCookie(context->getHead()->secure, _sessionToken,
					context->_session->expiresAt);
		}
	}
	void authorizeHeaders() {
		auto &head = *_exchange->request.context->_head;
		auto input = Rc<AuthInput>::alloc();
		input->secure = head.secure;
		StringView authorization;
		bool basic = _route && _route->basic;
		if (!authCookie(head, input->digest, _sessionToken)
				|| !authHeader(head, "authorization", authorization)
				|| (basic && !authorization.empty() && !input->digest.empty())) {
			fail(400);
			return;
		}
		if (!head.secure
				&& ((!_authConfig->allowHttp
							&& (_authRoute != AuthRoute::None || !input->digest.empty()))
						|| (basic && !authorization.empty()))) {
			fail(403);
			return;
		}
		if (_authRoute != AuthRoute::None && _authRoute != AuthRoute::Session
				&& !sameOrigin(head)) {
			fail(403);
			return;
		}
		if (!basic && !authorization.empty()) {
			fail(401);
			return;
		}
		_presentedDigest = input->digest;
		if (basic && !authorization.empty()) {
			if (!authSafeMethod(head.method) && !sameOrigin(head)) {
				fail(403);
				return;
			}
			if (!authBasic(authorization, *input)) {
				fail(400);
				return;
			}
			input->operation = AuthOperation::Basic;
			for (auto &field : head.headers) {
				if (field.name == "authorization") {
					OPENSSL_cleanse(field.value.data(), field.value.size());
					field.value.clear();
				}
			}
		} else if (input->digest.empty() || _authRoute == AuthRoute::Login) {
			authorizedHeaders({});
			return;
		}
		_handlerDeadline = httpDeadline(_server->config.http.headersTimeout);
		authJob(sprt::move(input),
				[this](AuthReply &&result) { authorizedHeaders(sprt::move(result)); });
	}
	void authorizedHeaders(AuthReply result) {
		_handlerDeadline = 0;
		if (result.error) {
			fail(result.error);
			return;
		}
		installAuth(sprt::move(result));
		auto &request = *_exchange->request.context;
		auto &head = *request.getHead();
		bool required = _authRoute == AuthRoute::Session || _authRoute == AuthRoute::Touch
				|| (_route
						&& (_route->session == SessionAccess::Required || !_route->roles.empty()));
		if (required && request.getAuthentication() == Authentication::Anonymous) {
			fail(401);
			return;
		}
		if (_route && !_route->roles.empty()
				&& sprt::find(_route->roles.begin(), _route->roles.end(),
						   request.getPrincipal().role)
						== _route->roles.end()) {
			fail(403);
			return;
		}
		const bool legacyDelete = _route && _route->resourceLegacyMethods
				&& resourceMethodOverride(head) == "DELETE";
		if (legacyDelete && (request.getAuthentication() != Authentication::Session
				   || _parser->hasBody())) {
			fail(403);
			return;
		}
		if (request.getAuthentication() == Authentication::Session
				&& (legacyDelete || !authSafeMethod(head.method))) {
			StringView csrf, origin;
			bool hasOrigin = false;
			Bytes token;
			if (!authHeader(head, "x-csrf-token", csrf) || !decodeAuthToken(csrf, token)
					|| !crypto::isEqualConstantTime(BytesView(token), BytesView(request._csrf))
					|| !authHeader(head, "origin", origin, &hasOrigin)
					|| (hasOrigin && !sameOrigin(head))) {
				fail(403);
				return;
			}
		}
		if (_authRoute == AuthRoute::Login) {
			StringView contentType;
			if (!authHeader(head, "content-type", contentType)
					|| httpLowercase(httpTrim(httpTake(contentType, ';'))) != "application/json") {
				fail(415);
				return;
			}
			if (head.contentCoding == ContentCoding::Identity
					&& _parser->remaining > LoginBodyLimit) {
				fail(413);
				return;
			}
		}
		beginHeaders();
	}
	void beginHeaders() {
		if (_authRoute != AuthRoute::None) {
			headersReady(*_exchange,
					{0, _authRoute == AuthRoute::Login ? BodyMode::Json : BodyMode::Bytes});
			postPump();
			return;
		}
		Rc<FileStore> store;
		if (_route->resourceRoute) {
			auto database = _server->hostDatabases[_hostConfigIndex];
			if (database != SIZE_MAX) { store = _server->databases[database]->fileStore; }
		}
		work(_parser->headBytes, [route = _route, store = sprt::move(store)]
				(HttpExchange &e, const CancellationToken &) {
			e.handler = route->factory();
			if (auto handler = dynamic_cast<ResourceHandler *>(e.handler.get())) { handler->setStore(store); }
			e.decision = e.handler ? e.handler->handleHeaders(e.request.getHead())
								   : RequestDecision{500, BodyMode::Bytes};
		}, [this](HttpExchange &e) { headersReady(e, e.decision); });
	}
	void headersReady(HttpExchange &e, RequestDecision decision) {
		auto reject = decision.rejectStatus;
		if (reject) {
			_close |= _parser->hasBody();
			reply(reject >= 400 && reject <= 599 ? reject : 500, {});
			return;
		}
		e.request.bodyMode = decision.body;
		auto coding = e.request.getHead().contentCoding;
		if (coding != ContentCoding::Identity) {
			openCodec(coding, false);
			if (!_codec->init()) {
				_codec.reset();
				fail(503);
				return;
			}
		}
		if (coding == ContentCoding::Identity && decision.body != BodyMode::Stream) {
			if (_parser->remaining > _server->config.http.bufferedBody) {
				fail(413);
				return;
			}
			if (_parser->remaining > _server->config.http.serverBufferedBody) {
				fail(503);
				return;
			}
		}
		if (_parser->expect && (_parser->hasBody() || (_h3 && !_h3Fin))) {
			_writer->sendContinue();
		}
	}

	void body(BytesView bytes) {
		if (_authRoute == AuthRoute::Login && bytes.size() > LoginBodyLimit - _exchange->buffered) {
			fail(413);
			return;
		}
		if (_exchange->request.bodyMode == BodyMode::Stream) {
			Bytes own(bytes.data(), bytes.data() + bytes.size());
			auto size = own.size();
			work(size, [own = sprt::move(own)](HttpExchange &e, const CancellationToken &) {
				e.bodyRejection = e.handler->handleBody(BytesView(own));
			}, [this](HttpExchange &e) {
				if (auto code = e.bodyRejection) {
					fail(code >= 400 && code <= 599 ? code : 500);
				}
			});
			return;
		}
		const auto &limits = _server->config.http;
		if (bytes.size() > limits.bufferedBody - _exchange->buffered) {
			fail(413);
			return;
		}
		auto &global = _server->httpBuffered;
		auto current = global.load();
		do {
			if (bytes.size() > limits.serverBufferedBody - current) {
				fail(503);
				return;
			}
		} while (!global.compare_exchange_weak(current, current + bytes.size()));
		_exchange->buffered += bytes.size();
		auto &out = _exchange->request.body;
		out.insert(out.end(), bytes.data(), bytes.data() + bytes.size());
	}
	void openCodec(ContentCoding coding, bool encode) {
		_codec.emplace(coding, encode, _server->codecBytes, _server->config.http.codecMemory);
	}
	bool acceptsRatio(size_t slack = 0) const {
		if (_decoded <= slack) {
			return true;
		}
		auto ratio = _server->config.http.expansionRatio;
		return (_decoded - 1) / ratio < _encoded;
	}
	void decodePart() {
		uint8_t output[HttpBlock];
		auto remaining = _codecInput.size() - _codecOffset;
		auto view =
				remaining ? BytesView(_codecInput.data() + _codecOffset, remaining) : BytesView();
		auto step = _codec->step(view, output);
		if (step.error) {
			auto code = _codec->budget.exhausted ? 503 : 400;
			_codec.reset();
			fail(code);
			return;
		}
		_codecOffset += step.consumed;
		_encoded += step.consumed;
		if (step.produced > _server->config.http.body - _decoded) {
			fail(413);
			return;
		}
		_decoded += step.produced;
		if (!acceptsRatio(64 * 1'024)) {
			fail(413);
			return;
		}
		_decodingPart = step.more;
		if (!_decodingPart) {
			_codecInput.clear();
			_codecOffset = 0;
		}
		if (step.produced) {
			body(BytesView(output, step.produced));
		}
		postPump();
	}
	void encodePart() {
		auto &part = _exchange->part;
		auto remaining = part.bytes.size() - _codecOffset;
		auto view =
				remaining ? BytesView(part.bytes.data() + _codecOffset, remaining) : BytesView();
		auto op = part.eof
				? HttpCodec::Operation::Finish
				: (part.flush ? HttpCodec::Operation::Flush : HttpCodec::Operation::Process);
		uint8_t output[HttpBlock];
		auto step = _codec->step(view, output, op);
		if (step.error
				|| (step.produced
						&& _writer->write(BytesView(output, step.produced)).status != Status::Ok)) {
			cancelTransport();
			return;
		}
		_codecOffset += step.consumed;
		_encodingPart = step.more;
		if (!_encodingPart) {
			_codecOffset = 0;
			_hasProducer = !part.eof;
			part.bytes.clear();
		}
		postPump();
	}
	void complete() {
		if (_codec) {
			auto ended = _codec->ended();
			_codec.reset();
			if (!ended) {
				fail(400);
				return;
			}
			if (!acceptsRatio()) {
				fail(413);
				return;
			}
		}
		_exchange->request.trailers = sprt::move(_parser->trailers);
		_handlerDeadline = httpDeadline(_server->config.http.progressTimeout);
		if (_authRoute != AuthRoute::None) {
			completeAuthRoute();
			return;
		}
		work(_exchange->buffered + _parser->trailerBytes + HttpWriter::maxFields,
				[](HttpExchange &e, const CancellationToken &token) {
			if (!httpDecodeBody(e.request)) {
				e.bodyRejection = 400;
			} else if (!token.isCancelled()) {
				e.action = e.handler->handleRequestStep(e.request);
			}
		}, [this](HttpExchange &e) {
			if (e.bodyRejection) {
				fail(e.bodyRejection);
				return;
			}
			resolveAction(e);
		});
	}
	void authJob(Rc<AuthInput> input, Function<void(AuthReply &&)> &&done) {
		DbStep step;
		step.input.resize(input->name.size() + input->password.size() + input->digest.size());
		step.maxResultBytes = SessionDataLimit + 256;
		auto config = _authConfig;
		scheduleDatabase(sprt::move(step), sprt::move(done), sprt::move(input), config);
	}
	void completeAuthRoute() {
		auto &request = _exchange->request;
		if (_authRoute == AuthRoute::Session) {
			showSession();
			return;
		}
		auto input = Rc<AuthInput>::alloc();
		input->secure = request.getHead().secure;
		if (_authRoute == AuthRoute::Login) {
			if (!httpDecodeBody(request) || !request.json.isDictionary()) {
				fail(400);
				return;
			}
			const auto &name = request.json.getString("name");
			const auto &password = request.json.getString("password");
			if (name.empty() || name.size() > 254 || password.empty() || password.size() > 1'024
					|| StringView(name).find(char(0)) != String::npos
					|| StringView(password).find(char(0)) != String::npos) {
				fail(400);
				return;
			}
			input->operation = AuthOperation::Login;
			input->name = name;
			input->password = password;
			input->digest = _presentedDigest;
			OPENSSL_cleanse(request.body.data(), request.body.size());
			request.body.clear();
			request.json = JsonValue();
		} else {
			input->operation =
					_authRoute == AuthRoute::Touch ? AuthOperation::Touch : AuthOperation::Logout;
		}
		authJob(sprt::move(input), [this](AuthReply &&result) {
			if (result.error) {
				fail(result.error);
				return;
			}
			installAuth(sprt::move(result));
			if (_authRoute == AuthRoute::Logout) {
				reply(204, {});
			} else {
				showSession();
			}
		});
	}
	void showSession() {
		auto context = _exchange->request.context;
		auto snapshot = context->getSession();
		if (!snapshot) {
			fail(401);
			return;
		}
		JsonValue value;
		value.setInteger(context->getPrincipal().userId, "userId");
		value.setInteger(int64_t(context->getPrincipal().role), "role");
		value.setInteger(int64_t(sessionSeconds(snapshot->expiresAt)), "expiresIn");
		value.setString(authToken(BytesView(context->_csrf)), "csrfToken");
		auto text = data::toString(value);
		ResponsePlan plan;
		plan.head.headers.emplace_back(HttpField{"Content-Type", "application/json"});
		plan.head.contentLength = text.size();
		plan.next = [text = sprt::move(text)](size_t, const CancellationToken &) {
			BodyPart part;
			part.bytes.assign(text.begin(), text.end());
			part.eof = true;
			return part;
		};
		_exchange->action = RequestAction(sprt::move(plan));
		resolveAction(*_exchange);
	}

	void resolveAction(HttpExchange &e) {
		if (e.action.database) {
			scheduleDatabase(sprt::move(*e.action.database));
			e.action.database.reset();
			return;
		}
		_handlerDeadline = 0;
		e.response = sprt::move(e.action.response);
		auto &head = e.response.head;
		if (!e.response.next && !head.contentLength) {
			head.contentLength = 0;
		}
		if (!e.response.next && head.contentLength && *head.contentLength && !_headRequest
				&& head.status != 204 && head.status != 205 && head.status != 304) {
			fail(500);
			return;
		}
		ContentCoding choice = ContentCoding::Identity;
		if (auto status = httpNegotiate(e.response, e.request.getHead(), _quality, choice)) {
			reply(status, {});
			return;
		}
		if (choice != ContentCoding::Identity) {
			_originalLength = head.contentLength;
			head.contentLength.reset();
			head.headers.emplace_back(HttpField{"Content-Encoding", codingName(choice)});
			if (!_headRequest && head.status != 304) {
				openCodec(choice, true);
				if (!_codec->init()) {
					_codec.reset();
					fail(503);
					return;
				}
			}
		}
		startReply(head, bool(e.response.next));
	}
	void dbFailure(Status status) {
		if (_dbPending) {
			_dbPending->token->cancel();
			_dbPending = nullptr;
		}
		_job = false;
		disarm();
		fail(status == Status::ErrorBusy ? 503 : (status == Status::ErrorTimeout ? 504 : 500));
	}
	void armDatabase(PendingDbStep *pending) {
		if (_dbPending.get() != pending) {
			return;
		}
		disarm();
		auto execution = pending->executionDeadline.load();
		auto until = execution ? execution : pending->queueDeadline;
		auto now = nowMicros();
		if (now >= until) {
			dbFailure(Status::ErrorTimeout);
			return;
		}
		_timer = ownerActor()->loop->schedule(TimeInterval::microseconds(until - now),
				[self = Rc<HttpConnection>(this), retained = Rc<PendingDbStep>(pending)](auto *,
						bool ok) {
			if (ok && self->_dbPending == retained) {
				self->armDatabase(retained);
			}
		},
				this);
		if (!_timer) {
			dbFailure(Status::ErrorUnknown);
		}
	}
	void scheduleDatabase(DbStep step, Function<void(AuthReply &&)> &&authComplete = {},
			Rc<AuthInput> input = nullptr, const SessionConfig *authConfig = nullptr) {
		auto req = _exchange->request.context;
		if (!input && _authConfig && step.useRequestPrincipal) {
			step.principal = req->getPrincipal();
		}
		auto data = _server;
		auto index = data->hostDatabases[_hostConfigIndex];
		if (index == SIZE_MAX || (!input && (!step.execute || !step.resume))
				|| step.principal.userId < 0
				|| uint32_t(step.principal.role) > uint32_t(db::AccessRoleId::System)) {
			dbFailure(Status::ErrorInvalidArguemnt);
			return;
		}
		auto limits = data->config.databaseLimits;
		size_t extra = !input && req->getSession() ? SessionDataLimit : 0;
		if (extra > limits.bytes || step.maxResultBytes > limits.bytes - extra
				|| step.input.size() > limits.bytes - extra - step.maxResultBytes) {
			dbFailure(Status::ErrorBusy);
			return;
		}
		auto admission = _h3 ? _h3Admission.get() : static_cast<WorkCredit *>(_client->_admission.get());
		auto credit = data->credit(data->databaseJobs, data->databaseBytes,
				step.input.size() + step.maxResultBytes + extra, limits.jobs, limits.bytes,
				admission->lease);
		if (!credit) {
			dbFailure(Status::ErrorBusy);
			return;
		}
		auto pending = Rc<PendingDbStep>::alloc();
		pending->step = sprt::move(step);
		pending->authComplete = sprt::move(authComplete);
		if (input) {
			pending->step.execute = [input = sprt::move(input), authConfig, auth = &pending->auth](
											const db::Transaction &tx, const DatabaseRegistry &,
											const Bytes &, const CancellationToken &) {
				return LogicResult{DatabaseStore::authorize(tx, *authConfig, *input, *auth)
							? Status::Ok
							: Status::ErrorUnknown,
					{}};
			};
		}
		pending->token = Rc<CancellationToken>::create(req->getCancellation());
		auto handlerDeadline = _handlerDeadline;
		pending->queueDeadline = sprt::min(handlerDeadline, httpDeadline(limits.queueTimeout));
		_dbPending = pending;
		_job = true;

		auto &cfg = data->config.hosts[_hostConfigIndex];
		DatabaseStore::JobContext context{pending->step.principal, req, cfg.documentRoot};
		context.sessions = _authConfig;
		context.authReply = &pending->auth;
		context.internalAuth = bool(pending->authComplete);
		auto owner = Rc<WorkerActor>(ownerActor());
		if (!data->databaseActors.front()->post(
					[data, index, credit, pending, owner, context, handlerDeadline, limits,
							self = Rc<HttpConnection>(this)]() mutable {
			DbResult result;
			bool infrastructure = true;
			auto &db = data->databases[index];
			if (pending->token->isCancelled() || data->forceStop.load()) {
				result.status = Status::ErrorCancelled;
			} else if (nowMicros() >= pending->queueDeadline) {
				result.status = Status::ErrorTimeout;
			} else {
				auto deadline = sprt::min(handlerDeadline, httpDeadline(limits.executionTimeout));
				pending->executionDeadline.store(deadline);
				owner->post([self, pending] { self->armDatabase(pending); });
				DatabaseStore::Control control{*pending->token, deadline, &data->forceStop};
				result = db->execute(context, control, pending->step, infrastructure);
			}
			// Deferred updates retain a lease while the queue slot returns before resume.
			auto lease = credit->lease;
			owner->post([self, pending, credit = sprt::move(credit), result = sprt::move(result),
								infrastructure]() mutable {
				credit = nullptr;
				self->databaseCompleted(pending, sprt::move(result), infrastructure);
			});
			if (!db->deferred.empty()) {
				auto token = Rc<CancellationToken>::create();
				DatabaseStore::Control control{*token, httpDeadline(limits.executionTimeout)};
				db->runDeferred(control);
			}
		})) {
			dbFailure(Status::ErrorUnknown);
			return;
		}
		armDatabase(pending);
		if (_input.size() - _used <= HttpReadAhead - HttpBlock) {
			resumeTransport();
		}
	}
	void databaseCompleted(PendingDbStep *pending, DbResult result, bool infrastructure) {
		if (transportClosed() || _dbPending.get() != pending || pending->token->isCancelled()) {
			return;
		}
		if (infrastructure) {
			dbFailure(result.status);
			return;
		}
		_dbPending = nullptr;
		_job = false;
		disarm();
		if (pending->authComplete) {
			if (!result.committed) {
				dbFailure(result.status);
				return;
			}
			auto done = sprt::move(pending->authComplete);
			done(sprt::move(pending->auth));
			postPump();
			return;
		}
		if (pending->auth.error) {
			fail(pending->auth.error);
			return;
		}
		if (result.committed && pending->auth.changed) {
			installAuth(sprt::move(pending->auth));
		}
		auto bytes = result.bytes.size();
		work(bytes + HttpWriter::maxFields,
				[resume = sprt::move(pending->step.resume), result = sprt::move(result)](
						HttpExchange &e, const CancellationToken &) mutable {
			e.action = resume(e.request, sprt::move(result));
		},
				[this](HttpExchange &e) { resolveAction(e); });
	}

	void waitWritable() {
		if (_waiting) {
			return;
		}
		_waiting = true;
		if (!arm(Timer::Output)) {
			return;
		}
		if (_writer->whenWritable([self = Rc<HttpConnection>(this)](Status status) {
			self->_waiting = false;
			if (status != Status::Ok) {
				self->cancelTransport();
				return;
			}
			self->postPump();
		}) != Status::Ok) {
			cancelTransport();
		}
	}
	void pull() {
		// Request the next part only after the connection reports write credit.
		if (!_pullCredit) {
			if (_waiting) {
				return;
			}
			_waiting = true;
			if (!arm(Timer::Output)) {
				return;
			}
			if (_writer->whenWritable([self = Rc<HttpConnection>(this)](Status status) {
				self->_waiting = false;
				if (status != Status::Ok) {
					self->cancelTransport();
					return;
				}
				self->_pullCredit = true;
				self->postPump();
			}) != Status::Ok) {
				cancelTransport();
			}
			return;
		}
		_pullCredit = false;
		work(HttpBlock + HttpWriter::maxFields,
				[](HttpExchange &e, const CancellationToken &token) {
			e.part = e.response.next(HttpBlock, token);
		}, [this](HttpExchange &e) {
			auto &part = e.part;
			if (part.status != Status::Ok || part.bytes.size() > HttpBlock
					|| (!part.eof && (part.bytes.empty() || !part.trailers.empty()))) {
				cancelTransport();
				return;
			}
			if (_codec) {
				if (_originalLength
						&& (part.bytes.size() > *_originalLength
								|| (part.eof && part.bytes.size() != *_originalLength))) {
					cancelTransport();
					return;
				}
				if (_originalLength) {
					*_originalLength -= part.bytes.size();
				}
				_encodingPart = true;
				return;
			}
			if (!part.bytes.empty() && _writer->write(BytesView(part.bytes)).status != Status::Ok) {
				cancelTransport();
				return;
			}
			_hasProducer = !part.eof;
			part.bytes.clear();
		});
	}
	void finishDiagnostics(bool cancelled) {
		if (!sprt::exchange(_requestActive, false)) { return; }
		--_server->requests;
		auto status = sprt::exchange(_responseStatus, 0);
		if (auto &callback = _server->config.requestCompleted) {
			auto &endpoint = _server->config.endpoints[_endpoint];
			callback(RequestCompletion{clientContext()->getId(), _nextRequest,
				StringView(endpoint.id), endpoint.protocol, status, cancelled});
		}
	}

	void endReply() {
		finishDiagnostics(false);
		disarm();
		_handlerDeadline = 0;
		_authConfig = nullptr;
		_authRoute = AuthRoute::None;
		_presentedDigest.clear();
		if (!_sessionToken.empty()) {
			OPENSSL_cleanse(_sessionToken.data(), _sessionToken.size());
		}
		_sessionToken.clear();
		_responseCookie.clear();
		_codec.reset();
		_codecInput.clear();
		_originalLength.reset();
		_codecOffset = _decoded = _encoded = 0;
		_decodingPart = _encodingPart = false;
		if (_exchange) {
			_exchange->request.context->getCancellation()->cancel();
			_exchange = nullptr;
		}
		if (_h3) { _phase = Phase::Closing; return; }
		if (_close || _eof || _draining || _server->state.load() == ServerState::Draining) {
			_phase = Phase::Closing;
			if (_transport->shutdownWrite() == Status::Ok && !transportClosed()) {
				arm(Timer::Output, true);
				resumeTransport();
			}
			return;
		}
		_phase = Phase::Reading;
		_parser.emplace(_server->config.http, secureTransport());
		_headRequest = _acceptTrailers = false;
		postPump();
	}
	void pump() {
		if (transportClosed() || _job || _waiting || _phase == Phase::Closing) {
			return;
		}
		if (_writer->busy()) {
			auto result = _writer->flush();
			if (result.status != Status::Ok && result.status != Status::ErrorBusy) {
				cancelTransport();
				return;
			}
			if (_writer->busy()) {
				if (result.acceptedBytes && !arm(Timer::Output, true)) {
					return;
				}
				waitWritable();
				return;
			}
			disarm();
		}
		if (_phase == Phase::Ending) {
			endReply();
			return;
		}
		if (_phase == Phase::Reply) {
			if (_encodingPart) {
				encodePart();
				return;
			}
			if (_hasProducer) {
				pull();
				return;
			}
			static const Vector<HttpField> empty;
			if (_writer->finish(_exchange ? _exchange->part.trailers : empty) != Status::Ok) {
				cancelTransport();
				return;
			}
			_phase = Phase::Ending;
			postPump();
			return;
		}
		if (_h3) {
			if (_decodingPart) { decodePart(); return; }
			if (_h3Credit) { _h3->consume(sprt::exchange(_h3Credit, 0)); }
			if (!_h3Input.empty()) {
				auto bytes = sprt::move(_h3Input.front());
				_h3Input.pop_front();
				_h3Credit = bytes.size();
				if (_route && _route->resourceLegacyMethods
						&& resourceMethodOverride(_exchange->request.getHead()) == "DELETE") {
					fail(403);
					return;
				}
				if (_authRoute != AuthRoute::None && _authRoute != AuthRoute::Login) {
					fail(400);
					return;
				}
				if (!arm(Timer::Body, true)) { return; }
				if (_codec) {
					_codecInput = sprt::move(bytes);
					_decodingPart = true;
				} else if (_parser->wireBytes > _server->config.http.body) {
					fail(413);
				} else {
					body(bytes);
				}
				postPump();
			} else if (_h3Fin) {
				complete();
				postPump();
			} else {
				arm(Timer::Body);
			}
			return;
		}
		if (!_parser->started() && _server->state.load() == ServerState::Draining) {
			_draining = true;
			if (secureTransport()) {
				endReply();
			} else {
				cancelTransport();
			}
			return;
		}
		if (_decodingPart) {
			decodePart();
			return;
		}
		using Event = HttpRequestParser::Event;
		while (!_job && _phase == Phase::Reading) {
			if (!_exchange && _used < _input.size() && !arm(Timer::Headers)) {
				return;
			}
			switch (_parser->parse(BytesView(_input), _used)) {
			case Event::More:
				compact();
				if (_eof) {
					if (_parser->started()) {
						fail(400);
					} else if (secureTransport()) {
						endReply();
					} else {
						cancelTransport();
					}
					postPump();
				} else if (arm(_exchange ? Timer::Body
										 : (_parser->started() ? Timer::Headers : Timer::Idle))) {
					resumeTransport();
				}
				return;
			case Event::Headers: selectRoute(); break;
			case Event::Body:
				if (_codec) {
					auto data = _parser->body;
					_codecInput.assign(data.data(), data.data() + data.size());
					_decodingPart = true;
					postPump();
					return;
				}
				body(_parser->body);
				break;
			case Event::Complete: complete(); break;
			case Event::Error: fail(_parser->error); break;
			}
		}
		postPump();
	}

	Rc<Http3Output> _h3;
	Rc<ClientContext> _h3Client;
	Rc<WorkerActor> _h3Actor, _h3Logic;
	Rc<WorkCredit> _h3Admission;
	sprt::__malloc_list<Bytes> _h3Input;
	size_t _h3Credit = 0, _h3Host = SIZE_MAX;
	bool _h3Fin = false, _h3Closed = false;
	Rc<TcpConnection> _client;
	Rc<HttpTransport> _transport;
	sprt::optional<HttpCodec> _codec;
	EncodingQuality _quality;
	Bytes _codecInput;
	sprt::optional<uint64_t> _originalLength;
	size_t _codecOffset = 0, _decoded = 0, _encoded = 0;
	bool _decodingPart = false, _encodingPart = false;
	bool _handshakeSlot = false;
	ServerData *_server = nullptr;
	size_t _endpoint = 0;
	const RouteConfig *_route = nullptr;
	size_t _hostConfigIndex = 0;
	const SessionConfig *_authConfig = nullptr;
	AuthRoute _authRoute = AuthRoute::None;
	Bytes _presentedDigest;
	String _sessionToken, _responseCookie;
	uint64_t _handlerDeadline = 0;
	Rc<PendingDbStep> _dbPending;
	sprt::optional<HttpRequestParser> _parser;
	sprt::optional<HttpWriter> _writer;
	Rc<HttpExchange> _exchange;
	Rc<sprt::dispatch::Handle> _timer;
	Timer _timerType = Timer::None;
	Phase _phase = Phase::Reading;
	Bytes _input;
	size_t _used = 0;
	uint64_t _nextRequest = 0;
	uint16_t _responseStatus = 0;
	bool _requestActive = false;
	bool _scheduled = false, _job = false, _waiting = false, _pullCredit = false;
	bool _eof = false, _close = false, _draining = false;
	bool _headRequest = false, _acceptTrailers = false, _hasProducer = false;
};
