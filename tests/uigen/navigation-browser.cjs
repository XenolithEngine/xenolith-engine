#!/usr/bin/env node
'use strict';
const fs = require('node:fs');
const path = require('node:path');
const http = require('node:http');
const os = require('node:os');
const browserProfile = fs.mkdtempSync(path.join(os.tmpdir(), 'xluigen-browser-'));
process.on('exit', () => fs.rmSync(browserProfile, {recursive: true, force: true}));
const {spawn} = require('node:child_process');
const output = path.resolve(process.argv[2]);
const server = http.createServer((req, res) => {
	const name = path.resolve(output,
			'.' + decodeURIComponent(new URL(req.url, 'http://localhost').pathname));
	if (!name.startsWith(output + path.sep)) {
		res.writeHead(403);
		res.end();
		return;
	}
	fs.readFile(name, (error, bytes) => {
		if (error) {
			res.writeHead(404);
			res.end();
			return;
		}
		const types = {
			'.html': 'text/html',
			'.js': 'text/javascript',
			'.json': 'application/json',
			'.svg': 'image/svg+xml',
			'.png': 'image/png',
			'.ttf': 'font/ttf'
		};
		res.writeHead(200,
				{'Content-Type': types[path.extname(name)] || 'application/octet-stream'});
		res.end(bytes);
	});
});
server.listen(0, '127.0.0.1');
const browser = spawn(process.env.CHROMIUM || 'chromium',
		[
			'--headless', '--disable-gpu', '--no-first-run', '--no-default-browser-check',
			'--remote-debugging-pipe', '--user-data-dir=' + browserProfile
		],
		{stdio: ['ignore', 'ignore', 'pipe', 'pipe', 'pipe']});
let serial = 0, buffer = '', errors = '';
const pending = new Map();
browser.stderr.on('data', chunk => errors += chunk);
browser.stdio[4].on('data', chunk => {
	buffer += chunk;
	let end;
	while ((end = buffer.indexOf('\0')) >= 0) {
		const message = JSON.parse(buffer.slice(0, end));
		buffer = buffer.slice(end + 1);
		if (message.id && pending.has(message.id)) {
			const handler = pending.get(message.id);
			pending.delete(message.id);
			message.error ? handler.reject(new Error(JSON.stringify(message.error)))
						  : handler.resolve(message.result);
		}
	}
});
function call(method, params = {}, sessionId) {
	return new Promise((resolve, reject) => {
		const id = ++serial;
		pending.set(id, {resolve, reject});
		browser.stdio[3].write(
				JSON.stringify({id, method, params, ...(sessionId ? {sessionId} : {})}) + '\0');
	});
}

