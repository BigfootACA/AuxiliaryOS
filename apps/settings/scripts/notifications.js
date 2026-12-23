(function () {
  settings.register('notifications', 'Notifications', function (model) {
    const policy = model.notifications || {};
    if (!policy.present) { settings.row('Notification service unavailable', 'No notification service is published over ipcbus.'); return; }
    settings.section('Do not disturb');
    const mode = !policy.dnd ? 0 : (policy.dnd_allow_critical ? 1 : 2);
    for (const item of [['Off', false, true], ['Priority only', true, true], ['Total silence', true, false]]) {
      settings.choice(item[0], mode === (item[0] === 'Off' ? 0 : item[0] === 'Priority only' ? 1 : 2), function () {
        try { sys.call('settings.set_dnd', item[1], item[2]); settings.open('notifications'); }
        catch (e) { settings.fail('Set do not disturb failed'); }
      });
    }
    settings.section('Channels');
    const channels = policy.channels || [];
    if (!channels.length) { settings.row('No notification channels', 'Channels appear after an app sends a notification.'); return; }
    for (let index = 0; index < channels.length; index++) {
      const channel = channels[index];
      settings.action((channel.app || 'Notification') + ' / ' + (channel.category || 'Default'),
        function () { settings.open('notification-channel', { index: index }); },
        'Importance: ' + (['Low', 'Normal', 'High'][channel.importance] || 'Normal') +
        '  Bypass DND: ' + (channel.bypass_dnd ? 'Yes' : 'No'));
    }
  });
}());
