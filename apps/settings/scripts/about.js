(function () {
  settings.register('about', 'About', function (model) {
    const info = model.system || {};
    settings.row('AuxiliaryOS', (info.sysname || 'AuxiliaryOS') + ' ' + (info.release || ''));
    settings.row('Architecture', info.machine || '--');
    settings.row('Hostname', info.nodename || '--');
    settings.row('Processor', info.cpu_name || '--');
  });
}());
