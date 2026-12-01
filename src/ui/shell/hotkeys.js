(function () {
  'use strict';
  const shell = window.rbShell, el = rb.el;
  const reserved = 'Ctrl+Alt+Shift+R';
  const named = {
    ArrowLeft: 'Left', ArrowRight: 'Right', ArrowUp: 'Up', ArrowDown: 'Down',
    Space: 'Space', Semicolon: ';', Equal: '=', Comma: ',', Minus: '-', Period: '.', Slash: '/',
    Backquote: '`', BracketLeft: '[', Backslash: '\\', BracketRight: ']', Quote: "'",
    NumpadAdd: '=', NumpadSubtract: '-',
  };

  function chord(e) {
    const code = e.code;
    if (e.metaKey || e.isComposing) return null;
    const fn = /^F(?:[1-9]|1\d|2[0-4])$/.test(code);
    if (!e.ctrlKey && !e.altKey && !fn) return null;
    const alpha = /^(?:Key([A-Z])|(?:Digit|Numpad)([0-9]))$/.exec(code);
    const literal = /^(?:Backspace|Tab|Enter|Escape|PageUp|PageDown|End|Home|Insert|Delete)$/.test(code);
    const key = named[code] || (alpha ? alpha[1] || alpha[2] : fn || literal ? code : '');
    if (!key) return null;
    return (e.ctrlKey ? 'Ctrl+' : '') + (e.altKey ? 'Alt+' : '') + (e.shiftKey ? 'Shift+' : '') + key;
  }

  function render(config) {
    const defaults = shell.catalog.defaultHotkeys || {};
    const custom = config.hotkeys || {};
    const bindings = Object.assign({}, defaults, custom);
    const commands = (shell.catalog.commands || []).filter(function (c) { return c.name !== 'none'; });
    const labels = new Map(commands.map(function (c) { return [c.name, c.title]; }));
    const table = el('table', { class: 'hotkey-table' }, [
      el('thead', null, [el('tr', null, [el('th', { text: 'Команда' }), el('th', { text: 'Сочетание' }), el('th')])]),
    ]);
    const help = el('p', { class: 'sub', role: 'status', text: 'Нажмите на сочетание, затем нажмите нужные клавиши.' });
    const body = el('tbody');
    let recording, pressed;

    function stop() {
      if (recording) recording.button.textContent = recording.text;
      recording = null;
      pressed = null;
      rb.call('ui.hotkeys.capture', { on: false }).catch(function () {});
    }

    function record(command, button, text) {
      stop();
      help.classList.remove('hotkey-conflict');
      help.textContent = 'Нажмите сочетание клавиш или Esc для отмены.';
      recording = { command: command, button: button, text: text };
      button.textContent = 'Запись…';
      rb.call('ui.hotkeys.capture', { on: true }).catch(function () {});  // native accelerators off while recording
    }

    function bind(value) {
      const row = recording;
      if (!row) return;
      const existing = bindings[value];
      let conflict;
      if (value === reserved) conflict = 'Это сочетание зарезервировано для сброса интерфейса';
      else if (/^Ctrl\+[1-9]$/.test(value) && !existing) conflict = 'Это сочетание переключает вкладки';
      else if (existing && existing !== 'none' && existing !== row.command) conflict = 'Уже назначено: ' + (labels.get(existing) || existing);
      if (conflict) {
        help.textContent = conflict;
        help.classList.add('hotkey-conflict');
        return;
      }
      stop();
      shell.customize.edit(function (draft) {
        const keys = Object.assign({}, draft.hotkeys);
        Object.keys(bindings).forEach(function (key) {
          if (bindings[key] !== row.command || key === value) return;
          if (defaults[key]) keys[key] = 'none';
          else delete keys[key];
        });
        if (defaults[value] === row.command) delete keys[value];
        else keys[value] = row.command;
        draft.hotkeys = keys;
      });
    }

    commands.forEach(function (c) {
      const keys = Object.keys(bindings).filter(function (key) { return bindings[key] === c.name; });
      const text = keys.join(' · ') || 'Не назначено';
      const button = el('button', { text: text, onclick: function () { record(c.name, button, text); }, onblur: stop });
      button.addEventListener('keydown', function (e) {
        if (!recording || e.isComposing) return;
        e.preventDefault();
        e.stopPropagation();
        if (e.key === 'Escape' && !e.ctrlKey && !e.altKey && !e.shiftKey) { stop(); return; }
        const value = chord(e);
        if (value && !e.repeat) { pressed = e.code; bind(value); }
        else if (!['Shift', 'Control', 'Alt', 'Meta'].includes(e.key)) {
          help.textContent = 'Используйте Ctrl, Alt или функциональную клавишу.';
          help.classList.add('hotkey-conflict');
        }
      });
      button.addEventListener('keyup', function (e) {
        // CEF may consume the raw keydown for an existing native shortcut.
        if (!recording || e.code === pressed || e.isComposing) return;
        const value = chord(e);
        if (!value) return;
        e.preventDefault();
        e.stopPropagation();
        bind(value);
      });
      body.append(el('tr', null, [
        el('td', { text: c.title }), el('td', null, [button]),
        el('td', null, [el('button', { text: 'Сбросить', onclick: function () {
          shell.customize.edit(function (draft) {
            draft.hotkeys = Object.fromEntries(Object.entries(draft.hotkeys || {}).filter(function (entry) {
              return entry[1] !== c.name && defaults[entry[0]] !== c.name;
            }));
          });
        } })]),
      ]));
    });
    table.append(body);
    return el('div', null, [help, commands.length ? table : el('p', { text: 'нет данных' })]);
  }

  shell.hotkeys = { render: render };
})();
