// Shared page helpers: widgets, generated rows, translation and navigation.

(function () {
  const lists = {};
  let sequence = 0;

  function t(message) { return tr(message); }

  // Translate the template first; the data is placed afterwards and never translated.
  function format(template) {
    const args = Array.prototype.slice.call(arguments, 1);
    let next = 0;
    return t(template).replace(/%(0(\d))?(lld|llu|zu|s|u|d|%)/g, function (all, pad, width, kind) {
      if (kind === '%') return '%';
      let value = String(args[next++]);
      while (width && value.length < Number(width)) value = '0' + value;
      return value;
    });
  }

  function el(name) { return sys.call('ui.find', name); }
  function text(name, value) { sys.call('ui.text', el(name), value); }
  function show(name, visible) { sys.call('ui.visible', el(name), !!visible); }

  function status(page, value) {
    text(page + '_status', value || '');
    show(page + '_status', value);
  }

  function create(list, item, kind) {
    const name = 'row_' + (++sequence);
    const object = sys.call('ui.create', list, 'm3_list_item', name);
    const row = { object: object, kind: kind, name: name };
    if (item.sub !== undefined) sys.call('ui.class', object, 'two-line');
    if (item.toggle) {
      row.toggle = sys.call('ui.create', object, 'lv_switch', name + '_switch');
      sys.call('ui.listen', row.toggle, 'value_changed', 'on_row_switch', item.key);
    }
    sys.call('ui.listen', object, 'clicked', 'on_row', item.key);
    return row;
  }

  // Rows are updated in place, which keeps the scroll position and keyboard focus.
  function rows(listName, items) {
    const list = el(listName);
    const state = lists[listName] || (lists[listName] = { rows: [], items: [] });
    const kinds = items.map(function (item) {
      return (item.sub !== undefined ? 's' : '') + (item.toggle ? 't' : '');
    });
    let kept = 0;
    while (kept < state.rows.length && kept < items.length && state.rows[kept].kind === kinds[kept]) kept++;
    while (state.rows.length > kept) sys.call('ui.remove', state.rows.pop().object);
    state.items = items;
    for (let i = 0; i < items.length; i++) {
      const item = items[i];
      item.key = listName + '/' + i;
      const row = i < state.rows.length ? state.rows[i] : (state.rows[i] = create(list, item, kinds[i]));
      const title = (item.selected ? '\u2713 ' : '') + item.title;
      sys.call('ui.text', row.object, item.sub !== undefined ? title + '\n' + item.sub : title);
      sys.call('ui.checked', row.object, !!item.selected);
      sys.call('ui.enabled', row.object, item.enabled !== false);
      if (row.toggle) sys.call('ui.checked', row.toggle, !!item.on);
    }
    return state.rows;
  }

  function item(key) {
    const at = String(key).lastIndexOf('/');
    const state = lists[String(key).slice(0, at)];
    return state ? state.items[Number(String(key).slice(at + 1))] : null;
  }

  function rowObject(listName, index) {
    const state = lists[listName];
    return state && state.rows[index] ? state.rows[index].object : null;
  }

  function choices(listName, values, current, choose) {
    return rows(listName, values.map(function (value) {
      return {
        title: value[1], selected: value[0] === current,
        run: function () { choose(value[0]); }
      };
    }));
  }

  globalThis.settings = {
    pages: {},
    view: 'home',
    params: {},
    t: t,
    format: format,
    el: el,
    text: text,
    show: show,
    status: status,
    rows: rows,
    item: item,
    rowObject: rowObject,
    choices: choices,
    get: function (section) { return sys.call('settings.get', section); },
    render: function () {
      const page = settings.pages[settings.view];
      if (page) page(settings.params);
    },
    // One change, then the page again with whatever message the change left.
    act: function (action, args) {
      const next = sys.call('settings.do', action, args || null);
      if (next === 'tick') settings.tick();
      settings.render();
      return next;
    },
    open: function (view, params) { nav.push(view, params || {}); },
    back: function () { if (settings.view !== 'home') nav.pop(); }
  };
}());
