#!/usr/bin/env node
// SPDX-License-Identifier: LGPL-3.0-or-later
// Decode reference PNG frames with the same code the web page uses.
'use strict';

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const zlib = require('zlib');

global.fflate = require('../web/vendor/fflate.js');
const jsQR = require('../web/vendor/jsqr.js');
const LogQR = require('../web/reader.js');

const dir = process.argv[2];
const payloadFile = process.argv[3];
if (!dir || !payloadFile) {
	console.error('usage: decode_test.js <frame-dir> <payload-file>');
	process.exit(2);
}

function readPng(file) {
	const buf = fs.readFileSync(file);
	assert.deepStrictEqual([...buf.subarray(0, 8)], [137, 80, 78, 71, 13, 10, 26, 10], 'PNG signature');
	let pos = 8, width = 0, height = 0, depth = 0, color = 0, interlace = 0;
	const idat = [];
	while (pos < buf.length) {
		const len = buf.readUInt32BE(pos);
		const type = buf.toString('ascii', pos + 4, pos + 8);
		const data = buf.subarray(pos + 8, pos + 8 + len);
		if (type === 'IHDR') {
			width = data.readUInt32BE(0);
			height = data.readUInt32BE(4);
			depth = data[8];
			color = data[9];
			interlace = data[12];
		} else if (type === 'IDAT') {
			idat.push(data);
		} else if (type === 'IEND') {
			break;
		}
		pos += 12 + len;
	}
	assert.strictEqual(depth, 8, '8-bit PNG');
	assert.strictEqual(interlace, 0, 'non-interlaced PNG');
	const channels = color === 0 ? 1 : color === 2 ? 3 : color === 6 ? 4 : 0;
	assert(channels, 'gray/RGB/RGBA PNG, color type ' + color);
	const raw = zlib.inflateSync(Buffer.concat(idat));
	const stride = width * channels;
	const out = Buffer.alloc(stride * height);
	let src = 0;
	for (let y = 0; y < height; y++) {
		const filter = raw[src++];
		const row = raw.subarray(src, src + stride);
		src += stride;
		const cur = out.subarray(y * stride, (y + 1) * stride);
		const prev = y ? out.subarray((y - 1) * stride, y * stride) : null;
		for (let x = 0; x < stride; x++) {
			const a = x >= channels ? cur[x - channels] : 0;
			const b = prev ? prev[x] : 0;
			const c = prev && x >= channels ? prev[x - channels] : 0;
			let v = row[x];
			if (filter === 1) v += a;
			else if (filter === 2) v += b;
			else if (filter === 3) v += (a + b) >> 1;
			else if (filter === 4) {
				const p = a + b - c;
				const pa = Math.abs(p - a), pb = Math.abs(p - b), pc = Math.abs(p - c);
				v += (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
			} else assert.strictEqual(filter, 0, 'PNG filter');
			cur[x] = v & 0xff;
		}
	}
	const rgba = new Uint8ClampedArray(width * height * 4);
	for (let i = 0, j = 0; i < width * height; i++, j += channels) {
		if (channels === 1) rgba[i * 4] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = out[j];
		else if (channels === 3) {
			rgba[i * 4] = out[j]; rgba[i * 4 + 1] = out[j + 1]; rgba[i * 4 + 2] = out[j + 2];
		} else {
			rgba[i * 4] = out[j]; rgba[i * 4 + 1] = out[j + 1];
			rgba[i * 4 + 2] = out[j + 2]; rgba[i * 4 + 3] = out[j + 3];
		}
		if (channels !== 4) rgba[i * 4 + 3] = 255;
	}
	return { width, height, data: rgba };
}

function decodePng(file) {
	const img = readPng(file);
	const code = jsQR(img.data, img.width, img.height, { inversionAttempts: 'dontInvert' });
	assert(code, 'jsQR decoded ' + path.basename(file));
	return code.data;
}

const manifest = JSON.parse(fs.readFileSync(path.join(dir, 'manifest.json'), 'utf8'));
const payload = fs.readFileSync(payloadFile);
assert.strictEqual(require('crypto').createHash('sha256').update(payload).digest('hex'), manifest.payload_sha256);
assert(manifest.frames.length === manifest.block_count);

function parityRank(k, session, count) {
	const rows = [];
	for (let p = 0; p < count; p++) {
		const bits = new Uint32Array((k + 31) >>> 5);
		for (const b of LogQR.selectBlocks(session, p, k, LogQR.parityDegree(k)))
			bits[b >>> 5] ^= 1 << (b & 31);
		rows.push(bits);
	}
	let rank = 0;
	for (let col = 0; col < k && rank < rows.length; col++) {
		const word = col >>> 5, bit = 1 << (col & 31);
		let r = rank;
		while (r < rows.length && !(rows[r][word] & bit)) r++;
		if (r === rows.length) continue;
		[rows[rank], rows[r]] = [rows[r], rows[rank]];
		for (let j = rank + 1; j < rows.length; j++) {
			if (!(rows[j][word] & bit)) continue;
			for (let w = 0; w < rows[j].length; w++) rows[j][w] ^= rows[rank][w];
		}
		rank++;
	}
	return rank;
}

for (const session of [manifest.session_id, 1, 0xdeadbeef]) {
	for (let k = 1; k <= 64; k++) {
		const count = Math.max(32, 2 * k + 8);
		assert.strictEqual(parityRank(k, session, count), k,
			'fountain parity rank for k=' + k + ', session=' + session.toString(16));
	}
}
console.log('PASS fountain parity rank 1..64');

const decoded = new Map();
for (const entry of manifest.frames) {
	const text = decodePng(path.join(dir, entry.file));
	const frame = LogQR.parseFrameText(text);
	assert.strictEqual(frame.header.sessionId, manifest.session_id);
	assert.strictEqual(frame.header.blockIndex, entry.index);
	assert.strictEqual(frame.header.blockCount, manifest.block_count);
	assert.strictEqual(frame.header.sourceCount, manifest.source_count);
	assert.strictEqual(frame.header.blockSize, manifest.block_size);
	assert.strictEqual(frame.header.compressedSize, manifest.compressed_size);
	assert.strictEqual(frame.header.totalCrc, manifest.total_crc);
	decoded.set(entry.index, { text, frame });
}
console.log('decoded %d frames, %d source + %d parity', decoded.size,
	manifest.source_count, manifest.parity_count);

async function collect(order, accept) {
	const asm = new LogQR.SessionAssembler();
	let fed = 0;
	for (const index of order) {
		if (!accept(index)) continue;
		const r = asm.addFrame(decoded.get(index).frame);
		if (r.status === 'accepted') fed++;
		if (asm.complete()) break;
	}
	return { asm, fed };
}

function allIndices() {
	return [...Array(manifest.block_count).keys()];
}

(async () => {
	{
		const { asm } = await collect(allIndices(), () => true);
		assert(asm.complete(), 'complete with all source frames');
		const result = await asm.finalize();
		assert.strictEqual(result.text, payload.toString('utf8'), 'byte-exact full reconstruction');
		console.log('PASS full set');
	}

	// Progress is the decoder rank: duplicates never move it, each frame moves it by at most one,
	// and it reaches sourceCount exactly when the assembler completes (no jump from half to done).
	for (let seed = 1; seed <= 8; seed++) {
		let x = seed * 2654435761 >>> 0;
		const order = [];
		for (let n = 0; n < manifest.block_count * 3; n++) {
			x = (Math.imul(x, 1103515245) + 12345) >>> 0;
			order.push(x % manifest.block_count);
		}
		const asm = new LogQR.SessionAssembler();
		let last = 0;
		for (const index of order) {
			const r = asm.addFrame(decoded.get(index).frame);
			const p = asm.progress();
			if (r.status === 'duplicate') assert.strictEqual(p.rank, last, 'duplicate frame moved progress');
			assert(p.rank >= last && p.rank <= last + 1, 'rank step ' + last + ' -> ' + p.rank);
			assert.strictEqual(asm.complete(), p.rank === manifest.source_count, 'complete exactly at full rank');
			last = p.rank;
			if (asm.complete()) break;
		}
		assert(asm.complete(), 'random order completes, seed ' + seed);
		assert.strictEqual((await asm.finalize()).text, payload.toString('utf8'));
	}
	console.log('PASS progress follows rank and completes exactly at 100%');

	for (const mod of [3, 4, 5]) {
		const drop = new Set();
		for (let i = 0; i < manifest.source_count; i++) if (i % mod === 0) drop.add(i);
		const order = [];
		for (const i of allIndices()) if (!drop.has(i)) order.push(i);
		const { asm } = await collect(order, () => true);
		const p = asm.progress();
		assert(asm.complete(), 'complete after dropping 1/' + mod + ' source frames');
		for (const i of drop) assert(p.recovered.includes(i), 'parity recovered block ' + i);
		const result = await asm.finalize();
		assert.strictEqual(result.text, payload.toString('utf8'), 'byte-exact fountain reconstruction');
		console.log('PASS dropped 1/%d source frames, recovered %s', mod, JSON.stringify(p.recovered));
	}

	for (let seed = 1; seed <= 5; seed++) {
		let x = seed;
		const drop = new Set();
		for (let i = 0; i < manifest.source_count; i++) {
			x = (Math.imul(x, 1103515245) + 12345) >>> 0;
			if (x % 100 < 30) drop.add(i);
		}
		const order = [];
		for (const i of allIndices()) if (!drop.has(i)) order.push(i);
		const { asm } = await collect(order, () => true);
		assert(asm.complete(), 'complete after random 30% drop, seed ' + seed);
		const result = await asm.finalize();
		assert.strictEqual(result.text, payload.toString('utf8'));
	}
	console.log('PASS random 30%% drops, 5 seeds');

	{
		const order = [];
		for (let i = 0; i < manifest.source_count; i += 2) order.push(i);
		for (let i = manifest.source_count; i < manifest.block_count; i++) order.push(i);
		const { asm } = await collect(order, () => true);
		assert(asm.complete(), 'complete after dropping half of the source frames');
		const result = await asm.finalize();
		assert.strictEqual(result.text, payload.toString('utf8'));
		console.log('PASS dropped 50%% of source frames');
	}

	{
		const { asm } = await collect(allIndices(),
			(i) => i >= manifest.source_count);
		assert(asm.complete(), 'parity-only reconstruction');
		const result = await asm.finalize();
		assert.strictEqual(result.text, payload.toString('utf8'));
		console.log('PASS parity-only reconstruction');
	}

	{
		const asm = new LogQR.SessionAssembler();
		for (let i = 0; i < manifest.source_count - 1; i++) asm.addFrame(decoded.get(i).frame);
		assert(!asm.complete(), 'incomplete with one source missing');
		let fed = 0;
		for (let i = manifest.source_count; i < manifest.block_count && !asm.complete(); i++) {
			asm.addFrame(decoded.get(i).frame);
			fed++;
		}
		assert(asm.complete(), 'parity finishes a single missing block (fed ' + fed + ')');
		console.log('PASS incomplete then parity');
	}

	{
		const text = decoded.get(0).text;
		const raw = Buffer.from(LogQR.b64uDecode(text));
		assert.strictEqual(LogQR.crc32(raw.subarray(32)), raw.readUInt32LE(24));
		const bad = Buffer.from(raw);
		bad[40] ^= 0x80;
		assert.throws(() => LogQR.parseFrameBytes(bad), /CRC/);
		bad.set(raw);
		bad[0] = 0;
		assert.throws(() => LogQR.parseFrameBytes(bad), /magic/);
		console.log('PASS CRC and magic rejection');
	}

	{
		const saved = global.DecompressionStream;
		global.DecompressionStream = undefined;
		try {
			const asm = new LogQR.SessionAssembler();
			for (let i = 0; i < manifest.source_count; i++) asm.addFrame(decoded.get(i).frame);
			const result = await asm.finalize();
			assert.strictEqual(result.text, payload.toString('utf8'));
		} finally {
			global.DecompressionStream = saved;
		}
		console.log('PASS fflate inflate fallback');
	}

	console.log('ALL PASS');
})().catch((e) => {
	console.error(e);
	process.exit(1);
});
