(function () {
  function securityLabel(value) {
    return ({sae: 'WPA3', 'psk-sha256': 'WPA2-SHA256', psk: 'WPA2',
      'psk-tkip': 'WPA/WPA2 (legacy TKIP)', open: 'Open', unsupported: 'Unsupported security'})[value] || value || 'Unknown';
  }
  settings.register('wifi', 'Wi-Fi', function (model) {
    const wifi = model.wifi || {};
    if (!wifi.present) { settings.row('Wi-Fi service unavailable', 'No wireless interface is published over ipcbus.'); return; }
    if (wifi.valid) settings.row((wifi.interface || 'Wi-Fi') + ': ' + (wifi.state || 'Unknown'),
      (wifi.authentication || 'Idle') + (wifi.ssid ? ' · ' + wifi.ssid : ''));
    settings.action('Scan for networks', function () {
      try { sys.call('settings.wifi_scan'); settings.open('wifi'); }
      catch (e) { settings.fail('Scan failed'); }
    }, wifi.scanning ? 'Scanning...' : 'Look for nearby access points.');
    if (wifi.claimed || wifi.authorized) settings.action('Disconnect', function () {
      try { sys.call('settings.wifi_disconnect'); settings.open('wifi'); }
      catch (e) { settings.fail('Disconnect failed'); }
    });
    settings.section('Networks');
    const aps = wifi.aps || [];
    if (!aps.length) { settings.row(wifi.results_valid ? 'No networks found' : 'No scan results'); return; }
    settings.virtual(aps, function (ap) {
      return { label: ap.ssid || 'Hidden network', detail: securityLabel(ap.security) +
        ', ' + (ap.frequency || 0) + ' MHz, ' + Math.round((ap.signal_mbm || 0) / 100) + ' dBm' };
    }, function (ap, index) {
      if (ap.security === 'unsupported' || !ap.ssid) { settings.fail('This network is not supported'); return; }
      if (ap.open) {
        try { sys.call('settings.wifi_connect', index); settings.open('wifi'); }
        catch (e) { settings.fail('Connect failed'); }
      } else {
        settings.open('wifi-password', { index: index, ssid: ap.ssid, security: ap.security });
      }
    });
  });
}());
