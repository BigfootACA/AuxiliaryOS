// SPDX-License-Identifier: LGPL-3.0-or-later
// Android Boot Image — XML + JS + libaux-abootimg.so

const t = (value) => typeof tr === 'function' ? tr(value) : value;
const imgPath = sys.call('ui.find', 'img_path');
const nameIn = sys.call('ui.find', 'name_in');
const cmdlineIn = sys.call('ui.find', 'cmdline_in');
const versionIn = sys.call('ui.find', 'version_in');
const pageIn = sys.call('ui.find', 'page_in');
const summaryLbl = sys.call('ui.find', 'summary_lbl');
const sectionNames = ['kernel', 'initrd', 'second', 'dtbo', 'dtb'];
const inputFields = sectionNames.map((name) => sys.call('ui.find', name + '_in'));
const outputFields = sectionNames.map((name) => sys.call('ui.find', 'out_' + name));
let loaded = false;

try {
  sys.call('ui.a11y', imgPath, { label: t('Android boot image'), role: 'textbox', state: 'enabled' });
  sys.call('ui.a11y', nameIn, { label: t('Name'), role: 'textbox', state: 'enabled' });
  sys.call('ui.a11y', cmdlineIn, { label: t('Command line'), role: 'textbox', state: 'enabled' });
} catch (e) {}

function text(handle) { return sys.call('ui.text', handle) || ''; }
function set(handle, value) { sys.call('ui.text', handle, value || ''); }

function reset() {
  loaded = false;
  set(nameIn, 'auxiliary');
  set(cmdlineIn, 'console=ttyAMA0');
  sys.call('ui.value', versionIn, 0);
  sys.call('ui.value', pageIn, 0);
  sectionNames.forEach((name, index) => { set(inputFields[index], index < 2 ? (index ? '/boot/initrd' : '/boot/Image') : ''); set(outputFields[index], ''); });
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
    loaded = false;
    set(summaryLbl, t('Cannot open boot image: ') + path);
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
  } catch (e) { set(summaryLbl, t('Cannot create boot image: ') + path); }
}

function extractImage() {
  const path = text(imgPath);
  if (!loaded || !path) { set(summaryLbl, t('Open or create a boot image first')); return; }
  const fields = { path: path };
  sectionNames.forEach((name, index) => { fields[name] = text(outputFields[index]); });
  try {
    sys.call('aboot.extract', fields);
    set(summaryLbl, t('Sections extracted'));
  } catch (e) { set(summaryLbl, t('Cannot extract boot image sections')); }
}

const subs = [];
subs.push(sys.call('ui.on', 'on_open', openImage));
subs.push(sys.call('ui.on', 'on_new', reset));
subs.push(sys.call('ui.on', 'on_create', createImage));
subs.push(sys.call('ui.on', 'on_extract', extractImage));
reset();
