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

struct TlsContext final : Ref {
	SSL_CTX *value = nullptr;
	~TlsContext() { SSL_CTX_free(value); }

	bool init(const TlsIdentity &identity) {
		if (identity.chain.empty() || identity.key.empty() || identity.chain.size() > INT_MAX
				|| identity.key.size() > INT_MAX) {
			return false;
		}
		value = SSL_CTX_new(TLS_server_method());
		if (!value || !SSL_CTX_set_min_proto_version(value, TLS1_3_VERSION)
				|| !SSL_CTX_set_max_proto_version(value, TLS1_3_VERSION)) {
			return false;
		}
		SSL_CTX_set_session_cache_mode(value, SSL_SESS_CACHE_OFF);
		SSL_CTX_set_num_tickets(value, 0);
		SSL_CTX_set_max_early_data(value, 0);
		auto chain = BIO_new_mem_buf(identity.chain.data(), int(identity.chain.size()));
		auto key = BIO_new_mem_buf(identity.key.data(), int(identity.key.size()));
		auto cert = chain ? PEM_read_bio_X509_AUX(chain, nullptr, nullptr, nullptr) : nullptr;
		auto pkey = key ? PEM_read_bio_PrivateKey(key, nullptr,
								  +[](char *, int, int, void *) { return -1; }, nullptr)
						: nullptr;
		bool valid = cert && pkey && SSL_CTX_use_certificate(value, cert) == 1
				&& SSL_CTX_use_PrivateKey(value, pkey) == 1
				&& SSL_CTX_check_private_key(value) == 1;
		// Accept whitespace between PEM blocks and reject a malformed trailing block.
		while (valid) {
			char *remaining = nullptr;
			auto size = BIO_get_mem_data(chain, &remaining);
			auto tail = httpTrim(size > 0 ? StringView(remaining, size) : StringView());
			while (!tail.empty()
					&& (tail.front() == '\r' || tail.front() == '\n' || tail.front() == ' '
							|| tail.front() == '\t')) {
				tail = tail.sub(1);
			}
			if (tail.empty()) {
				break;
			}
			if (!tail.starts_with("-----BEGIN CERTIFICATE-----")) {
				valid = false;
				break;
			}
			auto intermediate = PEM_read_bio_X509(chain, nullptr, nullptr, nullptr);
			valid = intermediate && SSL_CTX_add1_chain_cert(value, intermediate) == 1;
			X509_free(intermediate);
		}
		EVP_PKEY_free(pkey);
		X509_free(cert);
		BIO_free(key);
		BIO_free(chain);
		ERR_clear_error();
		return valid;
	}
};

struct TlsHost {
	String name;
	size_t host = SIZE_MAX;
	Rc<TlsContext> context;
};
using TlsHosts = Vector<TlsHost>;

bool tlsName(StringView name, String &out) {
	HttpAuthority authority;
	if (!httpAuthority(name, authority) || authority.port || authority.name.front() == '['
			|| authority.name.back() == '.' || name.back() == '.') {
		return false;
	}
	out = sprt::move(authority.name);
	return true;
}

int tlsSelectAlpn(SSL *, const unsigned char **out, unsigned char *len, const unsigned char *input,
		unsigned int size, void *) {
	constexpr StringView protocol = "http/1.1";
	for (size_t i = 0; i < size;) {
		auto n = input[i++];
		if (!n || n > size - i) {
			break;
		}
		if (StringView(reinterpret_cast<const char *>(input + i), n) == protocol) {
			*out = input + i;
			*len = n;
			return SSL_TLSEXT_ERR_OK;
		}
		i += n;
	}
	return SSL_TLSEXT_ERR_ALERT_FATAL;
}

class HttpTransport final : public Ref {
public:
	~HttpTransport() {
		SSL_free(_ssl);
		BIO_free(_peer);
	}
	bool init(TcpConnection *client, WorkerActor *owner, const TlsHosts *hosts) {
		_client = client;
		_owner = owner;
		_hosts = hosts;
		if (!_hosts) {
			return true;
		}
		_selected = hosts->front().host;
		BIO *internal = nullptr;
		_ssl = SSL_new(hosts->front().context->value);
		if (!_ssl || BIO_new_bio_pair(&internal, 2 * HttpBlock, &_peer, 2 * HttpBlock) != 1) {
			BIO_free(internal);
			return false;
		}
		SSL_set_bio(_ssl, internal, internal);
		SSL_set_accept_state(_ssl);
		SSL_set_app_data(_ssl, this);
		return true;
	}
	bool secure() const { return _ssl != nullptr; }
	bool handshaking() const { return secure() && !_ready; }
	size_t host() const { return _selected; }

