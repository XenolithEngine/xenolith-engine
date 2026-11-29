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

constexpr size_t SessionTokenSize = 32;
constexpr size_t SessionDataLimit = 16 * 1'024;
constexpr size_t LoginBodyLimit = 8 * 1'024;

enum class AuthOperation {
	Load,
	Basic,
	Login,
	Touch,
	Logout
};
enum class AuthRoute {
	None,
	Login,
	Session,
	Touch,
	Logout
};

struct AuthReply {
	uint16_t error = 0;
	Authentication authentication = Authentication::Anonymous;
	DbPrincipal principal;
	sprt::optional<SessionSnapshot> snapshot;
	Bytes digest;
	Bytes csrf;
	String cookie;
	bool changed = false;
	bool touched = false;
};

struct AuthInput final : Ref {
	AuthOperation operation = AuthOperation::Load;
	Bytes digest;
	String name;
	String password;
	bool secure = false;
	~AuthInput() {
		if (!password.empty()) {
			OPENSSL_cleanse(password.data(), password.size());
		}
	}
};

StringView sessionCookie(bool secure) {
	return secure ? "__Host-stappler_session" : "stappler_session";
}
String authToken(BytesView bytes) {
	return base64url::encode<memory::StandardInterface>(CoderSource(bytes.data(), bytes.size()));
}
bool decodeAuthToken(StringView text, Bytes &out) {
	if (text.size() != 43) {
		return false;
	}
	for (auto c : text) {
		if (!httpAlpha(c) && !httpDigit(c) && c != '-' && c != '_') {
			return false;
		}
	}
	out = base64url::decode<memory::StandardInterface>(text);
	return out.size() == SessionTokenSize && authToken(BytesView(out)) == text;
}
Bytes authDigest(BytesView bytes) {
	Bytes out(SHA256_DIGEST_LENGTH);
	SHA256(bytes.data(), bytes.size(), out.data());
	return out;
}
bool authRandom(Bytes &bytes) {
	bytes.resize(SessionTokenSize);
	return RAND_priv_bytes(bytes.data(), int(bytes.size())) == 1;
}
bool sameOrigin(const RequestHead &head) {
	StringView origin;
	bool seen = false;
	for (const auto &field : head.headers) {
		if (field.name != "origin") {
			continue;
		}
		if (seen) {
			return false;
		}
		seen = true;
		origin = field.value;
	}
	StringView scheme = head.secure ? "https://" : "http://";
	if (origin.size() <= scheme.size() || httpLowercase(origin.sub(0, scheme.size())) != scheme) {
		return false;
	}
	HttpAuthority authority;
	if (!httpAuthority(origin.sub(scheme.size()), authority)) {
		return false;
	}
	if (!authority.port) {
		authority.port = head.secure ? 443 : 80;
	}
	return mem_std::toString(authority.name, ":", authority.port) == head.authority;
}
bool authSafeMethod(StringView method) {
	return method == "GET" || method == "HEAD" || method == "OPTIONS" || method == "TRACE";
}
bool authHeader(const RequestHead &head, StringView key, StringView &value,
		bool *present = nullptr) {
	bool found = false;
	for (const auto &field : head.headers) {
		if (StringView(field.name) != key) {
			continue;
		}
		if (found) {
			return false;
		}
		found = true;
		value = field.value;
	}
	if (present) {
		*present = found;
	}
	return true;
}
bool authCookie(RequestHead &head, Bytes &digest, String &raw) {
	auto wanted = sessionCookie(head.secure);
	bool seen = false;
	for (auto &field : head.headers) {
		if (field.name != "cookie") {
			continue;
		}
		StringView rest(field.value);
		String kept;
		while (!rest.empty()) {
			auto pair = httpTrim(httpTake(rest, ';'));
			auto value = pair;
			auto name = httpTrim(httpTake(value, '='));
			if (name == wanted) {
				Bytes decoded;
				if (seen || !decodeAuthToken(value, decoded)) {
					return false;
				}
				seen = true;
				raw = httpCopy(value);
				digest = authDigest(BytesView(decoded));
				OPENSSL_cleanse(decoded.data(), decoded.size());
			} else if (name != sessionCookie(!head.secure) && !pair.empty()) {
				if (!kept.empty()) {
					kept.append("; ");
				}
				kept.append(pair.data(), pair.size());
			}
		}
		OPENSSL_cleanse(field.value.data(), field.value.size());
		field.value = sprt::move(kept);
	}
	return true;
}
bool authBasic(StringView header, AuthInput &input) {
	if (httpLowercase(httpTake(header, ' ')) != "basic") {
		return false;
	}
	httpOws(header);
	if (header.size() > 1'720 || header.empty() || header.size() % 4) {
		return false;
	}
	auto decoded = base64::decode<memory::StandardInterface>(header);
	auto encoded =
			base64::encode<memory::StandardInterface>(CoderSource(decoded.data(), decoded.size()));
	bool valid = false;
	if (encoded == header && !decoded.empty()) {
		StringView text(reinterpret_cast<const char *>(decoded.data()), decoded.size());
		auto name = httpTake(text, ':');
		valid = !name.empty() && name.size() <= 254 && !text.empty() && text.size() <= 1'024
				&& sprt::unicode::isValidUtf8(name) && sprt::unicode::isValidUtf8(text);
		for (auto c : decoded) { valid &= c >= 32 && c != 127; }
		if (valid) {
			input.name = httpCopy(name);
			input.password = httpCopy(text);
		}
	}
	if (!decoded.empty()) {
		OPENSSL_cleanse(decoded.data(), decoded.size());
	}
	if (!encoded.empty()) {
		OPENSSL_cleanse(encoded.data(), encoded.size());
	}
	return valid;
}
bool sessionRole(const SessionConfig &config, const db::User &user, DbPrincipal &principal) {
	auto role = config.resolveRole
			? config.resolveRole(user)
			: (user.isAdmin() ? db::AccessRoleId::Admin : db::AccessRoleId::Authorized);
	if (uint32_t(role) < uint32_t(db::AccessRoleId::Authorized)
			|| uint32_t(role) > uint32_t(db::AccessRoleId::Admin)) {
		return false;
	}
	principal = {int64_t(user.getObjectId()), role};
	return principal.userId > 0;
}
uint64_t sessionTime() { return Time::now().toMicros(); }
uint64_t sessionExpiry(uint64_t now, TimeInterval period) { return now + period.toMicros(); }
uint64_t sessionSeconds(uint64_t expiry) {
	auto now = sessionTime();
	return expiry > now ? (expiry - now + 999'999) / 1'000'000 : 0;
}
String makeSessionCookie(bool secure, StringView token, uint64_t expiry) {
	return mem_std::toString(sessionCookie(secure), "=", token, "; Path=/; HttpOnly; SameSite=Lax",
			secure ? "; Secure" : "", "; Max-Age=", sessionSeconds(expiry));
}

constexpr StringView SessionSchema =
		"CREATE TABLE IF NOT EXISTS __webserver_sessions_v1 ("
		"host TEXT NOT NULL, secure INTEGER NOT NULL, digest BLOB NOT NULL, user INTEGER NOT NULL,"
		"version INTEGER NOT NULL, expires INTEGER NOT NULL, absolute INTEGER NOT NULL,"
		"csrf BLOB NOT NULL, data BLOB NOT NULL, PRIMARY KEY(host,secure,digest));"
		"CREATE INDEX IF NOT EXISTS __webserver_sessions_v1_expiry ON __webserver_sessions_v1(expires);"
		"CREATE INDEX IF NOT EXISTS __webserver_login_expiry ON __login(date);";

struct SessionMutation {
	sprt::optional<SessionChange> change;
	Bytes data;
	Status status = Status::Ok;
};

} // namespace
