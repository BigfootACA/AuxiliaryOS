// SPDX-License-Identifier: LGPL-3.0-or-later

sys.call('ptr.reset');
const last = sys.call('ptr.status');
check(last.known === 0 && last.down === 0, 'a cleared trail has no sample');
