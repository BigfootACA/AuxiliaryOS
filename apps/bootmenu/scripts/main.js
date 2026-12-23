// SPDX-License-Identifier: LGPL-3.0-or-later
// Boot Manager — XML + JS + libaux-bootmenu.so

const t = (value) => typeof tr === 'function' ? tr(value) : value;
const statusLbl = sys.call('ui.find', 'status_lbl');
const entryList = sys.call('ui.find', 'entry_list');
const itemPanel = sys.call('ui.find', 'item_panel');
const itemList = sys.call('ui.find', 'item_list');
const defaultIn = sys.call('ui.find', 'default_in');
const orderIn = sys.call('ui.find', 'order_in');
const hiddenIn = sys.call('ui.find', 'hidden_in');
const timeoutIn = sys.call('ui.find', 'timeout_in');

let entries = [];
let items = [];
let selectedId = '';
let selectedItem = null;
let folder = '';
let startup = false;
let timeout = -1;
let countdown = null;
let entryView = null;
let itemView = null;

try {
  sys.call('ui.a11y', entryList, { label: t('Boot entries'), role: 'list', state: 'enabled' });
  sys.call('ui.a11y', itemList, { label: t('Boot items'), role: 'list', state: 'enabled' });
  sys.call('ui.a11y', statusLbl, { label: t('Boot status'), role: 'status', state: 'enabled' });
} catch (e) {}

function parseArgs() {
  const raw = (typeof app !== 'undefined' && app.args) ? app.args() : [];
  const values = Array.isArray(raw) ? raw : [];
  const result = { order: '', hidden: '', defaultId: 'auxiliaryos', timeout: -1 };
  for (let i = 0; i < values.length; i++) {
    const arg = String(values[i]);
    if (arg === '--startup') startup = true;
    else if (arg === '--order') result.order = String(values[++i] || '');
    else if (arg === '--hidden') result.hidden = String(values[++i] || '');
    else if (arg === '--default') result.defaultId = String(values[++i] || 'auxiliaryos');
    else if (arg === '--timeout') result.timeout = Number(values[++i]);
    else if (arg.indexOf('--order=') === 0) result.order = arg.slice(8);
    else if (arg.indexOf('--hidden=') === 0) result.hidden = arg.slice(9);
    else if (arg.indexOf('--default=') === 0) result.defaultId = arg.slice(10);
    else if (arg.indexOf('--timeout=') === 0) result.timeout = Number(arg.slice(10));
  }
  timeout = Number.isFinite(result.timeout) ? result.timeout : -1;
  sys.call('ui.text', defaultIn, result.defaultId);
  sys.call('ui.text', orderIn, result.order);
  sys.call('ui.text', hiddenIn, result.hidden);
  sys.call('ui.text', timeoutIn, '' + timeout);
  return result;
}

let policy = parseArgs();
startup = startup || policy.timeout >= 0;

function csv(value) {
  return String(value || '').split(',').map((part) => part.trim()).filter((part) => part);
}

function policyEntries(source) {
  const hidden = csv(sys.call('ui.text', hiddenIn));
  const order = csv(sys.call('ui.text', orderIn));
  let result = source.filter((item) => hidden.indexOf(item.id) < 0);
  const ordered = [];
  order.forEach((id) => {
    const found = result.find((item) => item.id === id);
    if (found) ordered.push(found);
  });
  result.forEach((item) => { if (ordered.indexOf(item) < 0) ordered.push(item); });
  return ordered;
}

function visibleEntries() {
  const source = policyEntries(entries);
  return source.filter((item) => (item.parent || '') === folder);
}

function entryLabel(item) {
  const prefix = item.bad ? '!' : (item.id === selectedId ? '* ' : '');
  return prefix + (item.title || item.name || item.id);
}

function bindEntryList() {
  const rows = visibleEntries();
  if (!entryView) {
    entryView = sys.call('ui.vlist', entryList, {
      count: rows.length,
      bind: function (row) {
        const index = row && row.index !== undefined ? row.index : row;
        const item = rows[index] || {};
        return {
          label: entryLabel(item),
          detail: item.detail || item.backend || '',
          icon: item.icon || '',
          enabled: !item.bad,
          selected: item.id === selectedId,
          indent: item.parent ? 1 : 0
        };
      },
      activate: function (event) {
        const item = rows[event.index];
        if (item) selectEntry(item);
      },
      select: function (event) {
        const item = rows[event.index];
        if (item) selectEntry(item);
      }
    });
  } else {
    sys.call('ui.vlist.setCount', entryView, rows.length);
    sys.call('ui.vlist.refresh', entryView);
  }
}

