// SPDX-License-Identifier: LGPL-3.0-or-later
// The complete drawing, gesture, keyboard, IME and accessibility surface is
// shared with user/image-viewer/ui.c through <aux_image_view>.

function startupArgs() {
  return app.args();
}
function acceptArgs(values) {
  if (!Array.isArray(values)) return;
  const paths = values.filter(function (value) { return typeof value === 'string' && value; });
  if (!paths.length) return;
  try { sys.call('imgv.set_files', paths); } catch (e) {}
}
acceptArgs(startupArgs());
app.on('newargs', acceptArgs);
app.on('hidden', function () { sys.call('imgv.pause'); });
app.on('visible', function () { sys.call('imgv.resume'); });
