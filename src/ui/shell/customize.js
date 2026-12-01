(function () {
  'use strict';
  const shell = window.rbShell, el = rb.el;
  const zones = { top: 'Сверху', bottom: 'Снизу', left: 'Слева', right: 'Справа' };
  const sections = { layout: 'Компоновка', theme: 'Тема', templates: 'Шаблоны', hotkeys: 'Клавиши' };
  const editor = document.getElementById('customize');
  const historyLimit = 150;
  let draft, original, resetSaved = false, busy = false, section = 'layout', undoStack = [], redoStack = [];
  let popup, dropMark, issueList = [], nextEntry = 0;

  function clone(config) { return JSON.parse(JSON.stringify(config)); }

  function metadata() {
    const native = new Map((shell.catalog.components || []).map(function (c) { return [c.id, c]; }));
    return shell.registry.metadata().map(function (c) { return Object.assign({}, c, native.get(c.id)); });
  }

  function component(id) { return metadata().find(function (c) { return c.id === id; }); }
  function title(id) { return component(id)?.title || id; }
  function find(config, id) {
    for (const zone of shell.layout.edges) {
      const index = config.zones[zone].findIndex(function (entry) { return entry.id === id; });
      if (index >= 0) return { zone: zone, index: index, entry: config.zones[zone][index] };
    }
    return null;
  }

  function vertical(zone) { return zone === 'left' || zone === 'right'; }

  function closePopup() {
    popup?.remove();
    popup = null;
  }

  function historyPush(stack, value) {
    stack.push(value);
    if (stack.length > historyLimit) stack.shift();
  }

  function refresh(editorToo) {
    closePopup();
    shell.render(draft, true);
    if (editorToo !== false) render();
    else updateHistory();
  }

  function edit(change, editorToo) {
    if (busy || !draft) return false;
    const next = clone(draft);
    change(next);
    if (JSON.stringify(next) === JSON.stringify(draft)) return false;
    historyPush(undoStack, draft);
    redoStack = [];
    draft = next;
    refresh(editorToo);
    return true;
  }

  function undo() {
    if (!undoStack.length || busy) return;
    historyPush(redoStack, draft);
    draft = undoStack.pop();
    refresh();
  }

  function redo() {
    if (!redoStack.length || busy) return;
    historyPush(undoStack, draft);
    draft = redoStack.pop();
    refresh();
  }

  function enter() {
    if (draft) return;
    original = clone(shell.config());
    draft = clone(original);
    shell.closeDialog();
    undoStack = [];
    redoStack = [];
    resetSaved = false;
    section = 'layout';
    issueList = shell.issues();
    editor.hidden = false;
    shell.visibility();
    refresh();
    editor.querySelector('.section-tab.on')?.focus();
  }

  function finish(config, issues) {
    closePopup();
    shell.closeDialog();
    editor.hidden = true;
    editor.replaceChildren();
    draft = null;
    shell.adopt(config, issues);
    shell.visibility();
  }

  async function exit(apply) {
    if (!draft || busy) return false;
    busy = true;
    let saved = shell.config();
    try {
      if (apply || resetSaved) {
        const result = await rb.call('ui.config.set', { config: apply ? draft : original });
        saved = result.config;
        issueList = result.issues || [];
      }
    } catch (e) {
      shell.fail(e);
      return false;
    } finally {
      busy = false;
    }
    finish(saved, apply || resetSaved ? issueList : shell.issues());
    return true;
  }

  async function reset() {
    if (busy) return;
    busy = true;
    try {
      const result = await rb.call('ui.config.reset');
      resetSaved = true;
      historyPush(undoStack, draft);
      redoStack = [];
      draft = clone(result.config);
      issueList = result.issues || [];
    } catch (e) {
      shell.fail(e);
    } finally {
      busy = false;
      refresh();
    }
  }

  function occupied(config, id) {
    return Object.values(config.zones).some(function (entries) {
      return entries.some(function (entry) { return entry.component === id || entry.items?.includes(id); });
    });
  }

  function addEntry(config, zone, kind, componentId, index) {
    let id;
    do { id = 'entry-' + (++nextEntry); } while (find(config, id));
    const bar = { id: id, kind: kind, autohide: false };
    if (kind === 'panel') Object.assign(bar, { component: componentId, size: 240 });
    else {
      bar.items = [];
      if (vertical(zone)) bar.size = 180;
    }
    config.zones[zone].splice(index ?? config.zones[zone].length, 0, bar);
    return bar;
  }

  function add(zone, kind) {
    if (draft.zones[zone].length >= 6) return shell.hint('На одной стороне помещается до шести полос и панелей');
    if (kind === 'bar') return edit(function (config) { addEntry(config, zone, kind); });
    const panel = metadata().filter(function (c) { return c.panel && (c.multi || !occupied(draft, c.id)); });
    if (!panel.length) return shell.hint('Все панели уже размещены');
    shell.dialog('Добавить панель · ' + zones[zone].toLowerCase(), el('div', { class: 'row' }, panel.map(function (c) {
      return el('button', { text: c.title, onclick: function () {
        shell.closeDialog();
        edit(function (config) { addEntry(config, zone, kind, c.id); });
      } });
    })));
  }

  function clearMark() {
    if (dropMark) dropMark.node.classList.remove(dropMark.cls);
    dropMark = null;
  }

  function mark(node, cls) {
    node.classList.add(cls);
    dropMark = { node: node, cls: cls };
  }

  function position(node, axis, x, y, reverse) {
    const r = node.getBoundingClientRect();
    const after = axis ? y >= r.y + r.height / 2 : x >= r.x + r.width / 2;
    return Number(reverse ? !after : after);
  }

  function targetAt(payload, x, y, hit) {
    clearMark();
    if (!hit) return null;
    const trash = hit.closest('[data-remove-target]');
    if (trash && payload.type === 'item' && payload.entry) {
      mark(trash, 'drop-target');
      return { remove: true };
    }
    const zoneNode = hit.closest('[data-zone]');
    const box = hit.closest('[data-entry]');
    if (!zoneNode) return null;
    const zone = zoneNode.dataset.zone;
    const target = box && find(draft, box.dataset.entry);
    if (payload.type === 'entry' || component(payload.id)?.panel) {
      const reverse = zone === 'bottom' || zone === 'right';
      const after = box ? position(box, !vertical(zone), x, y, reverse) : 0;
      if (box) mark(box, after ? 'entry-after' : 'entry-before');
      else mark(zoneNode, 'drop-target');
      return { zone: zone, index: target ? target.index + after : draft.zones[zone].length };
    }
    if (!target || target.entry.kind !== 'bar') return null;
    const item = hit.closest('[data-item]');
    const after = item ? position(item, vertical(zone), x, y, false) : 0;
    if (item) mark(item, after ? 'item-after' : 'item-before');
    else mark(box, 'drop-target');
    return { zone: zone, entry: target.entry.id, index: item ? Number(item.dataset.itemIndex) + after : target.entry.items.length };
  }

  function drop(payload, target) {
    if (!target || busy) return;
    const meta = component(payload.id);
    const from = payload.entry && find(draft, payload.entry);
    const fromPanel = from && from.entry.kind === 'panel';
    const reject = function (message) { shell.hint(message); };
    if (target.remove) {
      if (meta?.mandatory) return reject('Компонент «' + meta.title + '» обязателен');
      return edit(function (config) {
        const source = find(config, payload.entry);
        if (fromPanel) config.zones[source.zone].splice(source.index, 1);
        else source.entry.items.splice(payload.index, 1);
      });
    }
    const zone = target.zone;
    if (payload.type === 'entry' || meta?.panel) {
      const moving = !!from && (payload.type === 'entry' || fromPanel);
      if (moving && vertical(zone) && from.entry.items?.some(function (id) { return component(id)?.horizontalOnly; })) {
        return reject('Эта полоса содержит компоненты только для горизонтального размещения');
      }
      if ((!moving || from.zone !== zone) && draft.zones[zone].length >= 6) return reject('На этой стороне уже шесть полос и панелей');
      return edit(function (config) {
        if (!moving) { addEntry(config, zone, 'panel', payload.id, target.index); return; }
        const source = find(config, payload.entry);
        const index = target.index - Number(source.zone === zone && source.index < target.index);
        config.zones[source.zone].splice(source.index, 1);
        if (source.entry.kind === 'bar') {
          if (vertical(zone)) source.entry.size = source.entry.size || 180;
          else delete source.entry.size;
        }
        config.zones[zone].splice(index, 0, source.entry);
      });
    }
    if (meta?.horizontalOnly && vertical(zone)) return reject('Этот компонент размещается только горизонтально');
    const to = find(draft, target.entry);
    if (payload.entry !== target.entry && to.entry.items.length >= 40) return reject('В полосе уже 40 компонентов');
    edit(function (config) {
      if (from) find(config, payload.entry).entry.items.splice(payload.index, 1);
      const index = target.index - Number(payload.entry === target.entry && payload.index < target.index);
      find(config, target.entry).entry.items.splice(index, 0, payload.id);
    });
  }

  function drag(e, payload) {
    if (e.button !== 0 || busy) return;
    closePopup();
    function done() { clearMark(); document.body.classList.remove('layout-dragging'); }
    shell.pointer(e, function (x, y, hit) {
      document.body.classList.add('layout-dragging');
      return targetAt(payload, x, y, hit);
    }, function (target, x, y, moved) {
      done();
      if (moved) drop(payload, target);
    }, done);
  }

  function removeEntry(id) {
    const bar = find(draft, id).entry;
    if (bar.items?.some(function (item) { return component(item)?.mandatory; })) {
      return shell.hint('Сначала переместите обязательные компоненты в другую полосу');
    }
    edit(function (config) {
      const source = find(config, id);
      config.zones[source.zone].splice(source.index, 1);
    });
  }

  function limits(bar) { return bar.kind === 'panel' ? [160, 640] : [40, 480]; }
  function sizeOf(bar) { return bar.size || (bar.kind === 'panel' ? 240 : 48); }
  function clampSize(bar, size) {
    const range = limits(bar);
    return Math.max(range[0], Math.min(range[1], Math.round(size)));
  }

  function entryOptions(button, bar, zone) {
    if (popup?.dataset.optionsFor === bar.id) { closePopup(); return; }
    closePopup();
    const auto = el('input', { type: 'checkbox', checked: bar.autohide, onchange: function (e) {
      edit(function (config) { find(config, bar.id).entry.autohide = e.target.checked; });
    } });
    const size = el('input', {
      type: 'number', value: sizeOf(bar), min: limits(bar)[0], max: limits(bar)[1], 'aria-label': 'Размер',
      onchange: function (e) {
        edit(function (config) { find(config, bar.id).entry.size = clampSize(bar, Number(e.target.value)); });
      },
    });
    popup = el('div', { class: 'entry-options', dataset: { optionsFor: bar.id } }, [
      el('label', null, [auto, 'Автоскрытие']),
      vertical(zone) || bar.kind === 'panel' ? el('label', null, ['Размер, пиксели ', size]) : null,
      el('button', { class: 'danger', text: 'Удалить', onclick: function () { removeEntry(bar.id); } }),
    ]);
    document.body.append(popup);
    const r = button.getBoundingClientRect();
    popup.style.left = Math.max(0, Math.min(r.left, innerWidth - popup.offsetWidth)) + 'px';
    popup.style.top = Math.max(0, Math.min(r.bottom, innerHeight - popup.offsetHeight)) + 'px';
    auto.focus();
  }

  function decorateEntry(box, bar, zone) {
    const grip = shell.button('grip', bar.kind === 'panel' ? 'Переместить панель' : 'Переместить полосу');
    grip.classList.add('entry-grip');
    grip.addEventListener('pointerdown', function (e) { drag(e, { type: 'entry', entry: bar.id }); });
    const options = shell.button('settings', 'Параметры полосы или панели', function () { entryOptions(options, bar, zone); });
    box.prepend(el('div', { class: 'entry-tools' }, [grip, options]));
    if (!vertical(zone) && bar.kind !== 'panel') return;
    const handle = el('div', { class: 'resize-entry', role: 'separator', tabindex: 0,
      'aria-label': 'Изменить размер', 'aria-orientation': vertical(zone) ? 'vertical' : 'horizontal' });
    const sign = zone === 'right' || zone === 'bottom' ? -1 : 1;
    function commit(size) {
      edit(function (config) { find(config, bar.id).entry.size = size; });
    }
    handle.addEventListener('pointerdown', function (e) {
      if (e.button !== 0) return;
      const start = vertical(zone) ? e.clientX : e.clientY;
      const initial = sizeOf(bar);
      shell.pointer(e, function (x, y) {
        const next = clampSize(bar, initial + ((vertical(zone) ? x : y) - start) * sign);
        box.style.setProperty('--entry-size', next + 'px');
        return next;
      }, function (size, x, y, moved) { if (moved && size != null) commit(size); }, function () {
        box.style.setProperty('--entry-size', initial + 'px');
      });
    });
    handle.addEventListener('keydown', function (e) {
      const keys = vertical(zone) ? ['ArrowLeft', 'ArrowRight'] : ['ArrowUp', 'ArrowDown'];
      if (!keys.includes(e.key)) return;
      e.preventDefault();
      commit(clampSize(bar, sizeOf(bar) + (e.key === keys[0] ? -8 : 8) * sign));
    });
    box.append(handle);
  }

  function decorateItem(node, id) {
    node.setAttribute('inert', '');
    const wrapper = el('div', { class: 'edit-item', title: title(id), dataset: { item: id, itemIndex: node.dataset.itemIndex } });
    delete node.dataset.item;
    delete node.dataset.itemIndex;
    if (node.classList.contains('flex')) wrapper.classList.add('flex');
    node.replaceWith(wrapper);
    wrapper.append(node, el('span', { class: 'edit-item-label', text: title(id) }));
    wrapper.addEventListener('pointerdown', function (e) {
      drag(e, {
        type: 'item', id: id, index: Number(wrapper.dataset.itemIndex),
        entry: wrapper.closest('[data-entry]').dataset.entry,
      });
    });
  }

  function decorateZone(box, zone) {
    if (!box.children.length) box.append(el('div', { class: 'empty-zone', text: zones[zone] }));
  }

  function moveTabs(zone) {
    const bar = draft.zones[zone].find(function (entry) { return entry.kind === 'bar' && entry.items.includes('tabs'); });
    if (bar) return;
    const dest = draft.zones[zone].find(function (entry) { return entry.kind === 'bar' && entry.items.length < 40; });
    if (!dest && draft.zones[zone].length >= 6) return shell.hint('На этой стороне нет места для вкладок');
    edit(function (config) {
      Object.values(config.zones).flat().forEach(function (entry) {
        if (entry.items) entry.items = entry.items.filter(function (id) { return id !== 'tabs'; });
      });
      (dest ? find(config, dest.id).entry : addEntry(config, zone, 'bar')).items.unshift('tabs');
    });
  }

  function layoutEditor() {
    const palette = el('div', { class: 'palette', dataset: { removeTarget: '' } });
    metadata().filter(function (c) { return c.multi || !occupied(draft, c.id); }).forEach(function (c) {
      const node = el('button', { text: c.title, dataset: { palette: c.id }, title: 'Перетащите в ' + (c.panel ? 'зону' : 'полосу') });
      node.addEventListener('pointerdown', function (e) { drag(e, { type: 'item', id: c.id }); });
      palette.append(node);
    });
    const tabSettings = draft.tabs || {};
    const width = el('input', { type: 'number', min: 120, max: 400, value: tabSettings.width ?? 190 });
    width.addEventListener('change', function () {
      const value = Math.max(120, Math.min(400, Number(width.value)));
      width.value = value;
      edit(function (config) { config.tabs.width = value; });
    });
    return el('div', { class: 'editor-layout' }, [
      el('div', { class: 'row' }, shell.layout.edges.map(function (zone) {
        return el('button', { text: 'Вкладки: ' + zones[zone].toLowerCase(), onclick: function () { moveTabs(zone); } });
      })),
      el('div', { class: 'row tab-options' }, [
        el('label', null, ['Ширина вкладки ', width]),
        ...[['showClose', 'Кнопка закрытия'], ['labels', 'Заголовки вкладок']].map(function (opt) {
          return el('label', null, [el('input', { type: 'checkbox', checked: tabSettings[opt[0]] !== false, onchange: function (e) {
            edit(function (config) { config.tabs[opt[0]] = e.target.checked; });
          } }), opt[1]]);
        }),
      ]),
      el('div', { class: 'zone-options' }, shell.layout.edges.map(function (zone) {
        return el('div', null, [
          el('strong', { text: zones[zone] }),
          el('div', { class: 'row' }, [
            el('button', { text: '+ Полоса', onclick: function () { add(zone, 'bar'); } }),
            el('button', { text: '+ Панель', onclick: function () { add(zone, 'panel'); } }),
          ]),
        ]);
      })),
      el('h2', { text: 'Палитра компонентов' }), palette,
      el('div', { class: 'trash', dataset: { removeTarget: '' }, text: 'Перетащите сюда компонент, чтобы убрать его' }),
    ]);
  }

  function themeEditor() {
    const theme = Object.assign({}, shell.theme.defaults, draft.theme);
    const controls = el('div', { class: 'theme-fields' });
    function change(key, value) {
      edit(function (config) { config.theme[key] = value; }, false);
    }
    function field(label, node) { return el('label', null, [el('span', { text: label }), node]); }
    function select(key, label, values) {
      const node = el('select', { onchange: function (e) { change(key, e.target.value); } }, Object.keys(values).map(function (id) {
        return el('option', { value: id, text: values[id] });
      }));
      node.value = theme[key];
      controls.append(field(label, node));
    }
    function input(key, label, type, props) {
      const node = el('input', Object.assign({ type: type, value: theme[key], checked: type === 'checkbox' && theme[key] }, props));
      node.addEventListener('input', function () {
        if (node.checkValidity() && (type !== 'number' || node.value !== '')) {
          change(key, type === 'number' ? Number(node.value) : type === 'checkbox' ? node.checked : node.value);
        }
      });
      controls.append(field(label, node));
    }

    select('mode', 'Режим', { system: 'Системный', light: 'Светлый', dark: 'Тёмный' });
    const presets = { blue: 'Синий', teal: 'Бирюзовый', violet: 'Фиолетовый', rose: 'Розовый', amber: 'Янтарный' };
    const accent = el('input', { type: 'color', value: shell.theme.accents[theme.accent]?.[0] || theme.accent });
    accent.addEventListener('input', function () { change('accent', accent.value); });
    controls.append(field('Акцент', el('div', { class: 'row' }, [accent, ...Object.keys(presets).map(function (key) {
      return el('button', { title: presets[key], 'aria-label': presets[key], class: 'swatch', style: '--swatch:' + shell.theme.accents[key][0],
        onclick: function () { accent.value = shell.theme.accents[key][0]; change('accent', accent.value); } });
    })])));
    input('font', 'Шрифт', 'text', { maxlength: 40, required: true });
    input('fontSize', 'Размер шрифта', 'number', { min: 10, max: 18 });
    select('density', 'Плотность', { compact: 'Компактная', normal: 'Обычная', comfortable: 'Свободная' });
    input('radius', 'Скругление', 'number', { min: 0, max: 16 });
    input('opacity', 'Непрозрачность полос', 'number', { min: .6, max: 1, step: .01 });
    input('animations', 'Анимации', 'checkbox');
    select('icons', 'Значки', { line: 'Контурные', glyph: 'Символы' });

    const names = { chrome: 'Полосы', surface: 'Подложка', panel: 'Панели', text: 'Текст', muted: 'Вторичный текст', line: 'Границы' };
    return el('div', null, [controls, ...['light', 'dark'].map(function (mode) {
      return el('fieldset', { class: 'override-fields' }, [
        el('legend', { text: mode === 'light' ? 'Цвета светлой темы' : 'Цвета тёмной темы' }),
        ...Object.keys(names).map(function (key) {
          const base = shell.theme.colors[mode][key];
          const value = el('input', { type: 'color', value: theme.colors?.[mode]?.[key] || base });
          function set(color) {
            edit(function (config) {
              const colors = config.theme.colors || (config.theme.colors = {});
              const overrides = colors[mode] || (colors[mode] = {});
              if (color) overrides[key] = color;
              else delete overrides[key];
            }, false);
          }
          value.addEventListener('input', function () { set(value.value); });
          return field(names[key], el('div', { class: 'row' }, [
            value, shell.button('reload', 'Вернуть цвет по умолчанию', function () { value.value = base; set(null); }),
          ]));
        }),
      ]);
    })]);
  }

  function updateHistory() {
    editor.querySelector('[data-undo]').disabled = !undoStack.length;
    editor.querySelector('[data-redo]').disabled = !redoStack.length;
  }

  function render() {
    const oldScroll = editor.querySelector('.editor-content')?.scrollTop || 0;
    const showIssue = function (issue) {
      return typeof issue === 'string' ? issue : [issue.path, issue.message || issue.text || issue.reason].filter(Boolean).join(' · ') || JSON.stringify(issue);
    };
    const content = el('div', { class: 'editor-content' }, [
      issueList.length ? el('ul', { class: 'note warn' }, issueList.map(function (issue) { return el('li', { text: showIssue(issue) }); })) : null,
      { layout: layoutEditor, theme: themeEditor, templates: function () { return shell.templates.render(draft); },
        hotkeys: function () { return shell.hotkeys.render(draft); } }[section](),
    ]);
    editor.replaceChildren(
      el('nav', { class: 'editor-tabs', 'aria-label': 'Настройка интерфейса' }, Object.keys(sections).map(function (id) {
        return el('button', { class: 'section-tab ' + (id === section ? 'on' : ''), 'aria-pressed': String(id === section), text: sections[id], onclick: function () {
          closePopup(); section = id; render(); editor.querySelector('.section-tab.on').focus();
        } });
      })),
      content,
      el('footer', { class: 'editor-actions row' }, [
        el('button', { text: 'Отменить шаг', title: 'Ctrl+Z', dataset: { undo: '' }, onclick: undo }),
        el('button', { text: 'Повторить', title: 'Ctrl+Y', dataset: { redo: '' }, onclick: redo }),
        el('button', { text: 'Стандартный интерфейс', onclick: reset }),
        el('button', { text: 'Отменить изменения', onclick: function () { exit(false); } }),
        el('button', { class: 'primary', text: 'Применить', onclick: function () { exit(true); } }),
      ]));
    content.scrollTop = oldScroll;
    updateHistory();
  }

  document.addEventListener('pointerdown', function (e) {
    if (popup && !popup.contains(e.target) && !e.target.closest('.entry-tools')) closePopup();
  });

  document.addEventListener('keydown', function (e) {
    if (!draft || e.defaultPrevented || e.isComposing || document.getElementById('shell-dialog').open) return;
    if (e.key === 'Escape' && popup) { e.preventDefault(); closePopup(); }
    if (!e.ctrlKey || e.altKey || e.metaKey) return;
    if (e.code === 'KeyZ' || e.code === 'KeyY') {
      e.preventDefault();
      if (e.code === 'KeyY' || e.shiftKey) redo();
      else undo();
    }
  });

  shell.customize = {
    enter: enter, exit: exit, undo: undo, redo: redo, edit: edit,
    active() { return !!draft; },
    config() { return draft; },
    externalConfig(config, issues) {
      if (draft && !busy) finish(config, issues);
      else if (!draft) shell.adopt(config, issues);
    },
    rerender() { if (draft) render(); },
    preview(config, issues) {
      if (!draft || busy) return;
      issueList = issues || [];
      if (!edit(function (next) { Object.assign(next, clone(config)); })) render();
    },
    decorateItem: decorateItem, decorateEntry: decorateEntry, decorateZone: decorateZone,
  };
})();
