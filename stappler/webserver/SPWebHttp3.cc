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

struct Http3Session;

struct Http3Stream final : Http3Output {
	Http3Session *session = nullptr;
	int64_t id = -1;
	Rc<HttpConnection> request;
	Rc<sprt::dispatch::Handle> headerTimer;
	Function<void(Status)> writable;
	String method, scheme, authority, target, host, cookies;
	Vector<HttpField> fields;
	size_t fieldBytes = 0;
	uint16_t error = 0;
	Bytes output;
	size_t acked = 0;
	bool emitted = false, eof = false, trailers = false, cancelled = false, suppressed = false;
	bool readingTrailers = false;
	bool inputEnded = false, discardingInput = false;

	Status headers(const ResponseHead &, bool) override;
	WriteResult data(BytesView) override;
	Status whenWritable(Function<void(Status)> &&) override;
	Status finish(const Vector<HttpField> &) override;
	void sendContinue() override;
	void consume(size_t) override;
	void cancel() override;

	void releaseOutput();
	void notifyWritable();
	void disarmHeaders();
	void discardInput();
	void cancelRequest();
	void stop();
};

struct Http3Session final : QuicHttpApplication {
	QuicConnection *quic = nullptr;
	nghttp3_conn *conn = nullptr;
	Rc<ClientContext> client;
	mem_std::Map<int64_t, Rc<Http3Stream>> streams;
	Vector<Function<void()>> events;
	Rc<sprt::dispatch::Handle> drainTimer;
	bool shuttingDown = false;
	bool finalGoawayWritten = false;
	uint64_t controlWritten = 0, controlAcknowledged = 0;
	uint64_t maxClientStreams = 0;
	bool criticalStreamsBound = false;

	~Http3Session() override {
		if (conn) {
			nghttp3_conn_del(conn);
		}
	}
	bool init(QuicConnection &);
	void handleReady(QuicStreamTransport &) override { bindCriticalStreams(); }
	void handleData(QuicStreamTransport &, int64_t, BytesView, bool) override;
	void handleReset(QuicStreamTransport &, int64_t, uint64_t) override;
	void handleClosed(QuicStreamTransport &) override;
	int vectors(int64_t &, bool &, ngtcp2_vec *, size_t) override;
	void written(int64_t, size_t) override;
	void blocked(int64_t, bool) override;
	void unblocked(int64_t) override;
	void acknowledged(int64_t, uint64_t) override;
	void streamClosed(int64_t, uint64_t) override;
	void stopSending(int64_t) override;
	void drain() override;
	void cancelRequests() override;

	ServerData &server() const { return *quic->endpoint->server; }
	Http3Stream *find(int64_t id) {
		auto it = streams.find(id);
		return it == streams.end() ? nullptr : it->second.get();
	}
	Http3Stream *requestStream(int64_t);
	void startRequest(Http3Stream &, bool, Vector<HttpField>, size_t, uint16_t);
	void flushEvents();
	void fail(int);
	void checkDrained();
	bool bindCriticalStreams();
	int64_t control = -1, encoder = -1, decoder = -1;
};

nghttp3_nv h3Field(StringView name, StringView value) {
	const auto sensitive = name == "set-cookie" || name == "cookie" || name == "authorization"
			|| name == "proxy-authorization";
	return {reinterpret_cast<const uint8_t *>(name.data()),
		reinterpret_cast<const uint8_t *>(value.data()), name.size(), value.size(),
		uint8_t(sensitive ? NGHTTP3_NV_FLAG_NEVER_INDEX : NGHTTP3_NV_FLAG_NONE)};
}

