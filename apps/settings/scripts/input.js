(function () {
  settings.register('input', 'Input devices', function () {
    settings.row('Input devices', 'Input sources are reported after they generate an event.');
    settings.row('No input source observed', 'The native window event bridge has not reported a source.');
  });
}());
