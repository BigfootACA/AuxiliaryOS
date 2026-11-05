// UI layer only. The decoder/reassembler (reader.js) drives it through window.ui and listens for
// the events below; it must not touch the DOM itself.
//
// reader -> ui:
//   ui.setSession(id | null)
//   ui.setProgress({ received, rank, total, needed, fps, missing: [indices], recovered: [indices] })
//   ui.setStatus(key | text, vars)   // key from STRINGS (e.g. 'scanning'), otherwise shown verbatim
//   ui.setTorchAvailable(bool), ui.setFocusAvailable(bool)
//   ui.paused(), ui.scanVisible()
//   ui.complete({ text, meta: [[labelKey | label, value], ...] })   // reassembly verified
//   ui.snackbar(key | text, vars)
//   ui.t(key, vars) -> localized string, ui.lang() -> 'zh-Hans' | 'zh-Hant' | 'en'
// ui -> reader (CustomEvent on window):
//   "ui:pause" {detail:{paused}}, "ui:reset", "ui:torch" {detail:{on}}, "ui:save" {detail:{text}}, "ui:share" {detail:{text}}
//   "ui:lang" {detail:{lang}}, "ui:focus" {detail:{x, y}} (fractions of the viewport), "ui:open", "ui:back"
(function () {
	'use strict';
	const STRINGS = {
		'zh-Hant': {
			app: 'Log QR Reader', scan: '掃描', torch: '手電筒', language: '語言', progress: '接收進度',
			hint: '將相機對準板子螢幕上的 QR 碼', pause: '暫停', resume: '繼續', blockMap: '區塊地圖',
			reset: '重新開始', open: '查看日誌', logTitle: '日誌', back: '返回掃描', copy: '複製', save: '儲存',
			share: '分享', search: '搜尋日誌', filter: '篩選', all: '全部', state: '系統狀態',
			waiting: '等待第一個區塊…', scanning: '掃描中…', paused: '已暫停', done: '接收完成，CRC 校驗通過',
			stats: '{received} / {needed} 區塊 · {fps} 格/秒 · 缺 {missing}', matches: '{n} 筆',
			copied: '已複製', copyFailed: '無法複製', saved: '已儲存', cameraDenied: '無法使用相機，請允許相機權限',
			version: '版本', uptime: '開機時間', memory: '記憶體', notStarted: '未啟動', cmdline: '核心參數', reason: '重開原因',
		},
		'zh-Hans': {
			app: 'Log QR Reader', scan: '扫描', torch: '手电筒', language: '语言', progress: '接收进度',
			hint: '将相机对准板子屏幕上的二维码', pause: '暂停', resume: '继续', blockMap: '区块地图',
			reset: '重新开始', open: '查看日志', logTitle: '日志', back: '返回扫描', copy: '复制', save: '保存',
			share: '分享', search: '搜索日志', filter: '筛选', all: '全部', state: '系统状态',
			waiting: '等待第一个区块…', scanning: '扫描中…', paused: '已暂停', done: '接收完成，CRC 校验通过',
			stats: '{received} / {needed} 区块 · {fps} 帧/秒 · 缺 {missing}', matches: '{n} 处',
			copied: '已复制', copyFailed: '无法复制', saved: '已保存', cameraDenied: '无法使用相机，请允许相机权限',
			version: '版本', uptime: '运行时间', memory: '内存', notStarted: '未启动', cmdline: '内核参数', reason: '重启原因',
		},
		en: {
			app: 'Log QR Reader', scan: 'Scan', torch: 'Flashlight', language: 'Language', progress: 'Receive progress',
			hint: "Point the camera at the QR code on the board's screen", pause: 'Pause', resume: 'Resume', blockMap: 'Block map',
			reset: 'Start over', open: 'View log', logTitle: 'Log', back: 'Back to scan', copy: 'Copy', save: 'Save',
			share: 'Share', search: 'Search log', filter: 'Filter', all: 'All', state: 'System state',
			waiting: 'Waiting for the first block…', scanning: 'Scanning…', paused: 'Paused', done: 'Received, CRC verified',
			stats: '{received} / {needed} blocks · {fps} fps · {missing} missing', matches: '{n} matches',
			copied: 'Copied', copyFailed: 'Could not copy', saved: 'Saved', cameraDenied: 'Camera unavailable - allow camera access',
			version: 'Version', uptime: 'Uptime', memory: 'Memory', notStarted: 'Not started', cmdline: 'Kernel cmdline', reason: 'Reset reason',
		},
	};
	const LANG_KEY = 'log-qr-reader.lang';

	const $ = (id) => document.getElementById(id);
	const state = {
		total: 0, text: '', meta: [], filter: 'all', query: '', lang: 'en', done: false, focus: false, ringTimer: 0,
		status: ['waiting'], progress: { received: 0, total: 0, needed: 0, fps: 0, missing: [] },
	};
	const emit = (name, detail) => window.dispatchEvent(new CustomEvent(name, { detail }));

	function detectLang() {
		const forced = new URLSearchParams(location.search).get('lang');
		if (forced && STRINGS[forced]) return forced;
		let saved = null;
		try { saved = localStorage.getItem(LANG_KEY); } catch { /* storage unavailable */ }
		if (saved && STRINGS[saved]) return saved;
		for (const l of navigator.languages || [navigator.language || 'en']) {
			const s = l.toLowerCase();
			if (s.startsWith('zh')) return /hant|tw|hk|mo/.test(s) ? 'zh-Hant' : 'zh-Hans';
			if (s.startsWith('en')) return 'en';
		}
		return 'en';
	}

	function t(key, vars) {
		const table = STRINGS[state.lang];
		let s = table[key] ?? STRINGS.en[key] ?? key;
		if (vars) s = s.replace(/\{(\w+)\}/g, (m, k) => (k in vars ? vars[k] : m));
		return s;
	}

	function applyStatic() {
		document.documentElement.lang = state.lang;
		document.querySelectorAll('[data-i18n]').forEach((el) => { el.textContent = t(el.dataset.i18n); });
		document.querySelectorAll('[data-i18n-aria]').forEach((el) => el.setAttribute('aria-label', t(el.dataset.i18nAria)));
		document.querySelectorAll('[data-i18n-ph]').forEach((el) => el.setAttribute('placeholder', t(el.dataset.i18nPh)));
		const paused = $('btn-pause').getAttribute('aria-pressed') === 'true';
		$('btn-pause').setAttribute('aria-label', t(paused ? 'resume' : 'pause'));
		document.querySelectorAll('#lang-menu [data-lang]').forEach((b) =>
			b.setAttribute('aria-checked', String(b.dataset.lang === state.lang)));
	}

	function setLang(lang) {
		if (!STRINGS[lang]) return;
		state.lang = lang;
		try { localStorage.setItem(LANG_KEY, lang); } catch { /* storage unavailable */ }
		applyStatic();
		renderStatus();
		renderStats();
		renderMeta();
		renderLog();
		emit('ui:lang', { lang });
	}

	let snackTimer = 0;
	function snackbar(key, vars) {
		const el = $('snackbar');
		el.textContent = t(key, vars);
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

	// Progress is the decoder's rank: the number of independent blocks received out of the
	// sourceCount needed. It grows by at most one per frame and reaches 100% exactly when the
	// log can be reassembled.
	const rankOf = (p) => Math.min(p.needed || 0, p.rank ?? p.received ?? 0);

	function renderStats() {
		const p = state.progress;
		$('stats-line').textContent = t('stats', {
			received: rankOf(p), needed: p.needed || 0, fps: (p.fps || 0).toFixed(1),
			missing: Math.max(0, (p.needed || 0) - rankOf(p)),
		});
	}

	function setProgress(p) {
		state.progress = p;
		const need = p.needed || 0;
		if (need !== state.total) buildMap(need);
		const rank = rankOf(p);
		const pct = need ? Math.min(100, Math.floor((rank / need) * 100)) : 0;
		$('ring').style.setProperty('--p', pct);
		$('percent').textContent = pct + '%';
		renderStats();
		// One cell per needed block: blocks read directly, blocks solved from parity, and further
		// independent parity equations that still wait to be solved.
		const missing = new Set(p.missing || []);
		const recovered = new Set(p.recovered || []);
		const cells = $('block-map').children;
		let pending = Math.max(0, rank - (need - missing.size));
		for (let i = 0; i < cells.length; i++) {
			if (!missing.has(i)) cells[i].className = recovered.has(i) ? 'recovered' : 'ok';
			else if (pending > 0) { cells[i].className = 'pending'; pending--; }
			else cells[i].className = '';
		}
		if (rank) $('hint').hidden = true;
	}

	const isPaused = () => $('btn-pause').getAttribute('aria-pressed') === 'true';

	function renderStatus() {
		// While paused the pause state wins over whatever the reader reports.
		$('status-text').textContent = isPaused() && !state.done ? t('paused') : t(state.status[0], state.status[1]);
	}
	function setStatus(key, vars) { state.status = [key, vars]; renderStatus(); }

	function setTorchAvailable(ok) { $('btn-torch').hidden = !ok; }
	function setFocusAvailable(ok) { state.focus = !!ok; }

	// Completion does not leave the scan view on its own; the user opens the log when ready.
	function complete(result) {
		state.text = result.text || '';
		state.meta = result.meta || [];
		state.done = true;
		setStatus('done');
		$('scan').classList.add('done');
		$('btn-open').disabled = false;
		$('btn-open').focus();
		if (navigator.vibrate) navigator.vibrate(60);
		renderMeta();
		renderLog();
	}

	function renderMeta() {
		const el = $('meta');
		el.textContent = '';
		for (const [k, v] of state.meta) {
			const dt = document.createElement('dt');
			const dd = document.createElement('dd');
			dt.textContent = t(k);
			dd.textContent = v;
			el.append(dt, dd);
		}
		el.hidden = !state.meta.length || !(state.filter === 'all' || state.filter === 'state');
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
				let i = 0, at;
				const lower = line.toLowerCase();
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
		$('match-count').textContent = q ? t('matches', { n: hits }) : '';
		$('meta').hidden = !state.meta.length || !(state.filter === 'all' || state.filter === 'state');
		$('log').hidden = state.filter === 'state';
	}

	function showResult(on) {
		$('scan').hidden = on;
		$('result').hidden = !on;
	}

	function openLangMenu(anchor) {
		const menu = $('lang-menu');
		const r = anchor.getBoundingClientRect();
		menu.hidden = false;
		menu.style.top = r.bottom + 4 + 'px';
		menu.style.left = Math.max(8, Math.min(r.right - menu.offsetWidth, innerWidth - menu.offsetWidth - 8)) + 'px';
		menu.querySelector('[aria-checked="true"]')?.focus();
	}
	function closeLangMenu() { $('lang-menu').hidden = true; }

	document.querySelectorAll('.btn-lang').forEach((b) => b.addEventListener('click', (e) => {
		e.stopPropagation();
		if ($('lang-menu').hidden) openLangMenu(e.currentTarget);
		else closeLangMenu();
	}));
	$('lang-menu').addEventListener('click', (e) => {
		const item = e.target.closest('[data-lang]');
		if (!item) return;
		setLang(item.dataset.lang);
		closeLangMenu();
	});
	document.addEventListener('click', (e) => { if (!e.target.closest('#lang-menu')) closeLangMenu(); });
	document.addEventListener('keydown', (e) => { if (e.key === 'Escape') closeLangMenu(); });

	$('btn-pause').addEventListener('click', (e) => {
		const paused = !isPaused();
		e.currentTarget.setAttribute('aria-pressed', String(paused));
		e.currentTarget.setAttribute('aria-label', t(paused ? 'resume' : 'pause'));
		$('scan').classList.toggle('paused', paused);
		renderStatus();
		emit('ui:pause', { paused });
	});
	// Tap on the preview (not on the controls) to focus there.
	$('scan').addEventListener('click', (e) => {
		if (!state.focus || e.target.closest('button, .sheet, .top-bar, .menu')) return;
		const ring = $('focus-ring');
		ring.hidden = true;
		ring.style.left = e.clientX + 'px';
		ring.style.top = e.clientY + 'px';
		void ring.offsetWidth;
		ring.hidden = false;
		clearTimeout(state.ringTimer);
		state.ringTimer = setTimeout(() => { ring.hidden = true; }, 1500);
		emit('ui:focus', { x: e.clientX / innerWidth, y: e.clientY / innerHeight });
	});
	$('btn-torch').addEventListener('click', (e) => {
		const on = e.currentTarget.getAttribute('aria-pressed') !== 'true';
		e.currentTarget.setAttribute('aria-pressed', String(on));
		emit('ui:torch', { on });
	});
	$('btn-reset').addEventListener('click', () => {
		state.done = false;
		$('scan').classList.remove('done');
		setSession(null);
		buildMap(0);
		setProgress({ received: 0, rank: 0, total: 0, needed: 0 });
		$('btn-open').disabled = true;
		$('hint').hidden = false;
		setStatus('waiting');
		emit('ui:reset');
	});
	$('btn-open').addEventListener('click', () => { showResult(true); emit('ui:open'); });
	$('btn-back').addEventListener('click', () => { showResult(false); emit('ui:back'); });
	$('btn-copy').addEventListener('click', async () => {
		try { await navigator.clipboard.writeText(state.text); snackbar('copied'); }
		catch { snackbar('copyFailed'); }
	});
	$('btn-save').addEventListener('click', () => emit('ui:save', { text: state.text }));
	$('btn-share').addEventListener('click', () => emit('ui:share', { text: state.text }));
	$('search').addEventListener('input', (e) => { state.query = e.target.value; renderLog(); });
	document.querySelectorAll('.chip.filter').forEach((chip) => chip.addEventListener('click', () => {
		document.querySelectorAll('.chip.filter').forEach((c) => c.classList.toggle('selected', c === chip));
		state.filter = chip.dataset.filter;
		renderLog();
	}));

	state.lang = detectLang();
	applyStatic();
	renderStatus();
	renderStats();

	window.ui = {
		setSession, setProgress, setStatus, setTorchAvailable, setFocusAvailable, complete, snackbar, t,
		lang: () => state.lang, setLang, paused: isPaused, scanVisible: () => !$('scan').hidden,
	};
})();
