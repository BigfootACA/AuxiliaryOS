// Bluetooth adapters, devices and pairing.

(function () {
  const s = globalThis.settings;
  const t = s.t;
  let pairing = null;

  function call(adapter, method, args) {
    s.act('bluetooth', { adapter: adapter, method: method, arguments: args });
  }

  function named(title, address) { return t(title) + ' (' + address + ')'; }

  function connection(device) {
    return { Handle: device.Handle || 0, Connection: device.Connection || 0 };
  }

  s.pages.bluetooth = function () {
    const data = s.get('bluetooth');
    s.status('bluetooth', data.status);
    const state = data.state || {};
    const rows = [];
    const devices = [];
    // Devices that wait for a code; one field answers them in turn.
    const asking = [];

    const action = function (list, title, adapter, method, args, sub) {
      list.push({ id: [adapter, method, args], title: title, sub: sub,
        run: function () { call(adapter, method, args); } });
    };

    if (!data.available) {
      rows.push({ title: t('Bluetooth is unavailable'),
        sub: t('No Bluetooth service is published over ipcbus.') });
    } else {
      if (state.StoreError) rows.push({ title: t('Temporary pairing storage'),
        sub: t('Bonds are kept until restart while secure storage is unavailable.') });
      const adapters = state.Adapters || [];
      if (!adapters.length) rows.push({ title: t('No Bluetooth adapter'),
        sub: t('No Bluetooth radio was detected.') });
      for (const adapter of adapters) {
        const path = adapter.Path;
        if (!path) continue;
        rows.push({ title: adapter.Address || t('Bluetooth adapter') });
        action(rows, t(adapter.Powered ? 'Turn off' : 'Turn on'), path, 'SetPowered', !adapter.Powered);
        action(rows, t(adapter.Blocked ? 'Unblock radio' : 'Block radio'), path, 'SetBlocked',
          !adapter.Blocked);
        if (!adapter.Powered) continue;
        action(rows, t('Find devices'), path, 'StartDiscovery', null);
        action(rows, t('Stop discovery'), path, 'StopDiscovery', null);
        action(rows, t(adapter.Connectable ? 'Stop accepting connections' : 'Allow incoming connections'),
          path, 'SetConnectable', !adapter.Connectable);
      }
      for (const device of state.Devices || []) {
        const path = device.Adapter;
        const address = device.Address;
        if (!path || !address) continue;
        const bonded = device.Paired ? t('Bonded') : undefined;
        devices.push({ title: address });
        if (device.Connected) {
          action(devices, named('Disconnect', address), path, 'Disconnect', connection(device),
            t(device.Ready ? 'Input device ready' : 'Connected'));
          const pair = connection(device);
          pair.MITM = true;
          action(devices, named('Pair', address), path, 'Pair', pair, bonded);
        } else {
          action(devices, named('Connect', address), path, 'Connect',
            { Address: address, LE: !!device.LE, AddressType: device.AddressType || 0 }, bonded);
        }
        if (!device.Prompt) continue;
        const number = s.format('Pairing code: %06u', device.Value || 0);
        if (device.Prompt === 'PasskeyNotify') {
          devices.push({ title: number });
          continue;
        }
        const reply = connection(device);
        reply.Accept = true;
        if (device.Prompt === 'UserPasskeyRequest') {
          devices.push({ title: named('Confirm pairing', address),
            sub: t('Enter the code shown on the device') });
          asking.push({ path: path, address: address, args: reply });
        } else {
          action(devices, named('Confirm pairing', address), path, 'UserConfirmReply', reply,
            device.Prompt === 'UserConfirmRequest' ? number : t('Enter the code shown on the device'));
        }
        const reject = connection(device);
        reject.Accept = false;
        action(devices, t('Reject pairing'), path, 'UserConfirmReply', reject);
      }
    }
    s.rows('bluetooth_list', rows);
    s.rows('bluetooth_devices', devices);
    // A draft lasts as long as the adapter, handle and connection that asked for it.
    const same = pairing && asking.find(function (entry) {
      return entry.path === pairing.path && entry.args.Handle === pairing.args.Handle &&
        entry.args.Connection === pairing.args.Connection;
    });
    if (!same) sys.call('settings.do', 'bluetooth.clear', null);
    pairing = same || asking[0] || null;
    if (pairing) s.text('passkey_submit', named('Confirm pairing', pairing.address));
    s.show('passkey_box', pairing);
  };

  // The digits typed are read, checked, sent and scrubbed natively.
  s.passkey = function () {
    if (!pairing || s.view !== 'bluetooth') return;
    s.act('bluetooth.passkey', { adapter: pairing.path, handle: pairing.args.Handle,
      connection: pairing.args.Connection });
  };
}());