	static int selectSni(SSL *ssl, int *alert, void *) {
		auto self = static_cast<HttpTransport *>(SSL_get_app_data(ssl));
		auto raw = SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name);
		if (!raw) {
			return SSL_TLSEXT_ERR_OK;
		}
		String name;
		if (tlsName(raw, name)) {
			for (size_t i = 1; i < self->_hosts->size(); ++i) {
				const auto &entry = (*self->_hosts)[i];
				if (entry.name == name && SSL_set_SSL_CTX(ssl, entry.context->value)) {
					self->_selected = entry.host;
					return SSL_TLSEXT_ERR_OK;
				}
			}
		}
		*alert = SSL_AD_UNRECOGNIZED_NAME;
		return SSL_TLSEXT_ERR_ALERT_FATAL;
	}

	Status start(Function<Status(BytesView)> &&read, Function<void()> &&ready) {
		if (!secure()) {
			ready();
			return _client->read(sprt::move(read));
		}
		_read = sprt::move(read);
		_onReady = sprt::move(ready);
		return _client->read([self = Rc<HttpTransport>(this)](BytesView input) {
			if (input.empty()) {
				self->_tcpEof = true;
			} else if (self->_input.empty() && input.size() <= HttpBlock) {
				self->_client->pauseRead();
				self->_input.assign(input.data(), input.data() + input.size());
			} else {
				self->_client->cancel();
				return Status::ErrorBufferOverflow;
			}
			self->post();
			return Status::Ok;
		});
	}
	void closed() {
		_read = nullptr;
		_onReady = nullptr;
		_writable = nullptr;
	}
	Status pauseRead() {
		if (!secure()) {
			return _client->pauseRead();
		}
		_readEnabled = false;
		return Status::Ok;
	}
	Status resumeRead() {
		if (!secure()) {
			return _client->resumeRead();
		}
		_readEnabled = true;
		post();
		return Status::Ok;
	}
	WriteResult write(BytesView bytes) {
		if (!secure()) {
			return _client->write(bytes);
		}
		if (!_ready || _closing || _fatal || _client->isClosed()) {
			return {Status::ErrorCancelled, 0};
		}
		if (!_output.empty() || _blocked || BIO_ctrl_pending(_peer)) {
			return {Status::ErrorBusy, 0};
		}
		auto n = sprt::min(bytes.size(), HttpBlock);
		if (n) {
			_output.assign(bytes.data(), bytes.data() + n);
			post();
		}
		return {n == bytes.size() ? Status::Ok : Status::ErrorBusy, n};
	}
	Status whenWritable(Function<void(Status)> &&fn) {
		if (!secure()) {
			return _client->whenWritable(sprt::move(fn));
		}
		if (_writable || _closing || _fatal) {
			return Status::ErrorBusy;
		}
		_writable = sprt::move(fn);
		post();
		return Status::Ok;
	}
	Status shutdownWrite() {
		if (!secure()) {
			return _client->shutdownWrite();
		}
		_closing = true;
		post();
		return Status::Ok;
	}
	void cancel() { _client->cancel(); }

