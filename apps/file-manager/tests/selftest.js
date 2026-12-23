// XML file-manager contract checks for the package test harness.
// The harness supplies call(name, ...args) and check(condition, message).
function fileManagerXmlSelftest(call, check) {
  const list = call('fm.list', '.');
  check(Array.isArray(list), 'directory listing is an array');
  const result = call('fm.transfer', [], '.', false);
  check(result && Array.isArray(result.conflicts), 'transfer reports conflicts');
  const clip = call('fm.clipboard_get');
  check(clip && Array.isArray(clip.paths), 'clipboard returns paths');
  const info = call('fm.stat', '.');
  check(info && info.type === 'directory', 'properties use lstat metadata');
}
