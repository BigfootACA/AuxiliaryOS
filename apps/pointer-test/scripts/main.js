// SPDX-License-Identifier: LGPL-3.0-or-later
// Pointer Test — XML + JS + CSS + libaux-pointer-test.so (<aux_pointer_pad/>)

const coordLbl = sys.call('ui.find', 'coord_lbl');

const subs = [];
subs.push(sys.call('ui.on', 'on_pointer', function (ev) {
  const ud = ev && ev.user_data ? ev.user_data : '';
  sys.call('ui.text', coordLbl, ud || 'Pointer active');
}));
subs.push(sys.call('ui.on', 'on_reset', function () {
  try { sys.call('ptr.reset'); } catch (e) {}
  sys.call('ui.text', coordLbl, 'Touch or drag inside the pad');
}));
