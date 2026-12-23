(function () {
  settings.register('navigation', 'Navigation', function (model) {
    const prefs = model.prefs || {};
    settings.section('Navigation mode');
    for (const item of [['buttons', 'Bottom buttons'], ['gestures', 'Fullscreen gestures']]) settings.choice(
      item[1], prefs.nav === item[0], function () {
      try { sys.call('settings.set_nav', item[0]); settings.open('navigation'); }
      catch (e) { settings.fail('Navigation update failed'); }
    });
    settings.section('Gesture sensitivity');
    for (const item of [[0, 'Low'], [1, 'Medium'], [2, 'High']]) settings.choice(item[1],
      Number(prefs.gesture_sensitivity || 0) === item[0], function () {
        try { settings.setInt('gesture_sensitivity', item[0]); settings.open('navigation'); }
        catch (e) { settings.fail('Gesture sensitivity update failed'); }
      });
    settings.section('Gesture options');
    settings.row('Gesture edge width', String(prefs.gesture_edge_width_dp || 24) + ' dp');
    settings.action('Narrow gesture edge', function () {
      try { settings.setInt('gesture_edge_width_dp', Math.max(12,
        Number(prefs.gesture_edge_width_dp || 24) - 4)); settings.open('navigation'); }
      catch (e) { settings.fail('Gesture edge update failed'); }
    });
    settings.action('Widen gesture edge', function () {
      try { settings.setInt('gesture_edge_width_dp', Math.min(40,
        Number(prefs.gesture_edge_width_dp || 24) + 4)); settings.open('navigation'); }
      catch (e) { settings.fail('Gesture edge update failed'); }
    });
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
