// SPDX-License-Identifier: LGPL-3.0-or-later

const state = sys.call('emu.status');
check(typeof state.ready === 'boolean', 'keyboard readiness is reported');
check(state.ready || state.error_text !== '', 'an unavailable keyboard says why');
check(state.modifiers === 0, 'no modifier is held at start');
