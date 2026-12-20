// SPDX-License-Identifier: LGPL-3.0-or-later
// Android Boot Image — XML + JS + CSS + libaux-abootimg.so

const imgPath = sys.call('ui.find', 'img_path');
const outDir = sys.call('ui.find', 'out_dir');
const summaryLbl = sys.call('ui.find', 'summary_lbl');

sys.call('ui.text', outDir, '/tmp/aboot-out');

const subs = [];
subs.push(sys.call('ui.on', 'on_inspect', function () {
  const p = sys.call('ui.text', imgPath) || '';
  if (!p) { sys.call('ui.snackbar', 'Enter boot image path first', 1800); return; }
  try {
    const info = sys.call('aboot.inspect', p);
    sys.call('ui.text', summaryLbl, info);
    sys.call('ui.snackbar', 'Image loaded', 1400);
  } catch (e) {
    sys.call('ui.text', summaryLbl, 'Failed to inspect: ' + p);
    sys.call('ui.snackbar', 'Invalid or unreadable boot image', 2000);
  }
}));
subs.push(sys.call('ui.on', 'on_unpack', function () {
  const p = sys.call('ui.text', imgPath) || '';
  const d = sys.call('ui.text', outDir) || '/tmp/aboot-out';
  if (!p) { sys.call('ui.snackbar', 'Enter boot image path first', 1800); return; }
  try {
    sys.call('aboot.unpack', p, d);
    sys.call('ui.snackbar', 'Extracted to ' + d, 2000);
  } catch (e) {
    sys.call('ui.snackbar', 'Unpack failed', 2000);
  }
}));