bool Http3Session::init(QuicConnection &transport) {
	quic = &transport;
	client = server().makeQuicClient(quic->selectedHost, quic->clientId, quic->peer, *quic->actor);
	nghttp3_callbacks callbacks{};
	callbacks.begin_headers = [](nghttp3_conn *, int64_t id, void *user, void *) {
		static_cast<Http3Session *>(user)->requestStream(id);
		return 0;
	};
	callbacks.recv_header = [](nghttp3_conn *, int64_t id, int32_t, nghttp3_rcbuf *rawName,
									nghttp3_rcbuf *rawValue, uint8_t, void *user, void *) {
		auto self = static_cast<Http3Session *>(user);
		auto stream = self->find(id);
		if (!stream || stream->error || stream->cancelled) {
			return 0;
		}
		auto n = nghttp3_rcbuf_get_buf(rawName);
		auto v = nghttp3_rcbuf_get_buf(rawValue);
		StringView name(reinterpret_cast<const char *>(n.base), n.len);
		StringView value(reinterpret_cast<const char *>(v.base), v.len);
		const auto limit = self->server().config.http.headers;
		const auto remaining = limit - stream->fieldBytes;
		if (remaining < 32 || n.len > remaining - 32 || v.len > remaining - 32 - n.len) {
			stream->error = 431;
			return 0;
		}
		stream->fieldBytes += n.len + v.len + 32;
		if (stream->readingTrailers) {
			if (!httpTrailer(name)) {
				stream->error = 400;
			} else {
				stream->fields.emplace_back(HttpField{httpCopy(name), httpCopy(value)});
			}
			return 0;
		}
		if (name == ":method") {
			stream->method = httpCopy(value);
		} else if (name == ":scheme") {
			stream->scheme = httpCopy(value);
		} else if (name == ":authority") {
			stream->authority = httpCopy(value);
		} else if (name == ":path") {
			stream->target = httpCopy(value);
		} else if (name == "host") {
			if (!stream->host.empty()) {
				stream->error = 400;
			} else {
				stream->host = httpCopy(value);
			}
		} else if (name == "cookie") {
			if (!stream->cookies.empty()) {
				stream->cookies.append("; ");
			}
			stream->cookies.append(value.data(), value.size());
		} else if (name != ":protocol") {
			stream->fields.emplace_back(HttpField{httpCopy(name), httpCopy(value)});
		}
		return 0;
	};
	callbacks.end_headers = [](nghttp3_conn *, int64_t id, int fin, void *user, void *) {
		auto self = static_cast<Http3Session *>(user);
		if (auto stream = self->find(id)) {
			self->events.emplace_back(
					[self, id, fin, fields = sprt::exchange(stream->fields, {}),
							fieldBytes = stream->fieldBytes, error = stream->error]() mutable {
				if (auto stream = self->find(id); stream && !stream->cancelled) {
					self->startRequest(*stream, bool(fin), sprt::move(fields), fieldBytes, error);
				}
			});
		}
		return 0;
	};
	callbacks.begin_trailers = [](nghttp3_conn *, int64_t id, void *user, void *) {
		if (auto stream = static_cast<Http3Session *>(user)->find(id)) {
			stream->readingTrailers = true;
			// Trailers may follow HEADERS in the same QUIC packet.
			stream->fieldBytes = 0;
			stream->error = 0;
		}
		return 0;
	};
	callbacks.recv_trailer = callbacks.recv_header;
	callbacks.end_trailers = [](nghttp3_conn *, int64_t id, int, void *user, void *) {
		auto self = static_cast<Http3Session *>(user);
		if (auto stream = self->find(id)) {
			self->events.emplace_back(
					[self, id, error = stream->error,
							fields = sprt::exchange(stream->fields, {})]() mutable {
				if (auto stream = self->find(id); stream && stream->request) {
					if (error) {
						stream->cancel();
					} else {
						Rc<HttpConnection>(stream->request)->h3Trailers(sprt::move(fields));
					}
				}
			});
		}
		return 0;
	};
	callbacks.recv_data = [](nghttp3_conn *, int64_t id, const uint8_t *data, size_t len,
								  void *user, void *) {
		auto self = static_cast<Http3Session *>(user);
		self->events.emplace_back([self, id, bytes = Bytes(data, data + len)]() mutable {
			if (auto stream = self->find(id); stream && stream->request) {
				Rc<HttpConnection>(stream->request)->h3Receive(sprt::move(bytes), false);
			} else {
				self->quic->consumeStream(id, bytes.size());
			}
		});
		return 0;
	};
	callbacks.end_stream = [](nghttp3_conn *, int64_t id, void *user, void *) {
		auto self = static_cast<Http3Session *>(user);
		self->events.emplace_back([self, id] {
			if (auto stream = self->find(id)) {
				stream->inputEnded = true;
				if (auto request = stream->request) {
					request->h3Receive({}, true);
				}
			}
		});
		return 0;
	};
	callbacks.deferred_consume = [](nghttp3_conn *, int64_t id, size_t size, void *user, void *) {
		static_cast<Http3Session *>(user)->quic->consumeStream(id, size);
		return 0;
	};
	callbacks.acked_stream_data = [](nghttp3_conn *, int64_t id, uint64_t size, void *user,
										  void *) {
		auto self = static_cast<Http3Session *>(user);
		if (auto stream = self->find(id); stream && size) {
			stream->acked += size;
			if (stream->acked == stream->output.size()) {
				stream->releaseOutput();
				stream->notifyWritable();
			}
		}
		return 0;
	};
	callbacks.stop_sending = [](nghttp3_conn *, int64_t id, uint64_t error, void *user, void *) {
		auto self = static_cast<Http3Session *>(user);
		self->events.emplace_back([self, id, error] {
			ngtcp2_conn_shutdown_stream_read(self->quic->conn, 0, id, error);
			if (auto stream = self->find(id)) {
				stream->cancelRequest();
			}
		});
		return 0;
	};
	callbacks.reset_stream = [](nghttp3_conn *, int64_t id, uint64_t error, void *user, void *) {
		auto self = static_cast<Http3Session *>(user);
		self->events.emplace_back([self, id, error] {
			ngtcp2_conn_shutdown_stream_write(self->quic->conn, 0, id, error);
			if (auto stream = self->find(id)) {
				stream->cancelRequest();
			}
		});
		return 0;
	};
	auto &limits = server().config.http3;
	nghttp3_settings settings;
	nghttp3_settings_default(&settings);
	settings.max_field_section_size = server().config.http.headers;
	settings.qpack_max_dtable_capacity = limits.qpackCapacity;
	settings.qpack_encoder_max_dtable_capacity = limits.qpackCapacity;
	settings.qpack_blocked_streams = limits.qpackBlockedStreams;
	if (nghttp3_conn_server_new(&conn, &callbacks, &settings, nullptr, this) != 0) {
		return false;
	}
	maxClientStreams = limits.requestStreams;
	nghttp3_conn_set_max_client_streams_bidi(conn, maxClientStreams);
	nghttp3_conn_set_max_concurrent_streams(conn, limits.requestStreams + 8);
	return true;
}

