(function () {
  const presets = ['auto', 'aurora', 'dusk', 'mist', 'solid', 'live'];
  settings.register('wallpaper', 'Wallpaper', function (model) {
    const current = (model.prefs || {}).wallpaper;
    for (const name of presets) settings.choice(name, current === name, function () {
      try { sys.call('settings.set_wallpaper', name); settings.open('wallpaper'); }
      catch (e) { settings.fail('Wallpaper update failed'); }
    });
  });
}());
