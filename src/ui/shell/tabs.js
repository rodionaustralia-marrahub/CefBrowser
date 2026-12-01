(function () {
  'use strict';
  const shell = window.rbShell, el = rb.el;
  const deferred = new Set();
  let dragging = false;

  function label(t) {
    if (t.discarded) return ['выгружена', '', '◌'];
    if (t.frozen) return ['заморожена', 'frozen', '❄'];
    if (t.audible) return ['звук', 'media', '♪'];
    if (t.playing) return ['медиа', 'media', '▶'];
    if (t.capturing || t.webrtc) return ['звонок', 'media', '●'];
    if (t.protect) return ['защищена', 'prot', '◆'];
    return null;
  }

  function title(t) { return t.title || t.url || 'Новая вкладка'; }
  // State names the memory policy reports as the reason; its longer explanations are already in Russian.
  const REASONS = { Active: 'активная', Background: 'в фоне', Frozen: 'заморожена', Discarded: 'выгружена из памяти', Protected: 'защищена от выгрузки',
    Media: 'воспроизводит медиа', 'restored lazily': 'восстановлена, загрузится при открытии' };

  function favicon(t) {
    const fav = el('span', { class: 'fav', 'aria-hidden': 'true' });
    const fallback = t.private ? '◐' : t.internal ? '◈' : (rb.host(t.url) || title(t)).replace(/^www\./, '').charAt(0).toUpperCase();
    if (t.favicon && !t.private && /^https?:/i.test(t.favicon)) {
      fav.append(el('img', { src: t.favicon, alt: '', draggable: 'false', onerror: function () { fav.textContent = fallback; } }));
    } else {
      fav.textContent = fallback;
    }
    return fav;
  }

  function move(id, target, after) {
    const tabs = shell.state('tabs').tabs.filter(function (t) { return t.id !== id; });
    const index = tabs.findIndex(function (t) { return String(t.id) === target; });
    if (index !== -1 && String(id) !== target) shell.send('tabs.move', { id: id, index: index + Number(after) });
  }

  function dragTab(e, id) {
    if (dragging) return;
    dragging = true;
    let mark;
    function clear() {
      mark?.classList.remove('before', 'after');
      shell.wm.mark(null);
    }
    function finish() {
      clear();
      dragging = false;
      deferred.forEach(function (update) { update(); });
      deferred.clear();
    }
    shell.pointer(e, function (x, y, hit) {
      clear();
      const tile = shell.wm.at(x, y);
      shell.wm.mark(tile);
      mark = tile ? null : hit?.closest('.tab[data-id]');
      if (!mark || mark.dataset.id === String(id)) return null;
      const r = mark.getBoundingClientRect();
      const after = mark.closest('.vertical-tabs') ? y > r.y + r.height / 2 : x > r.x + r.width / 2;
      mark.classList.add(after ? 'after' : 'before');
      return { tab: mark.dataset.id, after: after };
    }, function (target, x, y, dragged) {
      finish();
      if (!dragged) shell.send('tabs.activate', { id: id });
      else if (shell.wm.drop(id, x, y)) return;
      else if (target) move(id, target.tab, target.after);
    }, finish);
  }

  function tabNode(t, options) {
    const sl = label(t);
    const active = t.id === shell.state('tabs').active || !!t.active;
    const cls = ['tab'];
    ['pinned', 'discarded', 'frozen', 'private'].forEach(function (key) { if (t[key]) cls.push(key); });
    if (active) cls.push('active');
    if (options.labels === false) cls.push('no-labels');
    const node = el('div', {
      class: cls.join(' '), role: 'tab', tabindex: 0, 'aria-selected': String(active), 'aria-label': title(t),
      title: title(t) + (sl ? ' — ' + sl[0] : '') + (t.reason ? '\n' + (REASONS[t.reason] || t.reason) : ''), dataset: { id: t.id },
    });
    const detail = [
      sl ? sl[0] : active ? 'активная' : 'фоновая',
      Number.isFinite(t.privateBytes) && t.privateBytes > 0 ? rb.bytes(t.privateBytes) : 'нет данных',
      rb.host(t.url) || (t.internal ? 'страница браузера' : ''),
    ].filter(Boolean).join(' · ');
    node.append(favicon(t), el('span', { class: 'tab-text' }, [
      el('span', { class: 'tab-title', text: title(t) }),
      options.vertical ? el('small', { text: detail }) : null,
    ]));
    if (sl) node.append(el('span', { class: 'badge ' + sl[1], text: sl[2], title: sl[0] }));
    if (options.close) {
      node.append(shell.button('x', 'Закрыть вкладку', function (e) {
        e.stopPropagation();
        shell.send('tabs.close', { id: t.id });
      }));
    }
    if (t.loading && !t.discarded) {
      const bar = el('i', { class: 'loading' });
      bar.style.transform = 'scaleX(' + Math.min(1, Math.max(0.08, t.progress || 0)) + ')';
      node.append(bar);
    }
    node.addEventListener('pointerdown', function (e) {
      if (e.button === 0 && !e.target.closest('button')) dragTab(e, t.id);
      if (e.button === 1) e.preventDefault();
    });
    node.addEventListener('click', function (e) {
      if (e.detail === 0 && !e.target.closest('button')) shell.send('tabs.activate', { id: t.id });
    });
    node.addEventListener('auxclick', function (e) {
      if (e.button === 1) { e.preventDefault(); shell.send('tabs.close', { id: t.id }); }
    });
    node.addEventListener('keydown', function (e) {
      if (e.target === node && (e.key === 'Enter' || e.key === ' ')) {
        e.preventDefault();
        shell.send('tabs.activate', { id: t.id });
      }
    });
    node.addEventListener('contextmenu', function (e) {
      e.preventDefault();
      shell.send('tabs.menu', { id: t.id, x: e.clientX, y: e.clientY });
    });
    return node;
  }

  function list() {
    const state = shell.state('tabs'), ws = shell.state('wm').current ?? shell.active()?.ws;
    return state.tabs.filter(function (t) { return t.ws === ws || (ws == null && t.ws == null); });
  }

  function renderer(ctx) {
    const vertical = ctx.vertical || ctx.panel;
    const narrow = vertical && !ctx.panel && (ctx.bar.size || 48) < 160;
    const box = el('div', { class: 'tab-box control' + (vertical ? ' vertical-tabs' : '') + (narrow ? ' narrow' : '') }, [
      vertical && !narrow ? el('input', { type: 'search', placeholder: 'Фильтр вкладок', 'aria-label': 'Фильтр вкладок' }) : null,
      el('div', { class: 'tab-list', role: 'tablist', 'aria-orientation': vertical ? 'vertical' : 'horizontal' }),
    ]);
    box.style.setProperty('--tab-width', (ctx.config.tabs?.width ?? 190) + 'px');
    return box;
  }

  function mount(box, ctx) {
    const filter = box.querySelector('input'), target = box.querySelector('.tab-list');
    const options = { vertical: ctx.vertical || ctx.panel, labels: ctx.panel || ctx.config.tabs?.labels !== false, close: ctx.config.tabs?.showClose !== false };
    const rows = new Map();
    let lastActive;
    function update() {
      if (dragging) { deferred.add(update); return; }
      const query = (filter?.value || '').trim().toLocaleLowerCase();
      const tabs = list().filter(function (t) { return (title(t) + ' ' + t.url).toLocaleLowerCase().includes(query); });
      const active = shell.state('tabs').active;
      const ids = new Set(tabs.map(function (t) { return t.id; }));
      rows.forEach(function (row, id) {
        if (!ids.has(id)) { row.node.remove(); rows.delete(id); }
      });
      tabs.forEach(function (t, index) {
        const signature = JSON.stringify([t, t.id === active]);
        let row = rows.get(t.id);
        if (!row || row.signature !== signature) {
          const node = tabNode(t, options);
          const focus = row?.node.contains(document.activeElement);
          if (row) row.node.replaceWith(node);
          if (focus) node.focus({ preventScroll: true });
          row = { node: node, signature: signature };
          rows.set(t.id, row);
        }
        if (target.children[index] !== row.node) target.insertBefore(row.node, target.children[index] || null);
      });
      if (active !== lastActive) {
        const node = rows.get(active)?.node;
        if (node) {
          const r = node.getBoundingClientRect(), clip = target.getBoundingClientRect();
          if (options.vertical && (r.top < clip.top || r.bottom > clip.bottom)) target.scrollTop += r.top - clip.top;
          if (!options.vertical && (r.left < clip.left || r.right > clip.right)) target.scrollLeft += r.left - clip.left;
        }
        lastActive = active;
      }
    }
    filter?.addEventListener('input', update);
    const offTabs = shell.watch('tabs', update);
    const offWm = shell.watch('wm', update);
    return function () { offTabs(); offWm(); deferred.delete(update); };
  }

  function search() {
    const input = el('input', { type: 'search', placeholder: 'Название или адрес', 'aria-label': 'Поиск вкладок' });
    const results = el('div', { class: 'search-results' });
    function update() {
      const query = input.value.trim().toLocaleLowerCase();
      const matches = list().filter(function (t) { return (title(t) + ' ' + t.url).toLocaleLowerCase().includes(query); });
      results.replaceChildren(...matches.map(function (t) {
        return el('button', { class: 'ghost', title: t.url, onclick: function () {
          shell.closeDialog();
          shell.send('tabs.activate', { id: t.id });
        } }, [favicon(t), el('span', { text: title(t) })]);
      }));
      if (!matches.length) results.textContent = 'Вкладки не найдены';
    }
    input.addEventListener('input', update);
    input.addEventListener('keydown', function (e) {
      if (e.key === 'Enter' && !e.isComposing) { e.preventDefault(); results.querySelector('button')?.click(); }
    });
    shell.dialog('Поиск вкладок', el('div', { class: 'search-box' }, [input, results]));
    const offTabs = shell.watch('tabs', update), offWm = shell.watch('wm', update);
    shell.onDialogClose(function () { offTabs(); offWm(); });
    input.focus();
  }

  shell.tabs = { label: label, title: title, favicon: favicon, list: list, search: search };
  shell.registry.define({ id: 'tabs', title: 'Вкладки', mandatory: true, render: renderer, mount: mount });
  shell.registry.define({ id: 'tablist', title: 'Список вкладок', panel: true, render: renderer, mount: mount });
})();
