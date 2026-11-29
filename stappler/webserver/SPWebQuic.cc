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

using sprt::dispatch::DatagramDestination;
using sprt::dispatch::DatagramPacket;
using sprt::dispatch::SocketAddress;

constexpr size_t QuicCidSize = 16;
constexpr size_t QuicPacketSize = 1'200;
constexpr StringView QuicTestAlpn = "stappler-ws3-quic/1";

struct QuicAddress {
	union {
		sockaddr sa;
		sockaddr_in v4;
		sockaddr_in6 v6;
	};
	socklen_t size = 0;

	QuicAddress() : v6{} { }
	explicit QuicAddress(const SocketAddress &from) : QuicAddress() {
		if (from.family == SocketAddress::Family::IPv4) {
			v4.sin_family = AF_INET;
			v4.sin_port = htons(from.port);
#if SPRT_MACOS
			v4.sin_len = sizeof(v4);
#endif
			if (inet_pton(AF_INET, from.host.c_str(), &v4.sin_addr) == 1) {
				size = sizeof(v4);
			}
		} else if (from.family == SocketAddress::Family::IPv6) {
			v6.sin6_family = AF_INET6;
			v6.sin6_port = htons(from.port);
			v6.sin6_scope_id = from.scopeId;
#if SPRT_MACOS
			v6.sin6_len = sizeof(v6);
#endif
			if (inet_pton(AF_INET6, from.host.c_str(), &v6.sin6_addr) == 1) {
				size = sizeof(v6);
			}
		}
	}

	static SocketAddress decode(const ngtcp2_addr &addr) {
		SocketAddress result;
		char text[INET6_ADDRSTRLEN];
		if (addr.addrlen == sizeof(sockaddr_in) && addr.addr->sa_family == AF_INET) {
			auto &v4 = *reinterpret_cast<const sockaddr_in *>(addr.addr);
			if (inet_ntop(AF_INET, &v4.sin_addr, text, sizeof(text))) {
				result.family = SocketAddress::Family::IPv4;
				result.host = text;
				result.port = ntohs(v4.sin_port);
			}
		} else if (addr.addrlen == sizeof(sockaddr_in6) && addr.addr->sa_family == AF_INET6) {
			auto &v6 = *reinterpret_cast<const sockaddr_in6 *>(addr.addr);
			if (inet_ntop(AF_INET6, &v6.sin6_addr, text, sizeof(text))) {
				result.family = SocketAddress::Family::IPv6;
				result.host = text;
				result.port = ntohs(v6.sin6_port);
				result.scopeId = v6.sin6_scope_id;
			}
		}
		return result;
	}
};

ngtcp2_tstamp quicNow() { return nowMicros() * 1'000; }

String quicCid(const uint8_t *bytes, size_t size) {
	return String(reinterpret_cast<const char *>(bytes), size);
}

bool quicRandomCid(ngtcp2_cid &cid, size_t size = QuicCidSize) {
	cid.datalen = size;
	return RAND_bytes(cid.data, int(size)) == 1;
}

struct QuicConnection;
struct QuicRoute {
	QuicConnection *owner = nullptr;
	bool reset = false;
	ngtcp2_stateless_reset_token token{};
};

struct QuicInput {
	Bytes bytes;
	SocketAddress local;
	SocketAddress peer;
	uint32_t interfaceIndex = 0;
	int8_t ecn = -1;
};

} // namespace

struct QuicEndpoint final : Ref {
	ServerData *server = nullptr;
	ServerData::Listener *listener = nullptr;
	QuicServerAccess::Factory factory;
	mem_std::Map<String, QuicRoute> routes;
	Vector<Rc<QuicConnection>> connections;
	Vector<Rc<QuicConnection>> waiting;
	void abortIngress();
	struct Retired {
		String cid;
		ngtcp2_stateless_reset_token token;
		ngtcp2_tstamp expires;
	};
	sprt::__malloc_list<Retired> retired;
	struct Send {
		Bytes bytes;
		DatagramDestination destination;
		Rc<QuicConnection> connection;
		Rc<WorkCredit> credit;
	};
	sprt::__malloc_list<Send> output;
	sprt::array<uint8_t, 32> current{}, previous{}, resetSecret{};
	ngtcp2_tstamp rotated = 0, bucketTime = 0, validationTime = 0;
	size_t tokens = 64, validations = 128;
	bool allowValidation();
	bool hasPrevious = false, writable = false, stopping = false, forced = false;

	bool init(ServerData *, ServerData::Listener *, const QuicServerAccess::Factory &);
	bool allowStateless();
	void receive(const DatagramPacket &);
	void stateless(BytesView, const DatagramPacket &);
	void flush();
	void send(Send &&);
	void wake();
	void stop(bool);
	void erase(QuicConnection *);
	bool addRoute(const String &, QuicRoute);
	void removeRoute(const String &, QuicConnection *);
	void prune();
};

namespace {

struct QuicHttpApplication : QuicApplication {
	virtual int vectors(int64_t &, bool &, ngtcp2_vec *, size_t) = 0;
	virtual void written(int64_t, size_t) = 0;
	virtual void blocked(int64_t, bool shut) = 0;
	virtual void unblocked(int64_t) = 0;
	virtual void acknowledged(int64_t, uint64_t) = 0;
	virtual void streamClosed(int64_t, uint64_t) = 0;
	virtual void stopSending(int64_t) = 0;
	virtual void drain() = 0;
	virtual void cancelRequests() = 0;
};

Rc<QuicHttpApplication> makeHttp3(QuicConnection &);

struct QuicConnection final : Ref, QuicStreamTransport {
	struct Chunk {
		Bytes data;
		uint64_t offset = 0;
		size_t sent = 0;
	};
	struct Stream {
		sprt::__malloc_list<Chunk> output;
		uint64_t assigned = 0, acknowledged = 0;
		size_t heldInput = 0;
		bool fin = false, finSent = false;
	};

