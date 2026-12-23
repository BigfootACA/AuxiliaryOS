// SPDX-License-Identifier: LGPL-3.0-or-later

sys.call('sysmon.sample', true);
const state = sys.call('sysmon.read');
check(state.valid === 1 && state.rows > 0, 'processes are listed');
check(typeof sys.call('sysmon.row', 0).name === 'string', 'a row has a name');
sys.call('sysmon.sort', 2);
check(sys.call('sysmon.read').sort === 2, 'the sort order is kept');
sys.call('sysmon.filter', 'no process has this name');
check(sys.call('sysmon.read').rows === 0, 'the filter hides everything else');
sys.call('sysmon.filter', '');
sys.call('sysmon.pause');
check(sys.call('sysmon.read').paused === 1, 'sampling pauses');
sys.call('sysmon.pause');
