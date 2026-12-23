(function () {
  settings.register('backlight', 'Backlight', function (model) {
    const value = Number((model.prefs || {}).brightness || 100);
    settings.row('Brightness', value + '%');
    settings.action('Decrease', function () {
      try { settings.setInt('brightness', Math.max(1, value - 5)); settings.open('backlight'); }
      catch (e) { settings.fail('Backlight update failed'); }
    });
    settings.action('Increase', function () {
      try { settings.setInt('brightness', Math.min(100, value + 5)); settings.open('backlight'); }
      catch (e) { settings.fail('Backlight update failed'); }
    });
  });
}());
