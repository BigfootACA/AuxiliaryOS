// Settings root activity: one hidden XML widget per page, navigated by name.
// Launch arguments are not read: another application may have chosen them.

sys.import('/scripts/common.js');
sys.import('/scripts/display.js');
sys.import('/scripts/services.js');
sys.import('/scripts/bluetooth.js');
sys.import('/scripts/usb.js');

(function () {
  const s = globalThis.settings;
  const t = s.t;

  // The XML translates its text when loaded; after a language change it is set again.
  const texts = {
    home_bar: 'Settings', s_network: 'Network & internet', s_devices: 'Connected devices',
    s_notifications: 'Notifications', s_display: 'Display & appearance',
    s_storage: 'Storage & performance', s_security: 'Security & privacy', s_system: 'System',
    s_about: 'About device', theme_bar: 'Theme', wallpaper_bar: 'Wallpaper', display_bar: 'Display',
    s_mode: 'Display mode', s_dpi: 'DPI', s_cutout: 'Display cutout', s_fps: 'Performance',
    cutout_bar: 'Display cutout', cutout_cancel: 'Cancel', backlight_bar: 'Backlight',
    pointer_bar: 'Pointer', navigation_bar: 'Navigation', s_navmode: 'Navigation mode',
    s_sensitivity: 'Gesture sensitivity', s_gestures: 'Gesture options', language_bar: 'Language',
    datetime_bar: 'Date & time', s_settime: 'Set time', timezone_bar: 'Time zone',
    lock_bar: 'Lock', s_timeout: 'Lock timeout', pin_cancel: 'Cancel', input_bar: 'Input devices',
    input_refresh: 'Refresh', network_bar: 'Network', network_refresh: 'Refresh',
    system_bar: 'System', system_refresh: 'Refresh', about_bar: 'About',
    vibration_bar: 'Vibration test', s_intensity: 'Intensity', s_tests: 'Tests',
    single_test: 'Single test', pattern_test: 'Pattern test', bluetooth_bar: 'Bluetooth',
    passkey_submit: 'Confirm pairing', usb_bar: 'USB Gadget', s_functions: 'USB functions',
    s_mass: 'Mass storage', wifi_bar: 'Wi-Fi', s_networks: 'Networks', password_cancel: 'Cancel',
    password_connect: 'Connect', performance_bar: 'Performance', governor_bar: 'Governor',
    logging_bar: 'Logging', boot_bar: 'Boot entries', firmware_bar: 'Firmware',
    security_bar: 'Security', s_secrets: 'Secrets', storage_bar: 'Storage',
    notifications_bar: 'Notifications', s_dnd: 'Do not disturb', s_channels: 'Channels',
    channel_bar: 'Notification channel', s_importance: 'Importance', s_channel_dnd: 'Do not disturb'
  };

  s.retranslate = function () {
    for (const name in texts) s.text(name, t(texts[name]));
  };

  // SETTINGS_DIRTY_* bits of the sources each page shows.
  const masks = {
    wifi: 1 << 0, performance: (1 << 1) | (1 << 2), governor: 1 << 1,
    logging: (1 << 3) | (1 << 4), log_level: 1 << 3, boot: 1 << 5, storage: 1 << 6,
    security: 1 << 7, lock: 1 << 7, firmware: 1 << 8, notifications: 1 << 9, channel: 1 << 9
  };

  const steps = {
    dpi_down: ['dpi', 0], dpi_up: ['dpi', 1], brightness_down: ['brightness', 0],
    brightness_up: ['brightness', 1], speed_down: ['pointer_speed', 0],
    speed_up: ['pointer_speed', 1], edge_down: ['edge', 0], edge_up: ['edge', 1],
    day_down: ['shift_time', -86400], day_up: ['shift_time', 86400],
    hour_down: ['shift_time', -3600], hour_up: ['shift_time', 3600],
    minute_down: ['shift_time', -60], minute_up: ['shift_time', 60]
  };

  const preferences = { show_fps: 'show_fps', gesture_handle: 'gesture_handle_visible',
    gesture_immersive: 'gesture_immersive', lock_enabled: 'lock_enabled' };
  const switches = { show_fps: 'fps_switch', gesture_handle: 'handle_switch',
    gesture_immersive: 'immersive_switch', lock_enabled: 'lock_switch' };

  // Timers run only while the page that needs them is shown.
  let timer = null;
  let ticking = null;

  function stopTimers() {
    if (timer !== null) sys.call('timer.cancel', timer);
    if (ticking !== null) sys.call('timer.cancel', ticking);
    timer = ticking = null;
  }

  function schedule() {
    if (timer !== null) return;
    if (s.view === 'datetime') timer = sys.call('timer.after', 1000, function () {
      timer = null;
      if (s.view !== 'datetime') return;
      s.clock();
      schedule();
    });
    // The vibration probe runs on its own thread and reports no descriptor.
    else if (s.view === 'vibration') timer = sys.call('timer.after', 400, function () {
      timer = null;
      if (s.view !== 'vibration') return;
      if (sys.call('settings.changed', 'vibration')) s.render();
      schedule();
    });
  }

  s.tick = function () {
    if (ticking !== null) return;
    ticking = sys.call('timer.after', 20, function () {
      ticking = null;
      if (sys.call('settings.do', 'vibration.tick', null) === 'tick') s.tick();
      else if (s.view === 'vibration') s.render();
    });
  };

  function enter(view, params) {
    stopTimers();
    s.view = view;
    s.params = params || {};
    sys.call('settings.view', view);
    s.entering = true;
    s.render();
    s.entering = false;
    schedule();
  }

  sys.call('ui.on', 'on_open', function (event) { s.open(event.user_data); });
  sys.call('ui.on', 'on_back', function () { s.back(); });
  sys.call('ui.on', 'on_key', function (event) { s.entry(event.user_data); });
  sys.call('ui.on', 'on_action', function (event) {
    const id = event.user_data;
    if (steps[id]) s.act(steps[id][0], { value: steps[id][1] });
    else if (id === 'clear_cutout' || id === 'clear_pin') s.act(id);
    else if (id === 'connect') s.connect();
    else if (id === 'passkey') s.passkey();
    else if (id === 'vibration_single') s.act('vibration.single');
    else if (id === 'vibration_pattern') s.act('vibration.pattern');
    else if (id === 'refresh') s.render();
  });
  // A click on a switch row flips the preference; the switch itself already has.
  sys.call('ui.on', 'on_toggle', function (event) {
    const id = event.user_data;
    s.act(id, { value: s.get('prefs')[preferences[id]] ? 0 : 1 });
  });
  sys.call('ui.on', 'on_switch', function (event) {
    const id = event.user_data;
    s.act(id, { value: sys.call('ui.checked', s.el(switches[id])) ? 1 : 0 });
  });
  sys.call('ui.on', 'on_row', function (event) {
    const row = s.item(event.user_data);
    if (row && row.run && row.enabled !== false) row.run();
  });
  sys.call('ui.on', 'on_row_button', function (event) {
    const button = s.button(event.user_data);
    if (button) button.run();
  });
  sys.call('ui.on', 'on_row_switch', function (event) {
    const row = s.item(event.user_data);
    if (row && row.change) row.change();
  });

  sys.call('ui.on', 'settings.bus', function () {
    const dirty = sys.call('settings.poll');
    if (dirty & (masks[s.view] || 0)) s.render();
  });
  sys.call('ui.on', 'settings.bluetooth', function () {
    if (sys.call('settings.changed', 'bluetooth')) s.render();
  });
  sys.call('ui.on', 'settings.usb', function () {
    if (sys.call('settings.changed', 'usb')) s.render();
  });
  sys.call('ui.on', 'settings.native', function (event) {
    const what = event.user_data;
    if (what === 'entry') s.entry('');
    else if (what === 'entry-done') s.back();
    else if (what === 'usb' && s.view === 'usb') s.render();
    else if (what === 'input' && s.view === 'input') s.render();
    else if ((what === 'focus' || what === 'blur') && s.view === 'vibration') s.render();
  });

  sys.call('nav.on', 'resume', function (event) {
    enter(event.view === 'root' ? 'home' : event.view, event.params);
  });
  sys.call('ui.shortcut', 'Escape', function () {
    if (s.view === 'home') sys.call('ui.close');
    else s.back();
  });

  app.on('visible', function () { s.render(); schedule(); });
  app.on('focus', function () { s.render(); });
  // A hidden or closing window keeps no typed secret and no pairing it was asked about.
  let cancelling = 0;
  let closing = false;

  function hide() {
    if (s.view !== 'pin' && s.view !== 'wifi_password' && s.view !== 'bluetooth') return false;
    if (sys.call('settings.do', 'hide', null) === 'cancel') cancelling++;
    return true;
  }

  s.hidden = function () {
    stopTimers();
    if (hide()) s.back();
  };
  // While a pairing is being turned down the window stays, for a few seconds at most.
  s.close = function () {
    stopTimers();
    const left = hide();
    if (closing || !cancelling) return true;
    closing = true;
    if (left) s.back();
    sys.call('timer.after', 5000, function () { sys.call('ui.close'); });
    return false;
  };
  sys.call('ui.on', 'settings.pairing', function () {
    if (cancelling) cancelling--;
    if (closing && !cancelling) sys.call('ui.close');
    else if (s.view === 'bluetooth') s.render();
  });
  app.on('hidden', s.hidden);
  app.on('close', s.close);

  s.retranslate();
  enter('home', {});
}());
