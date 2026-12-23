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
  if (dialogOpen) return;
  const config = collect();
  const error = validate(config);
  if (error) {
    sys.call('ui.text', statusLbl, error);
    sys.call('ui.snackbar', error, 2200);
    return;
  }
  ui.dialog({ title: t('Boot Linux'),
    text: t('Boot ') + config.kernel + t('? The machine will restart.'),
    actions: [{ id: 'cancel', label: t('Cancel'), kind: 'cancel' },
      { id: 'boot', label: t('Boot'), kind: 'filled' }] }, function (reply) {
    dialogOpen = false;
    if (!reply || reply.id !== 'boot') return;
    sys.call('ui.text', statusLbl, t('Loading the kernel...'));
    try {
      sys.call('bootlnx.boot', config.kernel, config.initrd, config.dtb,
        config.commandline, config.use_initrd, config.use_dtb);
      sys.call('ui.text', statusLbl, t('Boot request accepted'));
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
app.on('hidden', function () { dialogOpen = false; });
app.on('close', function () { return true; });
