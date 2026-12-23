// SPDX-License-Identifier: LGPL-3.0-or-later

const statusLbl = ui.find('status_lbl');

// printf for the %s, %d, %u and %04x of a translated message.
function format(message, values) {
  let next = 0;
  return tr(message).replace(/%(04x|[sdu])/g, (spec, kind) => {
    const value = values[next++];
    return kind === '04x' ? value.toString(16).padStart(4, '0') : String(value);
  });
}
function showStatus() {
  const last = sys.call('ptr.status');
  if (!last.known) {
    ui.text(statusLbl, tr('Touch or move pointer anywhere to draw trails'));
    return;
  }
  const values = [tr(last.down ? 'Pressed' : 'Released'), last.x, last.y];
  ui.text(statusLbl, last.source_known ?
    format('%s  |  X: %d  Y: %d  |  %u/%04x:%04x:%04x',
      values.concat(last.kind, last.bus, last.vendor, last.product)) :
    format('%s  |  X: %d  Y: %d', values));
}
function clear() {
  sys.call('ptr.reset');
  showStatus();
}

ui.on('on_pointer', showStatus);
ui.on('on_clear', clear);
ui.on('on_close', () => ui.close());
ui.shortcut('Escape', () => ui.close());
ui.shortcut('c', clear);
ui.shortcut('Delete', clear);
ui.a11y(ui.find('pad'), { label: tr('Pointer trail drawing area'), role: 'canvas', state: 'enabled' });
