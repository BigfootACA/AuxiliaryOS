(function () {
  settings.register('timezone', 'Time zone', function (model) {
    const current = Number((model.timezone || {}).current || 0);
    for (const zone of (model.timezone || {}).zones || []) settings.choice(zone.label,
      Number(zone.minutes) === current, function () {
        try { sys.call('settings.set_timezone', zone.minutes); settings.open('datetime'); }
        catch (e) { settings.fail('Time zone update failed'); }
      });
  });
}());
