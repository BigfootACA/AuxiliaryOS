// SPDX-License-Identifier: LGPL-3.0-or-later
// Run inside apphost after the XML framework merge.

sys.call('ptr.reset');
// The UI test feeds pointer press/motion/release events, checks the status,
// clears the trail, and verifies Escape/C/Delete keyboard actions.
