// SPDX-License-Identifier: LGPL-3.0-or-later
// Decode QEMU screendumps with the same reader code the web page uses.
'use strict';

const crypto = require('crypto');
const fs = require('fs');
const path = require('path');

const root = path.resolve(__dirname, '..');
globalThis.fflate = require(path.join(root, 'tools/log-qr-reader/web/vendor/fflate.js'));
const jsQR = require(path.join(root, 'tools/log-qr-reader/web/vendor/jsqr.js'));
const LogQR = require(path.join(root, 'tools/log-qr-reader/web/reader.js'));

function readPpm(file) {
	const data = fs.readFileSync(file);
	let at = 0;
	function token() {
		for (;;) {
			while (at < data.length && /\s/.test(String.fromCharCode(data[at]))) at++;
			if (data[at] !== 35) break;
			while (at < data.length && data[at] !== 10) at++;
		}
		const start = at;
		while (at < data.length && !/\s/.test(String.fromCharCode(data[at]))) at++;
		return data.toString('ascii', start, at);
	}
	if (token() !== 'P6') throw new Error(path.basename(file) + ': not a binary PPM');
	const width = Number(token());
	const height = Number(token());
	const maximum = Number(token());
	if (!width || !height || maximum !== 255)
		throw new Error(path.basename(file) + ': unsupported PPM');
	if (at >= data.length || !/\s/.test(String.fromCharCode(data[at])))
		throw new Error(path.basename(file) + ': missing raster');
	at++;
	const bytes = width * height * 3;
	if (data.length - at < bytes)
		throw new Error(path.basename(file) + ': short raster');
	const rgba = new Uint8ClampedArray(width * height * 4);
	for (let i = 0, j = at; i < width * height; i++, j += 3) {
		rgba[i * 4] = data[j];
		rgba[i * 4 + 1] = data[j + 1];
		rgba[i * 4 + 2] = data[j + 2];
		rgba[i * 4 + 3] = 255;
	}
	return { width, height, data: rgba };
}

function frame(image) {
	const code = jsQR(image.data, image.width, image.height, { inversionAttempts: 'dontInvert' });
	return code ? LogQR.parseFrameText(code.data) : null;
}

async function main() {
	const args = process.argv.slice(2);
	if (args.length < 2) {
		console.error('usage: logqr-decode.js <text-output> <image>...');
		process.exit(2);
	}
	const textFile = args[0];
	const assembler = new LogQR.SessionAssembler();
	let decoded = 0, empty = 0, rejected = 0, duplicates = 0;
	let firstError = null;
	for (const file of args.slice(1)) {
		let parsed;
		try {
			parsed = frame(readPpm(file));
		} catch (error) {
			rejected++;
			if (!firstError) firstError = path.basename(file) + ': ' + error.message;
			continue;
		}
		if (!parsed) {
			empty++;
			continue;
		}
		decoded++;
		const result = assembler.addFrame(parsed);
		if (result.status === 'duplicate') duplicates++;
		else if (result.status === 'conflict') rejected++;
	}
	const progress = assembler.progress();
	const result = {
		ok: false,
		images: args.length - 1,
		decoded,
		empty,
		rejected,
		duplicates,
		frames: progress.frames,
		parity: progress.parity,
		received: progress.received,
		needed: progress.needed,
		missing: progress.missing,
	};
	if (!progress.missing.length && assembler.header) {
		try {
			const finished = await assembler.finalize();
			fs.writeFileSync(textFile, finished.text);
			result.ok = true;
			result.session = assembler.header.sessionId;
			result.source_count = assembler.header.sourceCount;
			result.block_count = assembler.header.blockCount;
			result.block_size = assembler.header.blockSize;
			result.compressed_size = assembler.header.compressedSize;
			result.total_crc = assembler.header.totalCrc;
			result.text_length = finished.data.length;
			result.text_crc32 = LogQR.crc32(finished.data);
			result.text_sha256 = crypto.createHash('sha256').update(finished.data).digest('hex');
			result.text_file = textFile;
		} catch (error) {
			result.error = error.message;
		}
	} else if (!decoded) {
		result.error = firstError || 'no QR symbol found';
	} else {
		result.error = 'incomplete';
	}
	process.stdout.write(JSON.stringify(result) + '\n');
	if (!result.ok) process.exit(1);
}

main().catch((error) => {
	console.error(error.stack || error.message);
	process.exit(2);
});
