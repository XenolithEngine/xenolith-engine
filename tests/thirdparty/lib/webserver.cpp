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

#include "../tests.h"

#if SPRT_LINUX || SPRT_MACOS

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <ngtcp2/ngtcp2.h>
#include <ngtcp2/ngtcp2_crypto_ossl.h>
#include <nghttp3/nghttp3.h>
#include <zlib.h>
#include <brotli/encode.h>
#include <brotli/decode.h>
#include <sqlite3.h>

namespace thirdparty::test {

static void jsonString(const char *value) {
	if (!value) {
		printf("null");
		return;
	}
	putchar('"');
	for (auto p = reinterpret_cast<const unsigned char *>(value); *p; ++p) {
		if (*p == '"' || *p == '\\') {
			putchar('\\');
			putchar(*p);
		} else if (*p < 0x20) {
			printf("\\u%04x", unsigned(*p));
		} else {
			putchar(*p);
		}
	}
	putchar('"');
}

static void reportVersion(const char *name, const char *header, const char *runtime) {
	printf("WS0_VERSION {\"library\":");
	jsonString(name);
	printf(",\"header\":");
	jsonString(header);
	printf(",\"runtime\":");
	jsonString(runtime);
	printf("}\n");
}

void performWebserverVersionsTest() {
	reportVersion("openssl", OPENSSL_VERSION_STR, OpenSSL_version(OPENSSL_VERSION_STRING));
	checkStr("webserver OpenSSL runtime/header", OpenSSL_version(OPENSSL_VERSION_STRING),
			OPENSSL_VERSION_STR);
	auto transport = ngtcp2_version(0);
	auto http = nghttp3_version(0);
	reportVersion("ngtcp2", NGTCP2_VERSION, transport ? transport->version_str : nullptr);
	reportVersion("nghttp3", NGHTTP3_VERSION, http ? http->version_str : nullptr);
	check(transport && transport->version_num == NGTCP2_VERSION_NUM
					&& strcmp(transport->version_str, NGTCP2_VERSION) == 0,
			"webserver ngtcp2 runtime/header");
	check(http && http->version_num == NGHTTP3_VERSION_NUM
					&& strcmp(http->version_str, NGHTTP3_VERSION) == 0,
			"webserver nghttp3 runtime/header");
	reportVersion("zlib", ZLIB_VERSION, zlibVersion());
	checkStr("webserver zlib runtime/header", zlibVersion(), ZLIB_VERSION);
	reportVersion("sqlite", SQLITE_VERSION, sqlite3_libversion());
	checkInt("webserver SQLite runtime/header", sqlite3_libversion_number(), SQLITE_VERSION_NUMBER);
	char brotli[48];
	auto version = BrotliEncoderVersion();
	snprintf(brotli, sizeof(brotli), "%u.%u.%u", version >> 24, (version >> 12) & 0xfff,
			version & 0xfff);
	// Public Brotli headers do not expose the library version.
	reportVersion("brotli", nullptr, brotli);
	checkInt("webserver Brotli encoder/decoder", version, BrotliDecoderVersion());
}

void performWebserverQuicApiTest() {
	check(ngtcp2_crypto_ossl_init() == 0, "QUIC ossl helper initialization");
	auto ctx = SSL_CTX_new(TLS_server_method());
	check(ctx != nullptr, "QUIC server SSL_CTX");
	if (!ctx) {
		ngtcp2_crypto_ossl_free();
		return;
	}
	check(SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION) == 1
					&& SSL_CTX_set_max_proto_version(ctx, TLS1_3_VERSION) == 1,
			"QUIC server requires TLS 1.3");
	auto ssl = SSL_new(ctx);
	check(ssl != nullptr, "QUIC server SSL");
	if (ssl) {
		ngtcp2_crypto_ossl_ctx *crypto = nullptr;
		check(ngtcp2_crypto_ossl_ctx_new(&crypto, ssl) == 0 && crypto,
				"QUIC ossl context creation");
		if (crypto) {
			check(ngtcp2_crypto_ossl_ctx_get_ssl(crypto) == ssl, "QUIC ossl context SSL binding");
			check(ngtcp2_crypto_ossl_configure_server_session(ssl) == 0,
					"QUIC server registers OpenSSL third-party TLS callbacks");
			SSL_set_app_data(ssl, nullptr);
			SSL_free(ssl);
			ssl = nullptr;
			ngtcp2_crypto_ossl_ctx_del(crypto);
		}
	}
	SSL_free(ssl);
	SSL_CTX_free(ctx);
	ngtcp2_crypto_ossl_free();

