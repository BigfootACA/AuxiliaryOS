// Pages over the system services: network, performance, logging, boot, firmware,
// security, storage, notifications, information and vibration.

(function () {
  const s = globalThis.settings;
  const t = s.t;

  function information(view) {
    return function () {
      const data = s.get(view);
      s.status(view, data.status);
      s.rows(view + '_list', data.items.map(function (entry) {
        return { title: entry.label, sub: entry.detail || undefined };
      }));
    };
  }

  s.pages.input = information('input');
  s.pages.network = information('network');
  s.pages.system = information('system');

  function fact(title, value) { return { title: t(title), sub: value }; }

  s.pages.about = function () {
    const data = s.get('about');
    s.status('about', data.status);
    s.text('about_release', data.sysname + ' ' + data.release);
    s.rows('about_list', [fact('Architecture', data.machine), fact('Hostname', data.nodename),
      fact('Processor', data.cpu_name || '--')]);
  };

  // --- Wi-Fi ---

  const states = { idle: 'Idle', authenticating: 'Authenticating', authenticated: 'Authenticated',
    associating: 'Associating', associated: 'Associated' };
  const authentications = { idle: 'Not connected', scanning: 'Scanning',
    authenticating: 'Authenticating', associating: 'Associating',
    'four-way': 'Four-way handshake', connected: 'Connected', reconnecting: 'Reconnecting' };
  const securities = { sae: 'WPA3', 'psk-sha256': 'WPA2-SHA256', psk: 'WPA2',
    'psk-tkip': 'WPA/WPA2 (legacy TKIP)', open: 'Open', unsupported: 'Unsupported security' };

  function known(table, key) {
    return table[key] ? t(table[key]) : (key || t('Unknown'));
  }

  function security(key) { return t(securities[key] || 'Unknown'); }

  s.pages.wifi = function () {
    const wifi = s.get('wifi');
    s.status('wifi', wifi.status);
    if (!wifi.present) {
      s.rows('wifi_link', [{ title: t('Wi-Fi service unavailable'),
        sub: t('No wireless interface is published over ipcbus.') }]);
      s.rows('wifi_networks', []);
      s.show('s_networks', false);
      return;
    }
    s.show('s_networks', true);
    const link = [];
    if (wifi.valid) {
      link.push({ title: wifi.interface + ': ' + known(states, wifi.state),
        sub: known(authentications, wifi.authentication) + (wifi.ssid ? ' \u00b7 ' + wifi.ssid : '') });
      if (wifi.error) link.push({ title: t('Connection error'),
        sub: s.format('Connect failed: %s', wifi.error) });
    }
    link.push({
      id: 'scan', title: t('Scan for networks'),
      sub: t(wifi.scanning ? 'Scanning...' : 'Look for nearby access points.'),
      buttons: [{ label: t('Scan'), run: function () { s.act('wifi.scan'); } }]
    });
    const busy = wifi.valid && ((wifi.authentication && wifi.authentication !== 'idle') ||
      (wifi.state && wifi.state !== 'idle'));
    if (wifi.claimed || wifi.authorized || busy) link.push({
      id: 'disconnect', title: t('Disconnect'), sub: t('Release the current wireless connection.'),
      buttons: [{ label: t('Disconnect'), run: function () { s.act('wifi.disconnect'); } }]
    });
    s.rows('wifi_link', link);

    let networks;
    if (wifi.scanning && (!wifi.results_valid || !wifi.items.length))
      networks = [{ title: t('Scanning...') }];
    else if (!wifi.results_valid)
      networks = [{ title: t('No scan results'), sub: t('Start a scan to find nearby networks.') }];
    else if (!wifi.items.length)
      networks = [{ title: t('No networks found') }];
    else networks = wifi.items.map(function (ap) {
      return {
        id: ap.key, title: (ap.open ? '' : '\uf023 ') + (ap.ssid || t('Hidden network')),
        sub: security(ap.security) + ', ' + ap.frequency + ' MHz, ' +
          Math.round(ap.signal_mbm / 100) + ' dBm',
        run: function () {
          if (s.act('wifi.select', { name: ap.key }) === 'password') s.open('wifi_password');
        }
      };
    });
    s.rows('wifi_networks', networks);
  };

  s.pages.wifi_password = function () {
    const ap = s.get('wifi_ap');
    const sae = ap.security === 'sae';
    s.status('wifi_password', ap.status);
    s.text('wifi_password_bar', s.format('Connect to %s', ap.ssid || t('Wi-Fi network')));
    s.rows('wifi_password_list', [{ title: ap.ssid || t('Hidden network'), sub: security(ap.security) }]);
    sys.call('ui.placeholder', s.el('password'),
      t(sae ? '1 to 255 bytes' : '8 to 63 characters or 64 hex digits'));
    s.text('password_help', t(sae ? 'WPA3 accepts a password of 1 to 255 UTF-8 bytes.' :
      'WPA2 uses a passphrase of 8 to 63 UTF-8 bytes or a 64-digit hexadecimal PSK.'));
  };

  // The passphrase is read, sent and scrubbed natively; only the outcome comes back.
  s.connect = function () {
    if (s.view !== 'wifi_password') return;
    if (s.act('wifi.connect') === 'connected') s.back();
  };

  // --- Performance ---

  function frequency(hz) {
    if (hz >= 1e9) {
      const hundredths = Math.floor(hz / 1e7);
      return Math.floor(hundredths / 100) + '.' + String(hundredths % 100).padStart(2, '0') + ' GHz';
    }
    return hz > 0 ? Math.floor(hz / 1e6) + ' MHz' : '-';
  }

  function policyName(policy) {
    return t(policy.devfreq ? 'Device' : 'CPU policy') + ' ' + policy.device;
  }

  s.pages.performance = function () {
    const data = s.get('dvfs');
    s.status('performance', data.status);
    if (!data.items.length) {
      s.rows('performance_list', [{ title: t('No DVFS policies'),
        sub: t('No CPU or device frequency policy is published over ipcbus.') }]);
      return;
    }
    s.rows('performance_list', data.items.map(function (policy) {
      return {
        id: [policy.device, policy.devfreq], title: policyName(policy),
        sub: policy.governor + ', ' + frequency(policy.current) + ' (' + frequency(policy.min) +
          '-' + frequency(policy.max) + ')',
        run: function () { s.open('governor', { device: policy.device, devfreq: policy.devfreq }); }
      };
    }));
  };

  s.pages.governor = function (params) {
    const data = s.get('dvfs');
    s.status('governor', data.status);
    let policy = null;
    for (const entry of data.items)
      if (entry.device === params.device && entry.devfreq === params.devfreq) policy = entry;
    if (!policy) { s.rows('governor_list', [{ title: t('Policy unavailable') }]); return; }
    if (!policy.choices.length) {
      s.rows('governor_list', [{ title: t('No governors available') }]);
      return;
    }
    s.rows('governor_list', policy.choices.map(function (name) {
      return {
        id: [policy.device, policy.devfreq, name], title: name, selected: name === policy.governor,
        run: function () {
          s.act('governor', { device: policy.device, value: policy.devfreq ? 1 : 0, name: name });
        }
      };
    }));
  };

  // --- Logging ---

  const levels = ['Emergency', 'Alert', 'Critical', 'Error', 'Warning', 'Notice', 'Info',
    'Debug', 'Verbose'];

  function level(value) { return t(levels[value] || 'Unknown'); }

  const noLog = function () {
    return [{ title: t('Logging service unavailable'),
      sub: t('No log service is published over ipcbus.') }];
  };

  s.pages.logging = function () {
    const log = s.get('log');
    s.status('logging', log.status);
    if (!log.present) { s.rows('logging_list', noLog()); return; }
    s.rows('logging_list', [
      { id: 'system', title: t('System log level'), sub: level(log.level),
        run: function () { s.open('log_level', { console: false }); } },
      { id: 'console', title: t('Console log level'), sub: level(log.console_level),
        run: function () { s.open('log_level', { console: true }); } },
      fact('Used entries', String(log.size)),
      fact('Capacity', String(log.capacity))
    ]);
  };

  s.pages.log_level = function (params) {
    const log = s.get('log');
    const console = !!params.console;
    s.status('log_level', log.status);
    s.text('log_level_bar', t(console ? 'Console log level' : 'System log level'));
    if (!log.present) { s.rows('log_level_list', noLog()); return; }
    const current = console ? log.console_level : log.level;
    s.rows('log_level_list', levels.slice(0, console ? 5 : 9).map(function (name, value) {
      return {
        id: [console, value], title: t(name), selected: value === current,
        run: function () { s.act(console ? 'console_level' : 'log_level', { value: value }); }
      };
    }));
  };

  // --- Boot entries and firmware ---

  s.pages.boot = function () {
    const boot = s.get('boot');
    s.status('boot', boot.status);
    if (!boot.present) {
      s.rows('boot_list', [{ title: t('Boot manager unavailable'),
        sub: t('No boot manager is published over ipcbus.') }]);
      return;
    }
    const entries = [{
      id: 'rescan', title: t('Rescan boot entries'), sub: s.format('Generation %llu', boot.generation),
      buttons: [{ label: t('Rescan'), run: function () { s.act('rescan'); } }]
    }];
    for (const entry of boot.items) entries.push({
      title: entry.label, sub: entry.bad ? t('Unavailable') : entry.detail
    });
    s.rows('boot_list', entries);
  };

  s.pages.firmware = function () {
    const info = s.get('firmware');
    s.status('firmware', info.status);
    if (!info.present) {
      s.rows('firmware_list', [{ title: t('Firmware information unavailable'),
        sub: t('No firmware table service is published over ipcbus.') }]);
      return;
    }
    const facts = [['Source', info.source], ['BIOS release', info.release],
      ['Table size', s.format('%zu bytes', info.table_size)], ['BIOS vendor', info.bios_vendor],
      ['BIOS version', info.bios_version], ['System vendor', info.system_vendor],
      ['Product', info.product], ['System version', info.version], ['Serial number', info.serial],
      ['Board vendor', info.board_vendor], ['Board name', info.board_name]];
    s.rows('firmware_list', facts.filter(function (entry) { return entry[1]; })
      .map(function (entry) { return fact(entry[0], entry[1]); }));
  };

  // --- Security and storage ---

  s.pages.security = function () {
    const data = s.get('security');
    s.status('security', data.status);
    const open = function () { s.open('lock'); };
    s.rows('security_list', [
      { id: 'lock', title: t('Lock screen'), sub: t(data.lock_enabled ? 'Enabled' : 'Disabled'),
        run: open },
      { id: 'pin', title: 'PIN', sub: t(data.pin_configured ? 'Configured' : 'Not configured'), run: open }
    ]);
    const secrets = [{ title: t('Secret service'), sub: data.secret }];
    if (data.migrating) secrets.push({ title: t('Secret migration pending'),
      sub: t('Stored secrets will move to the protected store.') });
    s.rows('secrets_list', secrets);
  };

  s.pages.storage = function () {
    const data = s.get('storage');
    s.status('storage', data.status);
    s.rows('storage_list', [
      data.present ? fact('Block device generation', data.blocks) :
        { title: t('Storage information unavailable'),
          sub: t('No block device service is published over ipcbus.') },
      { id: 'boot', title: t('Boot entries'), run: function () { s.open('boot'); } },
      { id: 'firmware', title: t('Firmware'), run: function () { s.open('firmware'); } }
    ]);
  };

  // --- Notifications ---

  const importances = ['Low', 'Normal', 'High'];

  function noNotifications(data) {
    return data.reason || t('No notification service is published over ipcbus.');
  }

  function channelName(channel) {
    return (channel.app || t('Notification')) + ' / ' + (channel.category || t('Default'));
  }

  s.pages.notifications = function () {
    const data = s.get('notifications');
    s.status('notifications', data.status);
    s.rows('notifications_info', data.present ? [] :
      [{ title: t('Notification service unavailable'), sub: noNotifications(data) }]);
    s.show('s_dnd', data.present);
    s.show('dnd_caption', data.present);
    s.show('s_channels', data.present);
    if (!data.present) {
      s.rows('dnd_list', []);
      s.rows('channels_list', []);
      return;
    }
    const mode = !data.dnd ? 0 : data.critical ? 1 : 2;
    const modes = ['Off', 'Priority only', 'Total silence'];
    s.choices('dnd_list', modes.map(function (name, value) { return [value, t(name)]; }), mode,
      function (value) { s.act('dnd', { value: value }); }, 'dnd');
    s.text('dnd_caption', t('Do not disturb') + ': ' + t(modes[mode]));
    s.rows('channels_list', data.items.length ? data.items.map(function (channel) {
      return {
        id: [channel.app, channel.category], title: channelName(channel),
        sub: t('Importance') + ': ' + t(importances[channel.importance] || 'Unknown') + '  ' +
          t('Bypass DND') + ': ' + t(channel.bypass ? 'Yes' : 'No'),
        run: function () { s.open('channel', { app: channel.app, category: channel.category }); }
      };
    }) : [{ title: t('No notification channels'),
      sub: t('Channels appear after an app sends a notification.') }]);
  };

  s.pages.channel = function (params) {
    const data = s.get('notifications');
    s.status('channel', data.status);
    let channel = null;
    for (const entry of data.items)
      if (entry.app === params.app && entry.category === params.category) channel = entry;
    s.show('s_importance', channel);
    s.show('s_channel_dnd', channel);
    if (!data.present || !channel) {
      s.rows('channel_info', [{ title: t('Notification channel unavailable'),
        sub: t('It may have disappeared when the notification service changed.') }]);
      s.rows('importance_list', []);
      s.rows('bypass_list', []);
      return;
    }
    const change = function (action, value) {
      s.act(action, { app: channel.app, category: channel.category, value: value });
    };
    s.rows('channel_info', [{ title: channelName(channel) }]);
    s.choices('importance_list', importances.map(function (name, value) { return [value, t(name)]; }),
      channel.importance, function (value) { change('importance', value); }, [channel.app, channel.category]);
    s.choices('bypass_list', [[true, t('Allow during Do Not Disturb')],
      [false, t('Follow Do Not Disturb')]], channel.bypass,
      function (value) { change('bypass', value ? 1 : 0); }, [channel.app, channel.category]);
  };

  // --- Vibration ---

  const strengths = [[30, 'Low'], [60, 'Medium'], [100, 'High']];

  s.pages.vibration = function () {
    const data = s.get('vibration');
    s.status('vibration', data.status);
    const active = data.kind === 'ready';
    const state = [];
    if (data.kind === 'background')
      state.push({ title: t('Vibration test requires the foreground window.') });
    else if (data.kind === 'checking')
      state.push({ title: t('Checking'), sub: t('Searching for compatible vibration devices.') });
    else if (active) state.push(fact('Device', data.device));
    else {
      if (data.kind === 'retry') {
        state.push({ title: t('Available'), sub: t('Device is ready. Retry to open it.') });
        state.push(fact('Device', data.device));
      } else {
        state.push({ title: t('Unavailable'),
          sub: data.reason || t('No input device publishes FF_RUMBLE over ipcbus.') });
      }
      if (data.can_retry) state.push({
        id: 'retry', title: t('Retry vibration test'), sub: t('Open a fresh foreground session.'),
        buttons: [{ label: t('Retry'), run: function () { s.act('vibration.retry'); } }]
      });
    }
    s.rows('vibration_list', state);
    s.show('vibration_active', active);
    const current = data.intensity <= 35 ? 30 : data.intensity <= 75 ? 60 : 100;
    s.choices('intensity_list', strengths.map(function (entry) { return [entry[0], t(entry[1])]; }),
      current, function (value) { s.act('vibration.intensity', { value: value }); }, 'intensity');
    s.text('single_row', t('Single vibration') + '\n' + t('A short pulse at the selected intensity.'));
    s.text('pattern_row', t('Pulse pattern') + '\n' + t('Three pulses with a pause between them.'));
  };
}());
