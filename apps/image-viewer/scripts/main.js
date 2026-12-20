// SPDX-License-Identifier: LGPL-3.0-or-later
// Image Viewer — XML + JS + CSS + libaux-image-viewer.so (<aux_image_view/>)

const pathInput = sys.call('ui.find', 'path_input');
const infoLbl = sys.call('ui.find', 'info_lbl');

let currentPath = '/kifs/share/icons/auxiliaryos/auxiliaryos-logo.svg';
let zoomPct = 100;
let angleDeg = 0;

function openImage(p) {
  try {
    const meta = sys.call('imgv.open', p);
    currentPath = p;
    sys.call('ui.text', pathInput, currentPath);
    sys.call(
      'ui.text',
      infoLbl,
      meta.width + 'x' + meta.height + ' | Zoom ' + zoomPct + '% | ' + angleDeg + ' deg'
    );
  } catch (e) {
    sys.call('ui.text', infoLbl, 'Failed to load: ' + p);
    sys.call('ui.snackbar', 'Cannot decode image', 1800);
  }
}

const subs = [];
subs.push(sys.call('ui.on', 'on_load', function () {
  const p = sys.call('ui.text', pathInput) || currentPath;
  openImage(p);
}));
subs.push(sys.call('ui.on', 'on_zoom', function (ev) {
  const delta = parseInt(ev && ev.user_data ? ev.user_data : '0', 10);
  zoomPct = Math.max(25, Math.min(400, zoomPct + delta));
  try { sys.call('imgv.transform', zoomPct, angleDeg); } catch (e) {}
  sys.call('ui.text', infoLbl, currentPath + ' | Zoom ' + zoomPct + '% | ' + angleDeg + ' deg');
}));
subs.push(sys.call('ui.on', 'on_rotate', function () {
  angleDeg = (angleDeg + 90) % 360;
  try { sys.call('imgv.transform', zoomPct, angleDeg); } catch (e) {}
  sys.call('ui.text', infoLbl, currentPath + ' | Zoom ' + zoomPct + '% | ' + angleDeg + ' deg');
}));

try {
  const handoff = sys.call('imgv.take_open');
  if (handoff) currentPath = handoff;
} catch (e) {}

openImage(currentPath);
