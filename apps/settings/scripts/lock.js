(function () {
  settings.register('lock', 'Lock', function (model) {
    const prefs = model.prefs || {};
    settings.action('Lock screen', function () {
      try { settings.setBool('lock_enabled', !prefs.lock_enabled); settings.open('lock'); }
      catch (e) { settings.fail('Lock setting failed'); }
    }, prefs.lock_enabled ? 'Enabled' : 'Disabled');
    settings.section('Lock timeout');
    for (const item of [[0, 'Never'], [15, '15 seconds'], [30, '30 seconds'],
      [60, '1 minute'], [300, '5 minutes'], [900, '15 minutes']]) settings.choice(
      item[1], Number(prefs.idle_lock_sec) === item[0],
      function () {
        try { settings.setInt('idle_lock_sec', item[0]); settings.open('lock'); }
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
