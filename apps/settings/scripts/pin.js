(function () {
  const state = { stage: 'enter', first: '', input: '', active: false };

  function display() {
    const title = state.stage === 'confirm' ? 'Confirm PIN' : 'Enter new PIN';
    const masked = state.input.replace(/[0-9]/g, '•').split('').join(' ');
    settings.row(title, masked || '-');
    settings.keypad(false, function (key) {
      if (key === 'cancel') {
        state.active = false;
        settings.open('lock');
        return;
      }
      if (key === 'backspace') state.input = state.input.slice(0, -1);
      else if (key >= '0' && key <= '9' && state.input.length < 15) state.input += key;
      else if (key !== 'submit') return;
      if (key === 'submit') {
        if (state.input.length < 4) {
          settings.fail('PIN must contain at least 4 digits');
          settings.open('pin');
          return;
        }
        if (state.stage === 'enter') {
          state.first = state.input;
          state.input = '';
          state.stage = 'confirm';
          settings.open('pin');
          return;
        }
        if (state.first !== state.input) {
          settings.fail('PINs do not match');
          state.input = '';
          settings.open('pin');
          return;
        }
        try {
          sys.call('settings.set_pin', state.input);
          state.active = false;
          state.first = '';
          state.input = '';
          state.stage = 'enter';
          settings.open('lock');
        } catch (e) {
          settings.fail('PIN update failed');
          settings.open('pin');
        }
        return;
      }
      settings.open('pin');
    }, state.stage === 'confirm' ? 'Save PIN' : 'Continue');
  }

  settings.register('pin', 'Enter new PIN', function () {
    if (!state.active) {
      state.active = true;
      state.stage = 'enter';
      state.first = '';
      state.input = '';
    }
    display();
  });
}());
