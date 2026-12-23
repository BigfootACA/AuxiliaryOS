// SPDX-License-Identifier: LGPL-3.0-or-later
// The complete calendar surface, focus handling and localization are shared
// with user/calendar/ui.c through <aux_calendar>.

ui.keys(sys.call('ui.find', 'root'), function (event) {
  const modifiers = ['Control', 'Shift', 'Alt', 'Meta'];
  if (!event || typeof event.keycode !== 'number') return;
  if (event.value === 0 && modifiers.indexOf(event.code) < 0) return;
  try {
    if (sys.call('cal.key', event.keycode, event.value) === 2) ui.close();
  } catch (e) {}
});