function selectEntry(item) {
  selectedId = item.id || '';
  if (item.action === 2) {
    folder = selectedId;
    cancelCountdown();
    bindEntryList();
    sys.call('ui.text', statusLbl, t('Opened ') + selectedId);
    return;
  }
  sys.call('ui.text', statusLbl, (item.title || item.id) + (item.detail ? ' — ' + item.detail : ''));
  cancelCountdown();
  bindEntryList();
}

function refreshEntries() {
  let reply;
  try {
    reply = sys.call('bootm.list');
    entries = reply && Array.isArray(reply.entries) ? reply.entries.slice() :
      (Array.isArray(reply) ? reply.slice() : []);
  } catch (e) {
    entries = [];
    sys.call('ui.text', statusLbl, t('Cannot read boot entries'));
  }
  if (startup && !entries.some((item) => item.id === 'auxiliaryos')) {
    entries.unshift({ id: 'auxiliaryos', title: t('Continue to the desktop'),
      detail: t('Continue to the desktop'), action: 0, backend: 'builtin' });
  }
  if (!entries.some((item) => item.id === selectedId)) selectedId = policy.defaultId;
  bindEntryList();
  const count = visibleEntries().length;
  sys.call('ui.text', statusLbl, t('Boot entries: ') + count);
  armCountdown();
}

function cancelCountdown() {
  if (countdown !== null) {
    try { sys.call('timer.cancel', countdown); } catch (e) {}
  }
  countdown = null;
}

function armCountdown() {
  cancelCountdown();
  if (!startup || timeout < 0 || !selectedId || !entries.length) return;
  let remaining = timeout;
  const tick = function () {
    if (remaining <= 0) { countdown = null; bootSelected(true); return; }
    sys.call('ui.text', statusLbl, t('Booting ') + selectedId + ' in ' + remaining + '…');
    remaining--;
    countdown = sys.call('timer.after', 1000, tick);
  };
  countdown = sys.call('timer.after', 0, tick);
}

function bootSelected(automatic) {
  const item = entries.find((candidate) => candidate.id === selectedId);
  if (!item) {
    sys.call('ui.text', statusLbl, t('Select a boot entry first'));
    return;
  }
  cancelCountdown();
  if (item.action === 2) { selectEntry(item); return; }
  if (item.action === 0 || item.id === 'auxiliaryos') {
    try { sys.call('bootm.continue'); }
    catch (e) { sys.call('ui.text', statusLbl, t('Cannot continue to the desktop')); }
    return;
  }
  try {
    if (policy.nextId && policy.nextId === item.id) sys.call('bootm.next', item.id);
    sys.call('bootm.boot', item.id);
    sys.call('ui.text', statusLbl, t('Starting ') + (item.title || item.id) + (automatic ? '…' : ''));
  } catch (e) {
    sys.call('ui.text', statusLbl, t('Cannot start ') + (item.title || item.id));
  }
}

function emptyLinux() {
  const region = () => ({ base: '0000000000000000', size: '0000000000000000' });
  return { abootimg: '', kernel: '', initrd: {}, dtbo: {}, dtb: '', cmdline: '',
    framebuffer: region(), memory: region(), use_efi: false, skip_dtb: false,
    skip_dtbo: false, skip_initrd: false, skip_efi_memory_map: false,
    skip_kernel_fdt_memory: false, skip_kernel_fdt_cmdline: false,
    match_kernel_fdt_model: false, ignore_dtbo_error: false,
    update_framebuffer: false, load_custom_addresses: false,
    load_address: region(), kernel_address: region(), initrd_address: region(),
    dtb_address: region() };
}

function emptyItem() {
  return { id: '', name: '', description: '', icon: '', parent: '', enabled: true,
    shown: true, persist: false, mode: 0, extra: {} };
}

function itemRows() {
  return items.map((item) => ({ label: item.name || item.id,
    detail: item.id + ' · mode ' + item.mode + (item.enabled ? '' : ' · disabled'),
    icon: item.icon || '', enabled: true, selected: selectedItem && selectedItem.id === item.id }));
}

