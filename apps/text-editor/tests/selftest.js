// SPDX-License-Identifier: LGPL-3.0-or-later

check(sys.call('txted.state').editing && dialog === null, 'it starts in the document');
check(!ui.enabled(ui.find('btn_undo')), 'there is nothing to undo');
check(sys.call('txted.close'), 'an unchanged document closes');

/* Below a directory nothing else makes: the file is a new one. */
var path = '/tmp/text-editor-selftest-' + Math.random().toString(36).slice(2) + '/new.txt';
click('btn_find');
await turn();
check(dialog !== null && !sys.call('txted.state').editing, 'Find asks for the text');
openArgs([path]);
check(pending === path, 'a file waits for the prompt');
sys.call('txted.control', 'cancel', '');
await turn();
check(dialog === null && pending === null, 'the answered prompt lets the file in');
var opened = sys.call('txted.state');
check(opened.editing && !opened.error && !opened.modified && opened.name === 'new.txt',
  'the new file is open and unchanged');
