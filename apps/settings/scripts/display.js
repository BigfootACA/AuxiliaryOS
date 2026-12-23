(function () {
  const modes = [['auto', 'Mode: Auto'], ['mobile', 'Mode: Mobile'],
    ['tablet', 'Mode: Tablet'], ['desktop', 'Mode: Desktop'],
    ['eink', 'Mode: E-ink'], ['watch', 'Mode: Watch'], ['car', 'Mode: Car']];
  settings.register('display', 'Display', function (model) {
    const prefs = model.prefs || {};
    settings.section('Display mode');
    for (const item of modes) settings.choice(item[1], prefs.mode === item[0], function () {
      try { sys.call('settings.set_mode', item[0]); settings.open('display'); }
      catch (e) { settings.fail('Display mode update failed'); }
    });
    settings.section('DPI');
    settings.action('Decrease DPI', function () {
      try { settings.setInt('dpi', Math.max(72, (prefs.dpi || 130) - 10)); settings.open('display'); }
      catch (e) { settings.fail('DPI update failed'); }
    }, String(prefs.dpi || 130));
    settings.action('Increase DPI', function () {
      try { settings.setInt('dpi', Math.min(480, (prefs.dpi || 130) + 10)); settings.open('display'); }
      catch (e) { settings.fail('DPI update failed'); }
    });
    settings.section('Display cutout');
    settings.action('Configure cutout', function () { settings.open('cutout'); },
      [prefs.cutout_x, prefs.cutout_y, prefs.cutout_w, prefs.cutout_h].join(', '));
    if (prefs.cutout_w && prefs.cutout_h) settings.action('Clear cutout', function () {
      try { sys.call('settings.set_cutout', 0, 0, 0, 0); settings.open('display'); }
      catch (e) { settings.fail('Cutout update failed'); }
    });
    settings.section('Performance');
    settings.action('Show FPS counter', function () {
      try { settings.setBool('show_fps', !prefs.show_fps); settings.open('display'); }
      catch (e) { settings.fail('FPS setting failed'); }
    }, prefs.show_fps ? 'On' : 'Off');
  });
}());
