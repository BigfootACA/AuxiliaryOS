// SPDX-License-Identifier: LGPL-3.0-or-later

check(sys.call('txted.state').editing && dialog === null, 'it starts in the document');
check(!ui.enabled(ui.find('btn_undo')), 'there is nothing to undo');
check(sys.call('txted.close'), 'an unchanged document closes');

click('btn_find');
await turn();
check(dialog !== null && !sys.call('txted.state').editing, 'Find asks for the text');
openArgs(['/tmp/absent.txt']);
check(pending === '/tmp/absent.txt', 'a file waits for the prompt');
sys.call('txted.control', 'cancel', '');
await turn();
check(dialog === null && pending === null, 'the answered prompt lets the file in');
check(sys.call('txted.state').name === 'absent.txt', 'a new file has its name');
