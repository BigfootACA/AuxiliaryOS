// SPDX-License-Identifier: LGPL-3.0-or-later
// Without pkgd, the portal and an EFI runtime: what is refused before them.

const refused = (run) => { try { run(); } catch (e) { return true; } return false; };

check(refused(() => sys.call('dxe.choose_poll')), 'there is no choice without a chooser');
check(refused(() => sys.call('dxe.load', { runtime: 1, generation: 0, options: '', token: 1 })),
  'nothing loads without a confirmed file');
check(refused(() => sys.call('dxe.pin', '/efi/selftest-absent.efi')), 'an absent image is not opened');

sys.call('ui.text', efiPath, '/tmp/selftest.efi');
click('btn_load');
await turn();
check(!dialogOpen && sys.call('ui.text', statusLbl) === tr('EFI images must be under /efi'),
  'an image elsewhere is not asked about');
