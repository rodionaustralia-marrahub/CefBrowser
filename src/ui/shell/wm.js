(function () {
  'use strict';
  const shell = window.rbShell, el = rb.el;
  const layer = document.getElementById('panes');
  const modes = { single: 'Одна панель', split: 'Разделение', grid: 'Сетка', dwindle: 'Каскад', master: 'Главная панель' };
  let marked = null, interacting = false, lastRender;

  function tiles() {
    const state = shell.state('wm');
    return state.mode === 'single' || state.fullscreen ? [] : state.tiles || [];
  }

  function at(x, y) {
    if (shell.layout.viewport()?.hidden) return null;
    return tiles().find(function (t) { return x >= t.x && x < t.x + t.w && y >= t.y && y < t.y + t.h; });
  }

  function mark(tile) {
    marked = tile?.slot ?? null;
    layer.querySelectorAll('[data-slot]').forEach(function (node) {
      node.classList.toggle('target', marked !== null && node.dataset.slot === String(marked));
    });
  }

  function drop(tab, x, y) {
    const tile = at(x, y);
    if (!tile) return false;
    shell.send('wm.place', { tab: tab, slot: tile.slot });
    return true;
  }

  function bounds(node, r) {
    Object.assign(node.style, { left: r.x + 'px', top: r.y + 'px', width: r.w + 'px', height: r.h + 'px' });
    return node;
  }

  function pane(tile, state, tab) {
    const node = bounds(el('section', {
      class: 'pane' + (tile.slot === state.focus ? ' focused' : '') + (marked === tile.slot ? ' target' : ''),
      dataset: { slot: tile.slot },
    }), tile);
    if (!tile.tab) node.append(el('div', { class: 'pane-empty', text: 'Перетащите сюда вкладку' }));
    if (state.headers === false) return node;
    const text = tab ? shell.tabs.title(tab) : tile.tab ? 'нет данных' : 'Пустая панель';
    const grip = shell.button('grip', text, function () { shell.send('wm.focus', { slot: tile.slot }); });
    grip.classList.add('pane-grip');
    grip.append(tab ? shell.tabs.favicon(tab) : '', el('span', { class: 'pane-title', text: text }));
    const head = el('header', { class: 'pane-header' }, [grip]);
    head.style.height = Math.min(tile.h, state.header ?? 26) + 'px';
    if (tile.tab) head.append(shell.button('x', 'Закрыть панель', function () { shell.send('wm.remove', { slot: tile.slot }); }));
    head.addEventListener('pointerdown', function (e) {
      if (e.button !== 0 || !e.target.closest('.pane-grip')) return;
      interacting = true;
      function finish() { mark(null); interacting = false; render(); }
      shell.pointer(e, function (x, y) {
        const target = at(x, y);
        mark(target?.slot !== tile.slot ? target : null);
        return target;
      }, function (target, x, y, dragged) {
        finish();
        if (dragged && target && tile.slot !== target.slot) shell.send('wm.swap', { a: tile.slot, b: target.slot });
        else if (!dragged) shell.send('wm.focus', { slot: tile.slot });
      }, finish);
    });
    grip.addEventListener('click', function (e) { if (e.detail) e.stopImmediatePropagation(); }, true);
    node.append(head);
    return node;
  }

  function splitter(state, list) {
    if (list.length < 2 || state.mode === 'grid') return null;
    const area = shell.layout.viewport(), first = list[0], gap = list[1].x - first.x - first.w;
    if (!area || gap <= 0 || area.w <= gap) return null;
    const node = bounds(el('div', {
      class: 'splitter', role: 'separator', tabindex: 0, 'aria-orientation': 'vertical', 'aria-label': 'Ширина главной панели',
      'aria-valuemin': 20, 'aria-valuemax': 80, 'aria-valuenow': Math.round(state.ratio * 100),
    }), { x: first.x + first.w, y: first.y, w: gap, h: first.h });
    function ratio(value) { return Math.min(.8, Math.max(.2, value)); }
    node.addEventListener('keydown', function (e) {
      if (!['ArrowLeft', 'ArrowRight'].includes(e.key)) return;
      e.preventDefault();
      shell.send('wm.set', { ratio: ratio(state.ratio + (e.key === 'ArrowLeft' ? -.02 : .02)) });
    });
    node.addEventListener('pointerdown', function (e) {
      if (e.button !== 0) return;
      interacting = true;
      const start = e.clientX;
      let latest;
      function finish() { interacting = false; lastRender = null; render(); }
      shell.pointer(e, function (x) {
        latest = ratio(state.ratio + (x - start) / (area.w - gap));
        node.style.left = (area.x + latest * (area.w - gap)) + 'px';
        return latest;
      }, function (value, x, y, dragged) {
        finish();
        if (dragged && latest != null) shell.send('wm.set', { ratio: latest });
      }, finish);
    });
    return node;
  }

  function render() {
    if (interacting) return;
    const state = shell.state('wm'), list = tiles();
    const tabs = new Map(shell.state('tabs').tabs.map(function (t) { return [t.id, t]; }));
    const presentation = list.map(function (t) {
      const tab = tabs.get(t.tab);
      return tab ? [tab.title, tab.url, tab.favicon, tab.private, tab.internal] : null;
    });
    const key = JSON.stringify([list, state.mode, state.focus, state.headers, state.header, state.ratio, presentation]);
    if (key === lastRender) return;
    lastRender = key;
    const children = list.map(function (t) { return pane(t, state, tabs.get(t.tab)); });
    const split = splitter(state, list);
    if (split) children.push(split);
    const keepFocus = document.activeElement?.classList.contains('splitter');
    layer.replaceChildren(...children);
    if (keepFocus) split?.focus({ preventScroll: true });
  }

  function editWorkspace(workspace) {
    const input = el('input', { type: 'text', required: true, placeholder: 'Название', 'aria-label': 'Название', value: workspace?.name || '' });
    const form = el('form', { onsubmit: function (e) {
      e.preventDefault();
      const name = input.value.trim();
      if (!name) return;
      const cmd = workspace ? 'ws.rename' : 'ws.add';
      const args = workspace ? { id: workspace.id, name: name } : { name: name };
      rb.call(cmd, args).then(shell.closeDialog).catch(shell.fail);
    } }, [input, el('button', { type: 'submit', class: 'primary', text: 'Сохранить' })]);
    shell.dialog(workspace ? 'Переименовать рабочую область' : 'Новая рабочая область', form);
    input.focus();
    input.select();
  }

  function workspaceMenu() {
    const list = el('div', { class: 'workspace-list' });
    shell.dialog('Рабочие области', list);
    const off = shell.watch('wm', function (state) {
      const workspaces = state.workspaces || [];
      list.replaceChildren(...workspaces.map(function (ws) {
        return el('div', { class: 'row' }, [
          el('button', { class: ws.id === state.current ? 'primary' : '', text: ws.name, onclick: function () {
            rb.call('ws.switch', { id: ws.id }).then(shell.closeDialog).catch(shell.fail);
          } }),
          shell.button('settings', 'Переименовать', function () { editWorkspace(ws); }),
          el('button', { class: 'danger', text: 'Удалить', disabled: workspaces.length < 2, onclick: function () {
            shell.dialog('Удалить рабочую область?', el('div', { class: 'row' }, [
              el('span', { text: ws.name }),
              el('button', { class: 'danger', text: 'Удалить', onclick: function () {
                rb.call('ws.remove', { id: ws.id }).then(workspaceMenu).catch(shell.fail);
              } }),
              el('button', { text: 'Назад', onclick: workspaceMenu }),
            ]));
          } }),
        ]);
      }), el('button', { text: 'Добавить рабочую область', disabled: workspaces.length >= 8, onclick: function () { editWorkspace(); } }));
    });
    shell.onDialogClose(off);
  }

  function modeMenu() {
    const box = el('div', { class: 'row' }, Object.keys(modes).map(function (mode) {
      return el('button', {
        class: mode === shell.state('wm').mode ? 'primary' : '', text: modes[mode],
        onclick: function () { rb.call('wm.set', { mode: mode }).then(shell.closeDialog).catch(shell.fail); },
      });
    }));
    shell.dialog('Режим панелей', box);
  }

  shell.registry.define({
    id: 'wm-mode', title: 'Режим панелей',
    render() {
      const node = shell.button('grid', 'Режим панелей', modeMenu);
      node.append(el('span', { class: 'metric-value' }));
      return node;
    },
    mount(node) {
      return shell.watch('wm', function (state) {
        const text = modes[state.mode] || 'нет данных';
        node.querySelector('.metric-value').textContent = text;
        node.title = 'Режим панелей · ' + text;
      });
    },
  });

  shell.registry.define({
    id: 'workspaces', title: 'Рабочие области',
    render() {
      const node = shell.button('workspaces', 'Рабочие области', workspaceMenu);
      node.append(el('span', { class: 'metric-value' }));
      return node;
    },
    mount(node) {
      function update() {
        const state = shell.state('wm'), tabState = shell.state('tabs');
        const ws = state.workspaces?.find(function (w) { return w.id === state.current; });
        const all = tabState.tabs.filter(function (t) { return t.ws === state.current; });
        const shown = all.filter(function (t) { return t.visible; }).length;
        const count = ws && Number.isFinite(ws.tabs) && tabState.ready && all.every(function (t) { return typeof t.visible === 'boolean'; })
          ? shown + ' видимых · ' + Math.max(0, ws.tabs - shown) + ' скрытых' : 'нет данных';
        const text = [ws?.name, count].filter(Boolean).join(' · ');
        node.querySelector('.metric-value').textContent = text;
        node.title = 'Рабочие области · ' + text;
      }
      const offWm = shell.watch('wm', update), offTabs = shell.watch('tabs', update);
      return function () { offWm(); offTabs(); };
    },
  });

  shell.wm = { render: render, at: at, mark: mark, drop: drop };
})();
