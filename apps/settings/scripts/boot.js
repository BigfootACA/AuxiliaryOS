(function () {
  settings.register('boot', 'Boot entries', function (model) {
    const boot = model.boot || {};
    if (!boot.present) { settings.row('Boot manager unavailable', 'No boot manager is published over ipcbus.'); return; }
    settings.action('Rescan boot entries', function () {
      try { sys.call('settings.boot_rescan'); settings.open('boot'); }
      catch (e) { settings.fail('Rescan failed'); }
    }, 'Generation ' + String(boot.generation || 0));
    for (const entry of boot.entries || []) settings.row(entry.title || entry.id,
      entry.bad ? 'Unavailable' : (entry.detail || entry.version || ''));
  });
}());
