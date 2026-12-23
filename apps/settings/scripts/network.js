(function () {
  settings.register('network', 'Network', function (model) {
    const interfaces = model.network || [];
    if (!interfaces.length) { settings.row('No network interfaces'); return; }
    settings.virtual(interfaces, function (item) {
      return { label: item.name || 'Interface',
        detail: (item.up ? 'UP' : 'DOWN') + (item.running ? ', RUNNING' : '') +
          ', MTU ' + (item.mtu || 0) + '\nIPv4 ' + (item.ipv4 || '--') +
          (item.netmask ? ' / ' + item.netmask : '') + '\nMAC ' + (item.mac || '--') };
    });
  });
}());
