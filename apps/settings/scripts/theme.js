(function () {
  settings.register('theme', 'Theme', function (model) {
    const packs = model.themes || [];
    const current = model.prefs || {};
    if (!packs.length) {
      settings.row('Theme packs unavailable', current.theme || '');
      return;
    }
    settings.virtual(packs, function (pack) {
      return { label: pack.name || pack.id, detail: pack.appearance || '',
        selected: pack.id === current.theme_pack };
    }, function (pack) {
      try { sys.call('settings.set_theme', pack.id || pack.appearance || 'dark'); }
      catch (e) { settings.fail('Theme update failed'); return; }
      settings.open('theme');
    });
  });
}());