	nghttp3_conn *http = nullptr;
	nghttp3_callbacks callbacks{};
	nghttp3_settings settings;
	nghttp3_settings_default(&settings);
	check(nghttp3_conn_server_new(&http, &callbacks, &settings, nullptr, nullptr) == 0 && http,
			"HTTP/3 server context creation");
	nghttp3_conn_del(http);
	ERR_clear_error();
}

static bool decodeGzip(const unsigned char *input, size_t size, unsigned char *output,
		size_t capacity, size_t &written) {
	z_stream stream{};
	written = 0;
	if (inflateInit2(&stream, 15 + 16) != Z_OK) {
		return false;
	}
	size_t offset = 0;
	bool success = false;
	for (size_t step = 0; step < 100'000 && written < capacity; ++step) {
		if (stream.avail_in == 0 && offset < size) {
			auto chunk = size - offset < 7 ? size - offset : 7;
			stream.next_in = const_cast<unsigned char *>(input + offset);
			stream.avail_in = unsigned(chunk);
			offset += chunk;
		}
		stream.next_out = output + written;
		stream.avail_out = unsigned(capacity - written < 19 ? capacity - written : 19);
		auto beforeIn = stream.avail_in;
		auto beforeOut = stream.avail_out;
		auto result = inflate(&stream, Z_NO_FLUSH);
		written += beforeOut - stream.avail_out;
		if (result == Z_STREAM_END) {
			success = offset == size && stream.avail_in == 0;
			break;
		}
		if (result != Z_OK || (beforeIn == stream.avail_in && beforeOut == stream.avail_out)) {
			break;
		}
	}
	inflateEnd(&stream);
	return success;
}

static bool decodeBrotli(const unsigned char *input, size_t size, unsigned char *output,
		size_t capacity, size_t &written) {
	auto decoder = BrotliDecoderCreateInstance(nullptr, nullptr, nullptr);
	written = 0;
	if (!decoder) {
		return false;
	}
	size_t offset = 0, available = 0;
	const unsigned char *next = input;
	bool success = false;
	for (size_t step = 0; step < 100'000 && written < capacity; ++step) {
		if (available == 0 && offset < size) {
			available = size - offset < 7 ? size - offset : 7;
			next = input + offset;
			offset += available;
		}
		auto out = output + written;
		size_t space = capacity - written < 19 ? capacity - written : 19;
		auto beforeIn = available, beforeOut = space;
		auto result =
				BrotliDecoderDecompressStream(decoder, &available, &next, &space, &out, nullptr);
		written += beforeOut - space;
		if (result == BROTLI_DECODER_RESULT_SUCCESS) {
			success = offset == size && available == 0;
			break;
		}
		if (result == BROTLI_DECODER_RESULT_ERROR
				|| (beforeIn == available && beforeOut == space)) {
			break;
		}
	}
	BrotliDecoderDestroyInstance(decoder);
	return success;
}

