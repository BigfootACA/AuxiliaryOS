// SPDX-License-Identifier: LGPL-3.0-or-later
// XML selftest vectors. The host test runner supplies a generated BCD store.

function bootConfigSelftest(store) {
  const listed = sys.call('bcd.list', store);
  if (!listed || !Array.isArray(listed.objects) || !Array.isArray(listed.order)) throw new Error('list');
  const created = sys.call('bcd.apply', store, 'create', {
    type: '0x10200003', description: 'XML loader',
  });
  if (!created || !created.key) throw new Error('create');
  const id = created.key;
  sys.call('bcd.apply', store, 'description', {id, value: 'Updated loader'});
  sys.call('bcd.apply', store, 'path', {id, value: '\\Windows\\system32\\winload.efi'});
  sys.call('bcd.apply', store, 'device', {id, value: 'boot'});
  sys.call('bcd.apply', store, 'locale', {id, value: 'en-US'});
  sys.call('bcd.apply', store, 'boot-data', {id, element: 'os', text: 'partition=guid:{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}:{01234567-89ab-cdef-0123-456789abcdef}'});
  sys.call('bcd.apply', store, 'timeout', {value: 10});
  sys.call('bcd.apply', store, 'move', {id, delta: -1});
  sys.call('bcd.apply', store, 'default', {id});
  const detail = sys.call('bcd.object', store, id);
  if (!detail || !Array.isArray(detail.elements)) throw new Error('detail');
  sys.call('bcd.apply', store, 'delete-element', {id, type: '0x21000001'});
  sys.call('bcd.apply', store, 'delete', {id});
  return true;
}
