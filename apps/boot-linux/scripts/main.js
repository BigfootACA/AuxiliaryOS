// SPDX-License-Identifier: LGPL-3.0-or-later
// Boot Linux — XML + JS + libaux-boot-linux.so

const t = (value) => tr(value);
const kernelIn = sys.call('ui.find', 'kernel_in');
const initrdIn = sys.call('ui.find', 'initrd_in');
const dtbIn = sys.call('ui.find', 'dtb_in');
const cmdlineIn = sys.call('ui.find', 'cmdline_in');
const useInitrd = sys.call('ui.find', 'use_initrd');
const useDtb = sys.call('ui.find', 'use_dtb');
const statusLbl = sys.call('ui.find', 'status_lbl');
let dialogOpen = false;
let bootPending = false;
ui.a11y(kernelIn, { label: t('Kernel image'), role: 'textbox', state: 'enabled' });
ui.a11y(initrdIn, { label: t('Ramdisk'), role: 'textbox', state: 'enabled' });
ui.a11y(dtbIn, { label: t('Device tree blob'), role: 'textbox', state: 'enabled' });
ui.a11y(cmdlineIn, { label: t('Kernel command line'), role: 'textbox', state: 'enabled' });

sys.call('ui.text', kernelIn, '/boot/Image');
sys.call('ui.text', initrdIn, '/boot/ramdisk');
function errorText(error, fallback) {
  return error && error.message ? String(error.message) : fallback;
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
  if (!config.kernel) return t('Enter a kernel image to boot');
  if (config.use_initrd && !config.initrd) return t('Enter a ramdisk or turn the ramdisk off');
  if (config.use_dtb && !config.dtb) return t('Enter a device tree or turn the device tree off');
  try { sys.call('bootlnx.validate', config); }
  catch (e) { return errorText(e, t('Invalid Linux boot configuration')); }
  return '';
}

function requestBoot() {
  if (dialogOpen || bootPending) return;
  const config = collect();
  const error = validate(config);
  if (error) {
    sys.call('ui.text', statusLbl, error);
    sys.call('ui.snackbar', error, 2200);
    return;
  }
  const captured = {
    kernel: config.kernel, initrd: config.initrd, dtb: config.dtb,
    commandline: config.commandline, use_initrd: config.use_initrd,
    use_dtb: config.use_dtb
  };
  const dtbText = captured.use_dtb ?
    t('The device tree ') + captured.dtb + t(' replaces the running tree.') :
    t('The running device tree will be used.');
  ui.dialog({ title: t('Boot Linux'),
    text: t('Boot ') + captured.kernel + t('? The machine will restart. ') + dtbText,
    actions: [{ id: 'cancel', label: t('Cancel'), kind: 'cancel' },
      { id: 'boot', label: t('Boot'), kind: 'filled' }] }, function (reply) {
    dialogOpen = false;
    if (!reply || reply.id !== 'boot') return;
    sys.call('ui.text', statusLbl, t('Loading the kernel...'));
    try {
      sys.call('bootlnx.boot', captured.kernel, captured.initrd, captured.dtb,
        captured.commandline, captured.use_initrd, captured.use_dtb);
      bootPending = true;
    } catch (e) {
      const reason = errorText(e, t('Linux boot failed'));
      sys.call('ui.text', statusLbl, t('Boot failed: ') + reason);
      sys.call('ui.snackbar', reason, 2200);
    }
  });
  dialogOpen = true;
}

const subs = [];
subs.push(sys.call('ui.on', 'on_boot', requestBoot));
subs.push(sys.call('ui.on', 'bootlnx.bus_ready', function () {
  let state;
  try { state = sys.call('bootlnx.poll'); } catch (e) { return; }
  if (!state || !state.done) return;
  bootPending = false;
  if (state.error) {
    const reason = t('Boot failed: ') + String(state.error);
    sys.call('ui.text', statusLbl, reason);
    sys.call('ui.snackbar', reason, 2200);
  } else {
    sys.call('ui.text', statusLbl, t('Boot request returned'));
  }
}));
app.on('hidden', function () { dialogOpen = false; });
app.on('close', function () { return true; });
