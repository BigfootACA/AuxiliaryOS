// UI layer only. The decoder/reassembler (reader.js) drives it through window.ui and listens for
// the events below; it must not touch the DOM itself.
//
// reader -> ui:
//   ui.setSession(id | null)
//   ui.setProgress({ received, total, needed, fps, missing: [indices], recovered: [indices] })
//   ui.setStatus(text)
//   ui.setTorchAvailable(bool)
//   ui.complete({ text, meta: [[label, value], ...] })   // reassembly verified, shows "查看日誌"
//   ui.snackbar(text)
// ui -> reader (CustomEvent on window):
//   "ui:pause" {detail:{paused}}, "ui:reset", "ui:torch" {detail:{on}}, "ui:save" {detail:{text}}, "ui:share" {detail:{text}}
(function () {
	'use strict';
	const $ = (id) => document.getElementById(id);
	const state = { total: 0, text: '', meta: [], filter: 'all', query: '' };
	const emit = (name, detail) => window.dispatchEvent(new CustomEvent(name, { detail }));

	let snackTimer = 0;
	function snackbar(text) {
		const el = $('snackbar');
		el.textContent = text;
		el.classList.add('show');
		clearTimeout(snackTimer);
		snackTimer = setTimeout(() => el.classList.remove('show'), 2500);
	}

	function setSession(id) {
		$('session-chip').hidden = !id;
		$('session-id').textContent = id || '—';
		$('scan').classList.toggle('locked', !!id);
	}

	function buildMap(total) {
		const map = $('block-map');
		map.textContent = '';
		const frag = document.createDocumentFragment();
		for (let i = 0; i < total; i++) frag.appendChild(document.createElement('i'));
		map.appendChild(frag);
		state.total = total;
	}

	function setProgress(p) {
		const total = p.total || 0;
		if (total !== state.total) buildMap(total);
		const need = p.needed || total;
		const pct = need ? Math.min(100, Math.floor((p.received / need) * 100)) : 0;
		$('ring').style.setProperty('--p', pct);
		$('percent').textContent = pct + '%';
		$('blocks').textContent = `${p.received} / ${need}`;
		$('fps').textContent = (p.fps || 0).toFixed(1);
		const missing = new Set(p.missing || []);
		const recovered = new Set(p.recovered || []);
		$('missing-count').textContent = missing.size;
		const cells = $('block-map').children;
		for (let i = 0; i < cells.length; i++)
			cells[i].className = missing.has(i) ? '' : recovered.has(i) ? 'recovered' : 'ok';
		if (p.received) $('hint').hidden = true;
	}

	function setStatus(text) { $('status-text').textContent = text; }

	function setTorchAvailable(ok) { $('btn-torch').hidden = !ok; }

	function complete(result) {
		state.text = result.text || '';
		state.meta = result.meta || [];
		setStatus('接收完成，CRC 校驗通過');
		$('btn-open').disabled = false;
		renderMeta();
		renderLog();
		showResult(true);
	}

	function renderMeta() {
		const el = $('meta');
		el.textContent = '';
		el.hidden = !state.meta.length;
		for (const [k, v] of state.meta) {
			const dt = document.createElement('dt');
			const dd = document.createElement('dd');
			dt.textContent = k;
			dd.textContent = v;
			el.append(dt, dd);
		}
	}

	const levelOf = (line) => /\b(ERROR|FAIL|panic|Oops)\b/i.test(line) ? 'error' : /\bWARN/i.test(line) ? 'warn' : '';

	function renderLog() {
		const lines = state.text.split('\n');
		let nErr = 0, nWarn = 0, hits = 0;
		const q = state.query.toLowerCase();
		const frag = document.createDocumentFragment();
		for (const line of lines) {
			const lvl = levelOf(line);
			if (lvl === 'error') nErr++;
			if (lvl === 'warn') nWarn++;
			if (state.filter === 'error' && lvl !== 'error') continue;
			if (state.filter === 'warn' && lvl !== 'warn') continue;
			if (q && !line.toLowerCase().includes(q)) continue;
			const span = document.createElement('span');
			if (lvl) span.className = 'l-' + lvl;
			if (q) {
				let i = 0, lower = line.toLowerCase(), at;
				while ((at = lower.indexOf(q, i)) >= 0) {
					span.append(line.slice(i, at));
					const m = document.createElement('mark');
					m.textContent = line.slice(at, at + q.length);
					span.append(m);
					i = at + q.length;
					hits++;
				}
				span.append(line.slice(i));
			} else {
				span.textContent = line;
			}
			frag.append(span, '\n');
		}
		const log = $('log');
		log.textContent = '';
		log.appendChild(frag);
		$('n-error').textContent = nErr;
		$('n-warn').textContent = nWarn;
		$('match-count').textContent = q ? `${hits} 筆` : '';
		$('meta').hidden = state.filter !== 'state' && state.filter !== 'all' || !state.meta.length;
		$('log').hidden = state.filter === 'state';
	}

	function showResult(on) {
		$('scan').hidden = on;
		$('result').hidden = !on;
	}

	$('btn-pause').addEventListener('click', (e) => {
		const paused = e.currentTarget.getAttribute('aria-pressed') !== 'true';
		e.currentTarget.setAttribute('aria-pressed', String(paused));
		e.currentTarget.setAttribute('aria-label', paused ? '繼續' : '暫停');
		setStatus(paused ? '已暫停' : '掃描中…');
		emit('ui:pause', { paused });
	});
	$('btn-torch').addEventListener('click', (e) => {
		const on = e.currentTarget.getAttribute('aria-pressed') !== 'true';
		e.currentTarget.setAttribute('aria-pressed', String(on));
		emit('ui:torch', { on });
	});
	$('btn-reset').addEventListener('click', () => {
		setSession(null);
		buildMap(0);
		setProgress({ received: 0, total: 0 });
		$('btn-open').disabled = true;
		$('hint').hidden = false;
		setStatus('等待第一個區塊…');
		emit('ui:reset');
	});
	$('btn-open').addEventListener('click', () => showResult(true));
	$('btn-back').addEventListener('click', () => showResult(false));
	$('btn-copy').addEventListener('click', async () => {
		try { await navigator.clipboard.writeText(state.text); snackbar('已複製'); }
		catch { snackbar('無法複製'); }
	});
	$('btn-save').addEventListener('click', () => emit('ui:save', { text: state.text }));
	$('btn-share').addEventListener('click', () => emit('ui:share', { text: state.text }));
	$('search').addEventListener('input', (e) => { state.query = e.target.value; renderLog(); });
	document.querySelectorAll('.chip.filter').forEach((chip) => chip.addEventListener('click', () => {
		document.querySelectorAll('.chip.filter').forEach((c) => c.classList.toggle('selected', c === chip));
		state.filter = chip.dataset.filter;
		renderLog();
	}));

	window.ui = { setSession, setProgress, setStatus, setTorchAvailable, complete, snackbar };
})();
