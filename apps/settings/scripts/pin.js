(function () {
  settings.register('pin', 'Enter new PIN', function () {
    settings.row('Set PIN', 'PIN values are held only by the secure dialog.');
    settings.dialog({
      title: settings.text('Set PIN'),
      fields: [
        { name: 'pin', label: settings.text('Enter new PIN'), password: true,
          validate: function (value) { return /^[0-9]{4,15}$/.test(value) ? '' : settings.text('PIN must contain at least 4 digits'); } },
        { name: 'confirm', label: settings.text('Confirm PIN'), password: true,
          validate: function (value) { return /^[0-9]{4,15}$/.test(value) ? '' : settings.text('PIN must contain at least 4 digits'); } }
      ],
      actions: [{ id: 'save', label: settings.text('Save PIN'), kind: 'filled' },
        { id: 'cancel', label: settings.text('Cancel'), kind: 'cancel' }]
    }, function (result) {
      if (!result || result.id !== 'save') { settings.open('lock'); return; }
      const values = result.values || {};
      if (values.pin !== values.confirm) { settings.fail('PINs do not match'); return; }
      try { sys.call('settings.set_pin', values.pin); settings.open('lock'); }
      catch (e) { settings.fail('PIN update failed'); }
    });
  });
}());
