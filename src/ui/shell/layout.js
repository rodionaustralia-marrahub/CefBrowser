(function () {
  'use strict';
  const shell = window.rbShell, el = rb.el;
  const edges = ['top', 'bottom', 'left', 'right'];
  const zones = {};
  const viewport = document.getElementById('viewport');
  const origin = document.getElementById('origin');
  let config, hidden = false, last, frame = 0, mounted = [];

  function report(force) {
    const r = viewport.getBoundingClientRect();
    const next = { x: Math.round(r.x), y: Math.round(r.y), w: Math.round(r.width), h: Math.round(r.height), hidden: hidden,
      ww: window.innerWidth, wh: window.innerHeight };
    if (next.ww < 50 || next.wh < 50) return;  // window not laid out yet
    if (force || !last || Object.keys(next).some(function (k) { return next[k] !== last[k]; })) {
      last = next;
      rb.call('ui.viewport', next).catch(function (e) { console.error(e); });
    }
  }

  // Not requestAnimationFrame: a shell that is covered by a page gets no frames, and a wrong
  // viewport could then never be corrected.
  function schedule() {
    if (frame) return;
    frame = setTimeout(function () { frame = 0; report(false); }, 0);
  }

  function updateOrigin() {
    const collapsed = document.querySelector('.entry.collapsed [data-item="address"]');
    const tab = shell.active();
    origin.hidden = !collapsed;
    origin.textContent = collapsed && tab ? [rb.host(tab.url), shell.security(tab)[0]].filter(Boolean).join(' · ') : 'нет данных';
    origin.title = origin.textContent;
    schedule();
  }

  function entryNode(bar, zone, editing) {
    const vertical = zone === 'left' || zone === 'right';
    const panel = bar.kind === 'panel';
    const box = el('section', { class: 'entry ' + bar.kind, dataset: { entry: bar.id } });
    const content = el('div', { class: 'entry-content' });
    box.append(content);
    if (vertical || panel) box.style.setProperty('--entry-size', (bar.size || (panel ? 240 : 48)) + 'px');
    const ctx = { bar: bar, zone: zone, vertical: vertical, config: config, panel: panel };
    const items = panel ? [bar.component] : bar.items;
    items.forEach(function (id, index) {
      const instance = shell.registry.create(id, ctx);
      if (!instance) return;
      mounted.push(instance);
      const node = instance.node;
      node.dataset.item = id;
      node.dataset.itemIndex = index;
      content.append(node);
      if (editing) shell.customize.decorateItem(node, id);
      instance.mount();
    });
    if (editing) {
      box.classList.add('editing');
      shell.customize.decorateEntry(box, bar, zone);
    } else if (bar.autohide) {
      box.classList.add('autohide', 'collapsed');
      box.tabIndex = 0;
      box.setAttribute('aria-label', panel ? 'Автоскрываемая панель' : 'Автоскрываемая полоса');
      let hover = false, focus = false;
      const update = function () {
        box.classList.toggle('collapsed', !hover && !focus);
        updateOrigin();
      };
      box.addEventListener('pointerenter', function () { hover = true; update(); });
      box.addEventListener('pointerleave', function () { hover = false; update(); });
      box.addEventListener('focusin', function () { focus = true; update(); });
      box.addEventListener('focusout', function (e) { focus = box.contains(e.relatedTarget); update(); });
    }
    box.addEventListener('dblclick', function (e) {
      if (!editing && !panel && !e.target.closest('.control, button, input, select, a, [role="tab"]')) {
        shell.send('win.control', { action: 'maximize' });
      }
    });
    return box;
  }

  edges.forEach(function (zone) { zones[zone] = document.querySelector('[data-zone="' + zone + '"]'); });
  window.addEventListener('resize', schedule);
  const observer = new ResizeObserver(schedule);
  [viewport, document.getElementById('shell'), document.getElementById('attention')].concat(Object.values(zones)).forEach(function (node) {
    observer.observe(node);
  });

  shell.layout = {
    edges: edges,
    render(value, editing) {
      config = value;
      mounted.forEach(function (instance) { instance.unmount(); });
      mounted = [];
      document.body.classList.toggle('customizing', editing);
      edges.forEach(function (zone) {
        const box = zones[zone];
        box.replaceChildren();
        config.zones[zone].forEach(function (bar) { box.append(entryNode(bar, zone, editing)); });
        if (editing) shell.customize.decorateZone(box, zone);
      });
      updateOrigin();
      report(true);
    },
    hidePages(value) {
      if (hidden === value) return;
      hidden = value;
      report(true);
    },
    viewport() { return last && Object.assign({}, last); },
    updateOrigin: updateOrigin,
  };
})();
