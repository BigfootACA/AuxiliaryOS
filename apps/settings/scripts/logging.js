(function () {
  const levels = ['Emergency', 'Alert', 'Critical', 'Error', 'Warning', 'Notice', 'Info', 'Debug', 'Verbose'];
  settings.register('logging', 'Logging', function (model) {
    const log = model.log || {};
    if (!log.present) { settings.row('Logging service unavailable', 'No log service is published over ipcbus.'); return; }
    settings.action('System log level', function () { settings.open('log-level', { console: false }); }, levels[log.level] || 'Unknown');
    settings.action('Console log level', function () { settings.open('log-level', { console: true }); }, levels[log.console_level] || 'Unknown');
    settings.row('Used entries', String(log.size));
    settings.row('Capacity', String(log.capacity));
  });
}());
