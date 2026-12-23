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

s.open('display');
await turn();
s.hidden();
await turn();
check(s.view === 'display', 'hiding keeps a page without a secret');
