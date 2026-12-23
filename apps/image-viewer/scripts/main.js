// SPDX-License-Identifier: LGPL-3.0-or-later
// The UI of the C viewer runs inside <aux_image_view>; this only passes the
// app life cycle to it.

function openArgs(args) {
  if (!Array.isArray(args)) return;
  sys.call('imgv.args', args.filter(function (value) {
    return typeof value === 'string' && value.length < 4096 && value.indexOf('\0') < 0;
  }));
}

sys.call('ui.on', 'on_viewer_quit', function () { ui.close(); });
app.on('newargs', openArgs);
openArgs(app.args());
