// XML file-manager contract checks for the package test harness.
// The harness supplies call(name, ...args) and check(condition, message).
function fileManagerXmlSelftest(call, check) {
  call('fm.load', '/', false, false);
  check(call('fm.selected_count') === 0, 'a new listing selects nothing');
  const result = call('fm.transfer', [], '/', false);
  check(result && result.started === true, 'transfer is submitted to a worker');
  const clip = call('fm.clipboard_get');
  check(clip && Array.isArray(clip.paths), 'clipboard returns paths');
  const info = call('fm.stat', '/');
  check(info && info.type === 'directory', 'properties use lstat metadata');
}
fileManagerXmlSelftest(sys.call, check);
