// XML mount-manager contract checks for the package test harness.
// service: android-data

/* The data is locked, so the PIN is asked as soon as the window is up. */
const pinShown = () => ui.visible(find('pin_page'));
const pinError = () => ui.text(find('pin_error'));
const enter = async pin => {
  for (const digit of pin) click('pin_' + digit);
  await turn();
  check(ui.text(find('pin_dots')) === '*'.repeat(pin.length), 'the PIN is shown as dots only');
  click('pin_submit');
  await turn();
};
await turn();
check(pinOpen && pinShown(), 'locked Android data asks for the PIN');

/* No screen lock: only the empty PIN opens it. */
await enter('1');
check(pinShown() && pinError() !== '' && native('mnt.ce_state') === 0,
  'a PIN is refused when there is no screen lock');
await enter('');
check(!pinOpen && !pinShown() && native('mnt.ce_state') !== 0, 'the empty PIN unlocks without a screen lock');
check(!ui.visible(unlockButton), 'unlocked data offers no unlock');

/* A screen lock with a PIN. */
sys.call('test.lock', '2580');
check(updateUnlock(), 'locked data offers to unlock');
click('unlock_btn');
await turn();
check(pinShown() && pinError() === '', 'the PIN is asked again');
await enter('');
check(pinShown() && pinError() !== '' && native('mnt.ce_state') === 0, 'the empty PIN does not open a screen lock');
await enter('2581');
check(pinShown() && pinError() !== '' && ui.text(find('pin_dots')) === '' && native('mnt.ce_state') === 0,
  'a wrong PIN is refused and wiped');
await enter('2580');
check(!pinShown() && native('mnt.ce_state') !== 0, 'the right PIN unlocks');
check(ui.text(status) === T('Android data unlocked (read-only)'), 'the page says so');

const mounts = native('mnt.list', true);
check(Array.isArray(mounts), 'mount listing is an array');
const filesystems = native('mnt.filesystems');
check(Array.isArray(filesystems), 'filesystem choices come from the system');
let rejected = false;
try { native('mnt.validate', '', '/mnt/test', 'ext4'); }
catch (error) { rejected = true; }
check(rejected, 'invalid mount requests are rejected before the broker');
