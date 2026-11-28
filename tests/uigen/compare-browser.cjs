#!/usr/bin/env node
// Compare direct HTML with the native fixture's recorded source boxes.
const fs = require('node:fs');
const path = require('node:path');
const { spawn } = require('node:child_process');
const output = path.resolve(process.argv[2] || 'stappler-build/uigen-comparison');
const minimal = process.argv.includes('--minimal');
const fixture = path.resolve(__dirname, '../../utils/xluigen/fixtures/' + (minimal ? 'minimal' : 'controls'));
fs.mkdirSync(output, { recursive: true });
const browser = spawn(process.env.CHROMIUM || 'chromium', [
  '--headless', '--disable-gpu', '--no-first-run', '--no-default-browser-check',
  '--remote-debugging-pipe', '--user-data-dir=' + path.join(output, 'browser-profile'),
], { stdio: ['ignore', 'ignore', 'pipe', 'pipe', 'pipe'] });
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
      const handler = pending.get(message.id); pending.delete(message.id);
      message.error ? handler.reject(new Error(JSON.stringify(message.error))) : handler.resolve(message.result);
    }
  }
});
function call(method, params = {}, sessionId) {
  return new Promise((resolve, reject) => {
    const id = ++serial; pending.set(id, { resolve, reject });
    browser.stdio[3].write(JSON.stringify({ id, method, params, ...(sessionId ? { sessionId } : {}) }) + '\0');
  });
}
const deadline = setTimeout(() => {
  browser.kill(); console.error('Browser deadline: ' + errors.slice(-2000)); process.exit(1);
}, 60000);
(async () => {
  const { targetId } = await call('Target.createTarget', { url: 'about:blank' });
  const { sessionId } = await call('Target.attachToTarget', { targetId, flatten: true });
  await call('Page.enable', {}, sessionId);
  const results = [];
  for (const [width, height] of [[1024, 600], [1280, 720]]) {
   for (const page of (minimal ? ['home', 'form', 'confirm'] : ['controls'])) {
    const source = path.join(fixture, page + '.html');
    const prefix = minimal ? 'minimal-' + page + '-' : '';
    await call('Emulation.setDeviceMetricsOverride', { width, height, deviceScaleFactor: 1, mobile: false }, sessionId);
    await call('Page.navigate', { url: 'file://' + source }, sessionId);
    for (let i = 0; i < 300; ++i) {
      const result = await call('Runtime.evaluate', { expression: 'document.readyState', returnByValue: true }, sessionId);
      if (result.result.value === 'complete') break;
      await new Promise(resolve => setTimeout(resolve, 20));
    }
    await call('Runtime.evaluate', { expression: 'document.fonts.ready', awaitPromise: true }, sessionId);
    const native = JSON.parse(fs.readFileSync(path.join(output, `native-${prefix}${width}x${height}.json`)));
    const expression = `JSON.stringify((() => {
      const result = {fontLoaded: document.fonts.check('16px FixtureSans'), boxes: {}};
      for (const id of ${JSON.stringify(Object.keys(native))}) {
        const element = document.getElementById(id);
        const box = element.getBoundingClientRect();
        result.boxes[id] = {x: box.x, y: box.y, width: box.width, height: box.height};
      }
      result.textFits = [...document.querySelectorAll('p,h1,h2')].every(e => e.scrollHeight <= e.clientHeight + 1);
      return result;
    })())`;
    const evaluation = await call('Runtime.evaluate', { expression, returnByValue: true }, sessionId);
    if (evaluation.exceptionDetails) throw new Error(JSON.stringify(evaluation.exceptionDetails));
    const html = JSON.parse(evaluation.result.value);
    fs.writeFileSync(path.join(output, `browser-${prefix}${width}x${height}.json`), JSON.stringify(html, null, 2) + '\n');
    const shot = await call('Page.captureScreenshot', { format: 'png' }, sessionId);
    fs.writeFileSync(path.join(output, `browser-${prefix}${width}x${height}.png`), Buffer.from(shot.data, 'base64'));
    const differences = [];
    for (const [id, box] of Object.entries(native)) {
      for (const key of ['x', 'y', 'width', 'height']) {
        const delta = Math.abs(box[key] - html.boxes[id][key]);
        if (delta > 1) differences.push({ id, key, native: box[key], browser: html.boxes[id][key], delta });
      }
    }
    results.push({ page, width, height, density: 1, fontLoaded: html.fontLoaded,
      textFits: html.textFits && Object.values(native).every(box => !box.overflow && (box.glyphs === undefined || box.glyphs > 0)),
      comparedBoxes: Object.keys(native).length, differences });
  }
  }
  fs.writeFileSync(path.join(output, minimal ? 'comparison-minimal.json' : 'comparison.json'), JSON.stringify(results, null, 2) + '\n');
  const failed = results.some(result => !result.fontLoaded || !result.textFits || result.differences.length);
  console.log(JSON.stringify(results));
  await call('Browser.close'); clearTimeout(deadline);
  process.exitCode = failed ? 1 : 0;
})().catch(error => { console.error(error); browser.kill(); clearTimeout(deadline); process.exitCode = 1; });
