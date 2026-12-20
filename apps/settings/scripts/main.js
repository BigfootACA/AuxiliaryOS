// SPDX-License-Identifier: LGPL-3.0-or-later
// Settings — XML + JS + CSS + libaux-settings.so

const fpsSwitch = sys.call('ui.find', 'fps_switch');
const blLbl = sys.call('ui.find', 'bl_lbl');
const blSlider = sys.call('ui.find', 'bl_slider');
const netLbl = sys.call('ui.find', 'net_lbl');
const aboutLbl = sys.call('ui.find', 'about_lbl');

function refresh() {
  let info;
  try {
    info = sys.call('settings.info');
  } catch (e) {
    sys.call('ui.text', aboutLbl, 'Unable to read system info');
    return;
  }
  sys.call('ui.checked', fpsSwitch, !!info.fps_meter);
  const pct = typeof info.brightness_pct === 'number' ? info.brightness_pct : 80;
  sys.call('ui.value', blSlider, pct);
  sys.call('ui.text', blLbl, 'Brightness: ' + pct + '%');
  sys.call('ui.text', netLbl, info.network || 'No active interfaces');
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

const subs = [];
subs.push(sys.call('ui.on', 'on_theme', function (ev) {
  const mode = ev && ev.user_data ? ev.user_data : 'dark';
  try {
    sys.call('settings.set_theme', mode);
    sys.call('ui.snackbar', 'Switched to ' + mode + ' theme', 1500);
  } catch (e) {
    sys.call('ui.snackbar', 'Theme update failed', 1800);
  }
}));
subs.push(sys.call('ui.on', 'on_nav', function (ev) {
  const mode = ev && ev.user_data ? ev.user_data : 'buttons';
  try {
    sys.call('settings.set_nav', mode);
    refresh();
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
    refresh();
    sys.call('ui.snackbar', 'DPI set to ' + dpi, 1500);
  } catch (e) {
    sys.call('ui.snackbar', 'DPI update failed', 1800);
  }
}));
subs.push(sys.call('ui.on', 'on_fps', function () {
  const on = !!sys.call('ui.checked', fpsSwitch);
  try {
    sys.call('settings.set_fps_meter', on);
    sys.call('ui.snackbar', on ? 'FPS meter enabled' : 'FPS meter disabled', 1400);
  } catch (e) {}
}));
subs.push(sys.call('ui.on', 'on_brightness', function () {
  const v = sys.call('ui.value', blSlider);
  sys.call('ui.text', blLbl, 'Brightness: ' + v + '%');
  try { sys.call('settings.set_brightness', v); } catch (e) {}
}));
subs.push(sys.call('ui.on', 'on_refresh', function () {
  refresh();
  sys.call('ui.snackbar', 'Settings refreshed', 1400);
}));

refresh();
