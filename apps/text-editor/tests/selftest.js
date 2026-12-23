// SPDX-License-Identifier: LGPL-3.0-or-later

check(sys.call('txted.state').editing && dialog === null, 'it starts in the document');
check(!ui.enabled(ui.find('btn_undo')), 'there is nothing to undo');
check(sys.call('txted.close'), 'an unchanged document closes');

/* The file to open is the test's own: saving a new document writes it, empty. */
var name = 'text-editor-selftest-' + Math.random().toString(36).slice(2) + '.txt';
var path = '/tmp/' + name;
sys.call('txted.open', path);
sys.call('txted.action', 'save');
check(sys.call('txted.state').status === 'Saved document', 'the file is written');
sys.call('txted.action', 'new');
check(sys.call('txted.state').name !== name, 'a new document leaves it');
await turn();
click('btn_find');
await turn();
check(dialog !== null && !sys.call('txted.state').editing, 'Find asks for the text');
openArgs([path]);
check(pending === path, 'a file waits for the prompt');
sys.call('txted.control', 'cancel', '');
await turn();
check(dialog === null && pending === null, 'the answered prompt lets the file in');
var opened = sys.call('txted.state');
/* "New document" here would mean that no file was read. */
check(opened.editing && !opened.error && !opened.modified && opened.name === name &&
  opened.status === 'Opened document', 'the file is read back and unchanged');
