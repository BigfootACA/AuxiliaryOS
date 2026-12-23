(function () {
  settings.register('pointer', 'Pointer', function (model) {
    const value = Number((model.prefs || {}).pointer_speed || 100);
    settings.row('Pointer speed', value + '%');
    settings.action('Decrease', function () {
      try { settings.setInt('pointer_speed', Math.max(20, value - 10)); settings.open('pointer'); }
      catch (e) { settings.fail('Pointer speed update failed'); }
    });
    settings.action('Increase', function () {
      try { settings.setInt('pointer_speed', Math.min(200, value + 10)); settings.open('pointer'); }
      catch (e) { settings.fail('Pointer speed update failed'); }
    });
  });
}());