const deadline = setTimeout(() => {
	browser.kill();
	server.close();
	console.error('Browser deadline ' + errors.slice(-2_000));
	process.exit(1);
}, 120_000);
(async () => {
	await new Promise(resolve => server.listening ? resolve() : server.once('listening', resolve));
	const {targetId} = await call('Target.createTarget', {url: 'about:blank'});
	const {sessionId} = await call('Target.attachToTarget', {targetId, flatten: true});
	await call('Page.enable', {}, sessionId);
	await call('Runtime.enable', {}, sessionId);
	await call('Emulation.setDeviceMetricsOverride', {
		width: Number(process.argv[3] || 1_024),
		height: Number(process.argv[4] || 600),
		deviceScaleFactor: 1,
		mobile: false
	},
			sessionId);
	const evaluate = async expression => {
		const result = await call('Runtime.evaluate',
				{expression, returnByValue: true, awaitPromise: true}, sessionId);
		if (result.exceptionDetails)
			throw new Error(JSON.stringify(result.exceptionDetails));
		return result.result.value;
	};
	const url = 'http://127.0.0.1:' + server.address().port + '/index.html';
	const waitReady = async () => {
		for (let i = 0; i < 300; i++) {
			if (await evaluate('Boolean(window.xluigen?.ready)'))
				return;
			await new Promise(r => setTimeout(r, 20));
		}
		throw new Error('Preview startup: ' + await evaluate('document.body.innerText'));
	};
	await call('Page.navigate', {url}, sessionId);
	await waitReady();
	let checks = 0;
	const check = (value, name) => {
		checks++;
		if (!value)
			throw new Error(name);
		console.log('[ OK ] ' + name);
	};
	const idle = () => evaluate('xluigen.whenIdle().then(()=>true)');
	const click = async id => {
		const box=await evaluate(`(()=>{for(const f of [...document.querySelectorAll('#preview iframe')].reverse()){if(f.hidden)continue;const e=${JSON.stringify(id)}==='anonymous-check-label'?f.contentDocument.querySelector('label[for=check]'):f.contentDocument.getElementById(${JSON.stringify(id)});if(e){const b=e.getBoundingClientRect(),r=f.getBoundingClientRect();return{x:b.x+r.x+b.width/2,y:b.y+r.y+b.height/2};}}return null;})()`);
		if (!box)
			throw new Error('Missing click ' + id);
		await call('Input.dispatchMouseEvent',
				{type: 'mousePressed', ...box, button: 'left', clickCount: 1}, sessionId);
		await call('Input.dispatchMouseEvent',
				{type: 'mouseReleased', ...box, button: 'left', clickCount: 1}, sessionId);
		await idle();
	};
	const scenarios =
			JSON.parse(fs.readFileSync(path.join(__dirname, 'navigation-scenarios.json')));
	for (const step of scenarios) {
		if (step.click)
			await click(step.click);
		if (step.edit) {
			await evaluate(
					`document.querySelector('#preview iframe:not([hidden])').contentDocument.getElementById('device-name').select()`);
			await call('Input.insertText', {text: step.edit}, sessionId);
		}
		if (step.operation) {
			await evaluate(`xluigen.navigate(${JSON.stringify(step.operation)},${
					JSON.stringify(step.target || '')})`);
			await idle();
		}
		const state = await evaluate('xluigen.state()');
		check(JSON.stringify(state.pages) === JSON.stringify(step.pages)
						&& JSON.stringify(state.overlays) === JSON.stringify(step.overlays),
				step.name);
		if (step.focus)
			check(await evaluate(
						  `document.querySelector('#preview iframe:not([hidden])').contentDocument.activeElement.id==='device-name'`),
					'label focus uses native input');
		if (step.draft)
			check(await evaluate(
						  `document.querySelector('#preview iframe:not([hidden])').contentDocument.getElementById('device-name').value===${
								  JSON.stringify(step.draft)}`),
					'draft unchanged: '
							+ await evaluate(
									`document.querySelector('#preview iframe:not([hidden])').contentDocument.getElementById('device-name').value`));
	}
	const trace = await evaluate('xluigen.trace');
	fs.writeFileSync(path.join(output, 'browser-navigation-trace.json'),
			JSON.stringify(trace, null, 2) + '\n');
	check(trace.some(e => e.operation === 'action' && e.target === 'form.apply' && e.handled),
			'demo handler runs');
	check(!JSON.stringify(trace).includes('retained draft'), 'trace omits control values');
	await evaluate(`xluigen.notes(true)`);
	check(await evaluate(`document.querySelectorAll('body>iframe').length===1`),
			'notes use separate frame');
	await evaluate('xluigen.notes(false)');
	await evaluate(`xluigen.navigate('push','form')`);
	await idle();
	await call('Page.navigate', {url: url + '?page=form'}, sessionId);
	await waitReady();
	check(JSON.stringify((await evaluate('xluigen.state()')).pages) === '["form"]', 'direct entry');
	await evaluate(`xluigen.navigate('back')`);
	await idle();
	check((await evaluate('xluigen.state()')).pages.length === 1, 'direct Back no-op');
	await evaluate(`xluigen.navigate('home')`);
	await idle();
	await call('Page.navigate', {url: url + '?page=home'}, sessionId);
	await waitReady();
	await evaluate(`xluigen.navigate('push','form');xluigen.navigate('push','form')`);
	await idle();
	check((await evaluate('xluigen.state()')).pages.length === 2, 'duplicate push coalesces');
	await evaluate(`xluigen.navigate('back')`);
	await idle();
	check(await evaluate(`[...document.querySelectorAll('#preview iframe')].length===1`),
			'disposed frame removed');
	const navigate = async (operation, target = '') => {
		await evaluate(`xluigen.navigate(${JSON.stringify(operation)},${JSON.stringify(target)})`);
		await idle();
	};
	const nativeTrace = path.join(output, 'native-navigation-trace.json');
	if (fs.existsSync(nativeTrace)) {
		const normalize = rows =>
				rows.map(({operation, target, source, handled, pages, overlays, reason, kind}) => ({
					operation,
					target,
					source,
					handled,
					pages,
					overlays,
					...(reason ? {reason} : {}),
					...(kind ? {kind} : {})
				}));
		check(JSON.stringify(normalize(trace))
						=== JSON.stringify(normalize(JSON.parse(fs.readFileSync(nativeTrace)))),
				'shared browser/native traces match');
	}
	const oldRef = await evaluate(`xluigen.ref('open-form')`);
	await navigate('replace', 'form');
	check(await evaluate(`!xluigen.resolve(${JSON.stringify(oldRef)})`),
			'disposed browser reference invalid');
	await evaluate(`xluigen.navigate('push','home',${
			JSON.stringify(oldRef)});xluigen.navigate('push','home')`);
	await idle();
	check((await evaluate('xluigen.state()')).pages.length === 2,
			'stale request does not suppress following valid push');
	await navigate('home');
	await navigate('open-overlay', 'confirm');
	const held = await evaluate(
			`(()=>{const f=[...document.querySelectorAll('#preview iframe')].at(-1),e=f.contentDocument.getElementById('dialog-back');window.cancelCount=0;e.addEventListener('pointercancel',()=>window.cancelCount++);const b=e.getBoundingClientRect(),r=f.getBoundingClientRect();return{x:b.x+r.x+b.width/2,y:b.y+r.y+b.height/2};})()`);
	await call('Input.dispatchMouseEvent',
			{type: 'mousePressed', ...held, button: 'left', clickCount: 1}, sessionId);
	await navigate('close-overlay');
	check(await evaluate('window.cancelCount===1'), 'closing browser overlay cancels pointer');
	await call('Input.dispatchMouseEvent',
			{type: 'mouseReleased', ...held, button: 'left', clickCount: 1}, sessionId);
	await idle();
	check((await evaluate('xluigen.state()')).pages.length === 1,
			'cancelled browser pointer does not activate exposed page');
	await navigate('open-overlay', 'confirm');
	await click('open-form');
	check((await evaluate('xluigen.state()')).pages.length === 1,
			'modal captures underlying navigation target');
	await navigate('close-overlay');
	await navigate('open-overlay', 'surface');
	await click('open-form');
	check((await evaluate('xluigen.state()')).pages.length === 2,
			'outside surface reaches underlying page');
	await navigate('home');
	await evaluate('xluigen.limits.pages=1');
	await navigate('push', 'form');
	check((await evaluate('xluigen.state()')).pages.length === 1,
			'browser page depth limit retains current');
	await evaluate('xluigen.limits.pages=64');
	for (let i = 0; i < 12; i++) {
		await navigate('open-overlay', 'confirm');
		await navigate('close-overlay');
	}
	check(await evaluate(`document.querySelectorAll('#preview iframe').length===1`),
			'repeated browser overlays retain no extra frames');
	await navigate('push', 'form');
	await evaluate(
			`new Promise(resolve=>{addEventListener('popstate',()=>setTimeout(resolve,0),{once:true});history.back();})`);
	await idle();
	check(JSON.stringify((await evaluate('xluigen.state()')).pages) === '["home"]',
			'browser Back pops ordinary page');
	const afterBack = await evaluate('xluigen.state().generation');
	await evaluate('history.forward()');
	await new Promise(resolve => setTimeout(resolve, 100));
	await idle();
	check(await evaluate(`xluigen.state().generation===${afterBack}`),
			'browser Forward cannot resurrect disposed generation');
	await navigate('push', 'form');
	await navigate('home');
	const freshHome = await evaluate('xluigen.state().generation');
	await evaluate(
			`new Promise(resolve=>{addEventListener('popstate',()=>setTimeout(resolve,0),{once:true});history.back();})`);
	await idle();
	check(await evaluate(`xluigen.state().generation===${freshHome}`),
			'Home reconciles stale browser history');
	await navigate('replace', 'controls');
	const controlDocument =
			`document.querySelector('#preview iframe:not([hidden])').contentDocument`;
	check(await evaluate(`${controlDocument}.getElementById('field').required`),
			'required field semantics preserved');
	await click('anonymous-check-label');
	check(await evaluate(`${controlDocument}.activeElement.id==='check'&&${controlDocument}.getElementById('check').checked`), 'label without id focuses checkbox without toggling it');
	await evaluate(`(()=>{const d=${controlDocument},e=d.getElementById('field');e.value='draft';e.dispatchEvent(new InputEvent('input',{bubbles:true}));e.disabled=true;e.value='ignored';e.dispatchEvent(new InputEvent('input',{bubbles:true}));})()`);
	await idle();
	check(await evaluate(
				  `xluigen.trace.filter(e=>e.operation==='action'&&e.source==='field').length===1`),
			'accepted input emits once and disabled input does not emit');
	await evaluate(`(()=>{const e=${controlDocument}.getElementById('number');e.value='-';e.dispatchEvent(new Event('input',{bubbles:true}));e.dispatchEvent(new Event('change',{bubbles:true}));})()`);
	check(await evaluate(`!xluigen.trace.some(e=>e.operation==='action'&&e.source==='number')`),
			'number draft is not an accepted change');
	await evaluate(`(()=>{const e=${controlDocument}.getElementById('number');e.value='7';e.dispatchEvent(new KeyboardEvent('keydown',{key:'Enter',bubbles:true}));})()`);
	await idle();
	check(await evaluate(
				  `xluigen.trace.filter(e=>e.operation==='action'&&e.source==='number'&&e.kind==='change').length===1&&xluigen.trace.filter(e=>e.operation==='action'&&e.source==='number'&&e.kind==='submit').length===1`),
			'accepted number change and submit remain separate');
	await evaluate(`xluigen.unregisterAction('apply')`);
	await click('action');
	check(await evaluate(`xluigen.trace.at(-1).reason==='unhandled'`),
			'unregistered browser action is visible');
	await evaluate(`xluigen.notes(true)`);
	const cleanBefore = await evaluate(`${controlDocument}.documentElement.outerHTML`);
	await evaluate(`xluigen.notes(false);xluigen.notes(true)`);
	check(cleanBefore === await evaluate(`${controlDocument}.documentElement.outerHTML`),
			'notes toggle leaves product DOM unchanged');
	await call('Page.reload', {}, sessionId);
	await waitReady();
	check(JSON.stringify((await evaluate('xluigen.state()')).pages) === '["controls"]',
			'reload creates direct ordinary entry');
	check(await evaluate(`${controlDocument}.getElementById('field').value==='-'`),
			'reload starts fresh draft');
	console.log(checks + ' checks, 0 failures');
	await call('Browser.close');
	clearTimeout(deadline);
	server.close();
})().catch(error => {
	console.error(error);
	browser.kill();
	server.close();
	clearTimeout(deadline);
	process.exitCode = 1;
});
