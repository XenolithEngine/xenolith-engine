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

#include "SPCommon.h"
#include <sprt/runtime/dispatch/looper.h>
#include <sprt/runtime/dispatch/handle.h>
#include <sprt/runtime/platform.h>
#include <sprt/c/__sprt_unistd.h>
#include <sprt/cxx/cstdio>
#include <ngtcp2/ngtcp2.h>
#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_ossl.h>
#include <openssl/ssl.h>
#include <openssl/rand.h>
#include <netinet/in.h>
#include <arpa/inet.h>

using namespace stappler;
namespace dispatch = sprt::dispatch;
using sprt::Status;

namespace {

constexpr uint8_t Alpn[] = {19, 's', 't', 'a', 'p', 'p', 'l', 'e', 'r', '-', 'w', 's', '3', '-',
	'q', 'u', 'i', 'c', '/', '1'};
constexpr size_t MaxStreamBytes = 64 * 1'024;

static void event(const char *name) {
	sprt::printf("{\"event\":\"%s\"}\n", name);
	sprt::fflush(stdout);
}

static ngtcp2_tstamp now() {
	return sprt::platform::clock(sprt::platform::ClockType::Monotonic) * 1'000;
}

class Probe {
public:
	explicit Probe(dispatch::Looper *l) : loop(l) { }
	~Probe() {
		stopping = true;
		if (input) {
			input->cancel();
		}
		if (udp) {
			udp->cancel();
		}
		destroyConnection();
		SSL_CTX_free(context);
	}

	bool start(const char *cert, const char *key) {
		context = SSL_CTX_new(TLS_server_method());
		if (!context || SSL_CTX_set_min_proto_version(context, TLS1_3_VERSION) != 1
				|| SSL_CTX_set_max_proto_version(context, TLS1_3_VERSION) != 1
				|| SSL_CTX_use_certificate_chain_file(context, cert) != 1
				|| SSL_CTX_use_PrivateKey_file(context, key, SSL_FILETYPE_PEM) != 1
				|| SSL_CTX_check_private_key(context) != 1) {
			return false;
		}
		SSL_CTX_set_num_tickets(context, 0);
		SSL_CTX_set_max_early_data(context, 0);
		SSL_CTX_set_alpn_select_cb(context,
				[](SSL *, const unsigned char **out, unsigned char *len, const unsigned char *in,
						unsigned inLen, void *) {
			unsigned char *selection = nullptr;
			if (SSL_select_next_proto(&selection, len, Alpn, sizeof(Alpn), in, inLen)
					!= OPENSSL_NPN_NEGOTIATED) {
				return SSL_TLSEXT_ERR_ALERT_FATAL;
			}
			*out = selection;
			return SSL_TLSEXT_ERR_OK;
		},
				nullptr);
		dispatch::DatagramInfo info;
		info.address = dispatch::SocketAddress::parse("127.0.0.1:0");
		info.onPacket = [this](dispatch::DatagramHandle &, const dispatch::DatagramPacket &packet) {
			receive(packet);
		};
		udp = loop->bindDatagram(sprt::move(info));
		if (!udp) {
			return false;
		}
		local = sockaddrFor(udp->getAddress());
		input = loop->listenPollableHandle(0, dispatch::PollFlags::In,
				[this](dispatch::NativeHandle, dispatch::PollFlags) {
			char command[64];
			::__sprt_read(0, command, sizeof(command));
			stop();
			return Status::Done;
		});
		if (!input) {
			return false;
		}
		sprt::printf("{\"event\":\"ready\",\"port\":%u}\n", unsigned(udp->getAddress().port));
		sprt::fflush(stdout);
		return true;
	}

