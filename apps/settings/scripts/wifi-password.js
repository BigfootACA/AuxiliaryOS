(function () {
  settings.register('wifi-password', 'Connect to Wi-Fi', function (model, params) {
    const wifi = model.wifi || {};
    const index = params && typeof params.index === 'number' ? params.index : -1;
    const ap = (wifi.aps || [])[index];
    if (!ap) { settings.row('Network unavailable'); return; }
    settings.row(ap.ssid || 'Hidden network', ap.security || '');
    settings.dialog({
      title: settings.text('Connect to ' + (ap.ssid || 'Wi-Fi network')),
      fields: [{ name: 'password', label: settings.text('Passphrase'), password: true,
        validate: function (value) {
          const valid = ap.security === 'sae' ? value.length >= 1 && value.length <= 255 :
            ((value.length >= 8 && value.length <= 63) || /^[0-9a-fA-F]{64}$/.test(value));
          return valid ? '' : settings.text('Passphrase must be 8 to 63 UTF-8 bytes or 64 hex digits.');
        } }],
      actions: [{ id: 'connect', label: settings.text('Connect'), kind: 'filled' },
        { id: 'cancel', label: settings.text('Cancel'), kind: 'cancel' }]
    }, function (result) {
      if (!result || result.id !== 'connect') { settings.open('wifi'); return; }
      try { sys.call('settings.wifi_connect', index, (result.values || {}).password || ''); settings.open('wifi'); }
      catch (e) { settings.fail('Passphrase rejected'); }
    });
  });
}());
