// SPDX-License-Identifier: LGPL-3.0-or-later
// Run inside apphost after the XML framework merge.

function check(condition, message) {
  if (!condition) throw new Error(message);
}

const description = sys.call('emu.describe');
check(description.keys.length >= 52, 'all keyboard keys are exposed');
check(description.modifiers.length === 4, 'all modifiers are exposed');
const state = sys.call('emu.status');
check(typeof state.ready === 'boolean', 'keyboard readiness is reported');
// The UI test activates every key, modifier release, touch list, tap and swipe.
