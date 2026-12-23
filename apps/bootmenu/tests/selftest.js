// SPDX-License-Identifier: LGPL-3.0-or-later
// Against the real bootmgrd: what it lists, and what it refuses.
// service: bootmgrd

const refused = (run) => { try { run(); } catch (e) { return true; } return false; };

const view = sys.call('bootm.list', '', '', 'selftest-next');
check(view.next_id === 'selftest-next' && Array.isArray(view.entries) &&
  view.entries.every((item) => typeof item.id === 'string' && typeof item.title === 'string'),
  'the published entries are listed');
check(!refused(() => sys.call('bootm.rescan')), 'anyone may ask for a scan');
check(refused(() => sys.call('bootm.next', 'selftest-absent')), 'an unknown entry is not set next');
check(refused(() => sys.call('bootm.boot', '')), 'a boot needs an entry');

/* A row bootmgrd does not have: nothing can start, and its answer comes back. */
entries = [{ id: 'selftest-absent', parent: '', title: 'Selftest', detail: '', badge: '',
  action: 1, bad: false, published: '' }];
folder = '';
selectedId = 'selftest-absent';
nextConsumed = true;
bootSelected();
check(booting !== null, 'bootmgrd takes the request');
if (booting) await new Promise(function (next) {
  var say = status;
  status = function (text) { say(text); if (!booting) next(); };
});
check(sys.call('ui.text', statusLbl) ===
  format('Cannot start %s: %s', 'Selftest', 'No such file or directory'), 'the refusal is shown');
check(booting === null && badEntries['selftest-absent'] !== undefined,
  'the entry that did not start is marked');
