// SPDX-License-Identifier: LGPL-3.0-or-later
// XML selftest vectors. The host test runner supplies a temporary hive path.

function registryEditorSelftest(hive) {
  const root = sys.call('reg.list', hive, '\\');
  if (!root || !Array.isArray(root.subkeys) || !Array.isArray(root.values)) throw new Error('root list');
  sys.call('reg.apply', hive, 'mkdir', {key: 'XmlSelftest'});
  const values = [
    ['REG_SZ', 'text'], ['REG_EXPAND_SZ', '%SystemRoot%'], ['REG_BINARY', '00 ff'],
    ['REG_DWORD', '0x12345678'], ['REG_DWORD_BIG_ENDIAN', '0x01020304'],
    ['REG_LINK', 'target'], ['REG_MULTI_SZ', 'one\ntwo'],
    ['REG_RESOURCE_LIST', '01 02'], ['REG_FULL_RESOURCE_DESCRIPTOR', '03 04'],
    ['REG_RESOURCE_REQUIREMENTS_LIST', '05 06'], ['REG_QWORD', '0x1122334455667788'],
  ];
  for (const pair of values) sys.call('reg.apply', hive, 'set-value', {
    key: 'XmlSelftest', name: pair[0], type: pair[0], text: pair[1],
  });
  sys.call('reg.apply', hive, 'rename-value', {key: 'XmlSelftest', name: 'REG_SZ', new_name: 'renamed'});
  const found = sys.call('reg.search', hive, '1234605616436508552');
  if (!found || !found.some(item => item.name === 'REG_QWORD')) throw new Error('search');
  sys.call('reg.apply', hive, 'export', {key: 'XmlSelftest', file: hive + '.reg', prefix: ''});
  sys.call('reg.apply', hive, 'import', {key: 'Imported', file: hive + '.reg', prefix: ''});
  sys.call('reg.apply', hive, 'delete-key', {key: 'XmlSelftest'});
  return true;
}