	Rc<QuicEndpoint> endpoint;
	Rc<ServerData::Listener> leaseListener;
	Rc<WorkerActor> actor;
	Rc<WorkerActor> logic;
	Rc<WorkCredit> admission;
	Rc<QuicApplication> app;
	QuicHttpApplication *http = nullptr;
	uint64_t clientId = 0;
	SocketAddress peer;
	uint64_t applicationError = 0;
	Rc<sprt::dispatch::Handle> timer;
	mem_std::Map<int64_t, Stream> streams;
	Vector<Function<void()>> events;
	Vector<sprt::pair<String, QuicRoute>> added;
	Vector<String> removed;
	Vector<String> routeKeys; // ingress only
	ngtcp2_conn *conn = nullptr;
	SSL *ssl = nullptr;
	ngtcp2_crypto_ossl_ctx *crypto = nullptr;
	ngtcp2_crypto_conn_ref ref{[](ngtcp2_crypto_conn_ref *ref) {
		return static_cast<QuicConnection *>(ref->user_data)->conn;
	}, this};
	ngtcp2_stateless_reset_token initialReset{};
	sprt::array<uint8_t, 32> resetSecret{};
	ngtcp2_cid initialCid{};
	size_t queued = 0;
	size_t selectedHost = SIZE_MAX;
	sprt::atomic<bool> detached = false;
	Stream *findStream(int64_t id);
	bool handshaking = false, ready = false, done = false, flight = false;
	bool closing = false, draining = false, waitingCredit = false;
	ngtcp2_tstamp closeAt = 0, lastTimestamp = 0;
	ngtcp2_tstamp stamp() { return lastTimestamp = quicNow(); }
	Bytes pending, closePacket;
	DatagramDestination destination;
	ngtcp2_tstamp lastClose = 0;
	bool randomFailed = false;

	~QuicConnection() override { destroy(); }
	bool open(const QuicInput &, const ngtcp2_cid &odcid);
	void receive(const QuicInput &);
	void pump();
	void kick();
	bool pumpPosted = false;
	void schedule();
	void submit();
	void sent(Status, ngtcp2_tstamp);
	void stop(bool force, int error = 0);
	void finish();
	void destroy();
	void release(size_t);
	void dispatchEvents();
	void syncRoutes();
	void retireStream(int64_t);
	void closeFromPeer();
	bool isOwner() const { return actor->threadId == sprt::dispatch::Thread::getCurrentThreadId(); }

	Status openStream(bool, int64_t &) override;
	Status writeStream(int64_t, BytesView, bool) override;
	void consumeStream(int64_t, size_t) override;
	void resetStream(int64_t, uint64_t) override;
	// Test adapter jobs for LogicWorker are posted through the same bounded executor.
	Status dispatchLogic(size_t, Function<Resume()> &&) override;
};

int selectQuicAlpn(SSL *, const unsigned char **out, unsigned char *len, const unsigned char *input,
		unsigned int size, void *h3) {
	while (size) {
		auto length = *input++;
		--size;
		if (!length || length > size) {
			break;
		}
		if (StringView(reinterpret_cast<const char *>(input), length) == (h3 ? StringView("h3") : QuicTestAlpn)) {
			*out = input;
			*len = length;
			return SSL_TLSEXT_ERR_OK;
		}
		size -= length;
		input += length;
	}
	return SSL_TLSEXT_ERR_ALERT_FATAL;
}

int selectQuicSni(SSL *ssl, int *alert, void *) {
	auto ref = static_cast<ngtcp2_crypto_conn_ref *>(SSL_get_app_data(ssl));
	auto connection = static_cast<QuicConnection *>(ref->user_data);
	auto raw = SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name);
	if (!raw) {
		return SSL_TLSEXT_ERR_OK;
	}
	const auto &bindings =
			connection->endpoint->server->quicBindings[connection->endpoint->listener->index];
	String name;
	if (tlsName(raw, name)) {
		for (size_t i = 1; i < bindings.size(); ++i) {
			if (bindings[i].name == name && SSL_set_SSL_CTX(ssl, bindings[i].context->value)) {
				connection->selectedHost = bindings[i].host;
				return SSL_TLSEXT_ERR_OK;
			}
		}
	}
	*alert = SSL_AD_UNRECOGNIZED_NAME;
	return SSL_TLSEXT_ERR_ALERT_FATAL;
}

Error setupQuicTls(ServerData &server, size_t index) {
	static const bool initialized = ngtcp2_crypto_ossl_init() == 0;
	if (!initialized) {
		return Error::MissingCapability;
	}
	const auto &endpoint = server.config.endpoints[index];
	auto &bindings = server.quicBindings[index];
	auto add = [&](String name, const TlsBinding &binding) {
		for (const auto &old : bindings) {
			if (old.name == name) {
				return Error::InvalidConfig;
			}
		}
		size_t host = 0;
		for (; host < server.config.hosts.size(); ++host) {
			if (server.config.hosts[host].id == binding.host) {
				break;
			}
		}
		if (host == server.config.hosts.size()
				|| (endpoint.protocol == EndpointProtocol::Http3
						&& sprt::none_of(server.httpBindings[index].begin(),
								server.httpBindings[index].end(),
								[host](const auto &item) { return item.host == host; }))) {
			return Error::InvalidConfig;
		}
		for (const auto &identity : server.config.tlsIdentities) {
			if (identity.id != binding.identity) {
				continue;
			}
			auto tls = Rc<TlsContext>::create(identity);
			if (!tls) {
				return Error::TlsIdentityInvalid;
			}
			SSL_CTX_set_alpn_select_cb(tls->value, selectQuicAlpn,
					endpoint.protocol == EndpointProtocol::Http3 ? &server : nullptr);
			SSL_CTX_set_tlsext_servername_callback(tls->value, selectQuicSni);
			bindings.emplace_back(TlsHost{sprt::move(name), host, sprt::move(tls)});
			return Error::None;
		}
		return Error::InvalidConfig;
	};
	auto error = add({}, endpoint.tls.fallback);
	for (auto &binding : endpoint.tls.names) {
		if (error != Error::None) {
			break;
		}
		String name;
		error = tlsName(binding.name, name) ? add(sprt::move(name), binding.binding)
											: Error::InvalidConfig;
	}
	return error;
}

} // namespace

Status QuicServerAccess::attach(Server &server, StringView endpoint, Factory factory) {
	auto data = server._data;
	if (!data || !factory) {
		return Status::ErrorInvalidArguemnt;
	}
	sprt::unique_lock lock(data->commands);
	if (data->state.load() != ServerState::Created || data->stopAccepted) {
		return Status::ErrorAlreadyPerformed;
	}
	for (const auto &config : data->config.endpoints) {
		if (config.id == endpoint && config.protocol == EndpointProtocol::Datagram) {
			return data->quicFactories.try_emplace(config.id, sprt::move(factory)).second
					? Status::Ok
					: Status::ErrorAlreadyPerformed;
		}
	}
	return Status::ErrorInvalidArguemnt;
}

