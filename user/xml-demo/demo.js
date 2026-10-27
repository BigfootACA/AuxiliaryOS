const value = sys.call('ui.find', 'value');
const slider = sys.call('ui.find', 'slider');
const action = sys.call('ui.find', 'action');

function showLevel(event) {
    const level = sys.call('ui.value', slider);
    sys.call('ui.text', value, String(level));
    sys.call('ui.class', action, level > 50 ? 'action hot' : 'action');
}

function close(event) {
    sys.call('ui.close');
}

const changedListener = sys.call('ui.on', 'changed', showLevel);
const closeListener = sys.call('ui.on', 'close', close);
showLevel(null);
