// UI Phase checks on the real browser:  node tests/integration/ui.mjs
// Drives the shell through DevTools with synthetic mouse/keyboard input and the same IPC the shell uses.
import { execFileSync, spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { Browser, Suite, assert, processes, root, sleep, waitFor } from './cdp.mjs';

const s = new Suite('ui');
const b = new Browser('ui', 9362);
const shots = path.join(root, 'docs', 'screens', 'ui');
fs.mkdirSync(shots, { recursive: true });
const sh = (e) => b.evalIn(b.shellSession, e);
const rect = (sel) => sh(`(()=>{const e=document.querySelector(${JSON.stringify(sel)}); if(!e) return null; const r=e.getBoundingClientRect(); return {x:r.x,y:r.y,w:r.width,h:r.height,cx:r.x+r.width/2,cy:r.y+r.height/2};})()`);
const has = (sel) => sh(`!!document.querySelector(${JSON.stringify(sel)})`);
const mouse = (type, x, y, buttons) => b.send('Input.dispatchMouseEvent', { type, x: Math.round(x), y: Math.round(y), button: 'left', buttons, clickCount: 1 }, b.shellSession);
async function drag(from, to) {
  await mouse('mouseMoved', from.x, from.y, 0);
  await mouse('mousePressed', from.x, from.y, 1);
  for (let i = 1; i <= 8; i++) { await mouse('mouseMoved', from.x + (to.x - from.x) * i / 8, from.y + (to.y - from.y) * i / 8, 1); await sleep(25); }
  await mouse('mouseReleased', to.x, to.y, 0);
  await sleep(150);
}
const shot = (name) => { try { execFileSync('pwsh', ['-NoProfile', '-File', path.join(root, 'tools', 'screenshot.ps1'), '-Out', path.join(shots, name + '.png')], { stdio: 'ignore' }); } catch { /* window not in front */ } };
const cfg = async () => (await b.ipc('ui.config.get')).config;
const setCfg = async (c) => { const r = await b.ipc('ui.config.set', { config: c }); await sleep(350); return r; };
const wm = () => b.ipc('wm.state');
const clone = (x) => JSON.parse(JSON.stringify(x));
const itemsOf = (c) => Object.values(c.zones).flat().flatMap((e) => e.items || []);
const zoneOfTabs = (c) => Object.keys(c.zones).find((z) => c.zones[z].some((e) => (e.items || []).includes('tabs')));
const overlap = (a, c) => a.x < c.x + c.w && c.x < a.x + a.w && a.y < c.y + c.h && c.y < a.y + a.h;
const marker = async (frag) => { const sess = await b.page(frag, 20000); await waitFor(() => b.evalIn(sess, 'document.readyState === "complete" && location.href !== "about:blank"'), 20000, 200, 'page load'); await sleep(500); return { sess, get: () => b.evalIn(sess, 'window.__live') , set: (v) => b.evalIn(sess, `window.__live=${JSON.stringify(v)}`) }; };

const srv = spawn(process.execPath, [path.join(root, 'tests', 'integration', 'server.mjs')], { stdio: 'ignore' });
process.on('exit', () => { try { srv.kill(); } catch { /* gone */ } });
await waitFor(() => fetch('http://127.0.0.1:8765/stats').then((r) => r.ok), 8000, 200, 'test server');
await b.start({ fresh: true });
let info;

await s.test('UI1', 'Интерфейс по умолчанию — Minimal: вкладки, адрес, навигация, меню, управление окном; один процесс оболочки', async () => {
  info = await b.ipc('ui.config.get');
  assert(info.builtin && info.config.name === 'Minimal', 'default is ' + info.config.name);
  const items = itemsOf(info.config);
  for (const id of ['tabs', 'address', 'back', 'forward', 'reload', 'menu', 'window-controls']) assert(items.includes(id) && await has(`[data-item="${id}"]`), 'missing ' + id);
  for (const z of ['bottom', 'left', 'right']) assert(info.config.zones[z].length === 0, 'zone not empty: ' + z);
  const shellViews = (await b.targets()).filter((t) => t.url.startsWith('rb://app/shell.html')).length;
  assert(shellViews === 1, 'shell documents: ' + shellViews);
  const w = await wm(), vp = await sh('rbShell.test.viewport()');
  assert(w.tiles.length === 1 && w.tiles[0].y === vp.y && w.tiles[0].h === vp.h && w.tiles[0].w === vp.w, 'page area differs from the shell viewport');
  shot('01-minimal');
  return { элементы: items.join(' '), компонентов_в_реестре: info.components.length, область_страницы: `${vp.w}x${vp.h} от y=${vp.y}` };
});

await s.test('UI2', 'Реестр: у каждого компонента из таблицы ядра есть отрисовщик; UI_COMPONENT_REGISTRY.md собран из него', async () => {
  const missing = [];
  for (const c of info.components) if (!(await sh(`!!rbShell.registry.has && rbShell.registry.has(${JSON.stringify(c.id)})`))) missing.push(c.id);
  const lines = ['# UI component registry', '', 'Собрано тестом `tests/integration/ui.mjs` из таблицы `rb::ui::Components()` (ядро) и реестра оболочки', '(`src/ui/shell/registry.js`). Любой компонент можно поставить в любую полосу; ограничения — в колонке «Правила».', '',
    '| id | Название | Правила | Отрисовщик |', '|---|---|---|---|'];
  for (const c of info.components) {
    const rules = [c.mandatory && 'обязательный, один', c.horizontalOnly && 'только горизонтальные полосы', c.panel && 'панель (отдельная запись зоны)', c.multi && 'сколько угодно'].filter(Boolean).join('; ') || 'один экземпляр';
    lines.push(`| \`${c.id}\` | ${c.title} | ${rules} | ${missing.includes(c.id) ? '**нет**' : 'есть'} |`);
  }
  lines.push('', '## Команды (для кнопок и горячих клавиш)', '', '| Команда | Название | Клавиши по умолчанию |', '|---|---|---|');
  for (const c of info.commands) lines.push(`| \`${c.name}\` | ${c.title} | ${Object.entries(info.defaultHotkeys).filter(([, v]) => v === c.name).map(([k]) => k).join(', ')} |`);
  fs.writeFileSync(path.join(root, 'UI_COMPONENT_REGISTRY.md'), lines.join('\n') + '\n');
  assert(missing.length === 0, 'нет отрисовщика: ' + missing.join(', '));
  return { компонентов: info.components.length, команд: info.commands.length };
});

await s.test('UI3', 'Вкладки у любого из четырёх краёв окна; страница при этом не перезагружается', async () => {
  await b.open('https://example.com/');
  const m = await marker('example.com');
  await m.set('alive');
  const base = await cfg(), out = {};
  for (const edge of ['bottom', 'left', 'right', 'top']) {
    const c = clone(base);
    for (const z of Object.keys(c.zones)) for (const e of c.zones[z]) if (e.items) e.items = e.items.filter((i) => i !== 'tabs' && i !== 'newtab');
    const vertical = edge === 'left' || edge === 'right';
    c.zones[edge].push({ id: 'tabs-' + edge, kind: 'bar', autohide: false, size: 220, items: ['tabs', 'newtab'] });
    const r = await setCfg(c);
    assert(zoneOfTabs(r.config) === edge, 'validator moved tabs to ' + zoneOfTabs(r.config));
    const t = await rect(`[data-zone="${edge}"] [data-item="tabs"]`), vp = await sh('rbShell.test.viewport()'), w = await wm();
    assert(t && t.w > 0 && t.h > 0, 'tabs not rendered at ' + edge);
    assert(!overlap(t, { x: vp.x, y: vp.y, w: vp.w, h: vp.h }), 'tabs overlap the page area at ' + edge);
    assert(w.tiles[0].x === vp.x && w.tiles[0].y === vp.y && w.tiles[0].w === vp.w && w.tiles[0].h === vp.h, 'native page area out of sync at ' + edge);
    if (vertical) assert(t.h > t.w, 'not a vertical list at ' + edge);
    out[edge] = `страница ${vp.w}x${vp.h} от ${vp.x},${vp.y}`;
    shot('02-tabs-' + edge);
  }
  assert(await m.get() === 'alive', 'page was reloaded');
  await setCfg(base);
  return out;
});

await s.test('UI4', 'Customize UI мышью: перенос кнопки, добавление из палитры, удаление, Undo/Redo, отмена, применение', async () => {
  const before = await cfg();
  await sh('rbShell.test.enter()');
  await waitFor(() => sh('rbShell.test.customizing()'), 5000, 100, 'customize mode');
  await sleep(400);
  assert((await wm()).hidden === true, 'pages are not hidden while customizing');
  shot('03-customize');
  // 1. move "reload" to the right of "menu"
  const from = await rect('[data-item="reload"]'), to = await rect('[data-item="menu"]');
  await drag({ x: from.cx, y: from.cy }, { x: to.x + to.w - 2, y: to.cy });
  let c = await sh('rbShell.test.config()');
  const nav = c.zones.top.find((e) => e.items.includes('address')).items;
  assert(nav.indexOf('reload') > nav.indexOf('address'), 'reload did not move: ' + nav.join(' '));
  // 2. add "net" (ProxyHead) from the palette next to the address bar
  const pal = await rect('[data-palette="net"]'), addr = await rect('[data-item="address"]');
  assert(pal, 'no palette item for net');
  await drag({ x: pal.cx, y: pal.cy }, { x: addr.x + addr.w - 3, y: addr.cy });
  c = await sh('rbShell.test.config()');
  assert(itemsOf(c).includes('net'), 'net was not added: ' + itemsOf(c).join(' '));
  // 3. undo twice / redo once
  await sh('rbShell.test.undo()'); await sh('rbShell.test.undo()');
  c = await sh('rbShell.test.config()');
  assert(!itemsOf(c).includes('net') && JSON.stringify(c.zones) === JSON.stringify(before.zones), 'undo did not restore the layout');
  await sh('rbShell.test.redo()');
  c = await sh('rbShell.test.config()');
  const afterRedo = c.zones.top.find((e) => e.items.includes('address')).items;
  assert(afterRedo.indexOf('reload') > afterRedo.indexOf('address') && !itemsOf(c).includes('net'), 'redo wrong: ' + afterRedo.join(' '));
  // 4. a mandatory component cannot be thrown away
  const menu = await rect('[data-item="menu"]'), trash = await rect('[data-remove-target]');
  if (trash) await drag({ x: menu.cx, y: menu.cy }, { x: trash.cx, y: trash.cy });
  assert(itemsOf(await sh('rbShell.test.config()')).includes('menu'), 'mandatory menu was removed');
  // 5. cancel: nothing stored
  await sh('rbShell.test.exit(false)');
  await sleep(400);
  assert(JSON.stringify((await cfg()).zones) === JSON.stringify(before.zones), 'cancel changed the stored layout');
  // 6. again, and apply
  await sh('rbShell.test.enter()'); await sleep(500);
  const f2 = await rect('[data-item="reload"]'), t2 = await rect('[data-item="menu"]');
  await drag({ x: f2.cx, y: f2.cy }, { x: t2.x + t2.w - 2, y: t2.cy });
  await sh('rbShell.test.exit(true)');
  await sleep(600);
  const stored = (await cfg()).zones.top.find((e) => e.items.includes('address')).items;
  assert(stored.indexOf('reload') > stored.indexOf('address'), 'apply did not store: ' + stored.join(' '));
  assert((await wm()).hidden === false, 'pages stayed hidden after leaving the editor');
  await setCfg(before);
  return { перенос: nav.join(' '), сохранено_после_применения: stored.join(' ') };
});

await s.test('UI4b', 'Customize UI мышью: полоса переезжает в другую зону, боковая полоса меняет ширину', async () => {
  const before = await cfg();
  await sh('rbShell.test.enter()'); await sleep(600);
  // the navigation bar (with the address) goes from the top zone to the bottom zone
  const grip = await rect('[data-entry="nav"] .entry-grip'), bottom = await rect('[data-zone="bottom"]');
  assert(grip && bottom, 'no grip or bottom zone in the editor');
  await drag({ x: grip.cx, y: grip.cy }, { x: bottom.cx, y: bottom.cy });
  let c = await sh('rbShell.test.config()');
  assert(c.zones.bottom.some((e) => e.id === 'nav') && !c.zones.top.some((e) => e.id === 'nav'), 'bar did not move: top=' + c.zones.top.map((e) => e.id) + ' bottom=' + c.zones.bottom.map((e) => e.id));
  // tabs to the left with the quick button, then widen the bar by its inner edge
  await sh(`[...document.querySelectorAll('#customize button')].find((x) => x.textContent.trim() === 'Вкладки: слева').click()`);
  await sleep(400);
  c = await sh('rbShell.test.config()');
  assert(zoneOfTabs(c) === 'left', 'quick button did not move the tabs: ' + zoneOfTabs(c));
  const leftId = c.zones.left.find((e) => e.items.includes('tabs')).id, w0 = c.zones.left.find((e) => e.id === leftId).size;
  const h = await rect(`[data-entry="${leftId}"] .resize-entry`);
  assert(h, 'no resize handle on the vertical bar');
  await drag({ x: h.cx, y: h.cy }, { x: h.cx + 90, y: h.cy });
  c = await sh('rbShell.test.config()');
  const w1 = c.zones.left.find((e) => e.id === leftId).size;
  assert(Math.abs(w1 - w0 - 90) <= 12, `width ${w0} -> ${w1}, expected +90`);
  shot('03b-customize-moved');
  await sh('rbShell.test.exit(true)'); await sleep(600);
  const stored = await cfg(), addr = await rect('[data-zone="bottom"] [data-item="address"]'), vp = await sh('rbShell.test.viewport()');
  assert(stored.zones.bottom.some((e) => e.id === 'nav') && addr && addr.y >= vp.y + vp.h - 1, 'address bar is not below the page after applying');
  shot('03c-address-bottom-tabs-left');
  await setCfg(before);
  return { адресная_строка: 'перенесена вниз', вкладки: 'слева', ширина_полосы: `${w0} → ${w1}` };
});

await s.test('UI5', 'Темы: светлая, тёмная, системная, акцент, скругление, плотность — без перезапуска; тема не меняет компоновку', async () => {
  const base = await cfg(), out = {};
  const probe = () => sh(`(()=>{const top=document.querySelector('[data-zone="top"] .entry')||document.body; const cs=getComputedStyle(top); return {bg: cs.backgroundColor, color: cs.color, font: getComputedStyle(document.body).fontFamily, size: getComputedStyle(document.body).fontSize};})()`);
  for (const mode of ['light', 'dark', 'system']) {
    const c = clone(base); c.theme.mode = mode;
    await setCfg(c);
    out[mode] = (await probe()).bg;
    if (mode !== 'system') shot('04-theme-' + mode);
  }
  assert(out.light !== out.dark, 'light and dark look the same: ' + out.light);
  const c = clone(base); c.theme.mode = 'light'; c.theme.accent = '#a74470'; c.theme.radius = 14; c.theme.density = 'comfortable'; c.theme.fontSize = 15; c.theme.font = 'Georgia';
  const r = await setCfg(c);
  assert(r.issues.length === 0, 'issues: ' + r.issues.join('; '));
  const p = await probe();
  assert(/Georgia/i.test(p.font) && p.size === '15px', 'font not applied: ' + p.font + ' ' + p.size);
  assert(JSON.stringify(r.config.zones) === JSON.stringify(base.zones), 'theme change touched the layout');
  // a theme that would make the address unreadable is refused by the validator
  const bad = clone(base); bad.theme.colors = { light: { text: '#ffffff', chrome: '#fefefe', panel: '#ffffff' }, dark: { text: '#000000', chrome: '#010101', panel: '#000000' } };
  const rb = await b.ipc('ui.config.importText', { text: JSON.stringify(bad) });
  assert(rb.issues.length > 0 && !(rb.config.theme.colors.light || {}).text, 'unreadable theme accepted');
  await setCfg(base);
  return { ...out, отклонена_нечитаемая_тема: rb.issues[0] };
});

await s.test('UI5b', 'about:settings: «Тема» и «Акцентный цвет» (палитра) перекрашивают оболочку и страницу сразу, без перезагрузки', async () => {
  const base = await cfg();
  const id = await b.open('about:settings');
  const sess = await b.page('settings.html', 20000);
  const row = (p) => `document.querySelector('tr[data-path="${p}"]')?.querySelector('input,select')`;
  await waitFor(() => b.evalIn(sess, `!!document.querySelector('tr') && !!${row('ui.accent')}`), 10000, 200, 'settings rows');
  await b.evalIn(sess, 'window.__same = 1');
  const fire = async (p, v, ev) => { await b.evalIn(sess, `(()=>{const e=${row(p)}; e.value=${JSON.stringify(v)}; e.dispatchEvent(new Event('${ev}'));})()`); await sleep(500); };
  const look = (session) => b.evalIn(session, `({theme: document.documentElement.dataset.theme, accent: getComputedStyle(document.documentElement).getPropertyValue('--accent').trim()})`);
  assert(await b.evalIn(sess, `${row('ui.accent')}.type`) === 'color', 'accent is not a colour picker');
  const out = {};
  for (const mode of ['dark', 'light']) {
    await fire('ui.theme', mode, 'change');
    const page = await look(sess), shell = await look(b.shellSession);
    assert(page.theme === mode && shell.theme === mode, `theme ${mode}: page ${page.theme}, shell ${shell.theme}`);
    assert((await cfg()).theme.mode === mode, 'layout config not updated');
    out[mode] = 'страница и оболочка';
  }
  await fire('ui.accent', '#12ab34', 'input');
  assert((await look(sess)).accent === '#12ab34', 'no live preview while the palette is open');
  assert((await cfg()).theme.accent !== '#12ab34', 'preview was saved before the palette closed');
  await fire('ui.accent', '#12ab34', 'change');
  const shell = await look(b.shellSession);
  assert(shell.accent === '#12ab34', 'shell accent ' + shell.accent);
  assert(await b.evalIn(sess, 'window.__same') === 1, 'the settings page was reloaded');
  await b.ipc('tabs.close', { id });
  await setCfg(base);
  return { ...out, акцент: shell.accent };
});

await s.test('UI5c', 'Разбор интерфейса: нет слова «null», ключи настроек не на виду, минуты вместо секунд, удаление спрашивает, страница ошибки объясняет', async () => {
  const out = {};
  const visit = async (p) => { const id = await b.open('rb://app/' + p + '.html'); const sess = await b.page(p + '.html', 20000); await sleep(1500); return { id, sess }; };
  for (const p of ['proxyhead', 'mediagallery', 'resources', 'home']) {
    const { id, sess } = await visit(p);
    const text = await b.evalIn(sess, 'document.body.innerText');
    assert(!/(^|\n)\s*(null|undefined)\s*(\n|$)/.test(text), p + ' shows a bare null');
    assert(!/private bytes|commit|давление: normal|\bdirect\b/.test(text), p + ' shows an internal term: ' + (text.match(/private bytes|commit|давление: normal|\bdirect\b/) || [])[0]);
    await b.ipc('tabs.close', { id });
  }
  out.null_и_термины = 'нет на 4 страницах';
  let v = await visit('settings');
  const field = (p) => `document.querySelector('tr[data-path="${p}"] input')`;
  assert(!/\bui\.accent\b|mem\.freeze_after_sec/.test(await b.evalIn(v.sess, 'document.body.innerText')), 'setting keys are visible');
  const before = (await b.ipc('settings.dump'))['mem.freeze_after_sec'].value;
  assert(Number(await b.evalIn(v.sess, field('mem.freeze_after_sec') + '.value')) === before / 60, 'not shown in minutes');
  await b.evalIn(v.sess, `(()=>{const e=${field('mem.freeze_after_sec')}; e.value='3'; e.dispatchEvent(new Event('change'));})()`);
  await sleep(400);
  assert((await b.ipc('settings.dump'))['mem.freeze_after_sec'].value === 180, 'minutes were not saved as seconds');
  await b.setting('mem.freeze_after_sec', before);
  assert(await b.evalIn(v.sess, `[...document.querySelectorAll('tr[data-path] input, tr[data-path] select')].every((e) => e.getAttribute('aria-label'))`), 'a setting control has no accessible name');
  await b.ipc('tabs.close', { id: v.id });
  out.настройки = `${before} с показаны как ${before / 60} мин`;
  v = await visit('history');
  await b.evalIn(v.sess, `window.__asked = []; window.confirm = (q) => { window.__asked.push(q); return false; }; [...document.querySelectorAll('button')].find((x) => x.textContent === 'Очистить всю').click()`);
  const asked = await b.evalIn(v.sess, 'window.__asked');
  assert(asked.length === 1 && /всю историю/.test(asked[0]), 'clearing history did not ask: ' + JSON.stringify(asked));
  await b.ipc('tabs.close', { id: v.id });
  out.очистка_истории = asked[0];
  const id = await b.open('http://no-such-host.invalid/');
  const err = await waitFor(async () => (await b.targets()).find((t) => t.url.startsWith('data:text/html')), 15000, 300, 'error page');
  const es = (await b.send('Target.attachToTarget', { targetId: err.targetId, flatten: true })).sessionId;
  const page = await b.evalIn(es, `({why: document.querySelector('.why').innerText, buttons: [...document.querySelectorAll('a.btn')].map((a) => a.innerText)})`);
  assert(/не найден/.test(page.why) && page.buttons.join() === 'Повторить,Настройки сети', 'error page: ' + JSON.stringify(page));
  await b.evalIn(es, `document.querySelectorAll('a.btn')[1].click()`, false);
  await b.page('proxyhead.html', 10000);
  await b.ipc('tabs.close', { id });
  return { ...out, ошибка: page.why.slice(0, 60) + '…', кнопки: page.buttons.join(' / ') };
});

await s.test('UI6','Шесть встроенных шаблонов — конфигурации одного движка; применяются на лету', async () => {
  const names = info.templates.map((t) => t.name), out = {};
  for (const want of ['Minimal', 'Classic', 'Vertical', 'Network Studio', 'Window Manager', 'Immersive']) assert(names.includes(want), 'no template ' + want);
  for (const t of info.templates) {
    const r = await setCfg(t);
    assert(r.issues.length === 0, t.name + ': ' + r.issues.join('; '));
    for (const id of itemsOf(r.config).filter((i) => !['flex', 'spacer', 'separator'].includes(i))) assert(await has(`[data-item="${id}"]`), t.name + ': not rendered ' + id);
    for (const z of Object.keys(r.config.zones)) for (const e of r.config.zones[z]) assert(await has(`[data-zone="${z}"] [data-entry="${e.id}"]`), t.name + ': entry missing ' + e.id);
    const vp = await sh('rbShell.test.viewport()');
    assert(vp.w > 300 && vp.h > 300, t.name + ': page area ' + vp.w + 'x' + vp.h);
    out[t.name] = `${Object.values(r.config.zones).flat().length} полос/панелей, страница ${vp.w}x${vp.h}`;
    await sleep(500);
    shot('05-template-' + t.name.toLowerCase().replace(/\s+/g, '-'));
  }
  assert((await b.targets()).filter((t) => t.url.startsWith('rb://app/shell.html')).length === 1, 'more than one shell document');
  await b.ipc('ui.config.reset');
  await sleep(400);
  return out;
});

await s.test('UI7', 'Данные компонентов настоящие: память и сеть в панели совпадают с тем, что отдаёт браузер', async () => {
  const c = clone(await cfg());
  c.zones.top[1].items.push('net', 'mem', 'cache', 'media');
  c.zones.right.push({ id: 'mon', kind: 'panel', component: 'monitor', size: 260, autohide: false });
  await setCfg(c);
  await sleep(6000);  // the memory manager publishes every few seconds
  const gather = () => ['net', 'mem', 'cache', 'media', 'monitor'].map((i) => { const e = document.querySelector('[data-item="' + i + '"]'); return i + ': ' + (e ? (e.innerText + ' | ' + e.title).replace(/\s+/g, ' ').trim() : '-'); }).join(String.fromCharCode(10));
  const net = await b.ipc('net.state'), text = await sh('(' + gather.toString() + ')()');
  const procs = processes(), real = procs.reduce((a, x) => a + x.PrivateMB, 0);
  const shown = /(\d+(?:[.,]\d+)?)\s*(МБ|ГБ)/.exec(text.split('\n')[1]);
  assert(shown, 'memory component shows no figure: ' + text.split('\n')[1]);
  const shownMb = parseFloat(shown[1].replace(',', '.')) * (shown[2] === 'ГБ' ? 1024 : 1);
  assert(Math.abs(shownMb - real) < Math.max(120, real * 0.35), `memory shown ${shownMb} МБ, Windows says ${real} МБ`);
  assert(/Напрямую|direct/i.test(text.split('\n')[0]) === (net.mode === 'direct'), 'net component disagrees with net.state: ' + text.split('\n')[0]);
  shot('06-components');
  await b.ipc('ui.config.reset');
  return { показано: text.split('\n').map((l) => l.slice(0, 110)), память_по_Windows_МБ: real, статус_проверки_DPI: net.verify.dpi };
});

await s.test('UI7b', 'Сетевой центр: панель открывается командой, показывает настоящее состояние, DNS переключается, обход DPI без подтверждения не включается', async () => {
  const sw = (id) => `[data-item="network"] [data-mod="${id}"] .switch`;
  const checked = (id) => sh(`document.querySelector(${JSON.stringify(sw(id))}).getAttribute('aria-checked')`);
  const click = (sel) => sh(`document.querySelector(${JSON.stringify(sel)}).click()`);
  await b.ipc('cmd.run', { name: 'network-center' });
  await waitFor(() => has(sw('dns')), 5000, 100, 'network panel');
  const panel = await rect('[data-item="network"]'), before = await b.ipc('net.state');
  assert(Math.abs(panel.w - 340) < 20, 'panel width ' + panel.w);
  assert(before.mode === 'direct', 'test expects direct mode, got ' + before.mode);
  assert(await checked('proxy') === 'false' && await checked('dpi') === 'false', 'traffic switches disagree with direct mode');
  assert(await checked('dns') === String(before.dns.mode === 'doh'), 'DNS switch disagrees with net.state');
  // DNS: a real setting change and back.
  const flipped = before.dns.mode === 'doh' ? 'system' : 'doh';
  await click(sw('dns'));
  await waitFor(async () => (await b.ipc('net.state')).dns.mode === flipped, 5000, 150, 'DNS mode ' + flipped);
  await waitFor(async () => await checked('dns') === String(flipped === 'doh'), 5000, 150, 'DNS switch follows');
  const text = await sh('document.querySelector(\'[data-item="network"]\').innerText');
  shot('06b-network-center');
  await click(sw('dns'));
  await waitFor(async () => (await b.ipc('net.state')).dns.mode === before.dns.mode, 5000, 150, 'DNS restored');
  // Proxy without a profile explains itself and changes nothing.
  await click(sw('proxy'));
  await sleep(400);
  // DPI asks first. The test never confirms: the driver is not loaded here.
  await click(sw('dpi'));
  await waitFor(() => sh('document.getElementById("shell-dialog").open'), 3000, 100, 'DPI confirmation');
  const ask = await sh('document.getElementById("shell-dialog").innerText');
  assert(/WinDivert/.test(ask) && /прав\S* администратора/.test(ask), 'confirmation does not name the driver and admin rights: ' + ask);
  await sh('[...document.querySelectorAll("#shell-dialog button")].find((x) => x.textContent === "Отмена").click()');
  await sleep(300);
  const after = await b.ipc('net.state');
  assert(after.mode === 'direct' && !after.dpiRunning && !after.helperConnected, 'mode changed without confirmation: ' + after.mode);
  await b.ipc('cmd.run', { name: 'network-center' });
  await waitFor(async () => !(await has('[data-item="network"]')), 5000, 100, 'panel closes');
  await b.ipc('ui.config.reset');
  await sleep(400);
  return { ширина: panel.w, текст: text.replace(/\s+/g, ' ').slice(0, 260), подтверждение_DPI: ask.replace(/\s+/g, ' ').slice(0, 160) };
});

let ids = [];
await s.test('UI8', 'Window Manager: Single/Split/Grid/Dwindle/Master на настоящих CefBrowserView; живые страницы; обмен, фокус, размер', async () => {
  for (const p of ['/page/1', '/page/2', '/page/3']) await b.open('http://127.0.0.1:8765' + p);
  await sleep(1500);
  const tabs = (await b.tabs()).filter((t) => /127\.0\.0\.1|example/.test(t.url));
  ids = tabs.map((t) => t.id);
  assert(ids.length >= 4, 'tabs: ' + ids.length);
  const pages = (await b.targets()).filter((t) => /127\.0\.0\.1:8765\/page\//.test(t.url));
  const sessions = [];
  for (const t of pages) { const sess = (await b.send('Target.attachToTarget', { targetId: t.targetId, flatten: true })).sessionId; await b.evalIn(sess, `window.__live='${t.url.slice(-1)}'`); sessions.push([t.url.slice(-1), sess]); }
  const out = {};
  for (const mode of ['split', 'grid', 'dwindle', 'master', 'single']) {
    const w = await b.ipc('wm.set', { mode });
    await sleep(500);
    const st = await wm(), vp = await sh('rbShell.test.viewport()');
    const want = mode === 'single' ? 1 : mode === 'split' ? 2 : 4;
    assert(st.mode === mode && st.tiles.length === want, `${mode}: ${st.tiles.length} panes`);
    for (let i = 0; i < st.tiles.length; i++) {
      const t = st.tiles[i];
      assert(t.x >= vp.x && t.y >= vp.y && t.x + t.w <= vp.x + vp.w && t.y + t.h <= vp.y + vp.h, mode + ': pane outside the page area');
      for (let j = i + 1; j < st.tiles.length; j++) assert(!overlap(t, st.tiles[j]), mode + ': panes overlap');
    }
    const visible = (await b.tabs()).filter((t) => t.visible).map((t) => t.id).sort();
    assert(JSON.stringify(visible) === JSON.stringify(st.tiles.map((t) => t.tab).sort()), mode + ': visible tabs differ from panes');
    if (mode !== 'single') assert(await sh(`document.querySelectorAll('#panes .pane-header, #panes [data-slot]').length`) >= want, mode + ': pane headers are not drawn');
    out[mode] = st.tiles.map((t) => `${t.w}x${t.h}`).join(' ');
    if (mode !== 'single') shot('07-wm-' + mode);
    void w;
  }
  for (const [n, sess] of sessions) assert(await b.evalIn(sess, 'window.__live') === n, 'page ' + n + ' lost its state while tiling');
  await b.ipc('wm.set', { mode: 'master', ratio: 0.7 });
  let st = await wm();
  const main = st.tiles[0], total = (await sh('rbShell.test.viewport()')).w;
  assert(Math.abs(main.w / total - 0.7) < 0.03, 'ratio not applied: ' + main.w / total);
  const a = st.tiles[0].tab, c2 = st.tiles[1].tab;
  await b.ipc('wm.swap', { a: 0, b: 1 });
  st = await wm();
  assert(st.tiles[0].tab === c2 && st.tiles[1].tab === a, 'swap failed');
  await b.ipc('wm.focus', { slot: 1 });
  assert((await b.tabs()).find((t) => t.active).id === (await wm()).tiles[1].tab, 'focus does not follow the pane');
  const hiddenTab = (await b.tabs()).find((t) => !t.visible && ids.includes(t.id)) || (await b.tabs()).find((t) => !t.visible);
  if (hiddenTab) { await b.ipc('wm.place', { tab: hiddenTab.id, slot: 0 }); assert((await wm()).tiles[0].tab === hiddenTab.id, 'place failed'); }
  const n = (await wm()).tiles.length;
  await b.ipc('wm.remove', { slot: n - 1 });
  assert((await wm()).tiles.length === n - 1 && (await b.tabs()).length >= 4, 'remove pane closed a tab or kept the pane');
  // visible panes are never frozen/discarded by the memory manager
  const frozenVisible = (await b.tabs()).filter((t) => t.visible && (t.frozen || t.discarded));
  assert(frozenVisible.length === 0, 'a visible pane is frozen/discarded');
  return out;
});

await s.test('UI9', 'Рабочие пространства: создание, перенос вкладки, переключение, восстановление после перезапуска', async () => {
  const r = await b.ipc('ws.add', { name: 'Медиа' });
  await b.ipc('ws.moveTab', { tab: ids[0], ws: r.id });
  await b.ipc('ws.switch', { id: r.id });
  await b.ipc('wm.set', { mode: 'single' });
  let st = await wm();
  assert(st.current === r.id && st.tiles.length === 1 && st.tiles[0].tab === ids[0], 'workspace 2 shows ' + JSON.stringify(st.tiles));
  assert(st.workspaces.length === 2 && st.workspaces[1].tabs === 1, JSON.stringify(st.workspaces));
  await sleep(400);
  const shownTabs = await sh(`document.querySelectorAll('[data-item="tabs"] [role="tab"]').length`);
  assert(shownTabs === 1, 'tab strip shows ' + shownTabs + ' tabs in a workspace with one tab');
  await b.ipc('ws.switch', { id: st.workspaces[0].id });
  await b.ipc('wm.set', { mode: 'split' });
  const before = await wm(), urlsBefore = (await b.tabs()).map((t) => t.url + '#' + t.ws);
  await sleep(2600);  // session save is debounced
  await b.stop();
  await b.start();
  await sleep(1500);
  st = await wm();
  const urlsAfter = (await b.tabs()).map((t) => t.url + '#' + t.ws);
  assert(st.workspaces.length === 2 && st.workspaces[1].name === 'Медиа', 'workspaces after restart: ' + JSON.stringify(st.workspaces));
  assert(st.mode === 'split' && st.tiles.length === before.tiles.length, 'mode/panes after restart: ' + st.mode + ' ' + st.tiles.length);
  assert(JSON.stringify(urlsAfter) === JSON.stringify(urlsBefore), 'tabs/workspaces differ after restart');
  const loaded = (await b.tabs()).filter((t) => !t.discarded).length;
  assert(loaded === st.tiles.length, `only visible panes should be loaded after restore: ${loaded} loaded, ${st.tiles.length} panes`);
  await b.ipc('wm.set', { mode: 'single' });
  return { пространства: st.workspaces.map((w) => `${w.name}: ${w.tabs}`), загружено_после_перезапуска: `${loaded} из ${urlsAfter.length} вкладок` };
});

await s.test('UI10', 'Импорт/экспорт версионированного JSON, пользовательский шаблон, проверка чужого файла', async () => {
  const c = clone(await cfg());
  c.name = 'Мой набор'; c.zones.bottom.push({ id: 'st', kind: 'bar', autohide: false, items: ['status', 'flex', 'mem'] });
  const text = (await b.ipc('ui.config.exportText', { config: c })).text, parsed = JSON.parse(text);
  assert(parsed.format === 'rb-ui-layout' && parsed.version === 1, 'format/version missing');
  const back = await b.ipc('ui.config.importText', { text });
  assert(back.issues.length === 0 && JSON.stringify(back.config) === JSON.stringify(parsed), 'round trip changed the layout');
  await b.ipc('ui.templates.put', { config: back.config });
  assert((await b.ipc('ui.templates.get')).userTemplates.some((t) => t.name === 'Мой набор'), 'user template not stored');
  let refused = '';
  try { await b.ipc('ui.templates.put', { config: { ...back.config, name: 'Minimal' } }); } catch (e) { refused = e.message; }
  assert(refused, 'a built-in template name was overwritten');
  const hostile = { format: 'rb-ui-layout', version: 1, name: '<img src=x onerror=alert(1)>', zones: { top: [{ kind: 'bar', items: ['evil', 'back', 'back', '<script>'] }], left: [{ kind: 'bar', size: 99999, items: ['address'] }], nowhere: [] },
    theme: { accent: 'javascript:1', opacity: 0, font: '"><style>' }, hotkeys: { 'Ctrl+Alt+Shift+R': 'close-window', 'A': 'close-window', 'Ctrl+K': 'format-disk' } };
  const h = await b.ipc('ui.config.importText', { text: JSON.stringify(hostile) });
  const hi = itemsOf(h.config);
  assert(['address', 'tabs', 'menu', 'window-controls'].every((i) => hi.includes(i)) && !hi.includes('evil') && hi.filter((i) => i === 'back').length === 1, 'hostile layout: ' + hi.join(' '));
  assert(!h.config.zones.left.some((e) => (e.items || []).includes('address')), 'address left in a vertical bar');
  assert(Object.keys(h.config.hotkeys).length === 0 && h.config.theme.opacity >= 0.6 && /^#[0-9a-f]{6}$/i.test(h.config.theme.accent), 'hostile theme/hotkeys accepted');
  const junk = await b.ipc('ui.config.importText', { text: '{{{ not json' });
  assert(junk.config.name === 'Minimal' && junk.issues.length > 0, 'garbage did not fall back to Minimal');
  await b.ipc('ui.templates.remove', { name: 'Мой набор' });
  return { экспорт_байт: text.length, исправлений_во_враждебном_файле: h.issues.length, примеры: h.issues.slice(0, 4) };
});

await s.test('UI11', 'Горячие клавиши из конфигурации; зарезервированный аварийный сброс Ctrl+Alt+Shift+R', async () => {
  const c = clone(await cfg());
  c.hotkeys = { 'Ctrl+Alt+K': 'new-tab', 'Ctrl+T': 'none' };
  const r = await setCfg(c);
  assert(r.config.hotkeys['Ctrl+Alt+K'] === 'new-tab', 'hotkey dropped: ' + JSON.stringify(r.config.hotkeys) + ' ' + r.issues.join(';'));
  // Real keyboard input (DevTools-injected keys do not reach the browser's accelerator handler).
  const key = async (...vks) => {
    const ps = "Add-Type -Namespace W -Name U -MemberDefinition '[DllImport(\"user32.dll\")] public static extern bool SetForegroundWindow(IntPtr h); [DllImport(\"user32.dll\")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);'; " +
      "$p = Get-Process CefBrowser | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1; [W.U]::SetForegroundWindow($p.MainWindowHandle) | Out-Null; Start-Sleep -Milliseconds 300; " +
      `$k = @(${vks.join(',')}); foreach ($v in $k) { [W.U]::keybd_event($v, 0, 0, [UIntPtr]::Zero) }; [array]::Reverse($k); foreach ($v in $k) { [W.U]::keybd_event($v, 0, 2, [UIntPtr]::Zero) }`;
    execFileSync('pwsh', ['-NoProfile', '-Command', ps], { stdio: 'ignore' });
    await sleep(700);
  };
  const CTRL = 17, ALT = 18, SHIFT = 16;
  let n = (await b.tabs()).length;
  await key(CTRL, ALT, 75);
  assert((await b.tabs()).length === n + 1, 'Ctrl+Alt+K did not open a tab');
  n = (await b.tabs()).length;
  await key(CTRL, 84);
  assert((await b.tabs()).length === n, 'Ctrl+T still bound after being unassigned');
  // break the layout as far as the validator allows, then use the emergency chord
  const odd = clone(info.templates.find((t) => t.name === 'Immersive')); odd.theme.mode = 'light'; odd.zones.left.push({ id: 'x', kind: 'bar', size: 480, autohide: false, items: ['mem'] });
  await setCfg(odd);
  await key(CTRL, ALT, SHIFT, 82);
  const after = await b.ipc('ui.config.get');
  assert(after.builtin, 'emergency reset did not restore Minimal: ' + after.config.name);
  n = (await b.tabs()).length;
  await key(CTRL, 84);
  assert((await b.tabs()).length === n + 1, 'default Ctrl+T not restored after the reset');
  return 'Ctrl+Alt+K назначена и работает, Ctrl+T снята и возвращена сбросом, Ctrl+Alt+Shift+R вернул Minimal';
});

await s.test('UI12', 'Безопасность: адрес нельзя убрать; при автоскрытии виден настоящий адрес сайта; запрос разрешения не скрыть', async () => {
  const c = clone(await cfg());
  for (const z of Object.keys(c.zones)) for (const e of c.zones[z]) if (e.items) e.items = e.items.filter((i) => i !== 'address');
  const r = await b.ipc('ui.config.importText', { text: JSON.stringify(c) });
  assert(itemsOf(r.config).includes('address') && r.issues.length > 0, 'address could be removed');
  await setCfg(info.templates.find((t) => t.name === 'Immersive'));
  const id = await b.open('http://127.0.0.1:8765/page/9');
  await sleep(1200);
  await sh('document.activeElement && document.activeElement.blur()');
  await mouse('mouseMoved', 700, 500, 0);
  await sleep(600);
  const pill = await sh(`(()=>{const o=document.getElementById('origin'); return o&&!o.hidden?o.textContent:''})()`);
  assert(/127\.0\.0\.1/.test(pill) && /не защищено/i.test(pill), 'origin pill missing or wrong: "' + pill + '"');
  const sess = await b.page('page/9', 15000);
  b.evalIn(sess, 'navigator.geolocation.getCurrentPosition(()=>{},()=>{})', false).catch(() => {});
  await waitFor(() => sh(`(()=>{const p=document.getElementById('prompt'); return !!p && !p.hidden && p.getBoundingClientRect().height>0})()`), 8000, 200, 'permission prompt');
  const pr = await rect('#prompt'), vp = await sh('rbShell.test.viewport()');
  assert(pr.y + pr.h <= vp.y + 1, 'permission prompt is covered by the page');
  shot('08-immersive-prompt');
  await sh(`document.querySelector('#prompt button:last-of-type').click()`);
  // an internal page in a tab may not move the page area; a web page has no IPC at all
  const web = await b.evalIn(sess, 'typeof window.cefQuery');
  assert(web === 'undefined', 'web page sees cefQuery');
  await b.ipc('tabs.close', { id });
  await b.ipc('ui.config.reset');
  return { строка_происхождения: pill, веб_странице_доступен_IPC: 'нет' };
});

await b.stop();
// --rb-reset-ui: a stored odd layout is ignored at start
await s.test('UI13', 'Запуск с --rb-reset-ui игнорирует сохранённую компоновку', async () => {
  await b.start();
  await setCfg(info.templates.find((t) => t.name === 'Network Studio'));
  await sleep(800);
  await b.stop();
  await b.start({ args: ['--rb-reset-ui'] });
  const name = (await cfg()).name;
  await b.stop();
  assert(name === 'Minimal', 'layout after --rb-reset-ui: ' + name);
  return 'после запуска с ключом — Minimal';
});
process.exit(s.save() ? 1 : 0);
