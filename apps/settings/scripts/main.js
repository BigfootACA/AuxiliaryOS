// SPDX-License-Identifier: LGPL-3.0-or-later
// Settings — XML + JS + CSS + libaux-settings.so

const fpsSwitch = sys.call('ui.find', 'fps_switch');
const blLbl = sys.call('ui.find', 'bl_lbl');
const blSlider = sys.call('ui.find', 'bl_slider');
const netLbl = sys.call('ui.find', 'net_lbl');
const aboutLbl = sys.call('ui.find', 'about_lbl');

let lastInfo = null;
let lastBlText = '';
let blTimer = null;
let pendingBrightness = -1;

function renderAbout(info) {
  if (!info) return;
  const pkgs = typeof info.packages === 'number' && info.packages >= 0
    ? ('' + info.packages)
    : 'N/A';
  sys.call(
    'ui.text',
    aboutLbl,
    'OS: ' + (info.sysname || 'AuxiliaryOS') + ' ' + (info.release || '') +
      '\nArch: ' + (info.machine || '') +
      '\nHost: ' + (info.nodename || '') +
      '\nTheme: ' + (info.theme || 'dark') + ' | Nav: ' + (info.nav_mode || 'buttons') +
      '\nDisplay DPI: ' + (info.dpi || 320) + ' | Apps: ' + pkgs +
      '\nMemory: ' + (info.mem_mib || 0) + ' MiB | Uptime: ' + (info.uptime_s || 0) + 's'
  );
}

function refresh() {
  let info;
  try {
    info = sys.call('settings.info');
  } catch (e) {
    sys.call('ui.text', aboutLbl, 'Unable to read system info');
    return;
  }
  lastInfo = info;
  sys.call('ui.checked', fpsSwitch, !!info.fps_meter);
  const pct = typeof info.brightness_pct === 'number' ? info.brightness_pct : 80;
  sys.call('ui.value', blSlider, pct);
  lastBlText = 'Brightness: ' + pct + '%';
  sys.call('ui.text', blLbl, lastBlText);
  sys.call('ui.text', netLbl, info.network || 'No active interfaces');
  renderAbout(info);
}

function flushBrightness() {
  blTimer = null;
  if (pendingBrightness < 0) return;
  const v = pendingBrightness;
  pendingBrightness = -1;
  try { sys.call('settings.set_brightness', v); } catch (e) {}
}

const subs = [];
subs.push(sys.call('ui.on', 'on_theme', function (ev) {
  const mode = ev && ev.user_data ? ev.user_data : 'dark';
  try {
    sys.call('settings.set_theme', mode);
    if (lastInfo) {
      lastInfo.theme = mode;
      renderAbout(lastInfo);
    }
    sys.call('ui.snackbar', 'Switched to ' + mode + ' theme', 1500);
  } catch (e) {
    sys.call('ui.snackbar', 'Theme update failed', 1800);
  }
}));
subs.push(sys.call('ui.on', 'on_nav', function (ev) {
  const mode = ev && ev.user_data ? ev.user_data : 'buttons';
  try {
    sys.call('settings.set_nav', mode);
    if (lastInfo) {
      lastInfo.nav_mode = mode;
      renderAbout(lastInfo);
    }
    sys.call('ui.snackbar', 'Navigation: ' + mode, 1500);
  } catch (e) {
    sys.call('ui.snackbar', 'Navigation update failed', 1800);
  }
}));
subs.push(sys.call('ui.on', 'on_dpi', function (ev) {
  const dpi = parseInt(ev && ev.user_data ? ev.user_data : '320', 10);
  if (isNaN(dpi)) return;
  try {
    sys.call('settings.set_dpi', dpi);
    if (lastInfo) {
      lastInfo.dpi = dpi;
      renderAbout(lastInfo);
    }
    sys.call('ui.snackbar', 'DPI set to ' + dpi, 1500);
  } catch (e) {
    sys.call('ui.snackbar', 'DPI update failed', 1800);
  }
}));
subs.push(sys.call('ui.on', 'on_fps', function () {
  const on = !!sys.call('ui.checked', fpsSwitch);
  try {
    sys.call('settings.set_fps_meter', on);
  } catch (e) {}
}));
subs.push(sys.call('ui.on', 'on_brightness', function () {
  const v = sys.call('ui.value', blSlider);
  const txt = 'Brightness: ' + v + '%';
  if (txt !== lastBlText) {
    lastBlText = txt;
    sys.call('ui.text', blLbl, txt);
  }
  pendingBrightness = v;
  if (!blTimer) {
    try {
      blTimer = sys.call('timer.after', 180, flushBrightness);
    } catch (e) {
      flushBrightness();
    }
  }
}));
subs.push(sys.call('ui.on', 'on_refresh', function () {
  refresh();
  sys.call('ui.snackbar', 'Settings refreshed', 1400);
}));

refresh();
