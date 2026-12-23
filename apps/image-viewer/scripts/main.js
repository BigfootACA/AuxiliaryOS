// SPDX-License-Identifier: LGPL-3.0-or-later
// Decoding and animation run in the shared native image service.

const root = sys.call('ui.find', 'root');
const pathInput = sys.call('ui.find', 'path_input');
const infoLbl = sys.call('ui.find', 'info_lbl');
const frameworkApp = typeof app !== 'undefined' ? app : null;
let state = sys.call('imgv.snapshot');

function translate(message) {
  try {
    if (typeof tr === 'function') return tr(message);
  } catch (e) {}
  try { return sys.call('tr', message); } catch (e) { return message; }
}
function show(next) {
  if (!next) return;
  state = next;
  if (next.path) sys.call('ui.text', pathInput, next.path);
  if (!next.width) {
    sys.call('ui.text', infoLbl, translate('No image'));
    return;
  }
  const frame = Number(next.frame_count || 1) > 1 ?
    ' | ' + translate('Frame') + ' ' + (Number(next.frame) + 1) + '/' + next.frame_count : '';
  sys.call('ui.text', infoLbl,
    next.width + '×' + next.height + frame + ' | ' +
    translate('Zoom') + ' ' + next.zoom + '% | ' + next.rotation + '°');
}
function call(name, args) {
  try { show(sys.call.apply(null, [name].concat(args || []))); return true; }
  catch (e) {
    sys.call('ui.text', infoLbl, translate('Cannot decode image') + ': ' + translate('Invalid or unreadable file'));
    return false;
  }
}
function openPath(path) {
  if (!path) { sys.call('ui.snackbar', translate('Enter an image path first'), 1800); return; }
  call('imgv.open', [path]);
}
sys.call('ui.on', 'on_load', function () { openPath(String(sys.call('ui.text', pathInput) || '').trim()); });
sys.call('ui.on', 'on_nav', function (event) { call('imgv.navigate', [Number(event && event.user_data || 0)]); });
sys.call('ui.on', 'on_zoom', function (event) {
  const delta = Number(event && event.user_data || 0);
  call('imgv.transform', [Math.max(1, Math.min(3200, Number(state.zoom || 100) + delta)), Number(state.rotation || 0)]);
});
sys.call('ui.on', 'on_rotate', function () {
  call('imgv.transform', [Number(state.zoom || 100), (Number(state.rotation || 0) + 90) % 360]);
});
sys.call('ui.on', 'on_fit', function () {
  call('imgv.transform', [100, 0]);
  call('imgv.pan', [0, 0]);
});
sys.call('ui.on', 'on_pan', function (event) {
  const values = String(event && event.user_data || '0,0').split(',');
  call('imgv.pan', [Number(state.pan_x || 0) + Number(values[0] || 0), Number(state.pan_y || 0) + Number(values[1] || 0)]);
});

function args() {
  try {
    if (frameworkApp && typeof frameworkApp.args === 'function') return frameworkApp.args();
    return sys.call('app.args');
  } catch (e) { return []; }
}
function acceptArgs(values) {
  if (!Array.isArray(values) || !values.length) return;
  const paths = values.filter(function (value) { return typeof value === 'string' && value; });
  if (!paths.length) return;
  try {
    show(sys.call('imgv.set_files', paths));
  } catch (e) {
    openPath(paths[0]);
  }
}
acceptArgs(args());
try {
  if (frameworkApp && typeof frameworkApp.on === 'function') frameworkApp.on('newargs', acceptArgs);
  if (frameworkApp && typeof frameworkApp.on === 'function') {
    frameworkApp.on('hidden', function () { try { sys.call('imgv.pause'); } catch (e) {} });
    frameworkApp.on('visible', function () { try { sys.call('imgv.resume'); } catch (e) {} });
  }
} catch (e) {}
try { sys.call('ui.keys', root, function (event) {
  if (!event || event.value === 0) return;
  const key = event.code;
  if (key === 37) call('imgv.navigate', [-1]);
  else if (key === 39) call('imgv.navigate', [1]);
  else if (key === 187 || key === 107) call('imgv.transform', [Number(state.zoom || 100) + 25, Number(state.rotation || 0)]);
  else if (key === 189 || key === 109) call('imgv.transform', [Number(state.zoom || 100) - 25, Number(state.rotation || 0)]);
  else if (key === 82) call('imgv.transform', [Number(state.zoom || 100), (Number(state.rotation || 0) + 90) % 360]);
}); } catch (e) {}

for (const name of ['btn_load', 'btn_previous', 'btn_next', 'btn_fit', 'btn_zout', 'btn_zin', 'btn_rot']) {
  try { sys.call('ui.a11y', sys.call('ui.find', name), { label: translate(name), role: 'button' }); } catch (e) {}
}
show(state);
