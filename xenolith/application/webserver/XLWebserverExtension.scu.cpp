#include "XLWebserverExtension.h"
#include "XLAppThread.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith {

bool WebserverExtension::init(webserver::ServerConfig &&config, Started &&started,
		Ingress ingress) {
	_config = sp::move(config);
	_started = sp::move(started);
	_ingress = ingress;
	return true;
}

void WebserverExtension::initialize(AppThread *app) {
	auto loop = app->getLooper();
	_server = Rc<webserver::Server>::create(sp::move(_config), loop,
			_ingress == Ingress::BorrowedApp ? loop : nullptr);
	auto status = _server ? _server->startAsync([self = Rc<WebserverExtension>(this)](
														webserver::StartResult result) {
		auto started = sp::move(self->_started);
		if (started) {
			started(sp::move(result));
		}
	})
						  : Status::ErrorInvalidArguemnt;
	if (status != Status::Ok && _started) {
		webserver::StartResult result;
		result.status = status;
		result.error = webserver::Error::IoError;
		auto started = sp::move(_started);
		started(sp::move(result));
	}
}

void WebserverExtension::invalidate(AppThread *) { _server = nullptr; }

Status WebserverExtension::shutdown(TimeInterval timeout,
		Function<void(webserver::StopResult)> &&result, Function<void()> &&drained) {
	if (_drained || !_server) {
		if (result) {
			result(_stopResult.value_or(webserver::StopResult{}));
		}
		if (drained) {
			drained();
		}
		return Status::Ok;
	}
	if (!_waiters.empty()) {
		if (_stopResult && result) {
			auto callback = sp::move(result);
			_waiters.emplace_back(Waiter{{}, sp::move(drained)});
			callback(*_stopResult);
		} else {
			_waiters.emplace_back(Waiter{sp::move(result), sp::move(drained)});
		}
		return Status::Ok;
	}
	_waiters.emplace_back(Waiter{sp::move(result), sp::move(drained)});
	auto self = Rc<WebserverExtension>(this);
	auto status = _server->stopAsync(timeout, [self](webserver::StopResult stop) {
		self->_stopResult = stop;
		auto count = self->_waiters.size();
		for (size_t i = 0; i < count; ++i) {
			auto callback = sp::move(self->_waiters[i].result);
			if (callback) {
				callback(stop);
			}
		}
	});
	if (status != Status::Ok) {
		_waiters.clear();
		return status;
	}
	return _server->whenDrained([self] { self->notifyDrained(); });
}

void WebserverExtension::notifyDrained() {
	_drained = true;
	_server = nullptr;
	auto waiters = sp::move(_waiters);
	for (auto &waiter : waiters) {
		if (waiter.drained) {
			waiter.drained();
		}
	}
}

} // namespace stappler::xenolith
