// SPDX-License-Identifier: LGPL-3.0-or-later
// Toolbar, texts and the open dialog of the image viewer. The picture widget and
// the model are native and tell the script when something changed.

var buttons = { btn_open: 'Open', btn_rotate: 'Rotate', btn_fit: 'Fit or actual size',
  btn_previous: 'Previous image', btn_zoom_out: 'Zoom out', btn_zoom_in: 'Zoom in', btn_next: 'Next image' };
var dialog = null;
var fitted = true;

function openDialog(prompt) {
  function open(path) {
    var error = sys.call('imgv.open', path);
    return error ? error : true;
  }
  var handle = ui.dialog({
    title: tr('Open'),
    fields: [{ name: 'path', value: prompt, validate: open }],
    actions: [
      { id: 'cancel', label: tr('Cancel'), kind: 'cancel' },
      { id: 'open', label: tr('Open') }
    ]
  }, function (result) {
    if (dialog !== handle) return;
    dialog = null;
    if (result.response !== 'accept') sys.call('imgv.action', 'cancel');
  });
  dialog = handle;
}

/* The model says whether the open prompt is up; the dialog follows it. */
function followDialog(state) {
  if (state.dialog && !dialog) openDialog(state.prompt);
  else if (!state.dialog && dialog) {
    var handle = dialog;
    dialog = null;
    handle.close();
  }
}

function show() {
  var state = sys.call('imgv.state');
  if (state.quit) {
    ui.close();
    return;
  }
  fitted = state.fitted;
  ui.text(ui.find('bar'), state.title);
  ui.text(ui.find('info'), state.info);
  ui.class(ui.find('info'), state.error ? 'info error' : 'info');
  ui.text(ui.find('zoom'), state.zoom);
  ui.text(ui.find('btn_fit'), state.fitted ? '\uf066' : '\uf065');
  ui.visible(ui.find('empty'), !state.loaded);
  /* Centre controls on wide displays; let metadata use left width on narrow screens. */
  ui.visible(ui.find('spacer'), state.wide);
  ui.enabled(ui.find('btn_previous'), state.pages);
  ui.enabled(ui.find('btn_next'), state.pages);
  ui.enabled(ui.find('btn_zoom_out'), state.loaded);
  ui.enabled(ui.find('btn_zoom_in'), state.loaded);
  followDialog(state);
}

function openArgs(args) {
  if (!Array.isArray(args)) return;
  sys.call('imgv.args', args.filter(function (value) {
    return typeof value === 'string' && value.length < 4096 && value.indexOf('\0') < 0;
  }));
}

sys.call('ui.on', 'on_viewer_state', show);
sys.call('ui.on', 'on_action', function (event) {
  if (event && event.user_data) sys.call('imgv.action', event.user_data);
});
sys.call('ui.on', 'on_fit', function () {
  sys.call('imgv.action', fitted ? 'actual' : 'fit');
});
for (var name in buttons) ui.a11y(ui.find(name), { label: tr(buttons[name]) });
app.on('newargs', openArgs);
openArgs(app.args());
show();
