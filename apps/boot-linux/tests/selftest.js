// SPDX-License-Identifier: LGPL-3.0-or-later
// Against the real bootmgrd: nothing here has a kernel to boot.
// service: bootmgrd

const refused = (run) => { try { run(); } catch (e) { return true; } return false; };

check(refused(() => sys.call('bootlnx.boot', '', '', '', '', false, false)), 'a boot needs a kernel');
check(sys.call('bootlnx.poll').done === false, 'no boot is under way');

/* As in the C program, the files are looked at when the boot is confirmed. */
sys.call('ui.text', kernelIn, '/tmp/boot-linux-selftest-absent');
check(validate(collect()) === '', 'the fields are all the question needs');
var answer = null;
var ask = ui.dialog;
ui.dialog = function (options, done) { answer = done; };
click('btn_boot');
await turn();
ui.dialog = ask;
check(dialogOpen && answer !== null, 'the boot is asked about');

answer({ id: 'boot' });
check(bootPending, 'bootmgrd takes the request');
if (bootPending) await new Promise(function (next) {
  var say = status;
  status = function (text) { say(text); next(); };
});
check(!bootPending && sys.call('ui.text', statusLbl) === 'No such file or directory',
  'the missing kernel is refused');
