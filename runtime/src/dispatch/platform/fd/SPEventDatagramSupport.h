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

#ifndef RUNTIME_SRC_DISPATCH_PLATFORM_FD_SPEVENTDATAGRAMSUPPORT_H_
#define RUNTIME_SRC_DISPATCH_PLATFORM_FD_SPEVENTDATAGRAMSUPPORT_H_

#include <sprt/runtime/status.h>
#include <sprt/c/sys/__sprt_socket.h>

namespace sprt::dispatch::datagram_detail {

// Return false if ancillary metadata is incomplete or malformed.
template <typename Visitor>
bool visitDatagramControl(const __SPRT_MSGHDR_NAME &msg, Visitor &&visit) {
	if (msg.msg_flags & __SPRT_MSG_CTRUNC) {
		return false;
	}
	auto data = static_cast<const uint8_t *>(msg.msg_control);
	size_t remaining = msg.msg_controllen;
	while (remaining >= __SPRT_CMSG_LEN(0)) {
		__SPRT_CMSGHDR_NAME header;
		__builtin_memcpy(&header, data, sizeof(header));
		if (header.cmsg_len < __SPRT_CMSG_LEN(0) || header.cmsg_len > remaining) {
			return false;
		}
		visit(header, data + __SPRT_CMSG_LEN(0), header.cmsg_len - __SPRT_CMSG_LEN(0));
		auto stride = __SPRT_CMSG_ALIGN(header.cmsg_len);
		if (stride >= remaining) {
			return true;
		}
		remaining -= stride;
		data += stride;
	}
	return remaining == 0;
}

// A transient send leaves the entire packet and its credit at the head of the queue.
template <typename Queue, typename Send, typename Alive>
bool drainDatagramWrites(Queue &queue, size_t &pending, size_t budget, Send &&send, Alive &&alive) {
	size_t count = 0;
	for (; count < budget && alive() && !queue.empty(); ++count) {
		auto status = send(queue.front());
		if (status == Status::Pending) {
			break;
		}
		auto packet = sprt::move(queue.front());
		queue.pop_front();
		pending -= packet.bytes.size();
		if (packet.completion) {
			packet.completion(status);
		}
	}
	return count == budget && !queue.empty();
}

} // namespace sprt::dispatch::datagram_detail

#endif
