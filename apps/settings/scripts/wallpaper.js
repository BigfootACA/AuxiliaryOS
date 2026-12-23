(function () {
  const presets = [['auto', 'Auto'], ['aurora', 'Aurora'], ['dusk', 'Dusk'],
    ['mist', 'Mist'], ['solid', 'Solid'], ['live', 'Live']];
  settings.register('wallpaper', 'Wallpaper', function (model) {
    const current = (model.prefs || {}).wallpaper;
    for (const item of presets) settings.choice(item[1], current === item[0], function () {
      try { sys.call('settings.set_wallpaper', item[0]); settings.open('wallpaper'); }
      catch (e) { settings.fail('Wallpaper update failed'); }
    });
  });
}());
