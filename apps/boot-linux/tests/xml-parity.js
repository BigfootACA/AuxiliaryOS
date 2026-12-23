// XML boot-linux selftest. Run with the production native bridge in the merge gate.

function check(condition, message) {
  if (!condition) throw new Error(message);
}

function testConfig(config) {
  check(config.kernel.length > 0, 'kernel is required');
  if (config.use_initrd) check(config.initrd.length > 0, 'ramdisk is required');
  if (config.use_dtb) check(config.dtb.length > 0, 'device tree is required');
  check(typeof config.commandline === 'string', 'command line is text');
}

testConfig({ kernel: '/boot/Image', initrd: '/boot/initrd', dtb: '',
  commandline: 'console=ttyAMA0', use_initrd: true, use_dtb: false });
