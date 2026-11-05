// SPDX-License-Identifier: LGPL-3.0-or-later
// Log QR reader: camera -> QR -> frame validation -> XOR fountain -> zlib.
// The UI owns all DOM except <video id='camera'>; talk to it via window.ui and
// the ui:* events documented at the top of ui.js.
(function (root) {
	'use strict';

	const HEADER_SIZE = 32;
	const SCHEME_XOR = 1;
	const MAGIC = [0x4c, 0x51, 0x52, 0x46];
	const MAX_BLOCK = 715;
	const MAX_SOURCE = 65535;
	const PARITY_OVERHEAD = 8;

	let crcTable = null;
	function crc32(bytes, crc) {
		if (!crcTable) {
			crcTable = new Uint32Array(256);
			for (let i = 0; i < 256; i++) {
				let c = i;
				for (let j = 0; j < 8; j++)
					c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
				crcTable[i] = c >>> 0;
			}
		}
		let c = (crc === undefined ? 0 : crc) ^ 0xffffffff;
		for (let i = 0; i < bytes.length; i++)
			c = crcTable[(c ^ bytes[i]) & 0xff] ^ (c >>> 8);
		return (c ^ 0xffffffff) >>> 0;
	}

	const B64 = (() => {
		const t = new Int16Array(256).fill(-1);
		const a = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_';
		for (let i = 0; i < a.length; i++) t[a.charCodeAt(i)] = i;
		t['+'.charCodeAt(0)] = 62;
		t['/'.charCodeAt(0)] = 63;
		return t;
	})();

	function b64uDecode(text) {
		const out = new Uint8Array(Math.floor(text.length * 3 / 4) + 2);
		let n = 0, acc = 0, bits = 0;
		for (let i = 0; i < text.length; i++) {
			const c = text.charCodeAt(i);
			if (c === 61) break;
			const v = c < 256 ? B64[c] : -1;
			if (v < 0) throw new Error('base64url: bad character');
			acc = (acc << 6) | v;
			bits += 6;
			if (bits >= 8) {
				bits -= 8;
				out[n++] = (acc >>> bits) & 0xff;
			}
		}
		return out.subarray(0, n);
	}

	const u16 = (b, o) => b[o] | (b[o + 1] << 8);
	const u32 = (b, o) => (b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)) >>> 0;

	function parseFrameBytes(raw) {
		if (raw.length < HEADER_SIZE) throw new Error('short frame');
		for (let i = 0; i < 4; i++)
			if (raw[i] !== MAGIC[i]) throw new Error('bad magic');
		const h = {
			version: raw[4],
			headerSize: raw[5],
			scheme: raw[6],
			degree: raw[7],
			sessionId: u32(raw, 8),
			blockIndex: u16(raw, 12),
			blockCount: u16(raw, 14),
			sourceCount: u16(raw, 16),
			blockSize: u16(raw, 18),
			compressedSize: u32(raw, 20),
			blockCrc: u32(raw, 24),
			totalCrc: u32(raw, 28),
		};
		if (h.version !== 1) throw new Error('unsupported version');
		if (h.headerSize !== HEADER_SIZE) throw new Error('bad header size');
		if (h.scheme !== SCHEME_XOR) throw new Error('unsupported scheme');
		if (!h.blockSize || h.blockSize > MAX_BLOCK) throw new Error('bad block size');
		if (raw.length !== HEADER_SIZE + h.blockSize) throw new Error('bad frame length');
		if (!h.sourceCount || h.sourceCount > h.blockCount || h.blockCount > MAX_SOURCE)
			throw new Error('bad block counts');
		if (h.blockIndex >= h.blockCount) throw new Error('bad block index');
		if (!h.compressedSize || h.compressedSize > h.sourceCount * h.blockSize)
			throw new Error('bad compressed size');
		if (h.degree < 1 || h.degree !== parityDegree(h.sourceCount))
			throw new Error('bad degree');
		const data = raw.slice(HEADER_SIZE);
		if (crc32(data) !== h.blockCrc) throw new Error('block CRC mismatch');
		return { header: h, data };
	}

	function parseFrameText(text) {
		const s = String(text).trim();
		if (!s) throw new Error('empty QR payload');
		return parseFrameBytes(b64uDecode(s));
	}

	function xorshift32(x) {
		x ^= (x << 13);
		x ^= (x >>> 17);
		x ^= (x << 5);
		return x >>> 0;
	}

	function parityDegree(sourceCount) {
		if (sourceCount <= 2) return 1;
		let d = Math.min(7, sourceCount - 2);
		if ((d & 1) === 0) d--;
		return d;
	}

	function selectBlocks(sessionId, parityIndex, sourceCount, degree) {
		let x = (sessionId ^ Math.imul(0x9e3779b9, parityIndex + 1)) >>> 0;
		if (!x) x = 0x6d2b79f5;
		const used = new Set();
		const out = [];
		for (let j = 0; j < degree; j++) {
			let b = 0;
			for (let attempt = 0; attempt < 64; attempt++) {
				x = xorshift32(x);
				b = x % sourceCount;
				if (!used.has(b)) break;
			}
			while (used.has(b)) b = (b + 1) % sourceCount;
			used.add(b);
			out.push(b);
		}
		return out;
	}

	function inflateZlib(bytes) {
		if (typeof DecompressionStream === 'function' && typeof Response === 'function') {
			return new Response(new Blob([bytes]).stream().pipeThrough(new DecompressionStream('deflate')))
				.arrayBuffer().then((b) => new Uint8Array(b));
		}
		const f = root.fflate || (typeof require === 'function' ? require('./vendor/fflate.js') : null);
		if (!f || !f.unzlibSync) return Promise.reject(new Error('no zlib inflater'));
		try {
			return Promise.resolve(f.unzlibSync(bytes));
		} catch (e) {
			return Promise.reject(e);
		}
	}

	const TEXT = {
		en: {
			inflating: 'Inflating…', verifyFailed: 'Verification failed: {error}',
			torchUnsupported: 'This camera has no flashlight', newSession: 'A new log was detected - start over',
			saveFailed: 'Could not save - use Share', saveUnsupported: 'Saving is not available here',
			cameraUnsupported: 'This browser cannot use a camera',
		},
		'zh-Hans': {
			inflating: '正在解压缩…', verifyFailed: '校验失败：{error}',
			torchUnsupported: '此相机不支持手电筒', newSession: '检测到新的日志，请重新开始',
			saveFailed: '无法保存，请使用分享', saveUnsupported: '此环境不支持保存',
			cameraUnsupported: '此浏览器不支持相机',
		},
		'zh-Hant': {
			inflating: '正在解壓縮…', verifyFailed: '校驗失敗：{error}',
			torchUnsupported: '此相機不支援手電筒', newSession: '偵測到新的日誌，請重新開始',
			saveFailed: '無法儲存，請使用分享', saveUnsupported: '此環境不支援儲存',
			cameraUnsupported: '此瀏覽器不支援相機',
		},
	};

	function snapshotMeta(text) {
		const pick = (re) => {
			const m = text.match(re);
			return m ? m[1].trim() : '-';
		};
		const notStarted = [];
		const re = /^.*\bnot-started: (.+)$/gm;
		let m;
		while ((m = re.exec(text))) notStarted.push(m[1].trim());
		return [
			['version', pick(/^Linux version (.+)$/m)],
			['uptime', pick(/^Uptime: (.+)$/m)],
			['memory', pick(/^Memory: (.+)$/m)],
			['notStarted', notStarted.length ? notStarted.join('; ') : '-'],
			['cmdline', pick(/^Command line: (.+)$/m)],
			['reason', pick(/^.*\b(?:reset reason|boot reason|panic reason|last error): (.+)$/im)],
		];
	}

	class SessionAssembler {
		constructor() {
			this.reset();
		}

		reset() {
			this.header = null;
			this.blocks = new Map();
			this.direct = new Set();
			this.parity = new Map();
			this.recovered = new Set();
			this.basis = new Map();
			this.accepted = 0;
			this.rejected = 0;
			this.badCrc = 0;
			this.conflicts = 0;
			this.lastAttempt = 0;
		}

		_merge(header) {
			const h = this.header;
			if (!h) {
				this.header = Object.assign({}, header);
				return true;
			}
			if (h.sessionId !== header.sessionId || h.sourceCount !== header.sourceCount ||
				h.blockSize !== header.blockSize || h.compressedSize !== header.compressedSize ||
				h.totalCrc !== header.totalCrc || h.blockCount !== header.blockCount) {
				this.conflicts++;
				return false;
			}
			return true;
		}

		addFrame(frame) {
			const h = frame.header;
			if (!this._merge(h)) return { status: 'conflict' };
			const index = h.blockIndex;
			if (index < h.sourceCount) {
				if (this.direct.has(index)) return { status: 'duplicate', complete: this.complete() };
				this.blocks.set(index, frame.data);
				this.direct.add(index);
				this.recovered.delete(index);
				this.accepted++;
				const innovative = this._addEquation([index]);
				this._trySolve();
				return { status: 'accepted', kind: 'source', innovative, complete: this.complete() };
			}
			if (this.parity.has(index)) return { status: 'duplicate', complete: this.complete() };
			this.parity.set(index, frame.data);
			this.accepted++;
			const innovative = this._addEquation(
				selectBlocks(h.sessionId, index - h.sourceCount, h.sourceCount, h.degree));
			this._trySolve();
			return { status: 'accepted', kind: 'parity', innovative, complete: this.complete() };
		}

		// Incremental GF(2) elimination over the source blocks: rank() counts the independent
		// blocks received so far, so it is exactly sourceCount when reassembly becomes possible.
		_addEquation(sources) {
			const words = (this.header.sourceCount + 31) >>> 5;
			const v = new Uint32Array(words);
			for (const b of sources) v[b >>> 5] ^= 1 << (b & 31);
			for (;;) {
				let pivot = -1;
				for (let w = 0; w < words; w++) {
					if (!v[w]) continue;
					pivot = (w << 5) + (31 - Math.clz32(v[w] & -v[w]));
					break;
				}
				if (pivot < 0) return false;
				const row = this.basis.get(pivot);
				if (!row) {
					this.basis.set(pivot, v);
					return true;
				}
				for (let w = 0; w < words; w++) v[w] ^= row[w];
			}
		}

		rank() {
			return this.basis.size;
		}

		missing() {
			const out = [];
			if (!this.header) return out;
			for (let i = 0; i < this.header.sourceCount; i++)
				if (!this.blocks.has(i)) out.push(i);
			return out;
		}

		complete() {
			return !!this.header && this.blocks.size === this.header.sourceCount;
		}

		_trySolve() {
			const missing = this.missing();
			if (!missing.length) return true;
			if (this.parity.size < missing.length) return false;
			if (this.rank() === this.header.sourceCount) return this._solve(missing);
			if (this.parity.size < missing.length + PARITY_OVERHEAD &&
				this.parity.size - this.lastAttempt < 2 && this.lastAttempt)
				return false;
			this.lastAttempt = this.parity.size;
			return this._solve(missing);
		}

		_solve(missing) {
			const h = this.header;
			const u = missing.length;
			const words = (u + 31) >>> 5;
			const at = new Map(missing.map((v, i) => [v, i]));
			const sat = new Uint8Array(h.blockSize);
			const rows = [];

			for (const [index, data] of this.parity) {
				const bits = new Uint32Array(words);
				sat.set(data);
				let any = false;
				for (const b of selectBlocks(h.sessionId, index - h.sourceCount, h.sourceCount, h.degree)) {
					if (at.has(b)) {
						const i = at.get(b);
						bits[i >>> 5] |= 1 << (i & 31);
						any = true;
					} else {
						const block = this.blocks.get(b);
						if (!block) continue;
						for (let j = 0; j < sat.length; j++) sat[j] ^= block[j];
					}
				}
				if (!any) continue;
				rows.push({ bits, rhs: sat.slice() });
			}
			if (rows.length < u) return false;

			const pivots = [];
			let rank = 0;
			for (let col = 0; col < u && rank < rows.length; col++) {
				const bit = 1 << (col & 31), word = col >>> 5;
				let r = rank;
				while (r < rows.length && !(rows[r].bits[word] & bit)) r++;
				if (r === rows.length) continue;
				[rows[rank], rows[r]] = [rows[r], rows[rank]];
				for (let k = rank + 1; k < rows.length; k++) {
					if (!(rows[k].bits[word] & bit)) continue;
					const a = rows[k], b = rows[rank];
					for (let w = 0; w < words; w++) a.bits[w] ^= b.bits[w];
					for (let j = 0; j < a.rhs.length; j++) a.rhs[j] ^= b.rhs[j];
				}
				pivots[rank++] = col;
				if (rank === u) break;
			}
			if (rank < u) return false;

			const solved = new Array(u);
			for (let r = rank - 1; r >= 0; r--) {
				const col = pivots[r], row = rows[r];
				const value = row.rhs.slice();
				for (let c = col + 1; c < u; c++) {
					if (!(row.bits[c >>> 5] & (1 << (c & 31))) || !solved[c]) continue;
					const v = solved[c];
					for (let j = 0; j < value.length; j++) value[j] ^= v[j];
				}
				solved[col] = value;
			}
			for (let i = 0; i < u; i++) {
				if (!solved[i]) return false;
				this.blocks.set(missing[i], solved[i]);
				this.recovered.add(missing[i]);
			}
			return true;
		}

		progress() {
			const h = this.header;
			if (!h) return { received: 0, rank: 0, total: 0, needed: 0, missing: [], recovered: [], parity: 0 };
			const missing = this.missing();
			const recovered = [];
			for (const i of this.recovered) if (this.blocks.has(i) && !this.direct.has(i)) recovered.push(i);
			return {
				received: h.sourceCount - missing.length,
				rank: this.complete() ? h.sourceCount : this.rank(),
				total: h.blockCount,
				needed: h.sourceCount,
				missing,
				recovered: recovered.sort((a, b) => a - b),
				parity: this.parity.size,
				frames: this.accepted,
				rejected: this.rejected,
				conflicts: this.conflicts,
			};
		}

		async finalize() {
			const h = this.header;
			const p = this.progress();
			if (!h || p.missing.length) throw new Error('incomplete');
			const compressed = new Uint8Array(h.sourceCount * h.blockSize);
			for (let i = 0; i < h.sourceCount; i++) compressed.set(this.blocks.get(i), i * h.blockSize);
			const stream = compressed.subarray(0, h.compressedSize);
			const data = await inflateZlib(stream);
			const crc = crc32(data);
			if (crc !== h.totalCrc) throw new Error('total CRC mismatch');
			const text = new TextDecoder('utf-8').decode(data);
			return {
				text,
				data,
				meta: snapshotMeta(text),
			};
		}
	}

	function createCameraReader() {
		const video = document.getElementById('camera');
		if (!video || !window.ui) return null;
		const ui = window.ui;
		const canvas = document.createElement('canvas');
		const ctx = canvas.getContext('2d', { willReadFrequently: true });
		// Keep the element invisible until real frames play, so WebView never shows its placeholder poster.
		video.addEventListener('playing', () => video.classList.add('live'));
		let stream = null, track = null, detector = null, detectorBroken = false, detectorMisses = 0;
		let caps = {}, focusTimer = 0;
		let assembler = new SessionAssembler();
		let paused = false, scanning = false, raf = 0, lastScan = 0;
		let frames = 0, fps = 0, completed = false, currentId = null;
		const frameTimes = [];

		const tr = (key, vars) => {
			let text = (TEXT[ui.lang()] || TEXT.en)[key] || TEXT.en[key] || key;
			if (vars) text = text.replace(/\{(\w+)\}/g, (m, k) => (k in vars ? vars[k] : m));
			return text;
		};
		const status = (text, vars) => ui.setStatus(text, vars);
		const label = (id) => '0x' + (id >>> 0).toString(16).padStart(8, '0').toUpperCase();

		function setTorch(on) {
			if (!track || !track.applyConstraints) return;
			track.applyConstraints({ advanced: [{ torch: !!on }] })
				.catch(() => ui.snackbar(tr('torchUnsupported')));
		}

		function initDetector() {
			if (detector || detectorBroken || !('BarcodeDetector' in window)) return;
			try {
				detector = new BarcodeDetector({ formats: ['qr_code'] });
			} catch (e) {
				detectorBroken = true;
			}
		}

		function updateProgress() {
			const p = assembler.progress();
			if (!p.total) return;
			ui.setSession(label(assembler.header.sessionId));
			ui.setProgress({
				received: p.received,
				rank: p.rank,
				total: p.total,
				needed: p.needed,
				fps,
				missing: p.missing,
				recovered: p.recovered,
			});
		}

		async function onText(text) {
			let frame;
			try {
				frame = parseFrameText(text);
			} catch (e) {
				if (/CRC/.test(e.message)) assembler.badCrc++;
				assembler.rejected++;
				return;
			}
			if (currentId === null) {
				currentId = frame.header.sessionId;
				ui.setSession(label(currentId));
			} else if (frame.header.sessionId !== currentId) {
				return;
			}
			const r = assembler.addFrame(frame);
			if (r.status === 'conflict') {
				ui.snackbar(tr('newSession'));
				return;
			}
			if (r.status === 'accepted') {
				frames++;
				const now = performance.now();
				frameTimes.push(now);
				while (frameTimes.length && now - frameTimes[0] > 2000) frameTimes.shift();
				fps = frameTimes.length / 2;
				updateProgress();
			}
			if (assembler.complete()) await finish();
		}

		async function finish() {
			if (completed) return;
			completed = true;
			scanning = false;
			status(tr('inflating'));
			try {
				const result = await assembler.finalize();
				ui.setProgress(Object.assign(assembler.progress(), { fps, missing: [], recovered: [] }));
				ui.complete({ text: result.text, meta: result.meta });
			} catch (e) {
				completed = false;
				scanning = !!stream;
				status(tr('verifyFailed', { error: e.message }));
				ui.snackbar(tr('verifyFailed', { error: e.message }));
			}
		}

		function decodeJsQr() {
			const w = canvas.width, h = canvas.height;
			const img = ctx.getImageData(0, 0, w, h);
			const code = root.jsQR ? root.jsQR(img.data, w, h, { inversionAttempts: 'dontInvert' }) : null;
			return code && code.data ? code.data : null;
		}

		async function scan(now) {
			raf = requestAnimationFrame(scan);
			if (paused || completed || !scanning || now - lastScan < 100) return;
			lastScan = now;
			if (!video.videoWidth) return;
			const scale = Math.min(1, 1280 / Math.max(video.videoWidth, video.videoHeight));
			const w = Math.max(1, Math.round(video.videoWidth * scale));
			const h = Math.max(1, Math.round(video.videoHeight * scale));
			if (canvas.width !== w || canvas.height !== h) {
				canvas.width = w;
				canvas.height = h;
			}
			ctx.drawImage(video, 0, 0, w, h);

			initDetector();
			if (detector) {
				try {
					const codes = await detector.detect(canvas);
					if (codes.length) {
						detectorMisses = 0;
						await onText(codes[0].rawValue);
						return;
					}
					if (++detectorMisses < 20) return;
				} catch (e) {
					/* fall through to jsQR */
				}
				detector = null;
				detectorBroken = true;
			}
			const text = decodeJsQr();
			if (text) await onText(text);
		}

		async function startCamera() {
			if (stream) return true;
			if (!navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) {
				status('cameraDenied');
				return false;
			}
			try {
				stream = await navigator.mediaDevices.getUserMedia({
					audio: false,
					video: { facingMode: { ideal: 'environment' }, width: { ideal: 1920 }, height: { ideal: 1080 } },
				});
			} catch (e) {
				status('cameraDenied');
				return false;
			}
			video.srcObject = stream;
			video.setAttribute('playsinline', '');
			video.muted = true;
			try { await video.play(); } catch (e) { /* frames may still arrive */ }
			track = stream.getVideoTracks()[0] || null;
			if (track) track.addEventListener('ended', () => {
				if (track && track.readyState === 'ended') {
					stopCamera();
					if (!document.hidden && ui.scanVisible()) startCamera();
				}
			});
			if (paused) video.pause();
			try { caps = track && track.getCapabilities ? track.getCapabilities() : {}; } catch (e) { caps = {}; }
			ui.setTorchAvailable(!!(caps && caps.torch));
			ui.setFocusAvailable(supportsFocus());
			continuousFocus();
			scanning = !completed;
			if (scanning) status('scanning');
			raf = requestAnimationFrame(scan);
			return true;
		}

		function stopCamera() {
			scanning = false;
			cancelAnimationFrame(raf);
			clearTimeout(focusTimer);
			if (stream) for (const t of stream.getTracks()) t.stop();
			stream = null;
			track = null;
			caps = {};
			video.classList.remove('live');
			video.srcObject = null;
		}

		const has = (key, value) => Array.isArray(caps[key]) && caps[key].includes(value);
		const supportsFocus = () => has('focusMode', 'continuous') || has('focusMode', 'single-shot') || 'pointsOfInterest' in caps;

		function applyCamera(settings) {
			if (!track || !track.applyConstraints) return Promise.resolve(false);
			return track.applyConstraints({ advanced: [settings] }).then(() => true, () => false);
		}

		function continuousFocus() {
			const settings = {};
			if (has('focusMode', 'continuous')) settings.focusMode = 'continuous';
			if (has('exposureMode', 'continuous')) settings.exposureMode = 'continuous';
			if (Object.keys(settings).length) applyCamera(settings);
		}

		// x/y are fractions of the visible preview; the video is drawn with object-fit: cover, so map them
		// back onto the sensor frame before handing them to the camera as a point of interest.
		function focusAt(x, y) {
			if (!track || !video.videoWidth) return;
			const vw = video.videoWidth, vh = video.videoHeight;
			const cw = video.clientWidth || vw, ch = video.clientHeight || vh;
			const scale = Math.max(cw / vw, ch / vh);
			const px = Math.min(1, Math.max(0, ((x * cw - (cw - vw * scale) / 2) / scale) / vw));
			const py = Math.min(1, Math.max(0, ((y * ch - (ch - vh * scale) / 2) / scale) / vh));
			const settings = {};
			if ('pointsOfInterest' in caps) settings.pointsOfInterest = [{ x: px, y: py }];
			if (has('focusMode', 'single-shot')) settings.focusMode = 'single-shot';
			else if (has('focusMode', 'continuous')) settings.focusMode = 'continuous';
			if (has('exposureMode', 'single-shot')) settings.exposureMode = 'single-shot';
			if (!Object.keys(settings).length) return;
			clearTimeout(focusTimer);
			applyCamera(settings).then((ok) => {
				if (!ok) return;
				// Hold the tapped focus briefly, then let continuous autofocus follow the board again.
				if (settings.focusMode === 'single-shot') focusTimer = setTimeout(continuousFocus, 3000);
			});
		}

		function reset() {
			assembler = new SessionAssembler();
			currentId = null;
			completed = false;
			frames = 0;
			fps = 0;
			frameTimes.length = 0;
			ui.setSession(null);
			ui.setProgress({ received: 0, rank: 0, total: 0, needed: 0, fps: 0, missing: [], recovered: [] });
			if (stream) scanning = true;
			else startCamera();
			status('waiting');
		}

		function saveText(text) {
			const name = 'kernel-log-' + (currentId === null ? 'unknown' : label(currentId).slice(2)) + '.txt';
			if (root.AndroidBridge && root.AndroidBridge.saveText) {
				root.AndroidBridge.saveText(name, text);
				return;
			}
			if (navigator.clipboard && navigator.clipboard.writeText) {
				navigator.clipboard.writeText(text)
					.then(() => ui.snackbar('copied'))
					.catch(() => ui.snackbar(tr('saveFailed')));
			} else {
				ui.snackbar(tr('saveUnsupported'));
			}
		}

		function shareText(text) {
			if (root.AndroidBridge && root.AndroidBridge.shareText) {
				root.AndroidBridge.shareText(text);
				return;
			}
			if (navigator.share) {
				navigator.share({ text }).catch(() => {});
			} else if (navigator.clipboard && navigator.clipboard.writeText) {
				navigator.clipboard.writeText(text).then(() => ui.snackbar('copied'));
			}
		}

		window.addEventListener('ui:pause', (e) => {
			paused = !!(e.detail && e.detail.paused);
			if (paused) {
				video.pause();
			} else {
				video.play().catch(() => {});
				if (!completed) status(assembler.header ? 'scanning' : 'waiting');
			}
		});
		// Android takes the camera away while the app is in the background and the old track
		// stays frozen, so release it when hidden and open a fresh stream when visible again.
		document.addEventListener('visibilitychange', () => {
			if (document.hidden) stopCamera();
			else if (ui.scanVisible() && !stream) startCamera();
		});
		window.addEventListener('ui:reset', reset);
		window.addEventListener('ui:torch', (e) => setTorch(e.detail && e.detail.on));
		window.addEventListener('ui:focus', (e) => e.detail && focusAt(e.detail.x, e.detail.y));
		// The camera is only needed while the scan view is on screen.
		window.addEventListener('ui:open', stopCamera);
		window.addEventListener('ui:back', () => { if (!stream) startCamera(); });
		window.addEventListener('ui:save', (e) => saveText(e.detail && e.detail.text));
		window.addEventListener('ui:share', (e) => shareText(e.detail && e.detail.text));
		window.addEventListener('ui:lang', () => {
			if (!paused && scanning && !completed) status('scanning');
			updateProgress();
		});

		startCamera();
		return { reset, stop: stopCamera, assembler: () => assembler };
	}

	const api = {
		crc32, b64uDecode, parseFrameBytes, parseFrameText,
		xorshift32, parityDegree, selectBlocks, inflateZlib, SessionAssembler, createCameraReader,
	};
	if (typeof module !== 'undefined' && module.exports) module.exports = api;
	if (root) root.LogQR = api;
	if (typeof document !== 'undefined' && typeof window !== 'undefined' && window.ui) {
		const boot = () => createCameraReader();
		if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', boot);
		else boot();
	}
})(typeof window !== 'undefined' ? window : globalThis);
