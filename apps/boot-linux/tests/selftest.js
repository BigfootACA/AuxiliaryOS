// SPDX-License-Identifier: LGPL-3.0-or-later
// Nothing here has a kernel to boot: what is refused before bootmgrd.

const refused = (run) => { try { run(); } catch (e) { return true; } return false; };

check(refused(() => sys.call('bootlnx.boot', '', '', '', '', false, false)), 'a boot needs a kernel');
check(sys.call('bootlnx.poll').done === false, 'no boot is under way');

sys.call('ui.text', kernelIn, '/tmp/boot-linux-selftest-absent');
const message = validate(collect());
check(message !== '', 'a missing kernel has a message');
click('btn_boot');
await turn();
check(!dialogOpen && !bootPending, 'a missing kernel is not asked about');
check(sys.call('ui.text', statusLbl) === message, 'the message of the C program is shown');
