// USB gadget composition with its trial and confirmation, and the mass storage images.

(function () {
  const s = globalThis.settings;
  const t = s.t;
  const states = { selected: 'Selected', configured: 'Configured', disabled: 'Disabled',
    suspended: 'Suspended' };

  s.pages.usb = function () {
    const usb = s.get('usb');
    s.status('usb', usb.status);
    const info = [
      { title: t('Composition'), sub: usb.composition || t('Unavailable') },
      { title: t('Connection speed'), sub: usb.speed || t('Unknown') }
    ];
    if (usb.error) info.push({ title: '\uf071 ' + t('Last composition change'), sub: usb.error });
    if (usb.busy) {
      if (usb.can_confirm) {
        info.push({ title: t('Testing composition'),
          sub: t('Reconnect and confirm within 30 seconds. Otherwise the previous composition is restored.') });
        info.push({ title: t('Keep composition'), run: function () { s.act('usb.confirm'); } });
      } else info.push({ title: t('Composition change in progress') });
    }
    s.rows('usb_info', info);

    const editable = usb.managed && !usb.busy;
    const functions = usb.functions.map(function (entry) {
      const value = {
        title: entry.name,
        sub: states[entry.state] ? t(states[entry.state]) : entry.state
      };
      if (editable) {
        const toggle = function () { s.act('usb.toggle', { value: entry.index }); };
        value.toggle = true;
        value.on = entry.selected;
        value.run = toggle;
        value.change = toggle;
      }
      return value;
    });
    if (editable && usb.editing) {
      functions.push({ title: t('Try selected functions'),
        sub: t('Reverts in 30 seconds unless confirmed.') });
      functions.push({ title: t('Test composition'), run: function () { s.act('usb.test'); } });
    }
    s.rows('usb_functions', functions);

    if (!usb.managed) {
      s.rows('usb_luns', [{ title: t('Only an administrator can manage USB functions and disk images.') }]);
      s.rows('usb_image', []);
      return;
    }
    const luns = [];
    for (const lun of usb.luns) {
      const title = 'LUN ' + lun.lun + ' \u00b7 ' + t(lun.read_only ? 'Read-only' : 'Writable') +
        ' \u00b7 ' + t(lun.removable ? 'Removable' : 'Fixed') + (lun.ejected ? t(' \u00b7 Ejected') : '');
      luns.push({ title: title, sub: lun.path });
      if (lun.removable && !lun.ejected) luns.push({ title: t('Eject') + ' (LUN ' + lun.lun + ')',
        run: function () { s.act('usb.eject', { value: lun.lun }); } });
      luns.push({ title: t('Remove') + ' (LUN ' + lun.lun + ')',
        run: function () { s.act('usb.remove', { value: lun.lun }); } });
    }
    s.rows('usb_luns', luns);

    const option = function (title, on, action) {
      const flip = function () { s.act(action); };
      return { title: t(title), toggle: true, on: on, run: flip, change: flip };
    };
    const image = [
      option('Read-only', usb.read_only, 'usb.read_only'),
      option('Removable', usb.removable, 'usb.removable'),
      { title: t('Disk image'), sub: usb.image },
      { title: t('Choose image'), run: function () { s.act('usb.choose'); } }
    ];
    if (usb.has_image) image.push({ title: t('New LUN') + ': ' + t('Add image'),
      run: function () { s.act('usb.add'); } });
    s.rows('usb_image', image);
  };
}());
