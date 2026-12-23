// SPDX-License-Identifier: LGPL-3.0-or-later
// Android Boot Image — XML + JS + libaux-abootimg.so

const imgPath = sys.call('ui.find', 'img_path');
const nameIn = sys.call('ui.find', 'name_in');
const cmdlineIn = sys.call('ui.find', 'cmdline_in');
const versionIn = sys.call('ui.find', 'version_in');
const pageIn = sys.call('ui.find', 'page_in');
const summaryLbl = sys.call('ui.find', 'summary_lbl');
const sectionNames = ['kernel', 'initrd', 'second', 'dtbo', 'dtb'];
const inputFields = sectionNames.map((name) => sys.call('ui.find', name + '_in'));
const outputFields = sectionNames.map((name) => sys.call('ui.find', 'out_' + name));
const pages = [2048, 4096, 8192, 16384];
let loaded = false;

ui.a11y(imgPath, { label: tr('Android boot image'), role: 'textbox', state: 'enabled' });
ui.a11y(nameIn, { label: tr('Name'), role: 'textbox', state: 'enabled' });
ui.a11y(cmdlineIn, { label: tr('Command line'), role: 'textbox', state: 'enabled' });

function text(handle) { return sys.call('ui.text', handle) || ''; }
function set(handle, value) { sys.call('ui.text', handle, value || ''); }
function status(value) { set(summaryLbl, value); }
function errorText(error) {
  return error && error.message ? String(error.message) : String(error);
}

function newImage() {
  try { sys.call('aboot.reset'); } catch (e) { status(errorText(e)); return; }
  loaded = false;
  set(nameIn, '');
  set(cmdlineIn, 'console=ttyAMA0');
  sys.call('ui.value', versionIn, 0);
  sys.call('ui.value', pageIn, 0);
  status(tr('No boot image loaded'));
}

function openImage() {
  const path = text(imgPath);
  if (!path) { status(tr('Enter a boot image path')); return; }
  let info;
  try { info = sys.call('aboot.open', path); }
  catch (e) { status(errorText(e)); return; }
  if (info.error) { status(info.error); return; }
  loaded = true;
  set(nameIn, info.name);
  set(cmdlineIn, info.cmdline);
  sys.call('ui.value', versionIn, Number(info.header_version));
  sys.call('ui.value', pageIn, Math.max(0, pages.indexOf(Number(info.page_size))));
  status(info.summary + ' · DTBO ' + info.dtbo_size + ' B · DTB ' + info.dtb_size + ' B');
}

function createImage() {
  const path = text(imgPath);
  if (!path) { status(tr('Enter a boot image path')); return; }
  const fields = {
    path: path,
    name: text(nameIn),
    cmdline: text(cmdlineIn),
    header_version: Number(sys.call('ui.value', versionIn)),
    page_size: pages[Number(sys.call('ui.value', pageIn))] || 2048
  };
  sectionNames.forEach((name, index) => { fields[name] = text(inputFields[index]); });
  let info;
  try { info = sys.call('aboot.create', fields); }
  catch (e) { status(errorText(e)); return; }
  if (info.error) { status(tr(info.error)); return; }
  loaded = true;
  status(tr('Wrote %zu bytes to %s').replace('%zu', String(info.bytes))
    .replace('%s', function () { return path; }));
}

function extractImage() {
  if (!loaded) { status(tr('Open or create a boot image first')); return; }
  const fields = { path: text(imgPath) };
  sectionNames.forEach((name, index) => { fields[name] = text(outputFields[index]); });
  try {
    const error = sys.call('aboot.extract', fields);
    status(tr(error || 'Sections extracted'));
  } catch (e) { status(errorText(e)); }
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
app.on('newargs', applyArgs);
app.on('close', function () { return true; });
status(tr('No boot image loaded'));
applyArgs();
