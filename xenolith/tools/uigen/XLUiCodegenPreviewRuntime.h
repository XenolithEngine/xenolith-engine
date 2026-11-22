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

#ifndef XENOLITH_TOOLS_UIGEN_XLUICODEGENPREVIEWRUNTIME_H_
#define XENOLITH_TOOLS_UIGEN_XLUICODEGENPREVIEWRUNTIME_H_
static constexpr StringView s_previewRuntime = R"PREVIEW(
'use strict';
(async () => {
	const project = await (await fetch('project.json')).json();
	const pages = new Map(project.pages.map(p => [p.id, p]));
	const registry = new Map();
	const ordinary = [], overlays = [], pending = [], trace = [];
	let serial = 1, flushing = false, scheduled = false, closed = false;
	const limits = {pages: 64, overlays: 16};
	const root = document.getElementById('preview');
	const current = () => overlays.at(-1) || ordinary.at(-1);
	const base = () => ordinary.at(-1);
	const state = () => ({
		pages: ordinary.map(v => v.page.id),
		overlays: overlays.map(v => v.page.id),
		generation: current()?.generation || 0
	});
	const resolve = ref => [...ordinary, ...overlays].find(
			v => v.live && v.generation === ref.generation && v.document.getElementById(ref.id));
	const active = v => v.live && !v.suspended && (v === base() || overlays.includes(v));
	const record = (request, handled, reason = '') => {
		const item = {
			...state(),
			operation: request.operation,
			target: request.target || '',
			source: request.source?.id || '',
			sourceGeneration: request.source?.generation || 0,
			handled
		};
		if (reason)
			item.reason = reason;
		if (request.kind)
			item.kind = request.kind;
		trace.push(item);
		if (trace.length > 1_024)
			trace.shift();
	};
	const focusable =
			d => [...d.querySelectorAll('button,a[href],input,textarea,select,[tabindex]')].filter(
					e => !e.disabled && e.tabIndex >= 0 && e.getClientRects().length);
	function focus(v, id) {
		const element = v?.document.getElementById(id);
		if (!v || !active(v) || !element || element.disabled || !element.getClientRects().length)
			return false;
		element.focus();
		return v.document.activeElement === element;
	}
	function cancel(v) {
		v.suspended = true;
		for (const [id, target] of v.contacts) {
			target.dispatchEvent(new v.frame.contentWindow.PointerEvent('pointercancel',
					{pointerId: id, bubbles: true}));
			if (target.hasPointerCapture?.(id))
				target.releasePointerCapture(id);
		}
		v.contacts.clear();
		v.document.activeElement?.blur();
		v.suspended = false;
	}
	function dispose(v) {
		cancel(v);
		v.live = false;
		for (const off of v.listeners) off();
		v.listeners.length = 0;
		v.frame.remove();
	}
	function layout() {
		for (const v of ordinary) {
			v.frame.hidden = v !== base();
			v.frame.inert = v !== base();
			Object.assign(v.frame.style, {left: '0px', top: '0px', width: '100%', height: '100%'});
		}
		const host = root.getBoundingClientRect();
		for (let i = 0; i < overlays.length; ++i) {
			const v = overlays[i], mount = base()?.document.getElementById(v.page.mount);
			if (!mount)
				continue;
			const m = mount.getBoundingClientRect(), b = base().frame.getBoundingClientRect();
			Object.assign(v.frame.style, {
				left: `${b.left + m.left - host.left}px`,
				top: `${b.top + m.top - host.top}px`,
				width: `${m.width}px`,
				height: `${m.height}px`,
				zIndex: String(i + 1)
			});
			v.frame.style.clipPath = '';
			if (v.page.capture === 'surface') {
				const r = v.document.querySelector('[data-xl-root]').getBoundingClientRect();
				v.frame.style.clipPath = `inset(${r.top}px ${Math.max(0, m.width - r.right)}px ${
						Math.max(0, m.height - r.bottom)}px ${r.left}px)`;
			}
		}
	}
	const listen = (v, target, name, cb, options) => {
		target.addEventListener(name, cb, options);
		v.listeners.push(() => target.removeEventListener(name, cb, options));
	};
	function dispatch(v, descriptor) {
		const e = v.document.getElementById(descriptor.id);
		if (!active(v) || !e || e.disabled)
			return false;
		const source = {generation: v.generation, id: descriptor.id};
		if (descriptor.operation === 'focus')
			return focus(v, descriptor.target);
		if (descriptor.operation === 'action') {
			let handled = false;
			try {
				handled = registry.get(descriptor.target)?.({
					source,
					action: descriptor.target,
					kind: descriptor.kind,
					resolve: () => resolve(source)?.document.getElementById(source.id)
				}) === true;
			}
			catch (_) {
				handled = false;
			}
			record({operation: 'action', target: descriptor.target, source, kind: descriptor.kind},
					handled, handled ? '' : 'unhandled');
			if (!handled)
				console.warn('Unhandled action', descriptor.target, source.id);
			return handled;
		}
		navigate(descriptor.operation, descriptor.target, source);
		return true;
	}
	async function build(page) {
		const frame = document.createElement('iframe');
		frame.title = page.title || page.id;
		frame.style.visibility = 'hidden';
		const loaded = new Promise((resolve, reject) => {
			frame.onload = resolve;
			frame.onerror = reject;
		});
		frame.src = page.file;
		root.appendChild(frame);
		let timer;
		try {
			await Promise.race([
				loaded, new Promise((_, reject) => {
					timer = setTimeout(() => reject(new Error('Page deadline')), 30_000);
				})
			]);
		}
		catch (error) {
			frame.remove();
			throw error;
		}
		finally { clearTimeout(timer); }
		const d = frame.contentDocument;
		if (!d?.querySelector('[data-xl-root]')) {
			frame.remove();
			throw new Error('Page unavailable');
		}
		try {
			await Promise.race([
				d.fonts.ready, new Promise((_, reject) => {
					timer = setTimeout(() => reject(new Error('Font deadline')), 30_000);
				})
			]);
		}
		catch (error) {
			frame.remove();
			throw error;
		}
		finally { clearTimeout(timer); }
		const v = {
			page,
			frame,
			document: d,
			generation: serial++,
			live: true,
			restore: '',
			savedFocus: '',
			contacts: new Map(),
			listeners: []
		};
		listen(v, d, 'submit', e => e.preventDefault());
		listen(v, d, 'pointerdown', e => v.contacts.set(e.pointerId, e.target), true);
		for (const type of ['pointerup', 'pointercancel'])
			listen(v, d, type, e => v.contacts.delete(e.pointerId), true);
		for (const label of d.querySelectorAll('label[for]')) {
			listen(v, label, 'click', event => {
				event.preventDefault();
				focus(v, label.htmlFor);
			});
		}
		for (const descriptor of page.events) {
			const e = d.getElementById(descriptor.id);
			if (!e)
				continue;
			if (descriptor.kind === 'activate')
				listen(v, e, 'click', event => {
					if (e.tagName === 'A')
						event.preventDefault();
					if (descriptor.operation === 'action' && descriptor.widget !== 'button')
						queueMicrotask(() => dispatch(v, descriptor));
					else
						dispatch(v, descriptor);
				});
			if (descriptor.kind === 'change') {
				let accepted = e.type === 'checkbox' ? e.checked : e.value;
				const number = descriptor.widget === 'number-field';
				const changed = event => {
					if (event.isComposing)
						return;
					const value = e.type === 'checkbox' ? e.checked : e.value;
					if (number
							&& (value.trim() === '' || !Number.isFinite(Number(value))
									|| (e.min !== '' && Number(value) < Number(e.min))
									|| (e.max !== '' && Number(value) > Number(e.max))))
						return;
					if (value === accepted)
						return;
					accepted = value;
					dispatch(v, descriptor);
				};
				const type = e.matches('input:not([type=checkbox]),textarea') ? 'input' : 'change';
				listen(v, e, type, changed);
				if (type === 'input')
					listen(v, e, 'compositionend', changed);
				if (number) {
					listen(v, e, 'blur', changed);
					listen(v, e, 'keydown', event => {
						if (event.key === 'Enter')
							changed(event);
					});
				}
			}
			if (descriptor.kind === 'submit')
				listen(v, e, 'keydown', event => {
					if (event.key === 'Enter' && !event.isComposing && e.tagName !== 'TEXTAREA') {
						event.preventDefault();
						dispatch(v, descriptor);
					}
				});
		}
		listen(v, d, 'keydown', event => {
			const top = overlays.at(-1);
			if (event.key !== 'Tab' || !top)
				return;
			const inMount = v === base()
					&& v.document.getElementById(top.page.mount)?.contains(event.target);
			if (v !== top && !inMount)
				return;
			const ring = focusable(top.document);
			event.preventDefault();
			const pos = ring.indexOf(top.document.activeElement);
			ring[(pos + (event.shiftKey ? -1 : 1) + ring.length) % ring.length]?.focus();
		});
		listen(v, d, 'focusin', event => {
			const top = overlays.at(-1);
			if (top?.page.capture === 'modal' && v === base()
					&& v.document.getElementById(top.page.mount)?.contains(event.target))
				focusable(top.document)[0]?.focus();
		});
		frame.style.visibility = '';
		return v;
	}
	function closeOverlay() {
		const v = overlays.pop();
		dispose(v);
		layout();
		if (notesVisible)
			notes(true);
		focus(current(), v.restore);
	}
	async function execute(request) {
		const op = request.operation;
		if (op === 'back' || op === 'close-overlay') {
			if (overlays.length)
				closeOverlay();
			else if (op === 'back' && ordinary.length > 1) {
				dispose(ordinary.pop());
				layout();
				if (notesVisible)
					notes(true);
				focus(base(), base().savedFocus);
			}
			return true;
		}
		if (op === 'home' && !overlays.length && ordinary.length === 1
				&& base().page.id === project.home)
			return true;
		if (!['push', 'replace', 'home', 'open-overlay'].includes(op))
			return false;
		const page = pages.get(op === 'home' ? project.home : request.target);
		if (!page || (page.kind === 'overlay') !== (op === 'open-overlay')
				|| (op === 'push' && ordinary.length >= limits.pages)
				|| (op === 'open-overlay' && overlays.length >= limits.overlays))
			return false;
		if (op === 'open-overlay' && !base()?.document.getElementById(page.mount))
			return false;
		let v;
		try {
			v = await build(page);
		}
		catch (_) {
			return false;
		}
		if (closed) {
			dispose(v);
			return false;
		}
		const previous = current();
		if (previous) {
			previous.savedFocus = previous.document.activeElement?.id || '';
			v.restore = request.source?.id || previous.savedFocus;
			cancel(previous);
		}
		if (op === 'open-overlay')
			overlays.push(v);
		else {
			while (overlays.length) closeOverlay();
			if (op === 'home')
				while (ordinary.length) dispose(ordinary.pop());
			else if (op === 'replace' && ordinary.length)
				dispose(ordinary.pop());
			ordinary.push(v);
		}
		layout();
		if (notesVisible)
			notes(true);
		if (op === 'open-overlay')
			focusable(v.document)[0]?.focus();
		return true;
	}
	function historyState(replace = false) {
		const url = new URL(location.href);
		url.searchParams.set('page', base().page.id);
		const value = {xluigen: true, generation: current().generation};
		history[replace ? 'replaceState' : 'pushState'](value, '', url);
	}
	async function flush() {
		if (flushing)
			return;
		scheduled = false;
		flushing = true;
		const requests = pending.splice(0);
		let previous = '', target = '';
		for (const request of requests) {
			if (closed)
				break;
			if (['push', 'open-overlay'].includes(request.operation)
					&& request.operation === previous && request.target === target)
				continue;
			previous = '';
			target = '';
			if (request.source?.generation
					&& (!resolve(request.source) || !active(resolve(request.source)))) {
				record(request, false, 'stale-source');
				continue;
			}
			const handled = await execute(request);
			if (handled) {
				previous = request.operation;
				target = request.target;
			}
			record(request, handled, handled ? '' : 'refused');
			if (handled)
				historyState(
						['home', 'replace', 'back', 'close-overlay'].includes(request.operation));
		}
		flushing = false;
		if (pending.length && !scheduled) {
			scheduled = true;
			queueMicrotask(flush);
		}
	}
	function navigate(operation, target = '', source = null) {
		if (closed)
			return;
		pending.push({operation, target, source});
		if (!scheduled && !flushing) {
			scheduled = true;
			queueMicrotask(flush);
		}
	}
	let notesFrame = null, notesVisible = false;
	function notes(visible) {
		notesVisible = visible;
		notesFrame?.remove();
		notesFrame = null;
		if (visible && current()?.page.notes) {
			notesFrame = document.createElement('iframe');
			notesFrame.src = current().page.notes;
			notesFrame.dataset.generation = String(current().generation);
			notesFrame.style.cssText =
					'position:absolute;inset:0;width:100%;height:100%;border:0;z-index:1000;pointer-events:none';
			document.body.appendChild(notesFrame);
		}
	}
	const api = window.xluigen = {
		state,
		trace,
		limits,
		navigate,
		flush,
		resolve,
		focus: (ref) => {
			const v = resolve(ref);
			return focus(v, ref.id);
		},
		ref: id => ({generation: current().generation, id}),
		registerAction: (name, handler) => registry.set(name, handler),
		unregisterAction: name => registry.delete(name),
		declaredActions: project.actions,
		notes,
		whenIdle: async () => {
			while (scheduled || flushing || pending.length)
				await new Promise(r => setTimeout(r, 10));
		},
		shutdown: () => {
			closed = true;
			pending.length = 0;
			while (overlays.length) dispose(overlays.pop());
			while (ordinary.length) dispose(ordinary.pop());
			notes(false);
		}
	};
	for (const file of project.scripts) {
		const script = document.createElement('script');
		script.src = file;
		let timer;
		try {
			await Promise.race([
				new Promise((resolve, reject) => {
					script.onload = resolve;
					script.onerror = reject;
					document.head.appendChild(script);
				}),
				new Promise((_, reject) => {
					timer = setTimeout(() => reject(new Error('Script deadline')), 30_000);
				})
			]);
		}
		finally { clearTimeout(timer); }
	}
	const entry = new URL(location.href).searchParams.get('page') || project.entry;
	if (!pages.has(entry) || pages.get(entry).kind !== 'page'
			|| !await execute({operation: 'push', target: entry}))
		throw new Error('Invalid preview entry');
	historyState(true);
	historyState(false);
	window.addEventListener('popstate', async event => {
		const live = [...ordinary, ...overlays].some(v => v.generation === event.state?.generation);
		if (live) {
			navigate('back');
			await api.whenIdle();
		} else {
			historyState(true);
		}
		if (ordinary.length === 1 && !overlays.length)
			historyState(false);
	});
	window.addEventListener('resize', layout);
	window.addEventListener('pagehide', api.shutdown, {once: true});
	api.ready = true;
})().catch(() => {
	window.xluigen?.shutdown();
	document.body.textContent = 'Preview could not be initialized';
});
)PREVIEW";
#endif
