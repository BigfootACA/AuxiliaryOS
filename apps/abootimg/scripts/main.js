// SPDX-License-Identifier: LGPL-3.0-or-later
// Android Boot Image — XML + JS + libaux-abootimg.so

const t = (value) => tr(value);
const imgPath = sys.call('ui.find', 'img_path');
const nameIn = sys.call('ui.find', 'name_in');
const cmdlineIn = sys.call('ui.find', 'cmdline_in');
const versionIn = sys.call('ui.find', 'version_in');
const pageIn = sys.call('ui.find', 'page_in');
const summaryLbl = sys.call('ui.find', 'summary_lbl');
const sectionNames = ['kernel', 'initrd', 'second', 'dtbo', 'dtb'];
const inputFields = sectionNames.map((name) => sys.call('ui.find', name + '_in'));
const outputFields = sectionNames.map((name) => sys.call('ui.find', 'out_' + name));
const modernDir = sys.call('ui.find', 'modern_dir');
let loaded = false;
let dialogOpen = false;

ui.a11y(imgPath, { label: t('Android boot image'), role: 'textbox', state: 'enabled' });
ui.a11y(nameIn, { label: t('Name'), role: 'textbox', state: 'enabled' });
ui.a11y(cmdlineIn, { label: t('Command line'), role: 'textbox', state: 'enabled' });

function text(handle) { return sys.call('ui.text', handle) || ''; }
function set(handle, value) { sys.call('ui.text', handle, value || ''); }
function errorText(error, fallback) {
  return error && error.message ? String(error.message) : fallback;
}

function reset() {
  loaded = false;
  set(nameIn, 'auxiliary');
  set(cmdlineIn, 'console=ttyAMA0');
  sys.call('ui.value', versionIn, 0);
  sys.call('ui.value', pageIn, 0);
  outputFields.forEach((field) => set(field, ''));
  set(summaryLbl, t('No boot image loaded'));
}

function newImage() {
  try { sys.call('aboot.reset'); } catch (e) {}
  loaded = false;
  set(nameIn, '');
  set(cmdlineIn, 'console=ttyAMA0');
  sys.call('ui.value', versionIn, 0);
  sys.call('ui.value', pageIn, 0);
  set(summaryLbl, t('No boot image loaded'));
}

function openImage() {
  const path = text(imgPath);
  if (!path) { set(summaryLbl, t('Enter a boot image path')); return; }
  try {
    const info = sys.call('aboot.open', path);
    loaded = true;
    set(nameIn, info.name);
    set(cmdlineIn, info.cmdline);
    sys.call('ui.value', versionIn, Number(info.header_version));
    const pages = [2048, 4096, 8192, 16384];
    sys.call('ui.value', pageIn, Math.max(0, pages.indexOf(Number(info.page_size))));
    set(summaryLbl, info.summary + ' · DTBO ' + info.dtbo_size + ' B · DTB ' + info.dtb_size + ' B');
  } catch (e) {
    set(summaryLbl, t('Cannot open boot image: ') + errorText(e, path));
  }
}

function createImage() {
  const path = text(imgPath);
  const fields = {
    path: path,
    name: text(nameIn),
    cmdline: text(cmdlineIn),
    header_version: Number(sys.call('ui.value', versionIn)),
    page_size: [2048, 4096, 8192, 16384][Number(sys.call('ui.value', pageIn))] || 2048
  };
  sectionNames.forEach((name, index) => { fields[name] = text(inputFields[index]); });
  if (!path) { set(summaryLbl, t('Enter a boot image path')); return; }
  try {
    const summary = sys.call('aboot.create', fields);
    loaded = true;
    set(summaryLbl, t('Created ') + path + ' · ' + summary);
  } catch (e) { set(summaryLbl, t('Cannot create boot image: ') + errorText(e, path)); }
}

function extractImage() {
  const path = text(imgPath);
  if (!loaded) { set(summaryLbl, t('Open or create a boot image first')); return; }
  const fields = { path: path };
  sectionNames.forEach((name, index) => { fields[name] = text(outputFields[index]); });
  try {
    sys.call('aboot.extract', fields);
    set(summaryLbl, t('Sections extracted'));
  } catch (e) { set(summaryLbl, t('Cannot extract boot image sections: ') + errorText(e, '')); }
}

function modernPaths() {
  const path = text(imgPath);
  const dir = text(modernDir);
  if (!path || !dir || path.indexOf('/') !== 0 || dir.indexOf('/') !== 0 ||
      path.indexOf('/../') >= 0 || dir.indexOf('/../') >= 0)
    return null;
  return { path: path, dir: dir };
}

function modernUnpack() {
  const paths = modernPaths();
  if (!paths) { set(summaryLbl, t('Enter absolute image and directory paths')); return; }
  try {
    sys.call('aboot.modern_unpack', paths.path, paths.dir);
    set(summaryLbl, t('Modern sections unpacked'));
  } catch (e) {
    set(summaryLbl, t('Cannot unpack modern image: ') + errorText(e, ''));
  }
}

function modernRepack() {
  if (dialogOpen) return;
  const paths = modernPaths();
  if (!paths) { set(summaryLbl, t('Enter absolute image and directory paths')); return; }
  dialogOpen = true;
  ui.dialog({ title: t('Repack modern image'),
    text: t('Replace the boot image with these sections?'),
    actions: [{ id: 'cancel', label: t('Cancel'), kind: 'cancel' },
      { id: 'repack', label: t('Repack'), kind: 'danger' }] }, function (reply) {
    dialogOpen = false;
    if (!reply || reply.id !== 'repack') return;
    try {
      sys.call('aboot.modern_repack', paths.dir, paths.path);
      set(summaryLbl, t('Modern image repacked'));
    } catch (e) {
      set(summaryLbl, t('Cannot repack modern image: ') + errorText(e, ''));
    }
  });
}

function applyArgs() {
  const args = app.args();
  const values = Array.isArray(args) ? args : [];
  const path = values.find((value) => typeof value === 'string' &&
    value.indexOf('/') === 0 && value.indexOf('/../') < 0);
  if (path) { set(imgPath, path); openImage(); }
}

const subs = [];
subs.push(sys.call('ui.on', 'on_open', openImage));
subs.push(sys.call('ui.on', 'on_new', newImage));
subs.push(sys.call('ui.on', 'on_create', createImage));
subs.push(sys.call('ui.on', 'on_extract', extractImage));
subs.push(sys.call('ui.on', 'on_modern_unpack', modernUnpack));
subs.push(sys.call('ui.on', 'on_modern_repack', modernRepack));
app.on('newargs', applyArgs);
app.on('hidden', function () { dialogOpen = false; });
app.on('close', function () { return true; });
reset();
applyArgs();
