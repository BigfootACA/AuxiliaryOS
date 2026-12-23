(function () {
  settings.register('storage', 'Storage', function (model) {
    const storage = model.storage || {};
    settings.row(storage.present ? 'Block device generation' : 'Storage information unavailable',
      storage.present ? String(storage.blocks) : 'No block device service is published over ipcbus.');
    settings.action('Boot entries', function () { settings.open('boot'); });
    settings.action('Firmware', function () { settings.open('firmware'); });
  });
}());
