(function () {
  settings.register('cutout', 'Configure cutout', function (model) {
    const prefs = model.prefs || {};
    const number = function (value) { return /^-?[0-9]+$/.test(value) ? '' : settings.text('A number is required'); };
    settings.dialog({
      title: settings.text('Configure cutout'),
      fields: [
        { name: 'x', label: 'X', value: String(prefs.cutout_x || 0), validate: number },
        { name: 'y', label: 'Y', value: String(prefs.cutout_y || 0), validate: number },
        { name: 'width', label: 'Width', value: String(prefs.cutout_w || 0), validate: function (v) { return /^[0-9]+$/.test(v) ? '' : settings.text('Value is out of range'); } },
        { name: 'height', label: 'Height', value: String(prefs.cutout_h || 0), validate: function (v) { return /^[0-9]+$/.test(v) ? '' : settings.text('Value is out of range'); } }
      ],
      actions: [{ id: 'apply', label: settings.text('Apply'), kind: 'filled' },
        { id: 'cancel', label: settings.text('Cancel'), kind: 'cancel' }]
    }, function (result) {
      if (!result || result.id !== 'apply') { settings.open('display'); return; }
      const values = result.values || {};
      try { sys.call('settings.set_cutout', Number(values.x), Number(values.y), Number(values.width), Number(values.height)); settings.open('display'); }
      catch (e) { settings.fail('Value is out of range'); }
    });
  });
}());
