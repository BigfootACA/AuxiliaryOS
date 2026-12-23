(function () {
  settings.register('firmware', 'Firmware', function (model) {
    const info = model.firmware || {};
    if (!info.present) { settings.row('Firmware information unavailable', 'No firmware table service is published over ipcbus.'); return; }
    const facts = [['Source', info.source], ['BIOS release', info.release_valid ? info.release_major + '.' + info.release_minor : ''],
      ['Table size', String(info.table_size || 0) + ' bytes'], ['BIOS vendor', info.bios_vendor],
      ['BIOS version', info.bios_version], ['System vendor', info.system_vendor], ['Product', info.product],
      ['System version', info.version], ['Serial number', info.serial], ['Board vendor', info.board_vendor],
      ['Board name', info.board_name]];
    for (const fact of facts) if (fact[1]) settings.row(fact[0], String(fact[1]));
  });
}());
