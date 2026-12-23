// SPDX-License-Identifier: LGPL-3.0-or-later
// The UI of the C editor runs inside <aux_text_editor>; this only passes the
// app life cycle to it.

function openArgs(args) {
  if (!Array.isArray(args) || typeof args[0] !== 'string') return;
  if (args[0] && args[0].length < 4096) sys.call('txted.open', args[0]);
}

sys.call('ui.on', 'on_editor_quit', function () { ui.close(); });
app.on('newargs', openArgs);
app.on('close', function () { return sys.call('txted.close'); });
openArgs(app.args());
