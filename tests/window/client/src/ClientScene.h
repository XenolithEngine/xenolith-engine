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

#ifndef TESTS_WINDOW_CLIENT_SRC_CLIENTSCENE_H_
#define TESTS_WINDOW_CLIENT_SRC_CLIENTSCENE_H_

#include "XL2dScene.h"
#include "XL2dScrollView.h"
#include "XL2dLayer.h"
#include "XL2dLabel.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith {

class ClientContext;

namespace ui {
class TextInput;
class Select;
} // namespace ui

} // namespace stappler::xenolith

namespace STAPPLER_VERSIONIZED stappler::xenolith::client {

// Application messages from the server (GlobalCode::AppRequest/AppNotify), newest last. The handler
// that records them is installed before the connection opens, so a greeting sent as the session
// starts is kept too; a request is answered with { clientEcho: value }.
void installAppMessageLog(ClientContext *);
const Vector<Value> &getAppMessageLog();

// Используем базовую 2D-сцену в качестве основы
class ClientScene : public basic2d::Scene2d {
public:
	virtual ~ClientScene() = default;

	// переопределяем создание сцены
	virtual bool init(NotNull<AppThread> app, NotNull<core::RenderServerChannel>,
			const core::FrameConstraints &constraints) override;

	// переопределяем размещение объектов на сцене при изменении размера
	virtual void handleContentSizeDirty() override;

	virtual void handleEnter(Scene *) override;
	virtual void handleExit() override;

	// An AppNotify { label } from the server: the label's new text. A change nobody on the client
	// asked a frame for - the client must ask for it by itself.
	void setMessageLabel(StringView);

protected:
	using Scene2d::init;

	// Простой закрашенный квадрат — минимальный тест клиентского рендеринга без шрифтов
	basic2d::Layer *_square = nullptr;

	// Текстовая метка — проверка удалённого рендеринга шрифтов (материал шрифта компилируется на сервере)
	basic2d::Label *_label = nullptr;

	// Текстовое поле — проверка удалённого текстового ввода в обе стороны: фокус уходит на сервер
	// как acquireTextInput, а всё, что поле показывает, приходит обратно эхом от его процессора.
	ui::TextInput *_input = nullptr;
	ui::TextInput *_secondInput = nullptr;
	uint32_t _accepts[2] = {};

	// A drop-down: its list is a ui::SubWindow, which on a client can only be an in-scene overlay.
	ui::Select *_select = nullptr;

	// Запускаем бесконечную анимацию квадрата ровно один раз (проверка работы runAction в
	// клиентском контексте: пока действие активно, клиент шлёт серверу setReadyForNextFrame)
	bool _animStarted = false;
	uint64_t _animTick = 0;

	// The last input events the scene saw, newest last: what `client-input` reports.
	Vector<Value> _inputLog;
	InputListener *_inputListener = nullptr;

	void recordInput(StringView kind, const InputEvent &);
	void registerInputCommand();

	void requestRemoteScreenshot();

	// Команды инспектора, через которые драйвер читает состояние клиента напрямую, а не угадывает
	// его по картинке.
	void registerCommands();

	void startAnimation();
	void stopAnimation();
	void registerTextCommand();

	// Очередь сервера НЕ выбирается здесь: раньше сцена искала её по имени "RemoteClientQueue",
	// то есть согласование держалось на строке, о которой обе стороны договорились заранее.
	// Теперь работает реализация Scene2d по умолчанию — она сопоставляет gAPI сервера и тип
	// очереди (M3.4). Отсутствие этого переопределения и есть проверка.
};

} // namespace stappler::xenolith::client

#endif /* TESTS_WINDOW_CLIENT_SRC_CLIENTSCENE_H_ */
