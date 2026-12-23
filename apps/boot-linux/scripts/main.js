// SPDX-License-Identifier: LGPL-3.0-or-later
// Boot Linux — XML + JS + libaux-boot-linux.so

const kernelIn = sys.call('ui.find', 'kernel_in');
const initrdIn = sys.call('ui.find', 'initrd_in');
const dtbIn = sys.call('ui.find', 'dtb_in');
const cmdlineIn = sys.call('ui.find', 'cmdline_in');
const useInitrd = sys.call('ui.find', 'use_initrd');
const useDtb = sys.call('ui.find', 'use_dtb');
const statusLbl = sys.call('ui.find', 'status_lbl');
let dialogOpen = false;
let bootPending = false;
ui.a11y(kernelIn, { label: tr('Kernel image'), role: 'textbox', state: 'enabled' });
ui.a11y(initrdIn, { label: tr('Ramdisk'), role: 'textbox', state: 'enabled' });
ui.a11y(dtbIn, { label: tr('Device tree blob'), role: 'textbox', state: 'enabled' });
ui.a11y(cmdlineIn, { label: tr('Kernel command line'), role: 'textbox', state: 'enabled' });

sys.call('ui.text', kernelIn, '/boot/Image');
sys.call('ui.text', initrdIn, '/boot/ramdisk');

function status(text) {
  sys.call('ui.text', statusLbl, text);
}

function errorText(error) {
  return error && error.message ? String(error.message) : String(error);
}

function collect() {
  return {
    kernel: sys.call('ui.text', kernelIn) || '',
    initrd: sys.call('ui.text', initrdIn) || '',
    dtb: sys.call('ui.text', dtbIn) || '',
    commandline: sys.call('ui.text', cmdlineIn) || '',
    use_initrd: !!sys.call('ui.checked', useInitrd),
    use_dtb: !!sys.call('ui.checked', useDtb)
  };
}

function validate(config) {
  try { return sys.call('bootlnx.validate', config); }
  catch (e) { return errorText(e); }
}

function requestBoot() {
  if (dialogOpen || bootPending) return;
  const captured = collect();
  const error = validate(captured);
  if (error) {
    status(error);
    return;
  }
  const note = captured.use_dtb ?
    tr('The device tree %s replaces the running tree.').replace('%s', function () { return captured.dtb; }) :
    tr('The running device tree is used.');
  dialogOpen = true;
  ui.dialog({ title: tr('Boot Linux'),
    text: tr('Boot %s? The machine will restart.').replace('%s', function () { return captured.kernel; }) +
      '\n' + note,
    actions: [{ id: 'cancel', label: tr('Cancel'), kind: 'cancel' },
      { id: 'boot', label: tr('Boot'), kind: 'filled' }] }, function (reply) {
    dialogOpen = false;
    if (!reply || reply.id !== 'boot') return;
    status(tr('Loading the kernel...'));
    try {
      sys.call('bootlnx.boot', captured.kernel, captured.initrd, captured.dtb,
        captured.commandline, captured.use_initrd, captured.use_dtb);
      bootPending = true;
    } catch (e) {
      status(errorText(e));
    }
  });
}

const subs = [];
subs.push(sys.call('ui.on', 'on_boot', requestBoot));
subs.push(sys.call('ui.on', 'bootlnx.bus_ready', function () {
  let state;
  try { state = sys.call('bootlnx.poll'); }
  catch (e) { status(errorText(e)); return; }
  if (!state || !state.done) return;
  bootPending = false;
  if (state.error) status(state.error);
}));
app.on('close', function () { return true; });
