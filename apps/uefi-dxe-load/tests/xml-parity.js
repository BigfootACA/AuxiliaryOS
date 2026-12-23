// XML UEFI DXE selftest. Run with the production native bridge in the merge gate.

function check(condition, message) {
  if (!condition) throw new Error(message);
}

function testPath(path) {
  check(path.indexOf('/efi/') === 0 && path.indexOf('/../') < 0, 'EFI path policy');
}

testPath('/efi/BOOT/BOOTAA64.EFI');
