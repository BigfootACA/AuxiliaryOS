(function () {
  settings.register('navigation', 'Navigation', function (model) {
    const prefs = model.prefs || {};
    settings.section('Navigation mode');
    for (const mode of ['buttons', 'gestures']) settings.choice(mode, prefs.nav === mode, function () {
      try { sys.call('settings.set_nav', mode); settings.open('navigation'); }
      catch (e) { settings.fail('Navigation update failed'); }
    });
    settings.section('Gesture sensitivity');
    for (let level = 0; level < 3; level++) settings.choice(String(level + 1),
      Number(prefs.gesture_sensitivity || 0) === level, function () {
        try { settings.setInt('gesture_sensitivity', level); settings.open('navigation'); }
        catch (e) { settings.fail('Gesture sensitivity update failed'); }
      });
    settings.section('Gesture options');
    settings.action('Gesture bar', function () {
      try { settings.setBool('gesture_handle_visible', !prefs.gesture_handle_visible); settings.open('navigation'); }
      catch (e) { settings.fail('Gesture bar update failed'); }
    }, prefs.gesture_handle_visible ? 'On' : 'Off');
    settings.action('Immersive gestures', function () {
      try { settings.setBool('gesture_immersive', !prefs.gesture_immersive); settings.open('navigation'); }
      catch (e) { settings.fail('Immersive gesture update failed'); }
    }, prefs.gesture_immersive ? 'On' : 'Off');
  });
}());
