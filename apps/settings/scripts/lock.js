(function () {
  settings.register('lock', 'Lock', function (model) {
    const prefs = model.prefs || {};
    settings.action('Lock screen', function () {
      try { settings.setBool('lock_enabled', !prefs.lock_enabled); settings.open('lock'); }
      catch (e) { settings.fail('Lock setting failed'); }
    }, prefs.lock_enabled ? 'Enabled' : 'Disabled');
    settings.section('Lock timeout');
    for (const seconds of [0, 15, 30, 60, 300, 900]) settings.choice(
      seconds ? seconds + ' seconds' : 'Never', Number(prefs.idle_lock_sec) === seconds,
      function () {
        try { settings.setInt('idle_lock_sec', seconds); settings.open('lock'); }
        catch (e) { settings.fail('Lock timeout update failed'); }
      });
    settings.section('PIN');
    settings.action('Set PIN', function () { settings.open('pin'); });
    if (prefs.pin_configured) settings.action('Clear PIN', function () {
      try { sys.call('settings.clear_pin'); settings.open('lock'); }
      catch (e) { settings.fail('Clear PIN failed'); }
    });
  });
}());
