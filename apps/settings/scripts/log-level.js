(function () {
  const levels = ['Emergency', 'Alert', 'Critical', 'Error', 'Warning', 'Notice', 'Info', 'Debug', 'Verbose'];
  settings.register('log-level', 'Log level', function (model, params) {
    const log = model.log || {};
    const consoleLevel = !!(params && params.console);
    const selected = consoleLevel ? Number(log.console_level) : Number(log.level);
    const count = consoleLevel ? 5 : levels.length;
    for (let level = 0; level < count; level++) settings.choice(levels[level], selected === level, function () {
      try { sys.call('settings.set_log_level', consoleLevel, level); settings.open('logging'); }
      catch (e) { settings.fail('Set log level failed'); }
    });
  });
}());
