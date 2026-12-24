// Home, appearance, display, input preferences, language, date and time, lock and number entry.

(function () {
  const s = globalThis.settings;
  const t = s.t;

  const modes = [['auto', 'Mode: Auto'], ['mobile', 'Mode: Mobile'], ['tablet', 'Mode: Tablet'],
    ['desktop', 'Mode: Desktop'], ['eink', 'Mode: E-ink'], ['watch', 'Mode: Watch'], ['car', 'Mode: Car'],
    ['tv', 'Mode: TV']];
  const navigations = [['buttons', 'Bottom buttons'], ['gestures', 'Fullscreen gestures']];
  const wallpapers = [['auto', 'Auto'], ['aurora', 'Aurora'], ['dusk', 'Dusk'], ['mist', 'Mist'],
    ['solid', 'Solid'], ['live', 'Live']];
  const appearance = { light: 'Light', 'high-contrast': 'High contrast', dark: 'Dark' };

  function label(values, key) {
    for (const value of values) if (value[0] === key) return t(value[1]);
    return t(values[0][1]);
  }

  function translated(values) {
    return values.map(function (value) { return [value[0], t(value[1])]; });
  }

  function row(name, title, sub) {
    const value = sub === undefined ? t(title) : t(title) + '\n' + sub;
    const object = s.el(name);
    sys.call('ui.text', object, value);
    if (sub !== undefined) sys.call('ui.class', object, 'two-line');
  }

  function dpiText(prefs) { return prefs.dpi + ' dpi' + (prefs.dpi_auto ? ', auto' : ''); }

  s.pages.home = function () {
    const prefs = s.get('prefs');
    s.status('home', prefs.status);
    row('nav_wifi', 'Wi-Fi');
    row('nav_network', 'Network');
    row('nav_bluetooth', 'Bluetooth');
    row('nav_input', 'Input devices');
    row('nav_pointer', 'Pointer', prefs.pointer_speed + '%');
    row('nav_usb', 'USB Gadget');
    row('nav_vibration', 'Vibration test', t(prefs.vibration_available ? 'Available' : 'Unavailable'));
    row('nav_notifications', 'Notifications');
    row('nav_display', 'Display', label(modes, prefs.mode) + ', ' + prefs.dpi + ' dpi');
    row('nav_backlight', 'Backlight', prefs.brightness + '%');
    row('nav_wallpaper', 'Wallpaper', label(wallpapers, prefs.wallpaper));
    row('nav_theme', 'Theme', prefs.theme_pack_name || t(appearance[prefs.theme] || 'Dark'));
    row('nav_storage', 'Storage');
    row('nav_performance', 'Performance');
    row('nav_security', 'Security');
    row('nav_language', 'Language', prefs.language_label);
    row('nav_datetime', 'Date & time', (prefs.time || '--:--').slice(0, 5) + ', ' + prefs.zone_label);
    row('nav_navigation', 'Navigation', label(navigations, prefs.nav));
    row('nav_logging', 'Logging');
    row('nav_boot', 'Boot entries');
    row('nav_firmware', 'Firmware');
    row('nav_system', 'System info');
    row('nav_about', 'About');
  };

  s.pages.theme = function () {
    const data = s.get('themes');
    s.status('theme', data.status);
    s.rows('theme_list', data.items.map(function (pack) {
      return {
        id: pack.id, title: pack.name, selected: pack.selected,
        run: function () { s.act('theme', { name: pack.id }); }
      };
    }));
  };

  s.pages.wallpaper = function () {
    const prefs = s.get('prefs');
    s.status('wallpaper', prefs.status);
    s.choices('wallpaper_list', translated(wallpapers), prefs.wallpaper,
      function (name) { s.act('wallpaper', { name: name }); });
  };

  s.pages.display = function () {
    const prefs = s.get('prefs');
    const cutout = prefs.cutout_w > 0 && prefs.cutout_h > 0;
    s.status('display', prefs.status);
    s.choices('mode_list', translated(modes), prefs.mode,
      function (name) { s.act('mode', { name: name }); });
    row('dpi_row', 'DPI', dpiText(prefs));
    row('cutout_configure', 'Configure cutout', cutout ?
      prefs.cutout_x + ', ' + prefs.cutout_y + '  ' + prefs.cutout_w + 'x' + prefs.cutout_h : undefined);
    row('cutout_clear', 'Clear cutout');
    s.show('cutout_clear', cutout);
    row('fps_row', 'Show FPS counter', t('Display live frame rate overlay'));
    sys.call('ui.checked', s.el('fps_switch'), prefs.show_fps);
  };

  s.pages.backlight = function () {
    const prefs = s.get('prefs');
    s.status('backlight', prefs.status);
    row('brightness_row', 'Brightness', prefs.brightness + '%');
  };

  s.pages.pointer = function () {
    const prefs = s.get('prefs');
    s.status('pointer', prefs.status);
    row('speed_row', 'Pointer speed', prefs.pointer_speed + '%');
  };

  s.pages.navigation = function () {
    const prefs = s.get('prefs');
    s.status('navigation', prefs.status);
    s.choices('nav_list', translated(navigations), prefs.nav,
      function (name) { s.act('nav', { name: name }); });
    s.choices('sensitivity_list', translated([[0, 'Low'], [1, 'Medium'], [2, 'High']]),
      prefs.gesture_sensitivity, function (value) { s.act('sensitivity', { value: value }); });
    row('edge_row', 'Gesture edge width', prefs.gesture_edge_width_dp + ' dp');
    row('handle_row', 'Gesture bar', t('Show home indicator at bottom'));
    row('immersive_row', 'Immersive gestures', t('Hide system bars in apps'));
    sys.call('ui.checked', s.el('handle_switch'), prefs.gesture_handle_visible);
    sys.call('ui.checked', s.el('immersive_switch'), prefs.gesture_immersive);
  };

  s.pages.language = function () {
    const data = s.get('locales');
    s.status('language', data.status);
    s.rows('language_list', data.items.map(function (locale) {
      return {
        id: locale.code, title: locale.name, selected: locale.selected,
        run: function () {
          s.act('language', { name: locale.code });
          s.retranslate();
        }
      };
    }));
  };

  s.clock = function () {
    const clock = s.get('clock');
    s.text('clock_time', clock.time || '');
    s.text('clock_date', clock.date || '');
    return clock;
  };

  s.pages.datetime = function () {
    const clock = s.clock();
    s.status('datetime', clock.status);
    row('zone_row', 'Time zone', clock.zone_label);
    s.show('zone_link_list', clock.zone_known);
    row('day_row', 'Day');
    row('hour_row', 'Hour');
    row('minute_row', 'Minute');
  };

  s.pages.timezone = function () {
    const data = s.get('zones');
    s.status('timezone', data.status);
    let current = -1;
    s.rows('timezone_list', data.items.map(function (zone, index) {
      if (zone.selected) current = index;
      return {
        id: [zone.minutes, zone.label], title: zone.label, selected: zone.selected,
        run: function () {
          s.act('zone', { value: zone.minutes });
        }
      };
    }));
    // Focusing the current zone scrolls it into view when the page is opened.
    if (s.entering && current >= 0) {
      try { sys.call('ui.focus', s.rowObject('timezone_list', current)); }
      catch (e) { /* Without a focus group the list keeps its place. */ }
    }
  };

  s.pages.lock = function () {
    const prefs = s.get('prefs');
    s.status('lock', prefs.status);
    row('lock_row', 'Lock');
    sys.call('ui.checked', s.el('lock_switch'), prefs.lock_enabled);
    const values = prefs.idle_lock_listed ? [] : [{
      title: prefs.idle_lock_sec + ' ' + t(prefs.idle_lock_sec === 1 ? 'second' : 'seconds'),
      selected: true
    }];
    for (const entry of s.get('timeouts').items) values.push({
      id: entry.seconds, title: t(entry.label), selected: entry.seconds === prefs.idle_lock_sec,
      run: function () { s.act('idle_lock', { value: entry.seconds }); }
    });
    s.rows('timeout_list', values);
    row('pin_set', 'Set PIN');
    row('pin_clear', 'Clear PIN');
    s.show('pin_clear', prefs.pin_configured);
  };

  const feedback = ['', 'PIN must contain at least 4 digits', 'PINs do not match'];

  function showPin(data) {
    s.status('pin', data.status);
    // Without all its keys and a hidden input the page takes no PIN at all.
    s.show('pin_keypad', !data.unavailable);
    s.show('pin_submit', !data.unavailable);
    s.text('pin_bar', t(data.confirm ? 'Confirm PIN' : 'Enter new PIN'));
    s.text('pin_value', new Array(data.length).fill('\u2022').join(' '));
    s.text('pin_submit', t(data.confirm ? 'Save PIN' : 'Continue'));
    s.text('pin_feedback', data.feedback ? t(feedback[data.feedback] || '') : '');
    s.show('pin_feedback', data.feedback);
  }

  const stages = ['Cutout X position', 'Cutout Y position', 'Cutout width', 'Cutout height'];
  const cutoutFeedback = ['', 'A number is required', 'Value is out of range'];

  function showCutout(data) {
    s.status('cutout', data.status);
    s.text('cutout_stage', t(stages[data.stage] || stages[0]));
    s.text('cutout_value', data.input || '');
    s.text('cutout_submit', t(data.stage === 3 ? 'Apply' : 'Continue'));
    s.text('cutout_feedback', data.feedback ? t(cutoutFeedback[data.feedback] || '') : '');
    s.show('cutout_feedback', data.feedback);
    s.show('c_sign', data.signed);
  }

  // The digits stay native; the page only learns how to draw the entry.
  s.entry = function (key) {
    if (s.view !== 'pin' && s.view !== 'cutout') return;
    const data = sys.call('settings.entry', key);
    if (data.next === 'done') s.back();
    else if (s.view === 'pin') showPin(data);
    else showCutout(data);
  };

  s.pages.pin = function () { s.entry(''); };
  s.pages.cutout = function () { s.entry(''); };
}());