function bindItemList() {
  const rows = itemRows();
  if (!itemView) {
    itemView = sys.call('ui.vlist', itemList, {
      count: rows.length,
      bind: function (row) { return rows[row && row.index !== undefined ? row.index : row] || {}; },
      activate: function (event) { selectedItem = items[event.index] || null; bindItemList(); },
      select: function (event) { selectedItem = items[event.index] || null; bindItemList(); }
    });
  } else {
    sys.call('ui.vlist.setCount', itemView, rows.length);
    sys.call('ui.vlist.refresh', itemView);
  }
}

function refreshItems() {
  let reply;
  try { reply = sys.call('bootm.items') || {}; }
  catch (e) { reply = {}; sys.call('ui.text', statusLbl, t('Cannot load boot items')); }
  items = Object.keys(reply).map((key) => reply[key]).filter((item) => item && item.id);
  selectedItem = selectedItem && items.find((item) => item.id === selectedItem.id) || items[0] || null;
  bindItemList();
}

function itemFields(item) {
  const extra = item.extra || {};
  const fields = [
    { name: 'id', label: t('ID'), value: item.id || '', validate: (v) => v ? '' : t('ID is required') },
    { name: 'name', label: t('Name'), value: item.name || '', validate: (v) => v ? '' : t('Name is required') },
    { name: 'description', label: t('Description'), value: item.description || '' },
    { name: 'icon', label: t('Icon'), value: item.icon || '' },
    { name: 'parent', label: t('Parent folder'), value: item.parent || '' },
    { name: 'mode', label: t('Mode'), value: '' + (item.mode || 0), options: [
      { value: '0', label: t('Folder') }, { value: '1', label: t('EFI') },
      { value: '2', label: t('Linux') }, { value: '3', label: t('UEFI option') }
    ] },
    { name: 'enabled', label: t('Enabled'), value: !!item.enabled, kind: 'switch' },
    { name: 'shown', label: t('Show'), value: !!item.shown, kind: 'switch' },
    { name: 'persist', label: t('Persist'), value: !!item.persist, kind: 'switch' }
  ];
  if ((item.mode || 0) === 1) {
    fields.push({ name: 'efi_path', label: t('EFI path'), value: extra.efi_path || '' });
    fields.push({ name: 'efi_fv_guid', label: t('Firmware volume GUID'), value: extra.efi_fv_guid || '' });
    fields.push({ name: 'options', label: t('EFI options'), value: extra.options || '' });
    fields.push({ name: 'options_widechar', label: t('Wide-character EFI options'), value: !!extra.options_widechar, kind: 'switch' });
  } else if ((item.mode || 0) === 2) {
    const linux = Object.assign(emptyLinux(), extra);
    ['abootimg', 'kernel', 'dtb', 'cmdline', 'initrd', 'dtbo'].forEach((name) => {
      fields.push({ name: 'linux_' + name, label: t(name), value: typeof linux[name] === 'string' ? linux[name] : Object.keys(linux[name] || {}).map((key) => linux[name][key]).join('\n') });
    });
    ['use_efi', 'skip_dtb', 'skip_dtbo', 'skip_initrd', 'skip_efi_memory_map',
      'skip_kernel_fdt_memory', 'skip_kernel_fdt_cmdline', 'match_kernel_fdt_model',
      'ignore_dtbo_error', 'update_framebuffer', 'load_custom_addresses'].forEach((name) => {
      fields.push({ name: 'linux_' + name, label: t(name), value: !!linux[name], kind: 'switch' });
    });
  } else if ((item.mode || 0) === 3) {
    fields.push({ name: 'option', label: t('UEFI option (four hex digits)'), value: ('0000' + Number(extra.option || 0).toString(16)).slice(-4) });
  }
  return fields;
}

function mapPaths(value) {
  const result = {};
  String(value || '').split('\n').filter((part) => part).forEach((part, index) => { result['' + index] = part; });
  return result;
}

