// SPDX-License-Identifier: LGPL-3.0-or-later

const refused = (run) => { try { run(); } catch (e) { return true; } return false; };

click('btn_extract');
await turn();
check(!loaded && sys.call('ui.text', summaryLbl) === tr('Open or create a boot image first'),
  'there is nothing to extract yet');
check(refused(() => sys.call('aboot.extract', { path: '' })), 'the library has no image either');
check(refused(() => sys.call('aboot.create', {})), 'an image needs its fields');

sys.call('ui.text', imgPath, '/tmp/abootimg-selftest-absent');
click('btn_open');
await turn();
const info = sys.call('aboot.open', '/tmp/abootimg-selftest-absent');
check(!loaded && info.error !== '' && sys.call('ui.text', summaryLbl) === info.error,
  'a missing image says why');

click('btn_new');
await turn();
check(sys.call('ui.text', summaryLbl) === tr('No boot image loaded'), 'New starts over');
