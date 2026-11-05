#!/usr/bin/env node
// SPDX-License-Identifier: LGPL-3.0-or-later
// End-to-end camera-path test: fake camera plays the reference frames and the
// real page must decode them through getUserMedia -> jsQR -> reassembly.
'use strict';

const assert = require('assert');
const { spawn, spawnSync } = require('child_process');
const fs = require('fs');
const http = require('http');
const path = require('path');

const here = __dirname;
const web = path.resolve(here, '../web');
const out = process.argv[2] || path.join(here, 'out');
const frames = path.join(out, 'frames');
const manifestFile = path.join(frames, 'manifest.json');
const payloadFile = path.join(out, 'log.txt');
const video = path.join(out, 'frames.y4m');
const shot = path.join(out, 'browser.png');

assert(fs.existsSync(manifestFile), 'run run.sh first');
const manifest = JSON.parse(fs.readFileSync(manifestFile, 'utf8'));
const payload = fs.readFileSync(payloadFile);

if (!fs.existsSync(video) || fs.statSync(video).mtimeMs < fs.statSync(manifestFile).mtimeMs) {
	const r = spawnSync('ffmpeg', ['-hide_banner', '-loglevel', 'error',
		'-framerate', String(manifest.fps), '-i', path.join(frames, 'frame-%04d.png'),
		'-vf', 'pad=800:800:25:25:white,format=yuv420p',
		'-f', 'yuv4mpegpipe', '-y', video], { stdio: 'inherit' });
	assert.strictEqual(r.status, 0, 'ffmpeg created fake camera video');
}

const mime = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css',
	'.png': 'image/png', '.json': 'application/json' };
