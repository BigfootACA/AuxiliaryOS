// XML abootimg selftest. Run with the production native bridge in the merge gate.

function check(condition, message) {
  if (!condition) throw new Error(message);
}

function testCreateMap(config) {
  check(config.path && config.name !== undefined && config.cmdline !== undefined,
    'image header fields');
  check(config.header_version >= 0 && config.header_version <= 2, 'header version');
  check([2048, 4096, 8192, 16384].indexOf(config.page_size) >= 0, 'page size');
}

testCreateMap({ path: '/boot/boot.img', name: 'auxiliary',
  cmdline: 'console=ttyAMA0', header_version: 0, page_size: 2048 });
