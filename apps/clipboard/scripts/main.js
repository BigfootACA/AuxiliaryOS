// SPDX-License-Identifier: LGPL-3.0-or-later
// The UI of the C clipboard runs inside <aux_clipboard>.

sys.call('ui.on', 'on_clipboard_quit', function () { ui.close(); });
