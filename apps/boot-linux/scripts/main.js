// SPDX-License-Identifier: LGPL-3.0-or-later
// Boot Linux — XML + JS + libaux-boot-linux.so

const t = (value) => typeof tr === 'function' ? tr(value) : value;
const kernelIn = sys.call('ui.find', 'kernel_in');
const initrdIn = sys.call('ui.find', 'initrd_in');
const dtbIn = sys.call('ui.find', 'dtb_in');
const cmdlineIn = sys.call('ui.find', 'cmdline_in');
const useInitrd = sys.call('ui.find', 'use_initrd');
const useDtb = sys.call('ui.find', 'use_dtb');
const statusLbl = sys.call('ui.find', 'status_lbl');
const confirmBtn = sys.call('ui.find', 'btn_confirm');
const cancelBtn = sys.call('ui.find', 'btn_cancel');

let pending = false;

try {
  sys.call('ui.a11y', kernelIn, { label: t('Kernel image'), role: 'textbox', state: 'enabled' });
  sys.call('ui.a11y', initrdIn, { label: t('Ramdisk'), role: 'textbox', state: 'enabled' });
  sys.call('ui.a11y', dtbIn, { label: t('Device tree blob'), role: 'textbox', state: 'enabled' });
  sys.call('ui.a11y', cmdlineIn, { label: t('Kernel command line'), role: 'textbox', state: 'enabled' });
} catch (e) {}

sys.call('ui.text', kernelIn, '/boot/Image');
sys.call('ui.text', initrdIn, '/boot/initrd');
sys.call('ui.text', cmdlineIn, 'console=ttyAMA0');
sys.call('ui.visible', confirmBtn, false);
sys.call('ui.visible', cancelBtn, false);

function setPending(value) {
  pending = value;
  sys.call('ui.visible', confirmBtn, value);
  sys.call('ui.visible', cancelBtn, value);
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
  try { sys.call('bootlnx.validate', config); } catch (e) { return t('Invalid Linux boot configuration'); }
  return '';
}

function requestBoot() {
  const config = collect();
  const error = validate(config);
  if (error) {
    setPending(false);
  sys.call('ui.text', statusLbl, error);
    sys.call('ui.snackbar', error, 2200);
    return;
  }
  setPending(true);
  sys.call('ui.text', statusLbl,
    t('Boot ') + config.kernel + t('? The machine will restart. Press Confirm boot.'));
}

const subs = [];
subs.push(sys.call('ui.on', 'on_options', function () {
  if (pending) setPending(false);
}));
subs.push(sys.call('ui.on', 'on_boot', requestBoot));
subs.push(sys.call('ui.on', 'on_cancel', function () {
  setPending(false);
  sys.call('ui.text', statusLbl, t('Boot canceled'));
}));
subs.push(sys.call('ui.on', 'on_confirm', function () {
  if (!pending) return;
  const config = collect();
  const error = validate(config);
  if (error) {
    setPending(false);
    sys.call('ui.text', statusLbl, error);
    return;
  }
  setPending(false);
  sys.call('ui.text', statusLbl, t('Loading the kernel...'));
  try {
    sys.call('bootlnx.boot', config.kernel, config.initrd, config.dtb,
      config.commandline, config.use_initrd, config.use_dtb);
    sys.call('ui.text', statusLbl, t('Boot request accepted'));
  } catch (e) {
    sys.call('ui.text', statusLbl, t('Boot failed: ') + config.kernel);
    sys.call('ui.snackbar', t('Linux boot failed'), 2200);
  }
}));