const server = http.createServer((req, res) => {
	const name = decodeURIComponent(req.url.split('?')[0]);
	const file = path.join(web, name === '/' ? 'index.html' : name);
	if (!file.startsWith(web) || !fs.existsSync(file)) {
		res.writeHead(404);
		res.end();
		return;
	}
	res.writeHead(200, { 'Content-Type': mime[path.extname(file)] || 'application/octet-stream' });
	fs.createReadStream(file).pipe(res);
});

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function main() {
	await new Promise((r) => server.listen(0, '127.0.0.1', r));
	const httpPort = server.address().port;
	const debugPort = 20000 + (process.pid % 20000);
	const profile = path.join(out, 'chromium-profile');
	fs.rmSync(profile, { recursive: true, force: true });
	const args = [
		'--headless=new', '--no-sandbox', '--disable-gpu', '--no-first-run',
		'--autoplay-policy=no-user-gesture-required',
		'--use-fake-ui-for-media-stream', '--use-fake-device-for-media-stream',
		'--use-file-for-fake-video-capture=' + video,
		'--user-data-dir=' + profile,
		'--remote-debugging-port=' + debugPort,
		'http://127.0.0.1:' + httpPort + '/index.html',
	];
	const chrome = spawn('chromium', args, { stdio: ['ignore', 'ignore', 'pipe'] });
	let stderr = '';
	chrome.stderr.on('data', (d) => { stderr += d.toString(); });
	let ws = null;
	try {
		let targets = null;
		for (let i = 0; i < 100 && !targets; i++) {
			try {
				const r = await fetch('http://127.0.0.1:' + debugPort + '/json/list');
				targets = await r.json();
				if (!Array.isArray(targets) || !targets.length) targets = null;
			} catch (e) {
				await sleep(100);
			}
		}
		assert(targets, 'chromium devtools endpoint');
		const target = targets.find((t) => t.type === 'page' && t.url.includes('127.0.0.1')) ||
			targets.find((t) => t.type === 'page');
		ws = new WebSocket(target.webSocketDebuggerUrl);
		await new Promise((res, rej) => { ws.onopen = res; ws.onerror = rej; });
		let id = 0;
		const pending = new Map();
		const logs = [];
		ws.onmessage = (ev) => {
			const msg = JSON.parse(ev.data);
			if (msg.id && pending.has(msg.id)) {
				const { res, rej } = pending.get(msg.id);
				pending.delete(msg.id);
				if (msg.error) rej(new Error(msg.error.message));
				else res(msg.result);
			} else if (msg.method === 'Runtime.consoleAPICalled') {
				logs.push(msg.params.args.map((a) => a.value || a.description).join(' '));
			} else if (msg.method === 'Runtime.exceptionThrown') {
				logs.push('EXCEPTION ' + (msg.params.exceptionDetails.text || ''));
			}
		};
		const send = (method, params) => new Promise((res, rej) => {
			const n = ++id;
			pending.set(n, { res, rej });
			ws.send(JSON.stringify({ id: n, method, params: params || {} }));
		});
		await send('Runtime.enable');
		await send('Page.enable');
		const evaluate = async (expression) => {
			const r = await send('Runtime.evaluate', { expression, returnByValue: true, awaitPromise: true });
			if (r.exceptionDetails) {
				const d = r.exceptionDetails;
				throw new Error(d.text + ': ' + (d.exception && d.exception.description || ''));
			}
			return r.result.value;
		};

		let done = false, state = null;
		const start = Date.now();
		let ready = false;
		for (let i = 0; i < 100; i++) {
			ready = await evaluate("!!window.ui && !!document.getElementById('status-text')");
			if (ready) break;
			if (i === 20) await send('Page.navigate', { url: target.url });
			await sleep(100);
		}
		assert(ready, 'page loaded: ' + target.url + '\n' + logs.join('\n'));

		const paused = await evaluate(`(() => {
			const button = document.getElementById('btn-pause');
			button.click();
			return {
				pressed: button.getAttribute('aria-pressed'),
				label: button.getAttribute('aria-label'),
				dimmed: document.getElementById('scan').classList.contains('paused'),
				status: document.getElementById('status-text').textContent,
				videoPaused: document.getElementById('camera').paused,
			};
		})()`);
		assert.strictEqual(paused.pressed, 'true', 'pause button reflects the paused state');
		assert.strictEqual(paused.label, 'Resume', 'pause button offers resume while paused');
		assert(paused.dimmed, 'paused scan view is dimmed');
		assert.strictEqual(paused.status, 'Paused', 'status reports the paused state');
		assert(paused.videoPaused, 'pause stops the camera preview');
		const resumed = await evaluate(`(() => {
			const button = document.getElementById('btn-pause');
			button.click();
			return {
				pressed: button.getAttribute('aria-pressed'),
				dimmed: document.getElementById('scan').classList.contains('paused'),
				status: document.getElementById('status-text').textContent,
			};
		})()`);
		assert.strictEqual(resumed.pressed, 'false', 'resume clears the paused state');
		assert(!resumed.dimmed && resumed.status !== 'Paused', 'resume restores the scan view');

		const focus = await evaluate(`(() => {
			window.ui.setFocusAvailable(true);
			let detail = null;
			window.addEventListener('ui:focus', (e) => { detail = e.detail; }, { once: true });
			document.getElementById('scan').dispatchEvent(new MouseEvent('click', {
				bubbles: true, clientX: innerWidth / 2, clientY: innerHeight / 2,
			}));
			const ring = document.getElementById('focus-ring');
			return { hidden: ring.hidden, left: ring.style.left, top: ring.style.top, detail };
		})()`);
		assert(!focus.hidden, 'tap focus shows the focus ring');
		assert(focus.detail && focus.detail.x > 0 && focus.detail.x < 1 && focus.detail.y > 0 && focus.detail.y < 1,
			'tap focus reports viewport fractions: ' + JSON.stringify(focus.detail));

		await evaluate(`(() => {
			Object.defineProperty(document, 'hidden', { configurable: true, get: () => true });
			document.dispatchEvent(new Event('visibilitychange'));
		})()`);
		assert(await evaluate("document.getElementById('camera').srcObject === null"),
			'backgrounding releases the camera');
		await evaluate(`(() => {
			delete document.hidden;
			document.dispatchEvent(new Event('visibilitychange'));
		})()`);
		let recovered = false;
		for (let i = 0; i < 100 && !recovered; i++) {
			await sleep(100);
			recovered = await evaluate("!!document.getElementById('camera').srcObject");
		}
		assert(recovered, 'returning to the foreground reopens the camera');

		for (let i = 0; i < 180; i++) {
			await sleep(500);
			state = await evaluate(`(() => ({
				status: document.getElementById('status-text').textContent,
				done: !document.getElementById('btn-open').disabled,
				left: !document.getElementById('result').hidden,
				percent: document.getElementById('percent').textContent,
				session: document.getElementById('session-id').textContent,
				stats: document.getElementById('stats-line').textContent,
				bytes: document.getElementById('log').textContent.length,
				crc: document.getElementById('meta').textContent,
			}))()`);
			if (i % 10 === 0) console.log('%s %s %s', state.status, state.stats, state.session);
			if (state.done) { done = true; break; }
		}
		assert(done, 'page completed; last state ' + JSON.stringify(state) + '\n' + logs.join('\n'));
		assert(!state.left, 'completion stays on the scan view until the user opens the log');
		assert.strictEqual(state.percent, '100%', 'progress is 100% exactly at completion');
		await evaluate("document.getElementById('btn-open').click()");
		const scroll = await evaluate(`(() => {
			const body = document.querySelector('.result-body');
			const before = body.scrollTop;
			body.scrollTop = body.scrollHeight;
			return { visible: !document.getElementById('result').hidden, can: body.scrollHeight > body.clientHeight,
				moved: body.scrollTop > before };
		})()`);
		assert(scroll.visible, 'result view opens from the button');
		assert(scroll.can && scroll.moved, 'result view scrolls: ' + JSON.stringify(scroll));
		const text = await evaluate("document.getElementById('log').textContent");
		assert(text.includes(payload.toString('utf8').trim().split('\n').pop()),
			'decoded log contains the last payload line');
		assert(/6\.12/.test(state.crc), 'result meta shows the kernel version');
		await evaluate("window.ui.setLang('zh-Hans')");
		const zh = await evaluate(`(() => ({
			status: document.getElementById('status-text').textContent,
			label: document.querySelector('#meta dt').textContent,
		}))()`);
		assert(/校验/.test(zh.status), 'status follows the selected language: ' + zh.status);
		assert(zh.label === '版本', 'meta labels follow the selected language: ' + zh.label);
		await evaluate("window.ui.setLang('en')");
		const png = await send('Page.captureScreenshot', { format: 'png' });
		fs.writeFileSync(shot, Buffer.from(png.data, 'base64'));
		console.log('PASS browser camera path in %d ms, log chars %d, screenshot %s',
			Date.now() - start, text.length, shot);
		if (logs.length) console.log('console:', logs.join('\n'));
	} finally {
		if (ws) ws.close();
		chrome.kill('SIGTERM');
		server.close();
	}
}

main().catch((e) => {
	console.error(e.stack || e);
	process.exit(1);
});
