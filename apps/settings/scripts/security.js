(function () {
  settings.register('security', 'Security', function (model) {
    const prefs = model.prefs || {};
    const secret = model.secret || {};
    settings.action('Lock screen', function () { settings.open('lock'); }, prefs.lock_enabled ? 'Enabled' : 'Disabled');
    settings.action('PIN', function () { settings.open('lock'); }, prefs.pin_configured ? 'Configured' : 'Not configured');
    settings.section('Secrets');
    let status = 'Unavailable';
    if (secret.present) status = secret.error === 126 ? 'Locked' : (secret.error ? 'Unavailable' : 'Ready');
    settings.row('Secret service', status);
    if (secret.migrating) settings.row('Secret migration pending', 'Stored secrets will move to the protected store.');
  });
}());