bool Http3Session::bindCriticalStreams() {
	if (criticalStreamsBound) {
		return true;
	}
	for (auto id : {&control, &encoder, &decoder}) {
		if (*id == -1 && quic->openStream(false, *id) != Status::Ok) {
			return false;
		}
	}
	int result = nghttp3_conn_bind_control_stream(conn, control);
	if (!result) {
		result = nghttp3_conn_bind_qpack_streams(conn, encoder, decoder);
	}
	if (result) {
		fail(result);
		return false;
	}
	return criticalStreamsBound = true;
}

Http3Stream *Http3Session::requestStream(int64_t id) {
	if (auto stream = find(id)) {
		return stream;
	}
	auto stream = Rc<Http3Stream>::alloc();
	stream->session = this;
	stream->id = id;
	streams.emplace(id, stream);
	stream->headerTimer = quic->actor->loop->schedule(server().config.http.headersTimeout,
			[stream](auto *, bool ok) {
		stream->headerTimer = nullptr;
		if (ok) {
			stream->cancel();
		}
	}, stream.get());
	return stream.get();
}

void Http3Session::startRequest(Http3Stream &stream, bool fin, Vector<HttpField> fields,
		size_t fieldBytes, uint16_t error) {
	stream.disarmHeaders();
	if (!stream.host.empty()) {
		HttpAuthority host, authority;
		if (stream.authority.empty()) {
			stream.authority = stream.host;
		}
		if (!httpAuthority(stream.host, host) || !httpAuthority(stream.authority, authority)
				|| host.name != authority.name
				|| (host.port ? host.port : 443) != (authority.port ? authority.port : 443)) {
			error = 400;
		}
	}
	if (stream.scheme != "https" || stream.target.empty()
			|| (stream.target.front() != '/' && stream.target != "*")) {
		if (!error) {
			error = stream.method == "CONNECT" ? 501 : 400;
		}
	}
	if (!stream.cookies.empty()) {
		fields.emplace_back(HttpField{"cookie", sprt::move(stream.cookies)});
	}
	stream.request = Rc<HttpConnection>::create(&server(), quic->endpoint->listener->index,
			quic->selectedHost, client, quic->actor, quic->logic, quic->admission,
			Rc<Http3Output>(&stream), uint64_t(stream.id / 4) + 1);
	auto request = stream.request;
	request->h3Start(stream.method, stream.target, stream.authority, sprt::move(fields), fin,
			fieldBytes, error);
	stream.host.clear();
	stream.authority.clear();
	stream.scheme.clear();
	stream.method.clear();
	stream.target.clear();
}

