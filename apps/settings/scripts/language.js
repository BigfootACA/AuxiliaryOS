(function () {
  settings.register('language', 'Language', function (model) {
    const current = (model.prefs || {}).language;
    for (const locale of model.locales || []) settings.choice(locale.name || locale.code,
      locale.code === current, function () {
        try { sys.call('settings.set_language', locale.code); settings.open('language'); }
        catch (e) { settings.fail('Language update failed'); }
      });
  });
}());
