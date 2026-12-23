(function () {
  settings.register('governor', 'Governor', function (model, params) {
    const index = params && typeof params.index === 'number' ? params.index : -1;
    const policy = (model.dvfs || [])[index];
    if (!policy) { settings.row('Policy unavailable'); return; }
    const choices = String(policy.available || '').split(/\s+/).filter(Boolean);
    if (!choices.length) { settings.row('No governors available'); return; }
    for (const governor of choices) settings.choice(governor, governor === policy.governor, function () {
      try { sys.call('settings.set_governor', index, governor); settings.open('governor', params); }
      catch (e) { settings.fail('Set governor failed'); }
    });
  });
}());
