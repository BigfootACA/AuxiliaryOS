// SPDX-License-Identifier: LGPL-3.0-or-later
// What the window's hidden and close handlers do to the pages; no services run here.

const s = globalThis.settings;
await turn();
check(s.view === 'home', 'the home page opens first');

for (const page of ['pin', 'wifi_password', 'bluetooth']) {
  s.open(page);
  await turn();
  check(s.view === page, page + ' opens');
  s.hidden();
  await turn();
  check(s.view !== page, 'hiding leaves the ' + page + ' page');
  s.open(page);
  await turn();
  check(s.close() === true, 'closing ' + page + ' with no pairing to end is not held up');
  s.back();
  await turn();
}

/* Two devices ask for a code at once: each gets its turn, and a draft stays with its own. */
const get = s.get;
const asks = (address, handle) => ({ Adapter: '/test', Address: address, Handle: handle,
  Connection: 1, Prompt: 'UserPasskeyRequest' });
let devices = [asks('AA', 1), asks('BB', 2)];
s.get = () => ({ available: true, status: '', state: { Adapters: [], Devices: devices } });
s.open('bluetooth');
await turn();
const asked = () => sys.call('ui.text', s.el('passkey_submit'));
check(asked().indexOf('AA') >= 0, 'the first device that asked is answered first');
devices = [asks('CC', 3), asks('AA', 1), asks('BB', 2)];
s.render();
check(asked().indexOf('AA') >= 0, 'another request does not take the field over');
devices = [asks('BB', 2), asks('CC', 3)];
s.render();
check(asked().indexOf('BB') >= 0, 'the next device follows once the first is answered');
devices = [];
s.render();
check(!sys.call('ui.visible', s.el('passkey_box')), 'nobody asks any more');
s.get = get;
s.back();
await turn();

s.open('display');
await turn();
s.hidden();
await turn();
check(s.view === 'display', 'hiding keeps a page without a secret');
