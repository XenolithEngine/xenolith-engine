#include "XLWebserverExtension.h"
#include "XLRemoteListener.h"
#include "XLRemoteConnection.h"
#include "XLRemoteFontServer.h"
#include "XLRemoteBlockTransfer.h"
#include "XLAppWindow.h"
#include "XLContext.h"
#include "XLEntryPoint.h"
#include "XLServerAppThread.h"
#include "XLDirector.h"
#include "XL2dScene.h"
#include "XL2dSceneContent.h"
#include <stdio.h>
#include <stdlib.h>

namespace STAPPLER_VERSIONIZED stappler::xenolith::examples {
namespace {

DEFINE_CONFIG_FUNCTION((ContextConfig &cfg) {
	if (!cfg.window) {
		cfg.window = Rc<sprt::window::WindowInfo>::alloc();
	}
	cfg.context->flags |= sprt::window::ContextFlags::KeepRunningWithoutWindows;
});

class DemoScene final : public basic2d::Scene2d {
public:
	bool init(NotNull<AppThread> app, NotNull<core::RenderServerChannel> window,
			const core::FrameConstraints &constraints) override {
		if (!basic2d::Scene2d::init(app, window, constraints)) {
			return false;
		}
		setContent(Rc<basic2d::SceneContent2d>::create());
		return true;
	}
};
DEFINE_PRIMARY_SCENE_CLASS(DemoScene)

struct NetworkThreadCheck {
	sprt::thread::id app;
	bool borrowed = false;

	bool isValid(sprt::thread::id owner) const {
		return (owner == app) == borrowed && sprt::dispatch::Thread::getCurrentThreadId() == owner;
	}
};

class DemoDatagram final : public webserver::HostComponent {
public:
	bool init(NetworkThreadCheck check) {
		_check = check;
		return true;
	}
	void handleDatagram(webserver::DatagramEndpoint &endpoint,
			const sprt::dispatch::DatagramPacket &packet) override {
		if (_check.isValid(sprt::dispatch::Thread::getCurrentThreadId())) {
			endpoint.reply(packet, packet.payload);
		}
	}

private:
	NetworkThreadCheck _check;
};

class DemoRequest final : public webserver::RequestHandler {
public:
	bool init(NetworkThreadCheck check, Function<void()> &&action) {
		_check = check;
		_action = sp::move(action);
		return true;
	}
	webserver::RequestDecision handleHeaders(const webserver::RequestHead &) override {
		return {0, webserver::BodyMode::Bytes};
	}
	webserver::ResponsePlan handleRequest(const webserver::Request &request) override {
		webserver::ResponsePlan response;
		auto client = request.context->getClient();
		auto owner = client->getOwnerThreadId();
		if (!_check.isValid(owner) || owner != client->getAcceptThreadId()) {
			response.head.status = 500;
			return response;
		}
		response.head.status = 204;
		if (_action) {
			_action();
		}
		return response;
	}

private:
	NetworkThreadCheck _check;
	Function<void()> _action;
};

class DemoApp final : public ServerAppThread {
public:
	void loadExtensions() override {
		ServerAppThread::loadExtensions();
		const bool test = getenv("XL_WEBSERVER_TEST") != nullptr;
		NetworkThreadCheck check{sprt::dispatch::Thread::getCurrentThreadId(),
			getenv("XL_WEBSERVER_BORROWED") != nullptr};
		webserver::ServerConfig config;
		if (getenv("XL_WEBSERVER_DIAGNOSTICS")) {
			config.requestCompleted = [](const webserver::RequestCompletion &event) {
				fprintf(stderr, "webserver connection=%llu request=%llu status=%u cancelled=%d\n",
						(unsigned long long)event.connectionId, (unsigned long long)event.requestId,
						unsigned(event.responseStatus), int(event.cancelled));
			};
		}
		webserver::HostConfig host;
		host.id = "demo";
		host.authorities.emplace_back("127.0.0.1");
		if (test) {
			host.components.emplace_back(webserver::ComponentConfig{"echo",
				[check] { return Rc<DemoDatagram>::create(check); }});
		}
		auto addRoute = [&host, check](StringView path, StringView method,
								Function<void()> action = {}) {
			webserver::RouteConfig route;
			route.path = path.str<Interface>();
			route.methods.emplace_back(method.str<Interface>());
			route.factory = [check, action] {
				return Rc<DemoRequest>::create(check, Function<void()>(action));
			};
			host.routes.emplace_back(sp::move(route));
		};
		addRoute("/", "GET");
		if (test) {
			addRoute("/hold", "POST");
			addRoute("/exit", "POST", [this] {
				getLooper()->performOnThread([this] {
					if (_window) {
						_window->close();
					} else {
						requestExit();
					}
				}, this, false);
			});
		}
		config.hosts.emplace_back(sp::move(host));
		webserver::EndpointConfig endpoint;
		endpoint.id = "http";
		endpoint.protocol = webserver::EndpointProtocol::Http;
		endpoint.httpHosts.emplace_back("demo");
		if (auto port = getenv("XL_WEBSERVER_PORT")) {
			endpoint.port = uint16_t(strtoul(port, nullptr, 10));
		}
		config.endpoints.emplace_back(sp::move(endpoint));
		if (test) {
			webserver::EndpointConfig udp;
			udp.id = "udp";
			udp.protocol = webserver::EndpointProtocol::Datagram;
			udp.host = "demo";
			udp.component = "echo";
			config.endpoints.emplace_back(sp::move(udp));
		}
		auto mode = check.borrowed ? WebserverExtension::Ingress::BorrowedApp
								   : WebserverExtension::Ingress::Owned;
		_server = addExtension(Rc<WebserverExtension>::create(sp::move(config),
				WebserverExtension::Started([this, test](webserver::StartResult result) {
			if (result.status != Status::Ok) {
				printf("webserver error %d\n", int(result.error));
				fflush(stdout);
				_startupFailed = true;
				if (_window) {
					closeInitialWindow();
				} else if (_windowClosed) {
					requestExit();
				}
				return;
			}

			printf("webserver ready %u %u %u\n", unsigned(result.endpoints.front().port),
					unsigned(result.capabilities.backend),
					test ? unsigned(result.endpoints.back().port) : 0);
			fflush(stdout);
			if (test) {
				heartbeat();
			}
		}),
				mode));
	}

