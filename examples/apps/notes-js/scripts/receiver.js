// Headless broadcast receiver for JS Notes Demo
const info = sys.call('app.info');
const act = info.action || 'none';
try {
  sys.call('storage.write', 'last_broadcast', act);
} catch (e) {}
sys.call('conf.set', 'last_broadcast', act);
