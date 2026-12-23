(function () {
  const state = { stage: 0, values: [0, 0, 0, 0], input: '', replace: true, active: false };
  const labels = ['Cutout X position', 'Cutout Y position', 'Cutout width', 'Cutout height'];

  function signed() { return state.stage < 2; }
  function feedback(value) {
    settings.row(labels[state.stage], value || '-', value ? null : null);
  }
  function render() {
    settings.row(labels[state.stage], state.input || '-');
    settings.keypad(signed(), function (key) {
      if (key === 'cancel') {
        state.active = false;
        settings.open('display');
        return;
      }
      if (key === 'backspace') {
        if (state.replace) {
          state.input = '';
          state.replace = false;
        } else state.input = state.input.slice(0, -1);
      } else if (key === 'sign' && signed()) {
        state.input = state.input[0] === '-' ? state.input.slice(1) : '-' + state.input;
        state.replace = false;
      } else if (key >= '0' && key <= '9') {
        if (state.replace) {
          state.input = '';
          state.replace = false;
        }
        if (state.input.length < 11) state.input += key;
      } else if (key === 'submit') {
        let number;
        if (!state.input || state.input === '-') {
          settings.fail('A number is required');
          settings.open('cutout');
          return;
        }
        number = Number(state.input);
        if (!Number.isInteger(number) ||
            (signed() ? number < -2147483648 || number > 2147483647 :
              number < 0 || number > 100000)) {
          settings.fail('Value is out of range');
          settings.open('cutout');
          return;
        }
        state.values[state.stage] = number;
        if (state.stage < 3) {
          state.stage++;
          state.input = String(state.values[state.stage]);
          state.replace = true;
          settings.open('cutout');
          return;
        }
        try {
          sys.call('settings.set_cutout', state.values[0], state.values[1],
            state.values[2], state.values[3]);
          state.active = false;
          settings.open('display');
        } catch (e) {
          settings.fail('Value is out of range');
          settings.open('cutout');
        }
        return;
      } else return;
      settings.open('cutout');
    }, state.stage === 3 ? 'Apply' : 'Continue');
  }

  settings.register('cutout', 'Configure cutout', function (model) {
    if (!state.active) {
      const prefs = model.prefs || {};
      state.values = [Number(prefs.cutout_x || 0), Number(prefs.cutout_y || 0),
        Number(prefs.cutout_w || 0), Number(prefs.cutout_h || 0)];
      state.stage = 0;
      state.input = String(state.values[0]);
      state.replace = true;
      state.active = true;
    }
    render();
  });
}());
