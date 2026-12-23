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
        info.push({ id: 'confirm', title: t('Testing composition'),
          sub: t('Reconnect and confirm within 30 seconds. Otherwise the previous composition is restored.'),
          buttons: [{ label: t('Keep composition'), run: function () { s.act('usb.confirm'); } }] });
      } else info.push({ title: t('Composition change in progress') });
    }
    s.rows('usb_info', info);

    const editable = usb.managed && !usb.busy;
    const functions = usb.functions.map(function (entry) {
      const value = {
        id: entry.name, title: entry.name,
        sub: states[entry.state] ? t(states[entry.state]) : entry.state
      };
      if (editable) {
        const toggle = function () { s.act('usb.toggle', { name: entry.name }); };
        value.toggle = true;
        value.on = entry.selected;
        value.run = toggle;
        value.change = toggle;
      }
      return value;
    });
    if (editable && usb.editing) {
      functions.push({ id: 'test', title: t('Try selected functions'),
        sub: t('Reverts in 30 seconds unless confirmed.'),
        buttons: [{ label: t('Test composition'), run: function () { s.act('usb.test'); } }] });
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
      const act = function (action) {
        return function () { s.act(action, { value: lun.lun, name: lun.path }); };
      };
      const buttons = [{ label: t('Remove'), run: act('usb.remove') }];
      if (lun.removable && !lun.ejected) buttons.push({ label: t('Eject'), run: act('usb.eject') });
      luns.push({ id: [lun.lun, lun.path], title: title, sub: lun.path, buttons: buttons });
    }
    s.rows('usb_luns', luns);

    const option = function (title, on, action) {
      const flip = function () { s.act(action); };
      return { id: action, title: t(title), toggle: true, on: on, run: flip, change: flip };
    };
    const image = [
      option('Read-only', usb.read_only, 'usb.read_only'),
      option('Removable', usb.removable, 'usb.removable'),
      { id: 'image', title: t('Disk image'), sub: usb.image,
        buttons: [{ label: t('Choose image'), run: function () { s.act('usb.choose'); } }] }
    ];
    if (usb.has_image) image.push({ id: ['add', usb.image], title: t('New LUN'),
      buttons: [{ label: t('Add image'), run: function () { s.act('usb.add'); } }] });
    s.rows('usb_image', image);
  };
}());
