(function () {
  settings.register('system', 'System', function (model) {
    const info = model.system || {};
    const facts = [['System', (info.sysname || '') + ' ' + (info.release || '')],
      ['Version', info.version], ['Node', info.nodename], ['Machine', info.machine],
      ['Processor', info.cpu_name || '--'], ['Logical CPUs', info.cpu_count],
      ['Memory', Math.round((info.memory_total_kib || 0) / 1024) + ' MiB total, ' +
        Math.round((info.memory_available_kib || 0) / 1024) + ' MiB available']];
    for (const fact of facts) settings.row(fact[0], String(fact[1] || '--'));
  });
}());
