// SPDX-License-Identifier: LGPL-3.0-or-later

check(!sys.call('imgv.state').loaded && dialog === null, 'it starts without an image');
check(!ui.enabled(ui.find('btn_zoom_in')), 'there is nothing to zoom');

click('btn_empty_open');
await turn();
check(dialog !== null, 'Open asks for a path');
check(sys.call('imgv.open', '/nonexistent.png') !== '', 'a missing file says why');
sys.call('imgv.action', 'cancel');
await turn();
check(dialog === null, 'the prompt goes with the model');

click('btn_fit');
await turn();
check(!fitted, 'the actual size is chosen');
click('btn_fit');
await turn();
check(fitted, 'fit is chosen again');

openArgs(['--rotate', '45']);
await turn();
check(sys.call('imgv.state').error, 'a bad option is reported');