void Http3Session::flushEvents() {
	auto pending = sprt::exchange(events, {});
	for (auto &event : pending) {
		if (quic->closing) {
			break;
		}
		event();
	}
}

void Http3Session::handleData(QuicStreamTransport &, int64_t id, BytesView bytes, bool fin) {
	if (quic->closing) {
		return;
	}
	if (ngtcp2_is_bidi_stream(id) && !find(id)) {
		requestStream(id);
	}
	const auto count =
			nghttp3_conn_read_stream2(conn, id, bytes.data(), bytes.size(), fin, quic->stamp());
	if (count < 0) {
		fail(int(count));
		return;
	}
	if (criticalStreamsBound) {
		flushEvents();
	}
	quic->consumeStream(id, size_t(count));
}

void Http3Session::handleReset(QuicStreamTransport &, int64_t id, uint64_t) {
	if (quic->closing) {
		return;
	}
	auto result = nghttp3_conn_shutdown_stream_read(conn, id);
	if (result && result != NGHTTP3_ERR_STREAM_NOT_FOUND) {
		fail(result);
	}
	if (auto stream = find(id); stream && !stream->discardingInput) {
		stream->cancel();
	}
	flushEvents();
}

int Http3Session::vectors(int64_t &id, bool &fin, ngtcp2_vec *output, size_t capacity) {
	if (!bindCriticalStreams()) {
		return 0;
	}
	flushEvents();
	if (quic->closing) {
		return -1;
	}
	int end = 0;
	nghttp3_vec vec[16];
	const auto count =
			nghttp3_conn_writev_stream(conn, &id, &end, vec, sprt::min(capacity, size_t(16)));
	if (count < 0) {
		fail(int(count));
		return -1;
	}
	fin = bool(end);
	for (size_t i = 0; i < size_t(count); ++i) { output[i] = {vec[i].base, vec[i].len}; }
	return int(count);
}

void Http3Session::written(int64_t id, size_t count) {
	if (auto result = nghttp3_conn_add_write_offset(conn, id, count)) {
		fail(result);
		return;
	}
	if (id == control) {
		controlWritten += count;
	}
	if (shuttingDown && id == control && count) {
		finalGoawayWritten = true;
	}
}

void Http3Session::blocked(int64_t id, bool shut) {
	if (shut) {
		nghttp3_conn_shutdown_stream_write(conn, id);
	} else {
		nghttp3_conn_block_stream(conn, id);
	}
}

void Http3Session::unblocked(int64_t id) {
	auto result = nghttp3_conn_unblock_stream(conn, id);
	if (result && result != NGHTTP3_ERR_STREAM_NOT_FOUND) {
		fail(result);
	}
}

void Http3Session::acknowledged(int64_t id, uint64_t offset) {
	if (id == control) {
		controlAcknowledged = offset;
	}
	auto result = nghttp3_conn_update_ack_offset(conn, id, offset);
	if (result && result != NGHTTP3_ERR_STREAM_NOT_FOUND) {
		fail(result);
	}
	checkDrained();
}

void Http3Session::streamClosed(int64_t id, uint64_t error) {
	if (ngtcp2_is_bidi_stream(id)) {
		nghttp3_conn_set_max_client_streams_bidi(conn, ++maxClientStreams);
	}
	auto result = nghttp3_conn_close_stream(conn, id, error ? error : NGHTTP3_H3_NO_ERROR);
	if (auto stream = find(id)) {
		stream->stop();
		streams.erase(id);
	}
	flushEvents();
	if (result && result != NGHTTP3_ERR_STREAM_NOT_FOUND) {
		fail(result);
	}
	checkDrained();
}

void Http3Session::stopSending(int64_t id) {
	nghttp3_conn_shutdown_stream_write(conn, id);
	if (auto stream = find(id)) {
		stream->cancel();
	}
}

void Http3Session::cancelRequests() {
	client->getCancellation()->cancel();
	for (auto &entry : streams) { entry.second->cancelRequest(); }
}

void Http3Session::handleClosed(QuicStreamTransport &) {
	if (drainTimer) {
		sprt::exchange(drainTimer, nullptr)->cancel();
	}
	client->getCancellation()->cancel();
	nghttp3_conn_del(sprt::exchange(conn, nullptr));
	for (auto &entry : streams) { entry.second->stop(); }
	streams.clear();
}

