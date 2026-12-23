// SPDX-License-Identifier: LGPL-3.0-or-later
// The complete drawing, gesture, keyboard, IME and accessibility surface is
// shared with user/image-viewer/ui.c through <aux_image_view>.

const frameworkApp = app;

function startupArgs() {
  return frameworkApp.args();
}
function acceptArgs(values) {
  if (!Array.isArray(values)) return;
  const paths = values.filter(function (value) { return typeof value === 'string' && value; });
  if (!paths.length) return;
  try { sys.call('imgv.set_files', paths); } catch (e) {}
}
acceptArgs(startupArgs());
frameworkApp.on('newargs', acceptArgs);