namespace {

QuicConnection::Stream *QuicConnection::findStream(int64_t id) {
	auto it = streams.find(id);
	return it == streams.end() ? nullptr : &it->second;
}

bool QuicConnection::open(const QuicInput &packet, const ngtcp2_cid &odcid) {
	ngtcp2_pkt_hd header{};
	if (ngtcp2_accept(&header, packet.bytes.data(), packet.bytes.size()) != 0) {
		return false;
	}
	ngtcp2_callbacks callbacks{};
	callbacks.recv_client_initial = ngtcp2_crypto_recv_client_initial_cb;
	callbacks.recv_crypto_data = ngtcp2_crypto_recv_crypto_data_cb;
	callbacks.encrypt = ngtcp2_crypto_encrypt_cb;
	callbacks.decrypt = ngtcp2_crypto_decrypt_cb;
	callbacks.hp_mask = ngtcp2_crypto_hp_mask_cb;
	callbacks.update_key = ngtcp2_crypto_update_key_cb;
	callbacks.delete_crypto_aead_ctx = ngtcp2_crypto_delete_crypto_aead_ctx_cb;
	callbacks.delete_crypto_cipher_ctx = ngtcp2_crypto_delete_crypto_cipher_ctx_cb;
	callbacks.version_negotiation = ngtcp2_crypto_version_negotiation_cb;
	callbacks.get_path_challenge_data2 = ngtcp2_crypto_get_path_challenge_data2_cb;
	callbacks.rand = [](uint8_t *bytes, size_t len, const ngtcp2_rand_ctx *ctx) {
		if (RAND_bytes(bytes, int(len)) != 1) {
			memset(bytes, 0, len);
			static_cast<QuicConnection *>(ctx->native_handle)->randomFailed = true;
		}
	};
	callbacks.get_new_connection_id2 = [](ngtcp2_conn *, ngtcp2_cid *cid,
											   ngtcp2_stateless_reset_token *token, size_t len,
											   void *user) {
		auto self = static_cast<QuicConnection *>(user);
		if (len != QuicCidSize || !quicRandomCid(*cid, len)
				|| ngtcp2_crypto_generate_stateless_reset_token(token->data,
						   self->resetSecret.data(), self->resetSecret.size(), cid)
						!= 0) {
			return NGTCP2_ERR_CALLBACK_FAILURE;
		}
		self->added.emplace_back(quicCid(cid->data, cid->datalen), QuicRoute{self, true, *token});
		return 0;
	};
	callbacks.remove_connection_id = [](ngtcp2_conn *, const ngtcp2_cid *cid, void *user) {
		static_cast<QuicConnection *>(user)->removed.emplace_back(quicCid(cid->data, cid->datalen));
		return 0;
	};
	callbacks.handshake_completed = [](ngtcp2_conn *, void *user) {
		auto self = static_cast<QuicConnection *>(user);
		if (SSL_version(self->ssl) != TLS1_3_VERSION) {
			return NGTCP2_ERR_CALLBACK_FAILURE;
		}
		self->ready = true;
		if (sprt::exchange(self->handshaking, false)) {
			--self->endpoint->server->handshakes;
		}
		self->events.emplace_back([self] {
			if (self->endpoint->server->config.endpoints[self->endpoint->listener->index].protocol
					== EndpointProtocol::Http3) {
				auto http = makeHttp3(*self);
				self->http = http.get();
				self->app = sprt::move(http);
				if (!self->http) {
					self->applicationError = NGHTTP3_H3_INTERNAL_ERROR;
					self->stop(false);
				}
			} else {
				self->app = self->endpoint->factory();
			}
			if (self->app) {
				self->app->handleReady(*self);
			}
		});
		return 0;
	};
	callbacks.recv_stream_data = [](ngtcp2_conn *, uint32_t flags, int64_t id, uint64_t,
										 const uint8_t *bytes, size_t len, void *user, void *) {
		auto self = static_cast<QuicConnection *>(user);
		if (!self->ready || (flags & NGTCP2_STREAM_DATA_FLAG_0RTT)) {
			return NGTCP2_ERR_CALLBACK_FAILURE;
		}
		auto &stream = self->streams.try_emplace(id).first->second;
		stream.heldInput += len;
		Bytes data;
		if (len) {
			data.assign(bytes, bytes + len);
		}
		self->events.emplace_back([self, id, data = sprt::move(data),
										  fin = bool(flags & NGTCP2_STREAM_DATA_FLAG_FIN)] {
			if (self->app && self->findStream(id)) {
				self->app->handleData(*self, id, data, fin);
			}
		});
		return 0;
	};
	callbacks.acked_stream_data_offset = [](ngtcp2_conn *, int64_t id, uint64_t offset,
												 uint64_t length, void *user, void *) {
		auto self = static_cast<QuicConnection *>(user);
		if (self->http) {
			self->events.emplace_back([self, id, offset, length] {
				self->http->acknowledged(id, offset + length);
			});
		}
		if (auto stream = self->findStream(id); stream && offset <= stream->acknowledged) {
			stream->acknowledged = offset + length;
			while (!stream->output.empty()) {
				auto &chunk = stream->output.front();
				if (chunk.offset + chunk.data.size() > stream->acknowledged) {
					break;
				}
				self->release(chunk.data.size());
				stream->output.pop_front();
			}
		}
		return 0;
	};
	callbacks.stream_reset = [](ngtcp2_conn *, int64_t id, uint64_t, uint64_t error, void *user,
									 void *) {
		auto self = static_cast<QuicConnection *>(user);
		self->events.emplace_back([self, id, error] {
			if (self->app) {
				self->app->handleReset(*self, id, error);
			}
		});
		return 0;
	};
	callbacks.stream_close = [](ngtcp2_conn *, uint32_t, int64_t id, uint64_t error,
									 void *user, void *) {
		auto self = static_cast<QuicConnection *>(user);
		self->events.emplace_back([self, id, error] {
			if (self->http) { self->http->streamClosed(id, error); }
			self->retireStream(id);
		});
		return 0;
	};
	callbacks.extend_max_stream_data = [](ngtcp2_conn *, int64_t id, uint64_t, void *user, void *) {
		auto self = static_cast<QuicConnection *>(user);
		if (self->http) { self->events.emplace_back([self, id] { self->http->unblocked(id); }); }
		return 0;
	};
	callbacks.recv_stop_sending = [](ngtcp2_conn *, int64_t id, uint64_t, void *user, void *) {
		auto self = static_cast<QuicConnection *>(user);
		if (self->http) { self->events.emplace_back([self, id] { self->http->stopSending(id); }); }
		return 0;
	};
	QuicAddress local(packet.local), remote(packet.peer);
	if (!local.size || !remote.size) {
		return false;
	}
	ngtcp2_path path{{&local.sa, local.size}, {&remote.sa, remote.size},
		reinterpret_cast<void *>(uintptr_t(packet.interfaceIndex))};

	ngtcp2_settings settings;
	ngtcp2_settings_default(&settings);
	settings.initial_ts = stamp();
	settings.rand_ctx.native_handle = this;
	settings.handshake_timeout = sprt::min(endpoint->server->config.handshakeTimeout.toMicros(),
										 uint64_t(UINT64_MAX / 1'000))
			* 1'000;
	settings.max_tx_udp_payload_size = QuicPacketSize;
	settings.no_pmtud = 1;
	settings.token = header.token;
	settings.tokenlen = header.tokenlen;
	settings.token_type = NGTCP2_TOKEN_TYPE_RETRY;

	ngtcp2_transport_params params;
	ngtcp2_transport_params_default(&params);
	params.original_dcid = odcid;
	params.original_dcid_present = 1;
	params.retry_scid = header.dcid;
	params.retry_scid_present = 1;
	params.initial_max_data = 1'024 * 1'024;
	params.initial_max_stream_data_bidi_remote = 64 * 1'024;
	params.initial_max_stream_data_bidi_local = 64 * 1'024;
	params.initial_max_stream_data_uni = 64 * 1'024;
	params.initial_max_streams_bidi =
			endpoint->server->config.endpoints[endpoint->listener->index].protocol == EndpointProtocol::Http3
			? endpoint->server->config.http3.requestStreams : 64;
	params.initial_max_streams_uni = 8;
	params.max_idle_timeout = 30 * NGTCP2_SECONDS;
	params.disable_active_migration = 1;
	params.stateless_reset_token_present = 1;
	memcpy(params.stateless_reset_token, initialReset.data, sizeof(initialReset.data));

	const auto &bindings = endpoint->server->quicBindings[endpoint->listener->index];
	selectedHost = bindings.front().host;
	if (ngtcp2_conn_server_new(&conn, &header.scid, &initialCid, &path, header.version, &callbacks,
				&settings, &params, nullptr, this)
					!= 0
			|| !(ssl = SSL_new(bindings.front().context->value))
			|| ngtcp2_crypto_ossl_ctx_new(&crypto, ssl) != 0
			|| ngtcp2_crypto_ossl_configure_server_session(ssl) != 0 || randomFailed) {
		return false;
	}
	SSL_set_app_data(ssl, &ref);
	SSL_set_accept_state(ssl);
	ngtcp2_conn_set_tls_native_handle(conn, crypto);
	receive(packet);
	return true;
}

void QuicConnection::dispatchEvents() {
	auto pendingEvents = sprt::move(events);
	ScopedContext scope(endpoint->server->hosts[selectedHost]);
	for (auto &event : pendingEvents) {
		if (done || closing) { break; }
		event();
	}
}

void QuicConnection::receive(const QuicInput &packet) {
	if (done || !conn || draining) {
		return;
	}
	if (closing) {
		if (pending.empty() && !flight && !closePacket.empty()
				&& quicNow() - lastClose >= ngtcp2_conn_get_pto2(conn)) {
			pending = closePacket;
			submit();
		}
		return;
	}
	QuicAddress local(packet.local), remote(packet.peer);
	if (!local.size || !remote.size) {
		return;
	}
	ngtcp2_path path{{&local.sa, local.size}, {&remote.sa, remote.size},
		reinterpret_cast<void *>(uintptr_t(packet.interfaceIndex))};
	ngtcp2_pkt_info info{};
	if (packet.ecn >= 0) {
		info.ecn = uint8_t(packet.ecn);
	}
	const auto status = ngtcp2_conn_read_pkt(conn, &path, &info, packet.bytes.data(),
			packet.bytes.size(), stamp());
	syncRoutes();
	if (randomFailed) {
		finish();
		return;
	}
	if (status == NGTCP2_ERR_DRAINING) {
		closeFromPeer();
		return;
	}
	if (status == NGTCP2_ERR_DISCARD_PKT) {
		schedule();
		return;
	}
	if (status == NGTCP2_ERR_DROP_CONN || status == NGTCP2_ERR_IDLE_CLOSE) {
		finish();
		return;
	}
	if (status < 0) {
		stop(false, status);
		return;
	}
	dispatchEvents();
	pump();
}

void QuicConnection::syncRoutes() {
	if (added.empty() && removed.empty()) {
		return;
	}
	endpoint->server->ingressActor->post(
			[self = Rc<QuicConnection>(this), add = sprt::exchange(added, {}),
					remove = sprt::exchange(removed, {})] {
		if (self->detached.load()) {
			return;
		}
		for (auto &cid : remove) { self->endpoint->removeRoute(cid, self); }
		for (auto &entry : add) {
			if (!self->endpoint->addRoute(entry.first, entry.second)) {
				self->actor->post([self] { self->finish(); });
				return;
			}
		}
	});
}

void QuicConnection::schedule() {
	if (timer) {
		auto old = sprt::move(timer);
		old->cancel();
	}
	if (!conn || done) {
		return;
	}
	auto next = closing || draining ? closeAt : ngtcp2_conn_get_expiry2(conn);
	if (next == UINT64_MAX) {
		return;
	}
	auto now = quicNow();
	auto micros = next > now ? (next - now + 999) / 1'000 : 1;
	timer = Looper::getIfExists()->schedule(TimeInterval::microseconds(micros),
			[self = Rc<QuicConnection>(this)](auto *, bool ok) {
		if (!ok || self->done) {
			return;
		}
		self->timer = nullptr;
		if (self->closing || self->draining) {
			self->finish();
			return;
		}
		auto result = ngtcp2_conn_handle_expiry(self->conn, self->stamp());
		self->syncRoutes();
		if (self->randomFailed) {
			self->finish();
			return;
		}
		if (result == NGTCP2_ERR_IDLE_CLOSE || result == NGTCP2_ERR_DROP_CONN
				|| result == NGTCP2_ERR_HANDSHAKE_TIMEOUT) {
			self->finish();
		} else if (result) {
			self->stop(false, result);
		} else {
			self->pump();
		}
	});
	if (!timer) {
		finish();
	}
}

void QuicConnection::kick() {
	if (pumpPosted || done || closing || draining) {
		return;
	}
	pumpPosted = true;
	if (!actor->post([self = Rc<QuicConnection>(this)] {
		self->pumpPosted = false;
		self->pump();
	})) {
		pumpPosted = false;
	}
}

void QuicConnection::pump() {
	if (done || !conn || draining || closing) {
		return;
	}
	if (flight || waitingCredit || !pending.empty()) {
		schedule();
		return;
	}
	uint8_t bytes[QuicPacketSize];
	ngtcp2_path_storage path;
	ngtcp2_path_storage_zero(&path);
	ngtcp2_pkt_info info{};
	ngtcp2_ssize count = -1, length = 0;
	bool packet = false;
	auto generate = [&](int64_t id, Chunk *chunk, bool fin) {
		ngtcp2_vec vec{};
		if (chunk) {
			vec = {chunk->data.data() + chunk->sent, chunk->data.size() - chunk->sent};
		}
		count = -1;
		return ngtcp2_conn_writev_stream(conn, &path.path, &info, bytes, sizeof(bytes), &count,
				fin ? NGTCP2_WRITE_STREAM_FLAG_FIN : 0, id, chunk ? &vec : nullptr, chunk ? 1 : 0,
				stamp());
	};
	for (auto &entry : streams) {
		auto &stream = entry.second;
		if (stream.finSent) {
			continue;
		}
		auto it = stream.output.begin();
		while (it != stream.output.end() && it->sent == it->data.size()) { ++it; }
		auto chunk = it == stream.output.end() ? nullptr : &*it;
		if (!chunk && !stream.fin) {
			continue;
		}
		auto last = it;
		const bool fin = stream.fin && (!chunk || ++last == stream.output.end());
		length = generate(entry.first, chunk, fin);
		if (length == NGTCP2_ERR_STREAM_DATA_BLOCKED || length == NGTCP2_ERR_STREAM_SHUT_WR
				|| length == NGTCP2_ERR_STREAM_NOT_FOUND) {
			continue;
		}
		if (count >= 0) {
			if (chunk) {
				chunk->sent += size_t(count);
			}
			if (fin && (!chunk || chunk->sent == chunk->data.size())) {
				stream.finSent = true;
			}
		}
		packet = true;
		break;
	}
	if (http && ngtcp2_conn_get_max_data_left2(conn)) {
		int64_t id = -1;
		bool fin = false;
		ngtcp2_vec vectors[16];
		const auto vectorCount = http->vectors(id, fin, vectors, 16);
		if (done || closing) { return; }
		if (vectorCount >= 0 && id != -1) {
			length = ngtcp2_conn_writev_stream(conn, &path.path, &info, bytes, sizeof(bytes),
					&count, fin ? NGTCP2_WRITE_STREAM_FLAG_FIN : 0, id, vectors,
					size_t(vectorCount), stamp());
			if (length == NGTCP2_ERR_STREAM_DATA_BLOCKED || length == NGTCP2_ERR_STREAM_SHUT_WR
					|| length == NGTCP2_ERR_STREAM_NOT_FOUND) {
				http->blocked(id, length != NGTCP2_ERR_STREAM_DATA_BLOCKED);
				kick();
			} else {
				if (count >= 0) { http->written(id, size_t(count)); }
				if (done || closing) { return; }
				packet = true;
			}
		}
	}
	if (!packet) {
		length = generate(-1, nullptr, false);
	}
	syncRoutes();
	dispatchEvents();
	if (done || closing) { return; }
	if (randomFailed) {
		finish();
		return;
	}
	if (length < 0) {
		stop(false, int(length));
		return;
	}
	if (length) {
		pending.assign(bytes, bytes + length);
		destination = {};
		destination.peer = QuicAddress::decode(path.path.remote);
		destination.source = QuicAddress::decode(path.path.local);
		destination.interfaceIndex = uint32_t(uintptr_t(path.path.user_data));
		destination.ecn = int8_t(info.ecn);
		submit();
	}
	schedule();
}

void QuicConnection::submit() {
	if (done || flight || waitingCredit || pending.empty()) {
		return;
	}
	auto data = endpoint->server;
	auto credit = data->credit(data->udpOutCount, data->udpOutBytes, pending.size(),
			data->config.maxDatagramPackets, data->config.maxDatagramBytes, admission->lease);
	if (!credit) {
		waitingCredit = true;
		if (!data->ingressActor->post([self = Rc<QuicConnection>(this)] {
			if (!self->detached.load()) {
				self->endpoint->waiting.emplace_back(self);
				self->endpoint->wake();
			}
		})) {
			finish();
		}
		return;
	}
	flight = true;
	if (!data->ingressActor->post([self = Rc<QuicConnection>(this),
										  send = QuicEndpoint::Send{sprt::move(pending),
											  destination, this, sprt::move(credit)}]() mutable {
		self->endpoint->send(sprt::move(send));
	})) {
		finish();
	}
}

void QuicConnection::sent(Status status, ngtcp2_tstamp time) {
	if (done) {
		return;
	}
	flight = false;
	if (status != Status::Ok) {
		finish();
		return;
	}
	if (closing) {
		lastClose = time;
		submit();
		return;
	}
	if (!draining) {
		lastTimestamp = sprt::max(time, lastTimestamp);
		ngtcp2_conn_update_pkt_tx_time(conn, lastTimestamp);
		pump();
	}
}

void QuicConnection::stop(bool force, int error) {
	if (done) {
		return;
	}
	if (force || !conn) {
		finish();
		return;
	}
	if (closing || draining) {
		return;
	}
	closing = true;
	if (http) { http->cancelRequests(); }
	ngtcp2_ccerr cause;
	ngtcp2_ccerr_default(&cause);
	if (applicationError) {
		ngtcp2_ccerr_set_application_error(&cause, applicationError, nullptr, 0);
	} else if (error == NGTCP2_ERR_CRYPTO) {
		ngtcp2_ccerr_set_tls_alert(&cause, ngtcp2_conn_get_tls_alert(conn), nullptr, 0);
	} else if (error) {
		ngtcp2_ccerr_set_liberr(&cause, error, nullptr, 0);
	}
	uint8_t bytes[QuicPacketSize];
	ngtcp2_path_storage path;
	ngtcp2_path_storage_zero(&path);
	ngtcp2_pkt_info info{};
	const auto now = quicNow();
	auto length = ngtcp2_conn_write_connection_close(conn, &path.path, &info, bytes, sizeof(bytes),
			&cause, stamp());
	closeAt = now + 3 * ngtcp2_conn_get_pto2(conn);
	if (length > 0) {
		closePacket.assign(bytes, bytes + length);
		pending = closePacket;
		destination = {};
		destination.peer = QuicAddress::decode(path.path.remote);
		destination.source = QuicAddress::decode(path.path.local);
		destination.interfaceIndex = uint32_t(uintptr_t(path.path.user_data));
		if (destination.peer.isValid()) {
			submit();
		}
	}
	schedule();
}

void QuicConnection::closeFromPeer() {
	draining = true;
	if (http) { http->cancelRequests(); }
	pending.clear();
	closeAt = quicNow() + 3 * ngtcp2_conn_get_pto2(conn);
	schedule();
}

void QuicConnection::finish() {
	if (sprt::exchange(done, true)) {
		return;
	}
	detached.store(true);
	if (timer) {
		auto old = sprt::move(timer);
		old->cancel();
	}
	// The transport can reference HTTP/3 vectors up to destruction.
	if (conn) { ngtcp2_conn_del(sprt::exchange(conn, nullptr)); }
	if (app) {
		ScopedContext scope(endpoint->server->hosts[selectedHost]);
		app->handleClosed(*this);
		app = nullptr;
		http = nullptr;
	}
	actor->quicShutdown.erase(this);
	destroy();
	endpoint->server->ingressActor->post(
			[self = Rc<QuicConnection>(this)] { self->endpoint->erase(self); });
}

void QuicConnection::destroy() {
	if (conn) {
		ngtcp2_conn_del(sprt::exchange(conn, nullptr));
	}
	if (ssl) {
		SSL_set_app_data(ssl, nullptr);
		SSL_free(sprt::exchange(ssl, nullptr));
	}
	if (crypto) {
		ngtcp2_crypto_ossl_ctx_del(sprt::exchange(crypto, nullptr));
	}
	if (queued) {
		release(queued);
	}
	streams.clear();
	if (sprt::exchange(handshaking, false)) {
		--endpoint->server->handshakes;
	}
}

void QuicConnection::release(size_t size) {
	queued -= size;
	endpoint->server->reserved.fetch_sub(size);
	if (size) {
		endpoint->server->scheduleAllWritable();
	}
}

void QuicConnection::retireStream(int64_t id) {
	auto it = streams.find(id);
	if (it != streams.end()) {
		for (auto &chunk : it->second.output) { release(chunk.data.size()); }
		ngtcp2_conn_extend_max_offset(conn, it->second.heldInput);
		streams.erase(it);
	}
	if (!ngtcp2_conn_is_local_stream2(conn, id)) {
		if (ngtcp2_is_bidi_stream(id)) {
			ngtcp2_conn_extend_max_streams_bidi(conn, 1);
		} else {
			ngtcp2_conn_extend_max_streams_uni(conn, 1);
		}
	}
}

Status QuicConnection::openStream(bool bidi, int64_t &id) {
	if (!isOwner() || !ready || done || closing || draining) {
		return Status::ErrorNotPermitted;
	}
	auto result = bidi ? ngtcp2_conn_open_bidi_stream(conn, &id, nullptr)
					   : ngtcp2_conn_open_uni_stream(conn, &id, nullptr);
	if (result) {
		return Status::ErrorBusy;
	}
	streams.try_emplace(id);
	return Status::Ok;
}

Status QuicConnection::writeStream(int64_t id, BytesView bytes, bool fin) {
	if (!isOwner() || done || closing || draining) {
		return Status::ErrorCancelled;
	}
	auto stream = findStream(id);
	if (!stream || stream->fin
			|| (!ngtcp2_is_bidi_stream(id) && !ngtcp2_conn_is_local_stream2(conn, id))) {
		return Status::ErrorInvalidArguemnt;
	}
	auto data = endpoint->server;
	if (bytes.size() > data->config.connectionOutputLimit - queued) {
		return Status::ErrorBusy;
	}
	auto current = data->reserved.load();
	do {
		if (bytes.size() > data->config.serverOutputLimit - current) {
			return Status::ErrorBusy;
		}
	} while (!data->reserved.compare_exchange_weak(current, current + bytes.size()));
	if (!bytes.empty()) {
		auto &chunk = stream->output.emplace_back();
		chunk.offset = stream->assigned;
		chunk.data.assign(bytes.data(), bytes.data() + bytes.size());
		stream->assigned += bytes.size();
		queued += bytes.size();
	}
	stream->fin = fin;
	kick();
	return Status::Ok;
}

void QuicConnection::consumeStream(int64_t id, size_t bytes) {
	if (!isOwner() || done || !conn) {
		return;
	}
	auto stream = findStream(id);
	if (stream && bytes <= stream->heldInput) {
		stream->heldInput -= bytes;
		ngtcp2_conn_extend_max_stream_offset(conn, id, bytes);
		ngtcp2_conn_extend_max_offset(conn, bytes);
		kick();
	}
}

void QuicConnection::resetStream(int64_t id, uint64_t error) {
	if (isOwner() && !done && conn && !closing && !draining) {
		ngtcp2_conn_shutdown_stream(conn, 0, id, error);
		kick();
	}
}

Status QuicConnection::dispatchLogic(size_t bytes, Function<Resume()> &&work) {
	if (!isOwner() || done || closing || draining) {
		return Status::ErrorCancelled;
	}
	if (!logic) {
		auto resume = work();
		if (resume) {
			resume(*this);
		}
		return Status::Ok;
	}
	auto data = endpoint->server;
	auto credit = data->credit(data->logicCount, data->logicBytes, bytes, data->config.maxLogicJobs,
			data->config.maxLogicBytes, admission->lease);
	if (!credit) {
		++data->rejectedLogic;
		return Status::ErrorBusy;
	}
	return logic->post([self = Rc<QuicConnection>(this), credit, work = sprt::move(work)] {
		if (self->detached.load()) {
			return;
		}
		auto resume = work();
		self->actor->post([self, credit, resume = sprt::move(resume)] {
			if (!self->done && !self->closing && !self->draining && resume) {
				resume(*self);
				self->pump();
			}
		});
	})
			? Status::Ok
			: Status::ErrorCancelled;
}

} // namespace

bool QuicEndpoint::init(ServerData *data, ServerData::Listener *slot,
		const QuicServerAccess::Factory &create) {
	server = data;
	listener = slot;
	factory = create;
	rotated = bucketTime = validationTime = quicNow();
	return RAND_bytes(current.data(), int(current.size())) == 1
			&& RAND_bytes(resetSecret.data(), int(resetSecret.size())) == 1;
}

bool QuicEndpoint::allowStateless() {
	constexpr auto interval = NGTCP2_SECONDS / 256;
	auto now = quicNow();
	auto add = (now - bucketTime) / interval;
	if (add) {
		tokens = sprt::min(size_t(64), tokens + size_t(add));
		bucketTime += add * interval;
	}
	if (!tokens) {
		return false;
	}
	--tokens;
	return true;
}

bool QuicEndpoint::allowValidation() {
	constexpr auto interval = NGTCP2_SECONDS / 1'024;
	auto now = quicNow();
	auto add = (now - validationTime) / interval;
	if (add) {
		validations = sprt::min(size_t(128), validations + size_t(add));
		validationTime += add * interval;
	}
	if (!validations) {
		return false;
	}
	--validations;
	return true;
}

void QuicEndpoint::prune() {
	auto now = quicNow();
	while (!retired.empty() && retired.front().expires <= now) { retired.pop_front(); }
}

bool QuicEndpoint::addRoute(const String &cid, QuicRoute route) {
	if (!routes.try_emplace(cid, route).second) {
		return false;
	}
	route.owner->routeKeys.emplace_back(cid);
	return true;
}

void QuicEndpoint::removeRoute(const String &cid, QuicConnection *connection) {
	auto it = routes.find(cid);
	if (it == routes.end() || it->second.owner != connection) {
		return;
	}
	if (it->second.reset) {
		prune();
		if (retired.size() >= 4'096) {
			retired.pop_front();
		}
		retired.emplace_back(Retired{cid, it->second.token, quicNow() + 30 * NGTCP2_SECONDS});
	}
	routes.erase(it);
	auto key = sprt::find(connection->routeKeys.begin(), connection->routeKeys.end(), cid);
	if (key != connection->routeKeys.end()) {
		connection->routeKeys.erase(key);
	}
}

void QuicEndpoint::stateless(BytesView bytes, const DatagramPacket &packet) {
	if (!listener->datagram || bytes.empty() || bytes.size() > packet.payload.size()) {
		return;
	}
	DatagramDestination dst;
	dst.peer = packet.peer;
	if (listener->datagram->getCapabilities().packetInfo) {
		dst.source = packet.local;
		dst.interfaceIndex = packet.interfaceIndex;
	}
	if (listener->datagram->send(bytes, dst) != Status::Ok) {
		++server->droppedDatagrams;
	}
}

void QuicEndpoint::receive(const DatagramPacket &packet) {
	if (forced || !listener->datagram || packet.payload.empty() || packet.truncated
			|| packet.ancillaryTruncated
			|| (server->state.load() != ServerState::Ready && !stopping)) {
		return;
	}
	auto bytes = packet.payload;
	const bool longHeader = (bytes[0] & 0x80) != 0;
	ngtcp2_version_cid header{};
	auto decoded = ngtcp2_pkt_decode_version_cid(&header, bytes.data(), bytes.size(), QuicCidSize);
	if ((decoded && decoded != NGTCP2_ERR_VERSION_NEGOTIATION) || !header.dcidlen) {
		return;
	}
	uint8_t buffer[QuicPacketSize];
	if (longHeader && header.version != NGTCP2_PROTO_VER_V1) {
		if (!stopping && header.version && bytes.size() >= QuicPacketSize && allowStateless()) {
			uint8_t random;
			const uint32_t v1 = NGTCP2_PROTO_VER_V1;
			if (RAND_bytes(&random, 1) != 1) {
				return;
			}
			auto len = ngtcp2_pkt_write_version_negotiation(buffer, sizeof(buffer), random,
					header.scid, header.scidlen, header.dcid, header.dcidlen, &v1, 1);
			if (len > 0) {
				stateless(BytesView(buffer, size_t(len)), packet);
			}
		}
		return;
	}
	auto cid = quicCid(header.dcid, header.dcidlen);
	auto route = routes.find(cid);
	auto deliver = [&](Rc<QuicConnection> connection, const ngtcp2_cid *initial) {
		auto credit = server->credit(server->udpInCount, server->udpInBytes, bytes.size(),
				server->config.maxDatagramPackets, server->config.maxDatagramBytes,
				connection->admission->lease);
		if (!credit) {
			return false;
		}
		QuicInput input{Bytes(bytes.data(), bytes.data() + bytes.size()), packet.local, packet.peer,
			packet.interfaceIndex, packet.ecn};
		auto initialId = initial ? sprt::optional<ngtcp2_cid>(*initial) : sprt::nullopt;
		return connection->actor->post([connection, input = sprt::move(input), initialId, credit] {
			if (connection->detached.load()) {
				return;
			}
			if (initialId) {
				// This registry is owner-thread state. Its handler also runs when the reactor fails.
				connection->actor->quicShutdown.try_emplace(connection.get(),
						[connection] { connection->finish(); });
				if (!connection->open(input, *initialId)) {
					connection->finish();
				}
			} else {
				connection->receive(input);
			}
		});
	};
	if (route != routes.end()) {
		if (!deliver(Rc<QuicConnection>(route->second.owner), nullptr)) {
			++server->droppedDatagrams;
		}
		return;
	}
	if (stopping) {
		return;
	}
	if (!longHeader) {
		if (bytes.size() <= 21 || !(bytes[0] & 0x40) || !allowStateless()) {
			return;
		}
		prune();
		for (auto &entry : retired) {
			if (entry.cid != cid) {
				continue;
			}
			uint8_t random[24];
			if (RAND_bytes(random, sizeof(random)) != 1) {
				return;
			}
			auto len = ngtcp2_pkt_write_stateless_reset2(buffer,
					sprt::min(bytes.size() - 1, sizeof(buffer)), &entry.token, random,
					sizeof(random));
			if (len > 0) {
				stateless(BytesView(buffer, size_t(len)), packet);
			}
			return;
		}
		return;
	}

	ngtcp2_pkt_hd initial{};
	if (bytes.size() < QuicPacketSize || ngtcp2_accept(&initial, bytes.data(), bytes.size()) != 0) {
		return;
	}
	QuicAddress peer(packet.peer);
	if (!peer.size) {
		return;
	}
	const auto now = quicNow();
	if (now - rotated >= 300 * NGTCP2_SECONDS) {
		sprt::array<uint8_t, 32> next{}, nextReset{};
		if (RAND_bytes(next.data(), int(next.size())) != 1
				|| RAND_bytes(nextReset.data(), int(nextReset.size())) != 1) {
			return;
		}
		previous = current;
		current = next;
		resetSecret = nextReset;
		rotated = now;
		hasPrevious = true;
	}
	if (!initial.tokenlen) {
		if (!allowStateless() || initial.dcid.datalen < 8) {
			return;
		}
		ngtcp2_cid retry{};
		if (!quicRandomCid(retry)) {
			return;
		}
		uint8_t token[NGTCP2_CRYPTO_MAX_RETRY_TOKENLEN2];
		auto len = ngtcp2_crypto_generate_retry_token2(token, current.data(), current.size(),
				initial.version, &peer.sa, peer.size, &retry, &initial.dcid, now);
		if (len <= 0) {
			return;
		}
		len = ngtcp2_crypto_write_retry(buffer, sizeof(buffer), initial.version, &initial.scid,
				&retry, &initial.dcid, token, size_t(len));
		if (len > 0) {
			stateless(BytesView(buffer, size_t(len)), packet);
		}
		return;
	}
	if (initial.dcid.datalen != QuicCidSize || initial.tokenlen > NGTCP2_CRYPTO_MAX_RETRY_TOKENLEN2
			|| server->handshakes.load() >= server->config.maxHandshakes || !allowValidation()) {
		return;
	}
	ngtcp2_cid original{};
	auto verify = [&](const auto &secret) {
		return ngtcp2_crypto_verify_retry_token2(&original, initial.token, initial.tokenlen,
					   secret.data(), secret.size(), initial.version, &peer.sa, peer.size,
					   &initial.dcid, 10 * NGTCP2_SECONDS, now)
				== 0;
	};
	if (!verify(current) && (!hasPrevious || !verify(previous))) {
		return;
	}

	auto admission = server->admission();
	if (!admission) {
		return;
	}
	auto connection = Rc<QuicConnection>::alloc();
	connection->endpoint = this;
	connection->leaseListener = listener;
	connection->admission = sprt::move(admission);
	connection->actor = server->ingressActor;
	connection->clientId = server->nextClient++;
	connection->peer = packet.peer;
	connection->resetSecret = resetSecret;
	auto handshakes = server->handshakes.load();
	do {
		if (handshakes >= server->config.maxHandshakes) {
			return;
		}
	} while (!server->handshakes.compare_exchange_weak(handshakes, handshakes + 1));
	connection->handshaking = true;
	if (server->config.execution == ExecutionMode::ConnectionWorker) {
		connection->actor =
				server->connectionActors[server->nextWorker++ % server->connectionActors.size()];
	} else if (server->config.execution == ExecutionMode::LogicWorker) {
		connection->logic = server->logicActors[server->nextLogic++ % server->logicActors.size()];
	}
	if (!quicRandomCid(connection->initialCid)
			|| ngtcp2_crypto_generate_stateless_reset_token(connection->initialReset.data,
					   resetSecret.data(), resetSecret.size(), &connection->initialCid)
					!= 0) {
		return;
	}
	auto issued = quicCid(connection->initialCid.data, connection->initialCid.datalen);
	if (!addRoute(cid, QuicRoute{connection})) {
		return;
	}
	if (!addRoute(issued, QuicRoute{connection, true, connection->initialReset})) {
		routes.erase(cid);
		return;
	}
	connections.emplace_back(connection);
	if (!deliver(connection, &original)) {
		++server->droppedDatagrams;
		erase(connection);
	}
}

void QuicEndpoint::send(Send &&item) {
	if (forced || item.connection->detached.load() || !listener->datagram) {
		return;
	}
	output.emplace_back(sprt::move(item));
	flush();
}

void QuicEndpoint::flush() {
	if (writable || forced || !listener->datagram) {
		return;
	}
	while (!output.empty()) {
		auto &next = output.front();
		auto conn = next.connection;
		if (conn->detached.load() || listener->terminal) {
			output.pop_front();
			if (!conn->detached.load()) {
				conn->actor->post([conn] { conn->finish(); });
			}
			continue;
		}
		auto cap = listener->datagram->getCapabilities();
		if (!cap.ecnSend) {
			next.destination.ecn = -1;
		}
		if (!cap.packetInfo) {
			next.destination.source = {};
			next.destination.interfaceIndex = 0;
		}
		auto complete = [conn, credit = next.credit](Status status) mutable {
			auto time = quicNow();
			credit = nullptr;
			conn->actor->post([conn, status, time] { conn->sent(status, time); });
		};
		auto status = listener->datagram->send(next.bytes, next.destination, sprt::move(complete));
		if (status == Status::ErrorBusy) {
			writable = true;
			if (listener->datagram->whenWritable(next.bytes.size(),
						[self = Rc<QuicEndpoint>(this)](Status result) {
				self->writable = false;
				if (result == Status::Ok) {
					self->flush();
				} else {
					self->stop(true);
				}
			}) == Status::Ok) {
				return;
			}
			writable = false;
		}
		output.pop_front();
		if (status != Status::Ok) {
			conn->actor->post([conn] { conn->finish(); });
		}
	}
	wake();
}

void QuicEndpoint::wake() {
	if (waiting.empty() || forced) {
		return;
	}
	{
		sprt::unique_lock lock(server->workMutex);
		if (server->udpOutCount >= server->config.maxDatagramPackets
				|| server->config.maxDatagramBytes - server->udpOutBytes < QuicPacketSize) {
			return;
		}
	}
	auto next = sprt::move(waiting.front());
	waiting.erase(waiting.begin());
	next->actor->post([next] {
		next->waitingCredit = false;
		next->submit();
	});
}

void QuicEndpoint::erase(QuicConnection *connection) {
	for (auto it = waiting.begin(); it != waiting.end();) {
		if (it->get() == connection) {
			it = waiting.erase(it);
		} else {
			++it;
		}
	}
	auto owned = sprt::move(connection->routeKeys);
	for (auto &cid : owned) { removeRoute(cid, connection); }
	auto it = sprt::find_if(connections.begin(), connections.end(),
			[&](const auto &entry) { return entry.get() == connection; });
	if (it != connections.end()) {
		auto retained = sprt::move(*it);
		connections.erase(it);
		// Expired timer callbacks may still retain the closed connection. Routes
		// are gone and outstanding I/O retains its own operation leases.
		retained->admission = nullptr;
	}
	if (stopping && connections.empty() && !listener->terminal) {
		listener->handle->cancel();
	}
}

void QuicEndpoint::stop(bool force) {
	if (forced || (stopping && !force)) {
		return;
	}
	stopping = true;
	forced = force;
	if (force) {
		waiting.clear();
		output.clear();
	}
	auto snapshot = connections;
	for (auto &conn : snapshot) {
		if (!conn->actor->post([conn, force] {
			if (!force && conn->http && !conn->closing && !conn->draining) { conn->http->drain(); }
			else { conn->stop(force); }
		})) {
			conn->detached.store(true);
			if (conn->isOwner()) {
				conn->finish();
			}
			erase(conn);
		}
	}
	if ((force || connections.empty()) && !listener->terminal) {
		listener->handle->cancel();
	}
}

void QuicEndpoint::abortIngress() {
	auto snapshot = sprt::move(connections);
	for (auto &conn : snapshot) {
		conn->detached.store(true);
		if (conn->isOwner()) {
			conn->finish();
		} else {
			conn->actor->post([conn] { conn->finish(); });
		}
	}
	routes.clear();
	waiting.clear();
	output.clear();
}

void ServerData::notifyQuicWritable() {
	if (quicFactories.empty() || quicWritablePending.exchange(true)) {
		return;
	}
	if (!ingressActor->post([this] {
		quicWritablePending.store(false);
		for (auto &slot : listeners) {
			if (slot->quic) {
				slot->quic->wake();
			}
		}
	})) {
		quicWritablePending.store(false);
	}
}
