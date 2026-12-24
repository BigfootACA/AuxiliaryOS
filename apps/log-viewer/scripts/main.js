// SPDX-License-Identifier: LGPL-3.0-or-later
// Log viewer XML controller; the rows, filter and pages are the C viewer's.

const queryInput = ui.find('filter_input');
const followButton = ui.find('act_follow');
let once = false;

function call(name, ...args) {
  try { return sys.call(name, ...args); }
  catch (e) { ui.snackbar(tr('Operation failed')); return null; }
}

function showFollow(on) {
  ui.text(followButton, on ? tr('Stop following') : tr('Follow'));
}

function quit(message) {
  ui.dialog({title: tr('Log Viewer'), text: message}, function () { ui.close(); });
}

function open(args) {
  const info = call('logv.open', args);
  if (!info) return;
  showFollow(info.following);
  if (info.query) ui.text(queryInput, info.query);
  if (info.help) quit('log-viewer [-d INDEX] [--once] [--] [FILE]');
  else if (info.bad) quit(tr('Invalid startup arguments'));
  // The launcher opens the window there; it does not know an abbreviated option.
  else if (info.other_display) quit(tr('Write the display option in full: -d or --display'));
  once = info.once;
}

ui.on('on_log_read', function () {
  // With --once the window lasts until the log has been read.
  if (call('logv.read_done') !== false && once) ui.close();
});
ui.on('on_query', function () { call('logv.query', ui.text(queryInput) || ''); });
ui.on('on_page', function (event) { call('logv.page', event.user_data); });
ui.on('on_newest', function () { call('logv.newest'); });
ui.on('on_refresh', function () { call('logv.refresh'); });
ui.on('on_zoom', function (event) { call('logv.zoom', parseInt(event.user_data, 10)); });
ui.on('on_follow', function () {
  const on = call('logv.follow');
  if (on !== null) showFollow(on);
});
ui.on('on_log_fd', function (event) {
  if (call('logv.poll_follow', event.id) === null) showFollow(false);
});
ui.on('on_control', function () {
  ui.dialog({
    title: tr('Control'),
    fields: [{name: 'lines', label: tr('Lines per page'), value: '' + call('logv.per_page'),
      validate: function (value) {
        const number = Number(value);
        return number >= 64 && number <= 1000000 && Number.isInteger(number) ? '' :
          tr('Enter at least 64 lines');
      }}],
    actions: [{id: 'cancel', label: tr('Cancel'), kind: 'cancel'},
      {id: 'apply', label: tr('Apply'), kind: 'filled'}]
  }, function (result) {
    if (result.response === 'accept') call('logv.set_per_page', Number(result.values.lines));
  });
});

app.on('visible', function () { call('logv.hidden', false); });
app.on('hidden', function () { call('logv.hidden', true); });
app.on('close', function () {
  call('logv.hidden', true);
  return true;
});

// As the C viewer: Escape clears what was asked for, then closes.
ui.keys(ui.find('root'), function (event) {
  if (!event.value || (event.code !== 'Escape' && event.keycode !== 1)) return;
  if (ui.text(queryInput)) {
    ui.text(queryInput, '');
    call('logv.query', '');
  } else ui.close();
});

call('logv.attach');
open(app.args());
app.on('newargs', open);
