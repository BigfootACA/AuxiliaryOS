(function () {
  function call(adapter, method, args) {
    try { sys.call('settings.bluetooth_action', adapter, method, args === undefined ? null : args); settings.open('bluetooth'); }
    catch (e) { settings.fail('Bluetooth action failed'); }
  }
  settings.register('bluetooth', 'Bluetooth', function (model) {
    const state = model.bluetooth || {};
    const adapters = state.Adapters || state.adapters || [];
    const devices = state.Devices || state.devices || [];
    if (!model.bluetooth_available) { settings.row('Bluetooth is unavailable', 'No Bluetooth service is published over ipcbus.'); return; }
    if (!adapters.length) settings.row('No Bluetooth adapter', 'No Bluetooth radio was detected.');
    for (const adapter of adapters) {
      const path = adapter.Path || adapter.path;
      if (!path) continue;
      settings.section(adapter.Address || adapter.address || 'Bluetooth adapter');
      const powered = !!(adapter.Powered || adapter.powered);
      settings.action(powered ? 'Turn off' : 'Turn on', function () {
        call(path, 'SetPowered', !powered);
      });
      settings.action(adapter.Blocked ? 'Unblock radio' : 'Block radio', function () {
        call(path, 'SetBlocked', !adapter.Blocked);
      });
      if (powered) {
        settings.action('Find devices', function () { call(path, 'StartDiscovery'); });
        settings.action('Stop discovery', function () { call(path, 'StopDiscovery'); });
        settings.action(adapter.Connectable ? 'Stop accepting connections' : 'Allow incoming connections',
          function () { call(path, 'SetConnectable', !adapter.Connectable); });
      }
    }
    for (const device of devices) {
      const adapter = device.Adapter || device.adapter;
      const address = device.Address || device.address;
      if (!adapter || !address) continue;
      settings.section(address);
      if (device.Connected) {
        settings.action('Disconnect (' + address + ')', function () {
          call(adapter, 'Disconnect', { Handle: device.Handle || 0, Connection: device.Connection || 0 });
        }, device.Ready ? 'Input device ready' : 'Connected');
        settings.action('Pair (' + address + ')', function () {
          call(adapter, 'Pair', { Handle: device.Handle || 0, Connection: device.Connection || 0, MITM: true });
        }, device.Paired ? 'Bonded' : '');
      } else {
        settings.action('Connect (' + address + ')', function () {
          call(adapter, 'Connect', { Address: address, LE: !!device.LE,
            AddressType: device.AddressType || 0 });
        }, device.Paired ? 'Bonded' : '');
      }
      const prompt = device.Prompt || device.prompt;
      if (prompt === 'PasskeyNotify') settings.row('Pairing code', String(device.Value || 0));
      if (prompt === 'UserConfirmRequest') settings.action('Confirm pairing', function () {
        call(adapter, 'UserConfirmReply', { Handle: device.Handle || 0,
          Connection: device.Connection || 0, Accept: true });
      }, 'Pairing code: ' + String(device.Value || 0));
      if (prompt === 'UserPasskeyRequest') settings.action('Enter pairing code', function () {
        settings.input('Passkey', '', function (value) {
          if (!/^[0-9]{6}$/.test(value)) { settings.fail('Enter six digits'); return; }
          try { call(adapter, 'UserConfirmReply', { Handle: device.Handle || 0,
            Connection: device.Connection || 0, Accept: true, Passkey: Number(value) }); }
          finally { settings.hideInput(); }
        }, function () { settings.hideInput(); }, true);
      });
      if (prompt) settings.action('Reject pairing', function () {
        call(adapter, 'UserConfirmReply', { Handle: device.Handle || 0,
          Connection: device.Connection || 0, Accept: false });
      });
    }
  });
}());
