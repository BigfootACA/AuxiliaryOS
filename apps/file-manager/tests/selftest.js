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

/* Move and copy ask for a folder, on a page that stays until one is chosen. */
openChooser([], false, '/');
for (let i = 0; i < 200 && !chooserShown; i++) await turn();
check(chooserOpen && chooserShown && ui.visible(find('chooser')), 'the folder chooser opens and lists a folder');
click('chooser_cancel_btn');
await turn();
check(!chooserOpen && !ui.visible(find('chooser')), 'Cancel leaves the chooser');