	Rc<Director> handleAppWindowCreated(NotNull<AppWindow> window,
			const core::FrameConstraints &constraints) override {
		auto director = ServerAppThread::handleAppWindowCreated(window, constraints);
		window->setPresentationOnDemand(true);
		_window = window.get();
		if (_startupFailed || getenv("XL_WEBSERVER_NO_WINDOW")) {
			closeInitialWindow();
		}
		return director;
	}

	void handleAppWindowDestroyed(NotNull<AppWindow> window, Rc<Director> &&director) override {
		ServerAppThread::handleAppWindowDestroyed(window, sp::move(director));
		_window = nullptr;
		// AppWindow queues its final native close after this callback returns.
		getLooper()->performOnThread([this] {
			_windowClosed = true;
			if (getenv("XL_WEBSERVER_NO_WINDOW")) {
				printf("webserver no-window\n");
				fflush(stdout);
				if (_startupFailed) {
					requestExit();
				}
			} else {
				requestExit();
			}
		}, this, false);
	}

private:
	static void closeAfterFirstFrame(Context *context, Rc<AppWindow> window) {
		if (window->isInCloseRequest()) {
			return;
		}
		if (window->hasCompletedFirstFrame()) {
			window->close();
			return;
		}
		context->getLooper()->schedule(TimeInterval::milliseconds(50),
				[context = Rc<Context>(context), window = sp::move(window)](auto *, bool ok) {
			if (ok) {
				closeAfterFirstFrame(context.get(), window);
			}
		}, context);
	}

	void closeInitialWindow() {
		if (_closingInitialWindow) {
			return;
		}
		_closingInitialWindow = true;
		auto context = getContext();
		context->performOnThread([context, window = _window] {
			closeAfterFirstFrame(context, window);
		}, context, false);
	}

	void heartbeat() {
		if (_exiting) {
			return;
		}
		getLooper()->schedule(TimeInterval::milliseconds(50), [this](auto *, bool ok) {
			if (!ok || _exiting) {
				return;
			}
			printf("webserver tick\n");
			fflush(stdout);
			heartbeat();
		}, this);
	}

	void requestExit() {
		if (_exiting) {
			return;
		}
		_exiting = true;
		const auto delay = getenv("XL_WEBSERVER_FORCE") ? 0 : 1'000;
		auto status = _server->shutdown(TimeInterval::milliseconds(delay),
				[](webserver::StopResult result) {
			printf("webserver stop %d\n", int(result.drained));
			fflush(stdout);
		}, [this] {
			printf("webserver drained\n");
			fflush(stdout);
			auto context = Rc<Context>(getContext());
			context->performOnThread([context] { context->getController()->destroy(); },
					context.get(), true);
		});
		if (status != Status::Ok) {
			fprintf(stderr, "could not queue webserver shutdown: %d\n", int(status));
			return;
		}
		getLooper()->performOnThread([] {
			printf("webserver stopping\n");
			fflush(stdout);
		}, this, false);
	}

	WebserverExtension *_server = nullptr;
	Rc<AppWindow> _window;
	bool _exiting = false;
	bool _startupFailed = false;
	bool _windowClosed = false;
	bool _closingInitialWindow = false;
};
DEFINE_APP_THREAD_CLASS(DemoApp)

} // namespace
} // namespace stappler::xenolith::examples