private:
	void post() {
		if (_posted || _client->isClosed()) {
			return;
		}
		_posted = true;
		if (!_owner->post([self = Rc<HttpTransport>(this)] {
			self->_posted = false;
			self->pump();
		})) {
			_client->cancel();
		}
	}

	bool flush() {
		if (_blocked) {
			return false;
		}
		for (unsigned i = 0; i < 4; ++i) {
			char *data = nullptr;
			auto size = BIO_nread0(_peer, &data);
			if (size <= 0) {
				return true;
			}
			auto result = _client->write(BytesView(reinterpret_cast<const uint8_t *>(data), size));
			if (_client->isClosed()) {
				return false;
			}
			if (result.status != Status::Ok && result.status != Status::ErrorBusy) {
				_client->cancel();
				return false;
			}
			if (result.acceptedBytes) {
				BIO_nread(_peer, &data, int(result.acceptedBytes));
			}
			if (result.acceptedBytes == size_t(size)) {
				continue;
			}
			_blocked = true;
			if (_client->whenWritable([self = Rc<HttpTransport>(this)](Status status) {
				self->_blocked = false;
				if (status == Status::Ok) {
					self->post();
				}
			}) != Status::Ok) {
				_client->cancel();
			}
			return false;
		}
		post();
		return false;
	}

	bool feed() {
		bool progress = false;
		if (!_input.empty()) {
			size_t n = 0;
			if (BIO_write_ex(_peer, _input.data() + _inOffset, _input.size() - _inOffset, &n)
					== 1) {
				_inOffset += n;
				progress = n != 0;
				if (_inOffset == _input.size()) {
					_input.clear();
					_inOffset = 0;
				}
			}
		}
		if (_tcpEof && !_bioEof && _input.empty()) {
			BIO_shutdown_wr(_peer);
			_bioEof = true;
			progress = true;
		}
		return progress;
	}
	int error(int result) {
		auto value = SSL_get_error(_ssl, result);
		if (value != SSL_ERROR_WANT_READ && value != SSL_ERROR_WANT_WRITE
				&& value != SSL_ERROR_ZERO_RETURN) {
			_fatal = true;
			ERR_clear_error();
		}
		return value;
	}
	void pump() {
		if (_creditWait) {
			return;
		}
		for (unsigned i = 0; i < 8 && !_client->isClosed(); ++i) {
			auto progress = !_fatal && feed();
			if (!flush()) {
				return;
			}
			if (_fatal) {
				_client->cancel();
				return;
			}
			int waiting = SSL_ERROR_NONE;
			ERR_clear_error();
			if (!_ready) {
				auto result = SSL_do_handshake(_ssl);
				if (result == 1) {
					_ready = true;
					auto ready = sprt::move(_onReady);
					ready();
					continue;
				}
				waiting = error(result);
			} else if (!_output.empty()) {
				size_t n = 0;
				auto result = SSL_write_ex(_ssl, _output.data(), _output.size(), &n);
				if (result == 1) {
					_output.clear();
					continue;
				}
				waiting = error(result);
			} else if (_closing && !_sentNotify) {
				auto result = SSL_shutdown(_ssl);
				if (result >= 0) {
					_sentNotify = true;
					_peerNotify |= result == 1;
					continue;
				}
				waiting = error(result);
			} else {
				if (_sentNotify && !_sentFin) {
					_sentFin = true;
					if (_client->shutdownWrite() != Status::Ok || _client->isClosed()) {
						return;
					}
				}
				if (_closing && _peerNotify && _tcpEof) {
					return;
				}
				if (_writable && !_closing && _client->getPendingWriteBytes() == 0) {
					auto writable = sprt::move(_writable);
					writable(Status::Ok);
				} else if (_writable && !_closing && !_creditWait) {
					_creditWait = true;
					if (_client->whenWritable([self = Rc<HttpTransport>(this)](Status status) {
						self->_creditWait = false;
						if (status == Status::Ok && self->_writable && !self->_blocked
								&& self->_output.empty() && !BIO_ctrl_pending(self->_peer)) {
							auto fn = sprt::move(self->_writable);
							fn(Status::Ok);
						}
						self->post();
					}) != Status::Ok) {
						_client->cancel();
						return;
					}
					// The TCP writable registration is shared with flush.
					return;
				}
				if ((_closing || _readEnabled) && !_peerNotify) {
					uint8_t buffer[HttpBlock];
					size_t n = 0;
					auto result = SSL_read_ex(_ssl, buffer, sizeof(buffer), &n);
					if (result == 1) {
						if (!_closing) {
							deliver(BytesView(buffer, n));
						}
						continue;
					}
					waiting = error(result);
					if (waiting == SSL_ERROR_ZERO_RETURN) {
						_peerNotify = true;
						if (!_closing) {
							deliver({});
						}
						continue;
					}
				}
			}
			if (_fatal || BIO_ctrl_pending(_peer) || (progress && waiting != SSL_ERROR_NONE)) {
				continue;
			}
			if (!_tcpEof && _input.empty() && BIO_get_write_guarantee(_peer) >= HttpBlock
					&& (waiting == SSL_ERROR_WANT_READ || _closing || _readEnabled)) {
				_client->resumeRead();
			}
			return;
		}
		post();
	}
	void deliver(BytesView input) {
		auto fn = _read;
		if (fn && fn(input) != Status::Ok) {
			_client->cancel();
		}
	}

	Rc<TcpConnection> _client;
	WorkerActor *_owner = nullptr;
	const TlsHosts *_hosts = nullptr;
	SSL *_ssl = nullptr;
	BIO *_peer = nullptr;
	size_t _selected = SIZE_MAX;
	size_t _inOffset = 0;
	Bytes _input, _output;
	Function<Status(BytesView)> _read;
	Function<void()> _onReady;
	Function<void(Status)> _writable;
	bool _ready = false, _posted = false, _blocked = false, _creditWait = false;
	bool _tcpEof = false, _bioEof = false, _readEnabled = true;
	bool _closing = false, _sentNotify = false, _peerNotify = false, _sentFin = false,
		 _fatal = false;
};

} // namespace
