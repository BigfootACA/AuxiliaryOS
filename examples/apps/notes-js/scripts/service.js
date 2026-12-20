// Headless background service for JS Notes Demo
const info = sys.call('app.info');
try {
  sys.call('storage.write', 'service.stamp', 'synced:' + info.id);
} catch (e) {}
sys.call('conf.set', 'service_runs', 'ok');
