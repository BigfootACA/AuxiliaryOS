(function () {
  settings.register('notification-channel', 'Notification channel', function (model, params) {
    const channels = (model.notifications || {}).channels || [];
    const index = params && typeof params.index === 'number' ? params.index : -1;
    const channel = channels[index];
    if (!channel) { settings.row('Notification channel unavailable'); return; }
    settings.row((channel.app || 'Notification') + ' / ' + (channel.category || 'Default'));
    settings.section('Importance');
    for (let importance = 0; importance < 3; importance++) settings.choice(
      ['Low', 'Normal', 'High'][importance], channel.importance === importance, function () {
        try { sys.call('settings.set_channel', channel.app || '', channel.category || '', importance, !!channel.bypass_dnd); settings.open('notifications'); }
        catch (e) { settings.fail('Set notification channel failed'); }
      });
    settings.section('Do not disturb');
    settings.choice('Allow during Do Not Disturb', !!channel.bypass_dnd, function () {
      try { sys.call('settings.set_channel', channel.app || '', channel.category || '', channel.importance, true); settings.open('notifications'); }
      catch (e) { settings.fail('Set notification channel failed'); }
    });
    settings.choice('Follow Do Not Disturb', !channel.bypass_dnd, function () {
      try { sys.call('settings.set_channel', channel.app || '', channel.category || '', channel.importance, false); settings.open('notifications'); }
      catch (e) { settings.fail('Set notification channel failed'); }
    });
  });
}());