	void stop() {
		if (stopping) {
			return;
		}
		stopping = true;
		if (timer) {
			auto old = sprt::move(timer);
			old->cancel();
		}
		if (udp) {
			auto old = sprt::move(udp);
			old->cancel();
		}
		destroyConnection();
		event("stopped");
		loop->wakeup();
	}

private:
	dispatch::Looper *loop;
	Rc<dispatch::DatagramHandle> udp;
	Rc<dispatch::PollHandle> input;
	Rc<dispatch::Handle> timer;
	SSL_CTX *context = nullptr;
	SSL *ssl = nullptr;
	ngtcp2_crypto_ossl_ctx *crypto = nullptr;
	ngtcp2_conn *conn = nullptr;
	sockaddr_in local{}, remote{};
	dispatch::DatagramDestination destination;
	int64_t streamId = -1;
	bool inboundFin = false, outboundFin = false, flight = false, waiting = false;
	bool stopping = false, failing = false, handshake = false;
	size_t received = 0, consumed = 0, pending = 0;
	uint8_t echo[MaxStreamBytes]{};
	uint8_t output[1'200]{};

	ngtcp2_crypto_conn_ref connRef{[](ngtcp2_crypto_conn_ref *ref) {
		return static_cast<Probe *>(ref->user_data)->conn;
	}, this};

	static sockaddr_in sockaddrFor(const dispatch::SocketAddress &address) {
		sockaddr_in result{};
		result.sin_family = AF_INET;
		result.sin_port = htons(address.port);
#if SPRT_MACOS
		result.sin_len = sizeof(result);
#endif
		inet_pton(AF_INET, address.host.c_str(), &result.sin_addr);
		return result;
	}

	ngtcp2_path path() {
		ngtcp2_path result{};
		ngtcp2_addr_init(&result.local, reinterpret_cast<sockaddr *>(&local), sizeof(local));
		ngtcp2_addr_init(&result.remote, reinterpret_cast<sockaddr *>(&remote), sizeof(remote));
		return result;
	}

	bool open(const dispatch::DatagramPacket &packet) {
		ngtcp2_pkt_hd header{};
		if (ngtcp2_accept(&header, packet.payload.data(), packet.payload.size()) != 0
				|| header.version != NGTCP2_PROTO_VER_V1) {
			return false;
		}
		remote = sockaddrFor(packet.peer);
		destination.peer = packet.peer;
		destination.source = packet.local;
		destination.interfaceIndex = packet.interfaceIndex;
		ngtcp2_cid cid{};
		cid.datalen = 16;
		if (RAND_bytes(cid.data, int(cid.datalen)) != 1) {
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
		callbacks.rand = [](uint8_t *out, size_t size, const ngtcp2_rand_ctx *) {
			if (RAND_bytes(out, int(size)) != 1) {
				__builtin_trap();
			}
		};
		callbacks.get_new_connection_id2 = [](ngtcp2_conn *, ngtcp2_cid *id,
												   ngtcp2_stateless_reset_token *token, size_t size,
												   void *) {
			id->datalen = size;
			return RAND_bytes(id->data, int(size)) == 1
							&& RAND_bytes(token->data, sizeof(token->data)) == 1
					? 0
					: NGTCP2_ERR_CALLBACK_FAILURE;
		};
		callbacks.handshake_completed = [](ngtcp2_conn *, void *user) {
			auto self = static_cast<Probe *>(user);
			if (SSL_version(self->ssl) != TLS1_3_VERSION) {
				return NGTCP2_ERR_CALLBACK_FAILURE;
			}
			self->handshake = true;
			event("handshake");
			return 0;
		};
		callbacks.recv_stream_data = [](ngtcp2_conn *, uint32_t flags, int64_t id, uint64_t offset,
											 const uint8_t *data, size_t length, void *user,
											 void *) {
			auto self = static_cast<Probe *>(user);
			if (!self->handshake || (self->streamId != -1 && self->streamId != id)
					|| offset != self->received || length > MaxStreamBytes - self->received) {
				return NGTCP2_ERR_CALLBACK_FAILURE;
			}
			self->streamId = id;
			if (length) {
				__builtin_memcpy(self->echo + self->received, data, length);
			}
			self->received += length;
			if (flags & NGTCP2_STREAM_DATA_FLAG_FIN) {
				self->inboundFin = true;
				event("stream");
			}
			return 0;
		};
		ngtcp2_settings settings;
		ngtcp2_settings_default(&settings);
		settings.initial_ts = now();
		settings.handshake_timeout = 5 * NGTCP2_SECONDS;
		settings.max_tx_udp_payload_size = sizeof(output);
		settings.no_pmtud = 1;
		ngtcp2_transport_params params;
		ngtcp2_transport_params_default(&params);
		params.original_dcid = header.dcid;
		params.original_dcid_present = 1;
		params.initial_max_data = MaxStreamBytes;
		params.initial_max_stream_data_bidi_remote = MaxStreamBytes;
		params.initial_max_streams_bidi = 1;
		params.max_idle_timeout = 10 * NGTCP2_SECONDS;
		auto p = path();
		if (ngtcp2_conn_server_new(&conn, &header.scid, &cid, &p, header.version, &callbacks,
					&settings, &params, nullptr, this)
						!= 0
				|| !(ssl = SSL_new(context)) || ngtcp2_crypto_ossl_ctx_new(&crypto, ssl) != 0
				|| ngtcp2_crypto_ossl_configure_server_session(ssl) != 0) {
			destroyConnection();
			return false;
		}
		SSL_set_app_data(ssl, &connRef);
		SSL_set_accept_state(ssl);
		ngtcp2_conn_set_tls_native_handle(conn, crypto);
		event("initial");
		return true;
	}

	void receive(const dispatch::DatagramPacket &packet) {
		if (stopping || failing || packet.truncated || packet.ancillaryTruncated
				|| packet.payload.empty() || (!conn && !open(packet))) {
			return;
		}
		if (packet.peer.host != destination.peer.host
				|| packet.peer.port != destination.peer.port) {
			return;
		}
		auto p = path();
		ngtcp2_pkt_info info{};
		auto result = ngtcp2_conn_read_pkt(conn, &p, &info, packet.payload.data(),
				packet.payload.size(), now());
		if (result != 0) {
			fail(result);
			return;
		}
		pump();
	}

	void armTimer() {
		if (timer) {
			auto old = sprt::move(timer);
			old->cancel();
		}
		auto expiry = ngtcp2_conn_get_expiry2(conn);
		if (expiry == UINT64_MAX) {
			return;
		}
		auto time = now();
		auto delay = expiry <= time ? 1 : (expiry - time + 999) / 1'000;
		timer = loop->schedule(TimeInterval::microseconds(delay),
				[this](dispatch::Handle *, bool ok) {
			if (!ok || !conn || stopping || failing) {
				return;
			}
			timer = nullptr;
			auto st = ngtcp2_conn_handle_expiry(conn, now());
			if (st) {
				fail(st);
			} else {
				pump();
			}
		});
	}

	void pump() {
		if (!conn || stopping || failing || flight || waiting) {
			return;
		}
		if (pending) {
			send();
			return;
		}
		ngtcp2_path_storage ps;
		ngtcp2_path_storage_zero(&ps);
		ngtcp2_pkt_info info{};
		ngtcp2_ssize count = -1;
		const bool offer = inboundFin && !outboundFin;
		ngtcp2_vec vec{echo + consumed, received - consumed};
		auto length = ngtcp2_conn_writev_stream(conn, &ps.path, &info, output, sizeof(output),
				&count, offer ? NGTCP2_WRITE_STREAM_FLAG_FIN : 0, offer ? streamId : -1,
				offer ? &vec : nullptr, offer ? 1 : 0, now());
		if (length == NGTCP2_ERR_STREAM_DATA_BLOCKED) {
			length = ngtcp2_conn_writev_stream(conn, &ps.path, &info, output, sizeof(output),
					&count, 0, -1, nullptr, 0, now());
		} else if (offer && count >= 0) {
			consumed += size_t(count);
			outboundFin = consumed == received;
		}
		if (length < 0) {
			fail(int(length));
			return;
		}
		if (length) {
			pending = size_t(length);
			send();
		} else {
			armTimer();
		}
	}

	void send() {
		auto st = udp->send(BytesView(output, pending), destination, [this](Status status) {
			flight = false;
			if (stopping || !conn) {
				return;
			}
			if (failing) {
				destroyConnection();
				return;
			}
			if (status != Status::Ok) {
				fail(NGTCP2_ERR_DROP_CONN);
				return;
			}
			ngtcp2_conn_update_pkt_tx_time(conn, now());
			pump();
		});
		if (st == Status::Ok) {
			pending = 0;
			flight = true;
		} else if (st == Status::ErrorBusy) {
			waiting = udp->whenWritable(pending, [this](Status result) {
				waiting = false;
				if (result == Status::Ok && conn && !stopping) {
					send();
				}
			}) == Status::Ok;
			if (!waiting) {
				destroyConnection();
			}
		} else {
			destroyConnection();
		}
	}

	void fail(int error) {
		if (failing) {
			return;
		}
		failing = true;
		if (timer) {
			auto old = sprt::move(timer);
			old->cancel();
		}
		if (error != NGTCP2_ERR_DROP_CONN && error != NGTCP2_ERR_IDLE_CLOSE
				&& error != NGTCP2_ERR_DRAINING && !flight && !waiting) {
			ngtcp2_ccerr close;
			ngtcp2_ccerr_default(&close);
			if (error == NGTCP2_ERR_CRYPTO) {
				ngtcp2_ccerr_set_tls_alert(&close, ngtcp2_conn_get_tls_alert(conn), nullptr, 0);
			} else {
				ngtcp2_ccerr_set_liberr(&close, error, nullptr, 0);
			}
			auto length = ngtcp2_conn_write_connection_close(conn, nullptr, nullptr, output,
					sizeof(output), &close, now());
			if (length > 0) {
				pending = size_t(length);
				send();
				return;
			}
		}
		destroyConnection();
	}

	void destroyConnection() {
		if (timer) {
			auto old = sprt::move(timer);
			old->cancel();
		}
		const bool hadConnection = conn != nullptr;
		if (conn) {
			ngtcp2_conn_del(conn);
			conn = nullptr;
		}
		if (ssl) {
			SSL_set_app_data(ssl, nullptr);
			SSL_free(ssl);
			ssl = nullptr;
		}
		if (crypto) {
			ngtcp2_crypto_ossl_ctx_del(crypto);
			crypto = nullptr;
		}
		if (hadConnection) {
			event("destroyed");
		}
	}
};
} // namespace

int main(int argc, const char **argv) {
	return perform_main(argc, argv, [&]() -> int {
		if ((argc != 3 && argc != 4) || ngtcp2_crypto_ossl_init() != 0) {
			return 2;
		}
		int code = 1;
		{
			dispatch::LooperInfo info;
			info.workersCount = 0;
#if SPRT_LINUX
			info.engineMask = dispatch::QueueEngine::URing | dispatch::QueueEngine::EPoll;
#else
			info.engineMask = dispatch::QueueEngine::KQueue;
#endif
			if (argc == 4) {
				auto name = StringView(argv[3]);
				if (name == "epoll") {
					info.engineMask &= dispatch::QueueEngine::EPoll;
				} else if (name == "uring") {
					info.engineMask &= dispatch::QueueEngine::URing;
				} else if (name == "kqueue") {
					info.engineMask &= dispatch::QueueEngine::KQueue;
				} else {
					info.engineMask = dispatch::QueueEngine::None;
				}
			}
			if (info.engineMask != dispatch::QueueEngine::None)
				if (auto loop = dispatch::Looper::acquire(sprt::move(info))) {
					Probe probe(loop);
					if (probe.start(argv[1], argv[2])) {
						loop->run();
						probe.stop();
						code = 0;
					}
				}
		}
		ngtcp2_crypto_ossl_free();
		return code;
	});
}
