(function () {
  settings.register('applications', 'Applications', function (model) {
    const apps = model.applications || [];
    if (!apps.length) { settings.row('No installed applications'); return; }
    settings.virtual(apps, function (app) {
      return { label: app.label || app.name || app.id || 'Application',
        detail: app.id || app.version || '' };
    }, function () {});
  });
}());
