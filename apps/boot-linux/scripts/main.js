// SPDX-License-Identifier: LGPL-3.0-or-later
// Boot Linux — XML + JS + CSS + libaux-boot-linux.so

const kernelIn = sys.call('ui.find', 'kernel_in');
const initrdIn = sys.call('ui.find', 'initrd_in');
const dtbIn = sys.call('ui.find', 'dtb_in');
const cmdlineIn = sys.call('ui.find', 'cmdline_in');
const statusLbl = sys.call('ui.find', 'status_lbl');

const subs = [];
subs.push(sys.call('ui.on', 'on_boot', function () {
  const k = sys.call('ui.text', kernelIn) || '';
  const i = sys.call('ui.text', initrdIn) || '';
  const d = sys.call('ui.text', dtbIn) || '';
  const c = sys.call('ui.text', cmdlineIn) || '';
  if (!k) {
    sys.call('ui.snackbar', 'Kernel image path is required', 1800);
    return;
  }
  sys.call('ui.text', statusLbl, 'Submitting boot request for ' + k + '...');
  try {
    sys.call('bootlnx.boot', k, i, d, c);
    sys.call('ui.text', statusLbl, 'Boot request accepted');
  } catch (e) {
    sys.call('ui.text', statusLbl, 'Boot failed: check kernel path and bootmgrd');
    sys.call('ui.snackbar', 'Linux boot failed', 2000);
  }
}));
