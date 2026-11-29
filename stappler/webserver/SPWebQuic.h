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


#ifndef XENOLITH_STAPPLER_WEBSERVER_SPWEBQUIC_H_
#define XENOLITH_STAPPLER_WEBSERVER_SPWEBQUIC_H_

#include "SPWebServer.h"

namespace STAPPLER_VERSIONIZED stappler::webserver {

class QuicStreamTransport {
public:
	virtual Status openStream(bool bidirectional, int64_t &id) = 0;
	virtual Status writeStream(int64_t id, BytesView, bool fin) = 0;
	virtual void consumeStream(int64_t id, size_t bytes) = 0;
	using Resume = Function<void(QuicStreamTransport &)>;
	virtual Status dispatchLogic(size_t bytes, Function<Resume()> &&) = 0;
	virtual void resetStream(int64_t id, uint64_t error) = 0;

protected:
	~QuicStreamTransport() = default;
};

class QuicApplication : public Ref {
public:
	virtual void handleReady(QuicStreamTransport &) { }
	virtual void handleData(QuicStreamTransport &, int64_t id, BytesView, bool fin) = 0;
	virtual void handleReset(QuicStreamTransport &, int64_t id, uint64_t error) { }
	virtual void handleClosed(QuicStreamTransport &) { }
};

struct QuicServerAccess {
	using Factory = Function<Rc<QuicApplication>()>;
	static Status attach(Server &, StringView endpoint, Factory);
};

} // namespace stappler::webserver

#endif