void performWebserverCompressionTest() {
	unsigned char input[8'192], encoded[16'384], decoded[8'193];
	uint32_t state = 0x1357'9bdf;
	for (auto &byte : input) {
		state = state * 1'664'525 + 1'013'904'223;
		byte = static_cast<unsigned char>(state >> 24);
	}
	z_stream stream{};
	if (deflateInit2(&stream, 3, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
		fail("gzip streaming encoder", "initialization failed");
		return;
	}
	size_t offset = 0, written = 0;
	int result = Z_OK;
	for (size_t step = 0; step < 100'000 && result == Z_OK && written < sizeof(encoded); ++step) {
		if (stream.avail_in == 0 && offset < sizeof(input)) {
			auto chunk = sizeof(input) - offset < 17 ? sizeof(input) - offset : 17;
			stream.next_in = input + offset;
			stream.avail_in = unsigned(chunk);
			offset += chunk;
		}
		stream.next_out = encoded + written;
		stream.avail_out =
				unsigned(sizeof(encoded) - written < 13 ? sizeof(encoded) - written : 13);
		auto space = stream.avail_out;
		result = deflate(&stream, offset == sizeof(input) ? Z_FINISH : Z_NO_FLUSH);
		written += space - stream.avail_out;
	}
	check(result == Z_STREAM_END, "gzip fragmented streaming encode/finish");
	deflateEnd(&stream);
	size_t decodedSize = 0;
	if (result == Z_STREAM_END) {
		check(decodeGzip(encoded, written, decoded, sizeof(decoded), decodedSize)
						&& decodedSize == sizeof(input)
						&& memcmp(input, decoded, sizeof(input)) == 0,
				"gzip fragmented streaming decode and exact content");
		check(!decodeGzip(encoded, written - 1, decoded, sizeof(decoded), decodedSize),
				"gzip streaming rejects truncated input");
		encoded[written - 8] ^= 1;
		check(!decodeGzip(encoded, written, decoded, sizeof(decoded), decodedSize),
				"gzip streaming rejects bad checksum");
	}

	auto encoder = BrotliEncoderCreateInstance(nullptr, nullptr, nullptr);
	check(encoder != nullptr, "Brotli streaming encoder creation");
	if (!encoder) {
		return;
	}
	BrotliEncoderSetParameter(encoder, BROTLI_PARAM_QUALITY, 3);
	offset = 0;
	written = 0;
	size_t available = 0;
	const unsigned char *next = input;
	bool ok = true;
	for (size_t step = 0;
			step < 100'000 && ok && !BrotliEncoderIsFinished(encoder) && written < sizeof(encoded);
			++step) {
		if (available == 0 && offset < sizeof(input)) {
			available = sizeof(input) - offset < 17 ? sizeof(input) - offset : 17;
			next = input + offset;
			offset += available;
		}
		auto out = encoded + written;
		size_t space = sizeof(encoded) - written < 13 ? sizeof(encoded) - written : 13;
		auto before = space;
		ok = BrotliEncoderCompressStream(encoder,
					 offset == sizeof(input) ? BROTLI_OPERATION_FINISH : BROTLI_OPERATION_PROCESS,
					 &available, &next, &space, &out, nullptr)
				== BROTLI_TRUE;
		written += before - space;
	}
	ok = ok && BrotliEncoderIsFinished(encoder);
	check(ok, "Brotli fragmented streaming encode/finish");
	BrotliEncoderDestroyInstance(encoder);
	if (ok) {
		check(decodeBrotli(encoded, written, decoded, sizeof(decoded), decodedSize)
						&& decodedSize == sizeof(input)
						&& memcmp(input, decoded, sizeof(input)) == 0,
				"Brotli fragmented streaming decode and exact content");
		check(!decodeBrotli(encoded, written - 1, decoded, sizeof(decoded), decodedSize),
				"Brotli streaming rejects truncated input");
		const unsigned char invalid[] = {0xff, 0xff, 0xff, 0xff};
		check(!decodeBrotli(invalid, sizeof(invalid), decoded, sizeof(decoded), decodedSize),
				"Brotli streaming rejects malformed input");
	}
}

struct SqliteFixture {
	char path[4'096]{};
	sqlite3 *writer = nullptr;
	sqlite3 *reader = nullptr;
	~SqliteFixture() {
		sqlite3_close(reader);
		sqlite3_close(writer);
		if (path[0]) {
			remove(path);
			char sidecar[4'112];
			snprintf(sidecar, sizeof(sidecar), "%s-wal", path);
			remove(sidecar);
			snprintf(sidecar, sizeof(sidecar), "%s-shm", path);
			remove(sidecar);
		}
	}
};

static bool sqliteValue(sqlite3 *db, const char *sql, int64_t expected) {
	sqlite3_stmt *stmt = nullptr;
	bool ok = sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK;
	ok = ok && sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_int64(stmt, 0) == expected;
	sqlite3_finalize(stmt);
	return ok;
}

void performWebserverSqliteTest() {
	check(sqlite3_threadsafe() != 0, "SQLite built with thread safety");
	SqliteFixture fixture;
	auto tmp = getenv("TMPDIR");
	auto length = snprintf(fixture.path, sizeof(fixture.path), "%s/xl-ws0-XXXXXX",
			tmp && *tmp ? tmp : "/tmp");
	if (length < 0 || size_t(length) >= sizeof(fixture.path)) {
		fixture.path[0] = 0;
		fail("SQLite fixture", "temporary directory path too long");
		return;
	}
	auto fd = mkstemp(fixture.path);
	if (fd < 0) {
		fixture.path[0] = 0;
		fail("SQLite fixture", "mkstemp failed");
		return;
	}
	close(fd);
	auto flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX | SQLITE_OPEN_PRIVATECACHE;
	auto first = sqlite3_open_v2(fixture.path, &fixture.writer, flags, nullptr);
	auto second = sqlite3_open_v2(fixture.path, &fixture.reader, flags, nullptr);
	check(first == SQLITE_OK && second == SQLITE_OK, "SQLite two private-cache file connections");
	if (first != SQLITE_OK || second != SQLITE_OK) {
		return;
	}
	sqlite3_stmt *stmt = nullptr;
	bool wal = sqlite3_prepare_v2(fixture.writer, "PRAGMA journal_mode=WAL", -1, &stmt, nullptr)
			== SQLITE_OK;
	wal = wal && sqlite3_step(stmt) == SQLITE_ROW
			&& strcmp(reinterpret_cast<const char *>(sqlite3_column_text(stmt, 0)), "wal") == 0;
	sqlite3_finalize(stmt);
	check(wal, "SQLite file-backed WAL enabled");
	if (!wal) {
		return;
	}
	check(sqliteValue(fixture.writer, "SELECT json_extract('{\"key\":42}', '$.key')", 42),
			"SQLite JSON capability");
	check(
			sqlite3_exec(fixture.writer,
					"CREATE TABLE ws0(value INTEGER);" "INSERT INTO ws0 VALUES(1); BEGIN "
													   "IMMEDIATE; " "INSERT INTO ws0 VALUES(2)",
					nullptr, nullptr, nullptr)
					== SQLITE_OK,
			"SQLite write transaction starts");
	check(sqliteValue(fixture.reader, "SELECT count(*) FROM ws0", 1),
			"SQLite WAL reader sees committed data during write");
	checkInt("SQLite second writer reports BUSY",
			sqlite3_exec(fixture.reader, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr),
			SQLITE_BUSY);
	check(sqlite3_exec(fixture.writer, "ROLLBACK", nullptr, nullptr, nullptr) == SQLITE_OK
					&& sqliteValue(fixture.reader, "SELECT count(*) FROM ws0", 1),
			"SQLite rollback removes uncommitted mutation");
	check(sqlite3_exec(fixture.reader, "BEGIN IMMEDIATE; INSERT INTO ws0 VALUES(3); COMMIT",
				  nullptr, nullptr,
				  nullptr) == SQLITE_OK
					&& sqliteValue(fixture.writer, "SELECT sum(value) FROM ws0", 4),
			"SQLite writer reused after contention and commit visible");
}

} // namespace thirdparty::test

#endif
