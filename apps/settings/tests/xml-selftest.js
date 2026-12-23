// XML settings selftest. Run inside the apphost fixture; this file is written
// with the page bridge and is intentionally not executed during branch work.

function requireValue(condition, message) {
  if (!condition) throw new Error(message);
}

function testSnapshotShape() {
  const model = sys.call('settings.snapshot');
  requireValue(model && model.prefs && model.system, 'snapshot has core maps');
  requireValue(!Object.prototype.hasOwnProperty.call(model.prefs, 'pin_hash'),
    'PIN hash is never exported');
  requireValue(!Object.prototype.hasOwnProperty.call(model, 'passphrase'),
    'passphrase is never exported');
  requireValue(Array.isArray(model.network), 'network is an array');
  requireValue(Array.isArray(model.applications), 'applications is an array');
}

function testPreferenceRoundTrip() {
  const before = sys.call('settings.snapshot').prefs;
  const next = !before.show_fps;
  sys.call('settings.set_bool', 'show_fps', next);
  const after = sys.call('settings.snapshot').prefs;
  requireValue(after.show_fps === next, 'boolean preference persists');
  sys.call('settings.set_bool', 'show_fps', !!before.show_fps);
}

function testBounds() {
  let rejected = false;
  try { sys.call('settings.set_int', 'brightness', 0); }
  catch (e) { rejected = true; }
  requireValue(rejected, 'brightness lower bound is enforced');
  rejected = false;
  try { sys.call('settings.set_int', 'pointer_speed', 201); }
  catch (e) { rejected = true; }
  requireValue(rejected, 'pointer speed upper bound is enforced');
  rejected = false;
  try { sys.call('settings.set_cutout', 0, 0, 100001, 1); }
  catch (e) { rejected = true; }
  requireValue(rejected, 'cutout size upper bound is enforced');
}

function run() {
  testSnapshotShape();
  testPreferenceRoundTrip();
  testBounds();
  return 'settings XML selftest: all checks passed';
}

globalThis.settingsXmlSelftest = { run: run };
