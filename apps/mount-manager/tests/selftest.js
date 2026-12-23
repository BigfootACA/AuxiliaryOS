// XML mount-manager contract checks for the package test harness.
function mountManagerXmlSelftest(call, check) {
  const mounts = call('mnt.list', true);
  check(Array.isArray(mounts), 'mount listing is an array');
  const filesystems = call('mnt.filesystems');
  check(Array.isArray(filesystems), 'filesystem choices come from the system');
  let rejected = false;
  try { call('mnt.validate', '', '/mnt/test', 'ext4'); }
  catch (error) { rejected = true; }
  check(rejected, 'invalid mount requests are rejected before the broker');
}
mountManagerXmlSelftest(sys.call, check);
