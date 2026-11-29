#ifndef XENOLITH_APPLICATION_XLWEBSERVEREXTENSION_H_
#define XENOLITH_APPLICATION_XLWEBSERVEREXTENSION_H_

#include "XLApplicationExtension.h"
#include "SPWebServer.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith {

class SP_PUBLIC WebserverExtension final : public ApplicationExtension {
public:
	enum class Ingress {
		Owned,
		BorrowedApp
	};
	using Started = Function<void(webserver::StartResult)>;

	bool init(webserver::ServerConfig &&, Started &&, Ingress = Ingress::Owned);
	void initialize(AppThread *) override;
	void invalidate(AppThread *) override;
	void update(AppThread *, const UpdateTime &, bool) override { }

	// Call on the app thread, before tearing down the app Looper. The result may
	// report a timeout before the drained callback permits app teardown.
	Status shutdown(TimeInterval, Function<void(webserver::StopResult)> &&, Function<void()> &&);

private:
	struct Waiter {
		Function<void(webserver::StopResult)> result;
		Function<void()> drained;
	};
	void notifyDrained();

	webserver::ServerConfig _config;
	Started _started;
	Rc<webserver::Server> _server;
	Ingress _ingress = Ingress::Owned;
	Vector<Waiter> _waiters;
	sprt::optional<webserver::StopResult> _stopResult;
	bool _drained = false;
};

} // namespace stappler::xenolith

#endif
