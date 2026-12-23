(function () {
  settings.register('datetime', 'Date & time', function (model) {
    const zone = model.timezone || {};
    settings.action('Time zone', function () { settings.open('timezone'); }, String(zone.current || 0));
    settings.section('Set time');
    for (const item of [['Day', 86400], ['Hour', 3600], ['Minute', 60]]) {
      settings.action('Decrease ' + item[0], function () {
        try { sys.call('settings.shift_time', -item[1]); settings.open('datetime'); }
        catch (e) { settings.fail('Time update failed'); }
      });
      settings.action('Increase ' + item[0], function () {
        try { sys.call('settings.shift_time', item[1]); settings.open('datetime'); }
        catch (e) { settings.fail('Time update failed'); }
      });
    }
  });
}());