function itemFromValues(values, original) {
  const item = { id: values.id || '', name: values.name || '', description: values.description || '',
    icon: values.icon || '', parent: values.parent || '', mode: Number(values.mode || 0),
    enabled: !!values.enabled, shown: !!values.shown, persist: !!values.persist, extra: {} };
  if (item.mode === 1) item.extra = { efi_path: values.efi_path || '', efi_fv_guid: values.efi_fv_guid || '',
    options: values.options || '', options_widechar: !!values.options_widechar };
  else if (item.mode === 2) {
    item.extra = emptyLinux();
    ['abootimg', 'kernel', 'dtb', 'cmdline'].forEach((name) => { item.extra[name] = values['linux_' + name] || ''; });
    item.extra.initrd = mapPaths(values.linux_initrd);
    item.extra.dtbo = mapPaths(values.linux_dtbo);
    ['use_efi', 'skip_dtb', 'skip_dtbo', 'skip_initrd', 'skip_efi_memory_map',
      'skip_kernel_fdt_memory', 'skip_kernel_fdt_cmdline', 'match_kernel_fdt_model',
      'ignore_dtbo_error', 'update_framebuffer', 'load_custom_addresses'].forEach((name) => {
      item.extra[name] = !!values['linux_' + name];
    });
  } else if (item.mode === 3) item.extra = { option: parseInt(values.option || '0', 16) || 0 };
  return item;
}

function openEditor(original) {
  const editing = !!original;
  const base = original || emptyItem();
  sys.call('ui.dialog', { title: editing ? t('Edit boot item') : t('Add boot item'),
    text: t('All fields are validated by bootmgrd before saving.'), fields: itemFields(base),
    actions: [{ id: 'cancel', label: t('Cancel'), kind: 'text' }, { id: 'save', label: t('Save'), kind: 'filled' }] },
  function (reply) {
    if (!reply || reply.response !== 'save') return;
    const item = itemFromValues(reply.values || {}, base);
    try {
      sys.call('bootm.update_items', editing ? original : null, item);
      sys.call('bootm.rescan');
      refreshItems();
      sys.call('ui.text', statusLbl, t('Boot item saved'));
    } catch (e) { sys.call('ui.text', statusLbl, t('Cannot save boot item')); }
  });
}

function applyPolicy() {
  policy = parseArgs();
  policy.defaultId = sys.call('ui.text', defaultIn) || 'auxiliaryos';
  policy.nextId = policy.nextId || '';
  timeout = Number(sys.call('ui.text', timeoutIn));
  if (!Number.isFinite(timeout)) timeout = -1;
  refreshEntries();
  sys.call('ui.text', statusLbl, t('Policy applied for this activity'));
}

function manage() {
  sys.call('ui.visible', itemPanel, true);
  refreshItems();
}

const subs = [];
subs.push(sys.call('ui.on', 'on_boot', function () { bootSelected(false); }));
subs.push(sys.call('ui.on', 'on_continue', function () { selectedId = 'auxiliaryos'; bootSelected(false); }));
subs.push(sys.call('ui.on', 'on_rescan', function () { try { sys.call('bootm.rescan'); } catch (e) {} refreshEntries(); }));
subs.push(sys.call('ui.on', 'on_apply_policy', applyPolicy));
subs.push(sys.call('ui.on', 'on_manage', manage));
subs.push(sys.call('ui.on', 'on_close_items', function () { sys.call('ui.visible', itemPanel, false); }));
subs.push(sys.call('ui.on', 'on_add_item', function () { openEditor(null); }));
subs.push(sys.call('ui.on', 'on_edit_item', function () { if (selectedItem) openEditor(selectedItem); }));
subs.push(sys.call('ui.on', 'on_delete_item', function () {
  if (!selectedItem) return;
  sys.call('ui.dialog', { title: t('Delete boot item'), text: t('Delete ') + selectedItem.id + '?',
    actions: [{ id: 'cancel', label: t('Cancel'), kind: 'text' }, { id: 'delete', label: t('Delete'), kind: 'filled' }] },
  function (reply) {
    if (!reply || reply.response !== 'delete') return;
    try { sys.call('bootm.update_items', selectedItem, null); sys.call('bootm.rescan'); refreshItems(); }
    catch (e) { sys.call('ui.text', statusLbl, t('Cannot delete boot item')); }
  });
}));

if (typeof app !== 'undefined' && app.on) app.on('newargs', function () { policy = parseArgs(); refreshEntries(); });

sys.call('ui.visible', itemPanel, false);
refreshEntries();
