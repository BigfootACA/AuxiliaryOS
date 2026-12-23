(function () {
  settings.register('input', 'Input devices', function (model) {
    const sources = model.input || [];
    if (!sources.length) {
      settings.row('No input source observed', 'Input sources are reported after they generate an event.');
      return;
    }
    settings.virtual(sources, function (source) {
      return { label: source.label || 'Input device',
        detail: ('%04x:%04x bus %04x, %s events\nversion %04x, sequence %s, last %s ms')
          .replace('%04x', Number(source.vendor || 0).toString(16).padStart(4, '0'))
          .replace('%04x', Number(source.product || 0).toString(16).padStart(4, '0'))
          .replace('%04x', Number(source.bustype || 0).toString(16).padStart(4, '0'))
          .replace('%s', String(source.events || 0))
          .replace('%04x', Number(source.version || 0).toString(16).padStart(4, '0'))
          .replace('%s', String(source.sequence || 0))
          .replace('%s', String(source.timestamp_ms || 0)) };
    });
  });
}());