void Http3Session::fail(int error) {
	quic->applicationError = nghttp3_err_infer_quic_app_error_code(error);
	quic->stop(false);
}

void Http3Session::drain() {
	if (drainTimer || shuttingDown) {
		return;
	}
	if (!bindCriticalStreams()) {
		quic->stop(false);
		return;
	}
	if (auto result = nghttp3_conn_submit_shutdown_notice(conn)) {
		fail(result);
		return;
	}
	ngtcp2_conn_info info{};
	ngtcp2_conn_get_conn_info2(quic->conn, &info);
	const auto delay =
			TimeInterval::microseconds(sprt::max(uint64_t(1'000), info.smoothed_rtt / 500));
	drainTimer = quic->actor->loop->schedule(delay, [this](auto *, bool ok) {
		drainTimer = nullptr;
		if (!ok || quic->closing) {
			return;
		}
		if (auto result = nghttp3_conn_shutdown(conn)) {
			fail(result);
			return;
		}
		shuttingDown = true;
		quic->kick();
		checkDrained();
	}, this);
	quic->kick();
}

void Http3Session::checkDrained() {
	if (criticalStreamsBound && shuttingDown && finalGoawayWritten
			&& controlAcknowledged >= controlWritten && streams.empty()
			&& nghttp3_conn_is_drained2(conn)) {
		quic->applicationError = NGHTTP3_H3_NO_ERROR;
		quic->stop(false);
	}
}

Status Http3Stream::headers(const ResponseHead &head, bool noBody) {
	if (!session || cancelled) {
		return Status::ErrorCancelled;
	}
	Vector<HttpField> fields;
	fields.emplace_back(HttpField{":status", mem_std::toString(head.status)});
	for (const auto &field : head.headers) {
		fields.emplace_back(HttpField{httpLowercase(field.name), field.value});
	}
	if (head.status == 205) {
		fields.emplace_back(HttpField{"content-length", "0"});
	} else if (head.status != 204 && head.contentLength) {
		fields.emplace_back(HttpField{"content-length", mem_std::toString(*head.contentLength)});
	}
	Vector<nghttp3_nv> encoded;
	for (auto &field : fields) { encoded.emplace_back(h3Field(field.name, field.value)); }
	static const nghttp3_data_reader reader{
		[](nghttp3_conn *, int64_t id, nghttp3_vec *vec, size_t count, uint32_t *flags, void *user,
				void *) -> nghttp3_ssize {
		auto stream = static_cast<Http3Session *>(user)->find(id);
		if (!stream || stream->cancelled) {
			return NGHTTP3_ERR_WOULDBLOCK;
		}
		const bool hasData = !stream->output.empty() && !stream->emitted;
		if (stream->eof) {
			*flags |= NGHTTP3_DATA_FLAG_EOF;
			if (stream->trailers) {
				*flags |= NGHTTP3_DATA_FLAG_NO_END_STREAM;
			}
		} else if (!hasData) {
			return NGHTTP3_ERR_WOULDBLOCK;
		}
		if (!hasData) {
			return 0;
		}
		if (!count) {
			return NGHTTP3_ERR_WOULDBLOCK;
		}
		vec[0] = {stream->output.data(), stream->output.size()};
		stream->emitted = true;
		return 1;
	}};
	auto result = nghttp3_conn_submit_response(session->conn, id, encoded.data(), encoded.size(),
			noBody ? nullptr : &reader);
	if (result) {
		return Status::ErrorInvalidArguemnt;
	}
	suppressed = noBody;
	session->quic->kick();
	return Status::Ok;
}

WriteResult Http3Stream::data(BytesView bytes) {
	if (!session || cancelled || eof) {
		return {Status::ErrorCancelled, 0};
	}
	auto &quic = *session->quic;
	auto &server = session->server();
	if (!output.empty()) {
		return {Status::ErrorBusy, 0};
	}
	size_t size = sprt::min(bytes.size(), server.config.connectionOutputLimit - quic.queued);
	auto reserved = server.reserved.load();
	do {
		size = sprt::min(size, server.config.serverOutputLimit - reserved);
		if (!size) {
			return {Status::ErrorBusy, 0};
		}
	} while (!server.reserved.compare_exchange_weak(reserved, reserved + size));
	quic.queued += size;
	output.assign(bytes.data(), bytes.data() + size);
	auto result = nghttp3_conn_resume_stream(session->conn, id);
	if (result) {
		return {Status::ErrorCancelled, 0};
	}
	quic.kick();
	return {Status::Ok, size};
}

Status Http3Stream::whenWritable(Function<void(Status)> &&callback) {
	if (!session || cancelled) {
		return Status::ErrorCancelled;
	}
	writable = sprt::move(callback);
	notifyWritable();
	return Status::Ok;
}

void Http3Stream::notifyWritable() {
	if (!session || !writable || cancelled || !output.empty()) {
		return;
	}
	auto &server = session->server();
	const bool ready = session->quic->queued < server.config.connectionOutputLimit
			&& server.reserved.load() < server.config.serverOutputLimit;
	auto self = Rc<Http3Stream>(this);
	auto &actor = *session->quic->actor;
	if (ready) {
		actor.http3Writable.erase(this);
		actor.post([self, callback = sprt::move(writable)] {
			callback(self->cancelled ? Status::ErrorCancelled : Status::Ok);
		});
	} else if (actor.http3Writable.try_emplace(this, [self] { self->notifyWritable(); }).second) {
		server.scheduleWritable(actor);
	}
}

Status Http3Stream::finish(const Vector<HttpField> &fields) {
	if (!session || cancelled) {
		return Status::ErrorCancelled;
	}
	if (suppressed) {
		discardInput();
		return Status::Ok;
	}
	Vector<String> names;
	Vector<nghttp3_nv> encoded;
	names.reserve(fields.size());
	for (const auto &field : fields) {
		names.emplace_back(httpLowercase(field.name));
		encoded.emplace_back(h3Field(names.back(), field.value));
	}
	trailers = !fields.empty();
	if (trailers
			&& nghttp3_conn_submit_trailers(session->conn, id, encoded.data(), encoded.size())) {
		return Status::ErrorInvalidArguemnt;
	}
	eof = true;
	discardInput();
	if (cancelled) {
		return Status::ErrorCancelled;
	}
	if (nghttp3_conn_resume_stream(session->conn, id)) {
		return Status::ErrorCancelled;
	}
	session->quic->kick();
	return Status::Ok;
}

void Http3Stream::sendContinue() {
	if (session && !cancelled) {
		auto field = h3Field(":status", "100");
		if (nghttp3_conn_submit_info(session->conn, id, &field, 1)) {
			cancel();
		} else {
			session->quic->kick();
		}
	}
}

void Http3Stream::consume(size_t size) {
	if (session) {
		session->quic->consumeStream(id, size);
	}
}

void Http3Stream::releaseOutput() {
	if (output.empty()) {
		return;
	}
	const auto size = output.size();
	output = Bytes{};
	acked = 0;
	emitted = false;
	session->quic->release(size);
}

void Http3Stream::discardInput() {
	if (inputEnded || discardingInput) {
		return;
	}
	discardingInput = true;
	auto result = nghttp3_conn_shutdown_stream_read(session->conn, id);
	if (result && result != NGHTTP3_ERR_STREAM_NOT_FOUND) {
		session->fail(result);
		return;
	}
	ngtcp2_conn_shutdown_stream_read(session->quic->conn, 0, id, NGHTTP3_H3_NO_ERROR);
	session->quic->kick();
}

void Http3Stream::disarmHeaders() {
	if (headerTimer) {
		sprt::exchange(headerTimer, nullptr)->cancel();
	}
}

void Http3Stream::cancelRequest() {
	cancelled = true;
	disarmHeaders();
	if (session) {
		session->quic->actor->http3Writable.erase(this);
	}
	writable = nullptr;
	if (request) {
		sprt::exchange(request, nullptr)->h3Cancel();
	}
}

void Http3Stream::cancel() {
	if (!session || cancelled) {
		return;
	}
	cancelRequest();
	nghttp3_conn_shutdown_stream_write(session->conn, id);
	session->quic->resetStream(id, NGHTTP3_H3_REQUEST_CANCELLED);
	// Keep submitted output alive until ngtcp2 reports stream closure.
}

void Http3Stream::stop() {
	cancelRequest();
	releaseOutput();
	session = nullptr;
}

Rc<QuicHttpApplication> makeHttp3(QuicConnection &connection) {
	return Rc<Http3Session>::create(connection);
}

} // namespace
