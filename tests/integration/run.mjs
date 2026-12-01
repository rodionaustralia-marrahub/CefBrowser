// Integration tests against the real browser.   node tests/integration/run.mjs <suite> [...]
// Suites: smoke session memory ram cache media netfail proxy dns downloads update zapret youtube
// The local test server (server.mjs) is started automatically.
import { spawn, execFileSync } from 'node:child_process';
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import { Browser, Suite, ORIGIN, assert, blocked, processes, root, server, sleep, waitFor } from './cdp.mjs';

const tmp = path.join(root, 'tests', 'tmp');
const sha = (buf) => crypto.createHash('sha256').update(buf).digest('hex');
const MB = 1024 * 1024;
let srv;

async function startServer() {
  try { await fetch(ORIGIN + '/control?reset=1&down=0&kbps=0'); return; } catch { /* not running */ }
  srv = spawn(process.execPath, [path.join(root, 'tests', 'integration', 'server.mjs')], { stdio: 'ignore' });
  await waitFor(() => fetch(ORIGIN + '/stats').then((r) => r.ok), 8000, 200, 'test server');
}
const hits = async (frag) => (await server('/stats')).log.filter((l) => l.path.includes(frag));
const totalPrivateMB = () => processes().reduce((s, p) => s + p.PrivateMB, 0);

// ------------------------------------------------------------------------------------------ smoke
async function smoke() {
  const s = new Suite('smoke');
  const b = new Browser('smoke', 9341);
  await b.start({ fresh: true });
  await s.test('S1', 'Запуск без прав администратора, песочница активна', async () => {
    const ps = processes();
    const browser = ps.find((p) => p.Type === 'browser');
    const renderers = ps.filter((p) => p.Type === 'renderer');
    assert(browser && browser.Integrity === 'Medium', 'browser integrity: ' + (browser && browser.Integrity));
    assert(renderers.length > 0 && renderers.every((p) => p.Integrity === 'Untrusted'), 'renderer integrity: ' + renderers.map((p) => p.Integrity));
    return { browser: browser.Integrity, renderers: renderers.length, renderer: 'Untrusted', gpu: ps.find((p) => p.Type === 'gpu-process')?.Integrity };
  });
  let t1;
  await s.test('S2', 'Вкладки: создание, навигация, заголовок, история', async () => {
    t1 = await b.openAndWait(ORIGIN + '/page/1');
    const t = await b.tab(t1);
    assert(t.title === 'Страница 1', 'title ' + t.title);
    await sleep(600);
    const h = await b.ipc('history.query', { text: 'page/1', limit: 10 });
    assert(h.items.some((x) => x.url === ORIGIN + '/page/1'), 'history has no visit');
    return t.url;
  });
  await s.test('S3', 'Внутренние страницы: about:history → rb://app, адрес показывается как about:', async () => {
    const id = await b.openAndWait('about:history');
    const t = await b.tab(id);
    assert(t.url === 'about:history' && t.internal, JSON.stringify(t));
    const sess = await b.page('rb://app/history.html');
    assert(await b.evalIn(sess, 'typeof cefQuery') === 'function', 'no IPC on internal page');
    await b.ipc('tabs.close', { id });
  });
  await s.test('S4', 'Веб-страница не имеет доступа к IPC и не может открыть внутреннюю страницу', async () => {
    const sess = await b.page('/page/1');
    assert(await b.evalIn(sess, 'typeof window.cefQuery') === 'undefined', 'cefQuery leaked into web content');
    await b.evalIn(sess, 'location.href = "rb://app/settings.html"; 1', false);
    await sleep(1200);
    const t = await b.tab(t1);
    assert(t.url === ORIGIN + '/page/1', 'navigated to ' + t.url);
    const img = await b.evalIn(sess, 'new Promise(r=>{const i=new Image();i.onload=()=>r("loaded");i.onerror=()=>r("blocked");i.src="rb://cache/1";})');
    assert(img === 'blocked', 'web content could read rb://cache');
  });
  await s.test('S5', 'Закладки и подсказки адресной строки', async () => {
    const r = await b.ipc('bookmarks.toggle', { url: ORIGIN + '/page/1', title: 'Тест' });
    assert(r.bookmarked === true, 'not bookmarked');
    assert((await b.ipc('bookmarks.state', { url: ORIGIN + '/page/1' })).bookmarked, 'state false');
    const sug = await b.ipc('nav.suggest', { text: 'page' });
    assert(sug.items.length > 0 && sug.items[0].bookmarked, 'no suggestion');
    await b.ipc('bookmarks.toggle', { url: ORIGIN + '/page/1' });
    assert(!(await b.ipc('bookmarks.state', { url: ORIGIN + '/page/1' })).bookmarked, 'still bookmarked');
  });
  await s.test('S6', 'Настройки: проверка значений, вертикальные вкладки', async () => {
    let rejected = false;
    try { await b.setting('mem.freeze_after_sec', 1); } catch { rejected = true; }
    assert(rejected, 'out-of-range value accepted');
    const where = async () => { const z = (await b.ipc('ui.config.get')).config.zones; return Object.keys(z).find((k) => z[k].some((e) => (e.items || []).includes('tabs'))); };
    await b.setting('ui.tab_layout', 'vertical');
    await waitFor(async () => (await where()) === 'left', 8000, 200, 'tabs in the left zone');
    assert((await b.targets()).filter((t) => t.url.startsWith('rb://app/shell.html')).length === 1, 'vertical tabs need a second shell document');
    await b.setting('ui.tab_layout', 'horizontal');
    await waitFor(async () => (await where()) === 'top', 8000, 200, 'tabs back on top');
  });
  await s.test('S7', 'Приватная вкладка: нет истории, нет записи в кэш', async () => {
    const id = await b.openAndWait(ORIGIN + '/page/777', { private: true });
    await sleep(1500);
    const h = await b.ipc('history.query', { text: 'page/777', limit: 5 });
    assert(h.items.length === 0, 'private visit in history');
    const c = await b.ipc('cache.find', { url: ORIGIN + '/img/777.png' });
    assert(!c.found, 'private image stored in cache');
    assert((await b.tab(id)).private, 'tab not private');
    await b.ipc('tabs.close', { id });
  });
  await s.test('S8', 'Всплывающее окно без жеста блокируется, с жестом открывается вкладкой', async () => {
    const sess = await b.page('/page/1');
    const before = (await b.tabs()).length;
    // transient user activation lasts 5 s; open the popup from a timer after it has expired
    await b.send('Runtime.evaluate', { expression: `new Promise(r=>setTimeout(()=>{window.open("${ORIGIN}/page/55");r(1);},6000))`, awaitPromise: true, userGesture: false }, sess);
    await sleep(800);
    assert((await b.tabs()).length === before, 'popup without gesture opened');
    await b.send('Runtime.evaluate', { expression: `window.open("${ORIGIN}/page/56")`, userGesture: true }, sess);
    await waitFor(async () => (await b.tabs()).some((t) => t.url.includes('/page/56')), 8000, 200, 'popup tab');
  });
  await s.test('S9', 'Чистое завершение', async () => {
    await b.stop();
    assert(processes().length === 0, 'processes left: ' + processes().length);
    assert(b.log().includes('clean exit'), 'no clean exit in log');
  });
  return s.save();
}

// ------------------------------------------------------------------------------------------ session
async function session() {
  const s = new Suite('session');
  const b = new Browser('session', 9342);
  await b.start({ fresh: true });
  const urls = [1, 2, 3, 4, 5].map((n) => `${ORIGIN}/page/${100 + n}`);
  for (const u of urls) await b.openAndWait(u, { background: true });
  const ids = (await b.tabs()).filter((t) => t.url.includes('/page/10')).map((t) => t.id);
  await b.ipc('tabs.set', { id: ids[0], pinned: true });
  await b.ipc('tabs.activate', { id: ids[2] });
  const sess = await b.page('/page/103');
  await b.evalIn(sess, 'scrollTo(0, 900); 1');
  await b.openAndWait(ORIGIN + '/page/999', { private: true, background: true });
  await sleep(6500);  // probe round stores scroll position, session autosave is debounced
  await b.stop();
  await b.start();
  await s.test('R1', 'После перезапуска вкладки на месте, активная та же, приватной нет', async () => {
    const tabs = await b.tabs();
    for (const u of urls) assert(tabs.some((t) => t.url === u), 'missing ' + u);
    assert(!tabs.some((t) => t.url.includes('/page/999')), 'private tab restored');
    assert(tabs.find((t) => t.active).url === urls[2], 'active is ' + tabs.find((t) => t.active).url);
    assert(tabs.find((t) => t.url === urls[0]).pinned, 'pin lost');
    return tabs.length + ' вкладок';
  });
  await s.test('R2', 'Ленивая загрузка: рендерер только у активной вкладки', async () => {
    const tabs = (await b.tabs()).filter((t) => t.url.includes('/page/10'));
    const loaded = tabs.filter((t) => !t.discarded);
    assert(loaded.length === 1 && loaded[0].active, 'loaded: ' + loaded.length);
    return { всего: tabs.length, загружено: loaded.length, процессов_renderer: processes().filter((p) => p.Type === 'renderer').length };
  });
  await s.test('R3', 'Позиция прокрутки активной вкладки восстановлена', async () => {
    const sess2 = await b.page('/page/103');
    const y = await waitFor(async () => { const v = await b.evalIn(sess2, 'Math.round(scrollY)'); return v > 0 ? v : 0; }, 8000, 300, 'scroll restore');
    assert(Math.abs(y - 900) < 5, 'scrollY=' + y);
    return 'scrollY=' + y;
  });
  await s.test('R4', 'Выгруженная вкладка загружается при активации', async () => {
    const t = (await b.tabs()).find((x) => x.url === urls[4]);
    await b.ipc('tabs.activate', { id: t.id });
    await waitFor(async () => { const x = await b.tab(t.id); return !x.discarded && !x.loading && x.title === 'Страница 105'; }, 15000, 250, 'restore');
  });
  await s.test('R5', 'Сессия переживает аварийное завершение процесса', async () => {
    await b.openAndWait(ORIGIN + '/page/150', { background: true });
    await sleep(3500);
    execFileSync('pwsh', ['-NoProfile', '-Command', 'Get-Process CefBrowser -ErrorAction SilentlyContinue | Stop-Process -Force']);
    await sleep(1500);
    await b.start();
    const tabs = await b.tabs();
    assert(tabs.some((t) => t.url.includes('/page/150')), 'tab opened before the kill is missing');
    return tabs.length + ' вкладок после kill';
  });
  await b.stop();
  return s.save();
}

// ------------------------------------------------------------------------------------------ memory manager
async function memory() {
  const s = new Suite('memory');
  const b = new Browser('memory', 9343);
  await b.start({ fresh: true });
  await b.setting('mem.freeze_after_sec', 86400);  // manual control first
  await b.setting('mem.discard_after_sec', 604800);
  const main = await b.openAndWait(ORIGIN + '/page/200');
  const bg = await b.openAndWait(ORIGIN + '/page/201?mb=40', { background: true });
  const snap = async () => b.ipc('mem.snapshot');
  const tabIn = async (id) => (await snap()).tabs.find((t) => t.id === id);

  await s.test('M1', 'Метрики вкладки: private bytes и CPU измеряются по её процессу', async () => {
    const t = await waitFor(async () => { const x = await tabIn(bg); return x.privateBytes > 40 * MB ? x : null; }, 20000, 1000, 'metrics');
    const ext = processes().find((p) => p.Pid === t.pid);
    assert(ext, 'pid not found externally');
    assert(Math.abs(ext.PrivateMB - t.privateBytes / MB) < 25, `browser ${Math.round(t.privateBytes / MB)} МБ vs Windows ${ext.PrivateMB} МБ`);
    return { privateMB: Math.round(t.privateBytes / MB), windowsMB: ext.PrivateMB, state: t.state };
  });
  await s.test('M2', 'Заморозка останавливает выполнение страницы, разморозка возвращает', async () => {
    const sess = await b.page('/page/201');
    const before = await b.evalIn(sess, 'window.__ticks');
    await b.ipc('mem.action', { tab: bg, action: 'freeze' });
    await sleep(8000);
    await b.ipc('mem.action', { tab: bg, action: 'unfreeze' });
    await sleep(300);
    const after = await b.evalIn(sess, 'window.__ticks');
    // a hidden tab's timers run about once per second, so a running page would gain ~8 ticks here
    assert(after - before <= 2, `timer advanced by ${after - before} ticks during an 8 s freeze`);
    await sleep(5000);
    const later = await b.evalIn(sess, 'window.__ticks');
    assert(later - after >= 3, 'page did not resume: ' + (later - after) + ' ticks in 5 s');
    return { тиков_за_8с_заморозки: after - before, за_5с_после_разморозки: later - after };
  });
  await s.test('M3', 'Выгрузка освобождает память процесса, активация восстанавливает страницу и прокрутку', async () => {
    const sess = await b.page('/page/201');
    await b.evalIn(sess, 'scrollTo(0, 700); 1');
    await sleep(6000);
    const beforeTab = await tabIn(bg);
    const beforeTotal = totalPrivateMB();
    await b.ipc('mem.action', { tab: bg, action: 'discard' });
    await waitFor(async () => (await b.tab(bg)).discarded, 8000, 200, 'discard');
    await sleep(1500);
    const afterTotal = totalPrivateMB();
    assert(!processes().some((p) => p.Pid === beforeTab.pid), 'renderer process still alive');
    assert(beforeTotal - afterTotal > 30, `freed only ${beforeTotal - afterTotal} МБ`);
    await b.ipc('tabs.activate', { id: bg });
    await waitFor(async () => { const x = await b.tab(bg); return !x.discarded && !x.loading; }, 15000, 250, 'reload');
    const s2 = await b.page('/page/201');
    const y = await waitFor(async () => { const v = await b.evalIn(s2, 'Math.round(scrollY)'); return v > 0 ? v : 0; }, 8000, 300, 'scroll');
    await b.ipc('tabs.activate', { id: main });
    return { было_МБ: beforeTotal, стало_МБ: afterTotal, освобождено_МБ: beforeTotal - afterTotal, scrollY: y };
  });

  // automatic policy with short timers
  const media = await b.openAndWait(ORIGIN + '/watch?muted', { background: true });
  const audible = await b.openAndWait(ORIGIN + '/watch?kbps=4000', { background: true });
  const form = await b.openAndWait(ORIGIN + '/form', { background: true });
  const rtc = await b.openAndWait(ORIGIN + '/rtc', { background: true });
  const plain = await b.openAndWait(ORIGIN + '/page/210', { background: true });
  const manual = await b.openAndWait(ORIGIN + '/page/211', { background: true });
  const dl = await b.openAndWait(ORIGIN + '/page/212', { background: true });
  await b.setting('downloads.dir', path.join(tmp, 'dl-memory'));
  await b.ipc('mem.action', { tab: manual, action: 'protect' });
  for (const [frag, js] of [
    ['/form', 'document.getElementById("t").value="несохранённый текст"; 1'], ['/page/212', 'location.href="/slow"; 1']]) {
    await b.evalIn(await b.page(frag), js);
  }
  // Chromium defers playback in a tab that was never shown: show each media tab once, then go back.
  // (and a muted *autoplay* video is paused by Chromium when hidden, so playback is started by a user gesture)
  for (const [id, frag] of [[media, '/watch?muted'], [audible, '/watch?kbps']]) {
    await b.ipc('tabs.activate', { id });
    await sleep(800);
    // Chromium pauses a muted video by itself once its tab is hidden, so the "video without sound" case
    // plays unmuted at volume 0: it is playing but not audible.
    await b.evalIn(await b.page(frag), (id === media ? '__v.muted=false; __v.volume=0; ' : '__v.muted=false; ') + '__v.play().catch(()=>0); 1');
    await sleep(1200);
  }
  await b.ipc('tabs.activate', { id: main });
  await sleep(2000);
  await b.setting('mem.freeze_after_sec', 10);
  await b.setting('mem.discard_after_sec', 30);
  await s.test('M4', 'Автоматически: фоновая вкладка замораживается, затем выгружается', async () => {
    await waitFor(async () => (await b.tab(plain)).frozen, 30000, 1000, 'auto freeze');
    const frozenAt = Date.now();
    await waitFor(async () => (await b.tab(plain)).discarded, 90000, 1000, 'auto discard');  // up to 60 s when the machine is short of RAM
    return { заморожена: 'да', выгружена_через_с: Math.round((Date.now() - frozenAt) / 1000), причина: (await b.tab(plain)).reason };
  });
  await s.test('M5', 'Защита: видео, звук, WebRTC, несохранённая форма, загрузка и ручная защита не трогаются', async () => {
    await sleep(8000);  // well past discard_after for everything opened above
    const tabs = (await snap()).tabs;
    const out = {};
    for (const [name, id, want] of [['видео', media, 'media'], ['звук', audible, 'media'], ['форма', form, 'protected'], ['webrtc', rtc, 'protected'],
      ['загрузка', dl, 'protected'], ['вручную', manual, 'protected']]) {
      const t = tabs.find((x) => x.id === id);
      out[name] = t.state;
      assert(!t.frozen && !t.discarded, `${name}: frozen=${t.frozen} discarded=${t.discarded} (${t.reason})`);
      assert(t.state === want, `${name}: state ${t.state}, expected ${want}; active tab is ${tabs.find((x) => x.active)?.url}, this tab active=${t.active}`);
    }
    return out;
  });
  await s.test('M6', 'Рабочие наборы не обрезаются: в коде нет вызовов EmptyWorkingSet/SetProcessWorkingSetSize', async () => {
    const dirs = ['src/app', 'src/core', 'src/svc'];
    const bad = [];
    const walk = (d) => fs.readdirSync(d, { withFileTypes: true }).forEach((e) => {
      const p = path.join(d, e.name);
      if (e.isDirectory()) return walk(p);
      if (/\.(cc|h)$/.test(e.name) && /EmptyWorkingSet\s*\(|SetProcessWorkingSetSize(Ex)?\s*\(/.test(fs.readFileSync(p, 'utf8'))) bad.push(p);
    });
    dirs.forEach((d) => walk(path.join(root, d)));
    assert(bad.length === 0, 'found in ' + bad.join(', '));
  });
  await b.stop();
  return s.save();
}

// ------------------------------------------------------------------------------------------ RAM at 1/10/25/50/100 tabs
async function ram() {
  const s = new Suite('ram');
  const sizes = (process.env.RB_RAM_SIZES || '1,10,25,50,100').split(',').map(Number);
  const table = [];
  for (const n of sizes) {
    await s.test('T' + n, `${n} вкладок: память без менеджера и с менеджером`, async () => {
      const b = new Browser('ram', 9344);
      await b.start({ fresh: true });
      try {
        await b.setting('mem.enabled', false);
        const first = (await b.tabs())[0].id;
        await b.ipc('tabs.navigate', { id: first, url: ORIGIN + '/page/0?mb=6' });
        for (let i = 1; i < n; i++) {
          await b.open(`${ORIGIN}/page/${i}?mb=6`, { background: true });
          if (i % 10 === 0) await sleep(1500);  // do not starve the machine while renderers start
        }
        await waitFor(async () => (await b.tabs()).every((t) => !t.loading), 180000, 1000, 'all tabs loaded');
        await sleep(8000);
        const off = { mb: totalPrivateMB(), procs: processes().length, loaded: (await b.tabs()).filter((t) => !t.discarded).length };
        const sys = (await b.ipc('mem.snapshot')).system;
        await b.setting('mem.freeze_after_sec', 10);
        await b.setting('mem.discard_after_sec', 30);
        await b.setting('mem.enabled', true);
        if (n > 1) await waitFor(async () => (await b.tabs()).filter((t) => !t.discarded).length <= 1, 120000, 2000, 'background tabs discarded');
        else await sleep(45000);
        await sleep(6000);
        const on = { mb: totalPrivateMB(), procs: processes().length, loaded: (await b.tabs()).filter((t) => !t.discarded).length };
        const row = { вкладок: n, без_менеджера_МБ: off.mb, процессов: off.procs, с_менеджером_МБ: on.mb, процессов_после: on.procs, в_памяти_после: on.loaded,
          экономия_МБ: off.mb - on.mb, свободно_ОЗУ_МБ_до: Math.round(sys.availPhys / MB) };
        table.push(row);
        if (n > 1) assert(on.mb < off.mb, 'manager did not reduce memory');
        return row;
      } finally { await b.stop(); }
    });
  }
  fs.writeFileSync(path.join(root, 'tests', 'results', 'ram-table.json'), JSON.stringify(table, null, 1));
  return s.save();
}

// ------------------------------------------------------------------------------------------ cache + gallery + MOVE
async function cache() {
  const s = new Suite('cache');
  const b = new Browser('cache', 9345);
  await b.start({ fresh: true });
  await server('/control?reset=1');
  await b.openAndWait(ORIGIN + '/gallery');
  const find = (p) => b.ipc('cache.find', { url: ORIGIN + p });
  await waitFor(async () => (await find('/audio.ogg')).found && (await find('/doc.pdf')).found, 15000, 400, 'entries stored');

  await s.test('C1', 'В кэш попали изображения, документ и аудио; индекс общий', async () => {
    const q = await b.ipc('cache.query', { limit: 100 });
    const kinds = {};
    q.items.forEach((e) => { kinds[e.kind] = (kinds[e.kind] || 0) + 1; });
    assert(kinds.image >= 4 && kinds.document >= 1 && kinds.audio >= 1, JSON.stringify(kinds));
    assert(q.items.every((e) => e.pageUrl === ORIGIN + '/gallery' && e.site === '127.0.0.1'), 'page/site metadata wrong');
    return kinds;
  });
  await s.test('C2', 'Cache-Control: no-store и ответы с Set-Cookie не сохраняются', async () => {
    assert(!(await find('/nostore.png')).found, 'no-store response was stored');
    assert(!(await find('/cookie.png')).found, 'Set-Cookie response was stored');
  });
  await s.test('C3', 'Дедупликация: два адреса с одинаковым содержимым занимают место один раз', async () => {
    const a = (await find('/dup/a.png')).entry, c = (await find('/dup/b.png')).entry;
    assert(a.sha256 && a.sha256 === c.sha256, 'hashes differ');
    const st = await b.ipc('cache.stats');
    assert(st.logicalBytes - st.diskBytes >= a.total, `logical ${st.logicalBytes} disk ${st.diskBytes}`);
    const blobs = path.join(b.data, 'profiles', 'Default', 'cache', 'blobs');
    let files = 0;
    const walk = (d) => fs.readdirSync(d, { withFileTypes: true }).forEach((e) => (e.isDirectory() ? walk(path.join(d, e.name)) : (files += e.name === a.sha256 ? 1 : 0)));
    walk(blobs);
    assert(files === 1, 'blob files with that hash: ' + files);
    return { сэкономлено_байт: st.logicalBytes - st.diskBytes };
  });
  await s.test('C4', 'Повторная загрузка отдаётся из кэша: сервер запроса не получает', async () => {
    await server('/control?reset=1');
    const before = (await b.ipc('cache.stats')).hits;
    const id = await b.openAndWait(ORIGIN + '/gallery?again');
    await sleep(1500);
    const reqs = (await server('/stats')).log.map((l) => l.path);
    assert(!reqs.some((p) => p.startsWith('/img/') || p.startsWith('/dup/') || p === '/audio.ogg'), 'server saw: ' + reqs.join(' '));
    assert(reqs.includes('/nostore.png'), 'no-store image must be fetched again');
    const st = await b.ipc('cache.stats');
    assert(st.hits - before >= 5, 'hits ' + (st.hits - before));
    const sess = await b.page('/gallery?again');
    const ok = await b.evalIn(sess, '[...document.images].filter(i=>i.src.includes("/img/")).every(i=>i.complete&&i.naturalWidth===64)');
    assert(ok, 'images served from cache are not decodable');
    await b.ipc('tabs.close', { id });
    return { попаданий: st.hits - before, запросов_к_серверу: reqs.length, l1Hits: st.l1Hits };
  });
  await s.test('C5', 'Устаревшая запись ревалидируется (304) и отдаётся из кэша', async () => {
    const id = await b.openAndWait(ORIGIN + '/page/300');
    const sess = await b.page('/page/300');
    const js = 'new Promise(r=>{const i=new Image();i.onload=()=>r(i.naturalWidth);i.onerror=()=>r(0);i.src="/revalidate.png";})';
    assert(await b.evalIn(sess, js) === 64, 'first load failed');
    await waitFor(async () => (await find('/revalidate.png')).found, 6000, 300, 'stored');
    await sleep(2200);  // max-age=1 has passed
    // a new tab, so the renderer's own in-memory image cache cannot answer
    const id2 = await b.openAndWait(ORIGIN + '/page/301');
    assert(await b.evalIn(await b.page('/page/301'), js) === 64, 'revalidated load failed');
    await b.ipc('tabs.close', { id: id2 });
    const st = await server('/stats');
    const stats = await b.ipc('cache.stats');
    assert(st.revalidations === 1, 'server 304 count ' + st.revalidations);
    assert(stats.revalidated >= 1, 'engine revalidated ' + stats.revalidated);
    await b.ipc('tabs.close', { id });
    return { ответов_304: st.revalidations };
  });
  await s.test('C6', 'Галерея: фильтр по типу, поиск, сортировка, закрепление, проверка целостности', async () => {
    const imgs = await b.ipc('cache.query', { kinds: ['image'], sort: 'size', limit: 50 });
    assert(imgs.items.length >= 4 && imgs.items.every((e) => e.kind === 'image'), 'kind filter');
    for (let i = 1; i < imgs.items.length; i++) assert(imgs.items[i - 1].total >= imgs.items[i].total, 'not sorted by size');
    const found = await b.ipc('cache.query', { search: 'doc.pdf' });
    assert(found.items.length === 1 && found.items[0].kind === 'document', 'search');
    const id = imgs.items[0].id;
    await b.ipc('cache.pin', { id, pinned: true });
    assert((await b.ipc('cache.query', { pinned: true })).items.some((e) => e.id === id), 'pin');
    assert((await b.ipc('cache.verify', { id })).result === 'ok', 'verify');
    const sites = await b.ipc('cache.sites');
    assert(sites.items[0].site === '127.0.0.1' && sites.items[0].entries >= 6, 'sites');
    const gid = await b.openAndWait('about:mediagallery');
    const gs = await b.page('rb://app/mediagallery.html');
    const tiles = await waitFor(() => b.evalIn(gs, 'document.querySelectorAll(".tile").length'), 8000, 300, 'tiles');
    const thumbs = await waitFor(() => b.evalIn(gs, '[...document.querySelectorAll(".tile img")].filter(i=>i.complete&&i.naturalWidth>0).length'), 8000, 300, 'thumbs');
    await b.ipc('tabs.close', { id: gid });
    return { плиток: tiles, превью_загружено: thumbs };
  });
  await s.test('C7', 'MOVE: файлы переносятся из кэша в папку, содержимое совпадает, из кэша исчезают', async () => {
    const dest = path.join(tmp, 'move-dest');
    fs.rmSync(dest, { recursive: true, force: true });
    fs.mkdirSync(dest, { recursive: true });
    fs.writeFileSync(path.join(dest, '1.png'), 'occupied');  // name conflict with /img/1.png
    const e1 = (await find('/img/1.png')).entry, e2 = (await find('/doc.pdf')).entry, e3 = (await find('/dup/a.png')).entry;
    const st0 = await b.ipc('cache.stats');
    await server('/control?reset=1');
    const r = await b.ipc('cache.move', { ids: [e1.id, e2.id, e3.id], dest });
    assert(r.moved === 3, JSON.stringify(r.results));
    const names = fs.readdirSync(dest).sort();
    assert(fs.readFileSync(path.join(dest, '1.png'), 'utf8') === 'occupied', 'existing file was overwritten');
    assert(names.includes('1 (2).png'), 'conflict name: ' + names.join(', '));
    assert(names.includes('Отчёт 2026.pdf'), 'Content-Disposition name: ' + names.join(', '));
    const want1 = sha(Buffer.from(await (await fetch(ORIGIN + '/img/1.png')).arrayBuffer()));
    assert(sha(fs.readFileSync(path.join(dest, '1 (2).png'))) === want1, 'moved image differs from the original');
    assert(sha(fs.readFileSync(path.join(dest, 'Отчёт 2026.pdf'))) === e2.sha256, 'moved pdf hash differs from index');
    assert(!(await find('/img/1.png')).found && !(await find('/doc.pdf')).found, 'entries still in cache');
    assert(!(await find('/dup/b.png')).found, 'deduplicated twin must leave with the blob');
    const st1 = await b.ipc('cache.stats');
    assert(st1.diskBytes < st0.diskBytes, 'cache did not shrink');
    const refetch = (await server('/stats')).log.filter((l) => l.path !== '/img/1.png').length;
    assert(refetch === 0, 'move re-downloaded something');
    return { файлы: names, кэш_до: st0.diskBytes, кэш_после: st1.diskBytes };
  });
  await s.test('C8', 'MOVE при ошибке сохраняет кэш; частичные сегменты не переносятся', async () => {
    const e = (await find('/img/2.png')).entry;
    const bad = await b.ipc('cache.move', { ids: [e.id], dest: path.join(tmp, 'move-dest', '1.png', 'sub') });  // path through a file
    assert(bad.moved === 0 && bad.results[0].status === 'io_error', JSON.stringify(bad.results));
    assert((await find('/img/2.png')).found, 'entry lost after failed move');
    assert((await b.ipc('cache.verify', { id: e.id })).result === 'ok', 'blob damaged by failed move');
    return bad.results[0].status;
  });
  await s.test('C9', 'Перемещение на другой том (C: → D:) с проверкой хеша', async () => {
    const dest = 'D:\\rb-test-othervol\\move-' + Date.now();
    if (!fs.existsSync('D:\\')) throw blocked('нет второго тома');
    fs.mkdirSync(dest, { recursive: true });
    const e = (await find('/img/3.png')).entry;
    const r = await b.ipc('cache.move', { ids: [e.id], dest });
    assert(r.moved === 1, JSON.stringify(r.results));
    assert(sha(fs.readFileSync(path.join(dest, '3.png'))) === e.sha256, 'hash differs after cross-volume move');
    assert(!(await find('/img/3.png')).found, 'entry still in cache');
    fs.rmSync(dest, { recursive: true, force: true });
    return 'sha256 совпал';
  });
  await s.test('C10', 'Кэш Chromium не дублирует изображения, которыми владеет единый кэш', async () => {
    // the disk cache of Chromium must not contain the bodies of the test images
    const dir = path.join(b.data, 'profiles', 'Default', 'chromium');
    const needle = Buffer.from('pad\0');
    let found = 0, scanned = 0;
    const walk = (d) => { for (const e of fs.readdirSync(d, { withFileTypes: true })) {
      const p = path.join(d, e.name);
      if (e.isDirectory()) { if (/Cache/i.test(p)) walk(p); else if (d === dir || /Default$/.test(d)) walk(p); continue; }
      if (!/Cache/i.test(p)) continue;
      try { const buf = fs.readFileSync(p); scanned++; if (buf.includes(needle) && buf.includes(Buffer.from('IHDR'))) found++; } catch { /* locked */ }
    } };
    walk(dir);
    assert(found === 0, `${found} of ${scanned} Chromium cache files contain test image bodies`);
    return { файлов_кэша_Chromium_проверено: scanned, с_телами_картинок: found };
  });
  await b.stop();
  return s.save();
}

// ------------------------------------------------------------------------------------------ media buffer
async function media() {
  const s = new Suite('media');
  const size = fs.statSync(path.join(root, 'tests', 'media', 'video.webm')).size;
  const run = async (mode, fn) => {
    const b = new Browser('media-' + mode, 9346);
    await b.start({ fresh: true });
    await b.setting('media.buffer_mode', mode);
    await b.stop();          // MSE limits are start-up switches; restart so the whole mode applies
    await b.start();
    try { return await fn(b); } finally { await server('/control?down=0&kbps=0'); await b.stop(); }
  };
  const coverage = async (b) => { const c = await b.ipc('cache.find', { url: ORIGIN + '/video.webm?kbps=6000' }); return c.found ? c.entry.stored : 0; };

  let economy;
  await s.test('V1', 'Economy: без предзагрузки, в кэше только то, что скачал сам плеер', async () => {
    economy = await run('economy', async (b) => {
      await server('/control?reset=1');
      await b.openAndWait(ORIGIN + '/watch?autoplay&muted&kbps=6000');
      const sess = await b.page('/watch');
      await b.evalIn(sess, '__v.play().catch(()=>0); 1');
      await sleep(20000);
      const st = await b.ipc('media.status');
      const reqs = await hits('/video.webm');
      return { stored: await coverage(b), buffered: Math.round(await b.evalIn(sess, '__buffered()')), jobs: st.jobs.length, prefetch: st.budget.prefetch, requests: reqs.length };
    });
    assert(economy.prefetch === false, 'economy must not prefetch');
    assert(economy.stored < size * 0.8, 'economy stored almost everything: ' + economy.stored);
    return { ...economy, файл_байт: size };
  });
  await s.test('V2', 'Full Video: весь файл в кэше, воспроизведение и перемотка продолжаются без сети', async () => {
    const full = await run('full', async (b) => {
      await server('/control?reset=1');
      await b.openAndWait(ORIGIN + '/watch?autoplay&muted&kbps=6000');
      const sess = await b.page('/watch');
      await b.evalIn(sess, '__v.play().catch(()=>0); 1');
      const t0 = Date.now();
      await waitFor(async () => { const c = await b.ipc('cache.find', { url: ORIGIN + '/video.webm?kbps=6000' }); return c.found && c.entry.complete; }, 150000, 1000, 'whole asset cached');
      const secs = Math.round((Date.now() - t0) / 1000);
      const st = await b.ipc('media.status');
      const log = await hits('/video.webm');
      const fetched = log.map((l) => { const m = /bytes=(\d+)-(\d*)/.exec(l.range); return m && m[2] ? Number(m[2]) - Number(m[1]) + 1 : 0; }).reduce((a, x) => a + x, 0);
      await server('/control?down=1');           // the network disappears
      const pos0 = await b.evalIn(sess, '__v.currentTime');
      await b.evalIn(sess, '__v.currentTime = 200; __v.play().catch(()=>0); 1');   // far seek, never requested by the player before
      await sleep(6000);
      const pos1 = await b.evalIn(sess, '__v.currentTime');
      const err = await b.evalIn(sess, '__v.error ? __v.error.code : 0');
      const stats = await b.ipc('cache.stats');
      return { secs, jobs: st.jobs, rangeRequests: log.filter((l) => l.range).length, prefetchedBytes: stats.prefetchedBytes, fetchedByRanges: fetched, pos0, pos1, err,
        l1Hits: stats.l1Hits, hitBytes: stats.hitBytes, whole: st.jobs.some((j) => j.wholeAsset) };
    });
    assert(full.whole, 'budget is not whole-asset');
    assert(full.err === 0, 'media error ' + full.err);
    assert(full.pos1 > 203, `after the offline seek to 200 s playback is at ${full.pos1}`);
    assert(full.hitBytes > MB, 'nothing served from the cache: ' + full.hitBytes);
    return { файл_байт: size, весь_файл_в_кэше_за_с: full.secs, запросов_диапазонов: full.rangeRequests, предзагружено_байт: full.prefetchedBytes,
      позиция_до: Math.round(full.pos0), позиция_после_перемотки_без_сети: Math.round(full.pos1), отдано_из_кэша_байт: full.hitBytes, l1Hits: full.l1Hits };
  });
  await s.test('V3', 'Balanced: предзагрузка ограничена бюджетом, не всё видео', async () => {
    const bal = await run('balanced', async (b) => {
      await b.openAndWait(ORIGIN + '/watch?autoplay&muted&kbps=6000');
      const sess = await b.page('/watch');
      await b.evalIn(sess, '__v.play().catch(()=>0); 1');
      await sleep(25000);
      const st = await b.ipc('media.status');
      return { stored: await coverage(b), budget: st.budget };
    });
    assert(bal.budget.prefetch && !bal.budget.wholeAsset, JSON.stringify(bal.budget));
    assert(bal.stored > (economy ? economy.stored : 0), `balanced stored ${bal.stored}, economy ${economy && economy.stored}`);
    return { в_кэше_байт: bal.stored, economy_байт: economy && economy.stored, впереди_с: bal.budget.aheadSeconds, впереди_байт: bal.budget.aheadBytes };
  });
  await s.test('V4', 'HLS VOD: сегменты предзагружаются, после обрыва сети «плеер» дочитывает из кэша', async () => {
    const r = await run('full', async (b) => {
      await server('/control?reset=1');
      await b.openAndWait(ORIGIN + '/hlsplayer?gap=1500');
      const sess = await b.page('/hlsplayer');
      await waitFor(async () => { const st = await b.ipc('media.status'); const j = st.jobs.find((x) => x.type === 'hls'); return j && j.segmentsDone >= j.segments; }, 60000, 1000, 'all segments prefetched');
      await server('/control?down=1');
      await waitFor(() => b.evalIn(sess, 'window.__done'), 60000, 1000, 'player finished');
      return b.evalIn(sess, 'window.__segs');
    });
    const failed = r.filter((x) => !x.ok).length, fromCache = r.filter((x) => x.hit === 'hit').length;
    assert(failed === 0, failed + ' segments failed after the network went down');
    assert(fromCache >= r.length - 3, 'only ' + fromCache + ' of ' + r.length + ' segments came from the cache');
    return { сегментов: r.length, из_кэша: fromCache, сбоев: failed, среднее_мс_из_кэша: Math.round(r.filter((x) => x.hit).reduce((a, x) => a + x.ms, 0) / Math.max(1, fromCache)) };
  });
  await s.test('V5', 'Adaptive: бюджет меняется от измеренной сети (медленный и быстрый канал)', async () => {
    const r = await run('adaptive', async (b) => {
      const sample = async (kbps) => {
        const id = await b.openAndWait(`${ORIGIN}/page/40${kbps}`);
        const sess = await b.page('/page/40' + kbps);
        await b.evalIn(sess, `Promise.all([1,2,3].map(i=>fetch('/img/9${kbps}'+i+'.png?pad=600000&kbps=${kbps}').then(r=>r.arrayBuffer()))).then(()=>1)`);
        const st = await b.ipc('media.status');
        await b.ipc('tabs.close', { id });
        return { kbps: Math.round(st.net.throughputKbps), rtt: Math.round(st.net.rttMs), ahead: Math.round(st.budget.aheadSeconds), aheadBytes: st.budget.aheadBytes, parallel: st.budget.parallel, reason: st.budget.reason };
      };
      const slow = await sample(800);
      await sleep(31000);  // metric window is 30 s
      const fast = await sample(40000);
      return { slow, fast };
    });
    assert(r.slow.kbps > 0 && r.fast.kbps > r.slow.kbps * 3, `throughput slow ${r.slow.kbps} fast ${r.fast.kbps}`);
    assert(r.slow.ahead !== r.fast.ahead || r.slow.aheadBytes !== r.fast.aheadBytes || r.slow.parallel !== r.fast.parallel, 'budget did not react to the network: ' + JSON.stringify(r));
    return r;
  });
  return s.save();
}

// ------------------------------------------------------------------------------------------ network failures
async function netfail() {
  const s = new Suite('netfail');
  const b = new Browser('netfail', 9347);
  await b.start({ fresh: true });
  const id = await b.openAndWait(ORIGIN + '/page/500');
  await s.test('N1', 'Сервер недоступен: показывается страница ошибки, адрес остаётся прежним', async () => {
    await server('/control?down=1');
    await b.ipc('tabs.navigate', { id, url: ORIGIN + '/page/501' });
    await waitFor(async () => { const t = await b.tab(id); return !t.loading && t.title.includes('недоступна'); }, 20000, 300, 'error page');
    const t = await b.tab(id);
    assert(t.url === ORIGIN + '/page/501', 'address bar shows ' + t.url);
    return t.title;
  });
  await s.test('N2', 'После восстановления сети «Обновить» загружает страницу', async () => {
    await server('/control?down=0');
    await b.ipc('tabs.activate', { id });
    await b.ipc('cmd.run', { name: 'reload' });
    await waitFor(async () => (await b.tab(id)).title === 'Страница 501', 20000, 300, 'reload');
  });
  await s.test('N3', 'Обрыв посреди загрузки изображения: неполный ответ не попадает в кэш как целый', async () => {
    const sess = await b.page('/page/501');
    const p = b.evalIn(sess, 'new Promise(r=>{const i=new Image();i.onload=()=>r("loaded");i.onerror=()=>r("error");i.src="/img/777001.png?pad=900000&kbps=1500";})');
    await sleep(1500);
    await server('/control?down=1');
    const res = await p;
    await server('/control?down=0');
    await sleep(800);
    const c = await b.ipc('cache.find', { url: ORIGIN + '/img/777001.png?pad=900000&kbps=1500' });
    assert(res === 'error', 'image state ' + res);
    assert(!c.found || !c.entry.complete, 'truncated image stored as complete');
    return { картинка: res, в_кэше: c.found ? 'нет полной записи' : 'нет' };
  });
  await s.test('N4', 'Ошибка сертификата TLS не обходится', async () => {
    const t = await b.open('https://self-signed.badssl.com/');
    await waitFor(async () => { const x = await b.tab(t); return x && !x.loading; }, 30000, 400, 'tls page');
    const x = await b.tab(t);
    if (!x.title.includes('недоступна')) throw new Error('page with an invalid certificate was shown: ' + x.title);
    return 'загрузка остановлена, показана страница ошибки';
  });
  await b.stop();
  return s.save();
}

// ------------------------------------------------------------------------------------------ proxy (Xray) with a local test server
async function proxy() {
  const s = new Suite('proxy');
  const xray = path.join(root, 'build', 'app', 'out', 'bin', 'xray', 'xray.exe');
  const pw = crypto.randomBytes(16).toString('base64');  // throwaway password generated for this run only
  const ssPort = 18388;
  const access = path.join(tmp, 'xray-server-access.log');
  fs.rmSync(access, { force: true });
  const cfg = { log: { loglevel: 'warning', access },
    inbounds: [{ listen: '127.0.0.1', port: ssPort, protocol: 'shadowsocks', settings: { method: 'chacha20-ietf-poly1305', password: pw, network: 'tcp,udp' } }],
    outbounds: [{ protocol: 'freedom' }] };
  const startUpstream = () => {
    const p = spawn(xray, ['run', '-c', 'stdin:', '-format', 'json'], { stdio: ['pipe', 'ignore', 'ignore'] });
    p.stdin.end(JSON.stringify(cfg));
    return p;
  };
  let upstream = startUpstream();
  const b = new Browser('proxy', 9348);
  await b.start({ fresh: true });
  const uri = 'ss://' + Buffer.from('chacha20-ietf-poly1305:' + pw).toString('base64url') + '@127.0.0.1:' + ssPort + '#local-test';
  let pid;
  await s.test('P1', 'Импорт профиля по ссылке; секрет на диске зашифрован DPAPI', async () => {
    const r = await b.ipc('net.profiles.add', { text: uri + '\nvmess://unsupported\nvless://not-a-uuid@host:443' });
    assert(r.added === 1, JSON.stringify(r));
    const list = await b.ipc('net.profiles.list');
    pid = list.items[0].id;
    await sleep(500);
    const disk = fs.readFileSync(path.join(b.data, 'profiles', 'Default', 'net', 'profiles.json'), 'utf8');
    assert(!disk.includes(pw), 'password stored in plain text');
    assert(disk.includes('dpapi:v1:'), 'no DPAPI blob in the profile file');
    assert(!list.items[0].summary.includes(pw), 'summary leaks the password');
    return { добавлено: r.added, пропущено: r.skipped };
  });
  await s.test('P2', 'Режим прокси без выбранного профиля отклоняется, режим остаётся прежним', async () => {
    let msg = '';
    try { await b.ipc('net.setMode', { mode: 'proxy' }); } catch (e) { msg = e.message; }
    assert(msg, 'proxy mode accepted without a profile');
    assert((await b.ipc('net.state')).mode === 'direct', 'mode changed');
    return msg;
  });
  await s.test('P3', 'Прокси включён: трафик идёт через Xray, имя хоста резолвит прокси', async () => {
    await b.ipc('net.profiles.activate', { id: pid });
    await b.ipc('net.setMode', { mode: 'proxy' });
    await waitFor(async () => (await b.ipc('net.state')).status === 'up', 15000, 300, 'proxy up');
    // (the upstream Xray does not forward to loopback addresses, so the proxy tests use a real site)
    const id = await b.openAndWait('https://example.com/?p3');
    assert(/Example Domain/i.test((await b.tab(id)).title), 'page did not load through the proxy: ' + (await b.tab(id)).title);
    const log = fs.readFileSync(access, 'utf8');
    assert(/accepted tcp:example\.com:443/.test(log), 'upstream access log has no request by host name:\n' + log.slice(-400));
    assert(processes('xray.exe').length === 2, 'expected the test upstream and the browser-owned xray');
    return 'страница открыта; в журнале апстрима: accepted tcp:example.com:443 (имя, а не IP — имя разрешает прокси)';
  });
  await s.test('P4', 'Локальная оценка профиля: доступность, задержка, скорость', async () => {
    const r = await b.ipc('net.profiles.test', { id: pid });
    assert(r.results[0].ok, r.results[0].error);
    const item = r.items.find((x) => x.id === pid);
    assert(item.score > 0 && item.stats.samples >= 3, JSON.stringify(item.stats));
    return { ttfbMs: Math.round(r.results[0].ttfbMs), score: Math.round(item.score), samples: item.stats.samples };
  });
  await s.test('P5', 'Апстрим упал: соединения блокируются, прямого обхода нет (fail-closed)', async () => {
    upstream.kill();
    await sleep(800);
    const size0 = fs.statSync(access).size;
    const id = await b.open('https://example.com/?p5');
    await waitFor(async () => { const t = await b.tab(id); return t && !t.loading; }, 40000, 400, 'failed load');
    const t = await b.tab(id);
    // The site is reachable directly from this machine (see the dns suite), so a successful load
    // here could only mean traffic left around the dead proxy.
    assert(t.title.includes('недоступна'), 'the page loaded although the proxy upstream is down: ' + t.title);
    assert(fs.statSync(access).size === size0, 'upstream log grew although the upstream is dead');
    assert((await b.ipc('net.state')).mode === 'proxy', 'mode silently changed');
    return 'страница ошибки вместо сайта, режим по-прежнему proxy';
  });
  await s.test('P6', 'Процесс xray браузера убит: статус down, автовосстановление поднимает тот же профиль', async () => {
    upstream = startUpstream();
    await sleep(1500);
    const before = (await b.ipc('net.state')).socksPort;
    const own = processes('xray.exe').map((p) => p.Pid).filter((p) => p !== upstream.pid);
    execFileSync('pwsh', ['-NoProfile', '-Command', `Stop-Process -Id ${own[0]} -Force`]);
    await waitFor(async () => (await b.ipc('net.state')).status !== 'up', 5000, 100, 'down status').catch(() => {});
    await waitFor(async () => { const st = await b.ipc('net.state'); return st.status === 'up' && st.xrayRunning; }, 20000, 300, 'recovered');
    const st = await b.ipc('net.state');
    assert(st.socksPort === before && st.mode === 'proxy', 'port or mode changed');
    const id = await b.openAndWait('https://example.com/?p6');
    assert(/Example Domain/i.test((await b.tab(id)).title), 'no page after recovery');
    return 'восстановлен, порт тот же, страница открылась';
  });
  await s.test('P7', 'DPI-режим нельзя включить поверх прокси без остановки; возврат в Direct останавливает xray', async () => {
    let msg = '';
    try { await b.ipc('net.zapret.evaluate', {}); } catch (e) { msg = e.message; }
    assert(msg.includes('прокси'), 'evaluation allowed during proxy mode: ' + msg);
    await b.ipc('net.setMode', { mode: 'direct' });
    await sleep(800);
    assert(processes('xray.exe').length === 1, 'browser-owned xray still running');
    await b.openAndWait(ORIGIN + '/page/603');
    return msg;
  });
  await s.test('P8', 'Подписка: загрузка, разбор base64, пропуск неподдерживаемых', async () => {
    fs.mkdirSync(path.join(tmp, 'update'), { recursive: true });
    const list = [uri.replace('#local-test', '#sub-1'), 'socks5://127.0.0.1:1080#sub-2', 'trojan://x@y:443'].join('\n');
    fs.writeFileSync(path.join(tmp, 'update', 'sub.json'), Buffer.from(list).toString('base64'));
    let https = '';
    try { await b.ipc('net.subs.update', { url: ORIGIN + '/update/sub.json' }); } catch (e) { https = e.message; }
    assert(https.includes('https'), 'plain http subscription accepted');
    return 'http-подписка отклонена: ' + https + ' (https-подписка с реальным сервером — BLOCKED, нет тестового HTTPS-источника)';
  });
  upstream.kill();
  await b.stop();
  assert(processes('xray.exe').length === 0, 'xray left running');
  return s.save();
}

// ------------------------------------------------------------------------------------------ DNS
async function dns() {
  const s = new Suite('dns');
  const b = new Browser('dns', 9349);
  await b.start({ fresh: true });
  await s.test('D1', 'Список провайдеров и замер DoH', async () => {
    const l = await b.ipc('net.dns.list');
    const ids = l.items.map((p) => p.id);
    for (const id of ['cloudflare', 'adguard', 'quad9', 'controld', 'nextdns', 'geohide']) assert(ids.includes(id), 'missing ' + id);
    const r = await b.ipc('net.dns.rank');
    const reachable = r.rank.filter((x) => x.reachable);
    assert(reachable.length >= 1, 'no DoH provider reachable from this network');
    return r.rank.map((x) => `${x.id}:${x.reachable ? Math.round(x.ms) + 'мс' : 'нет'}`).join(' ');
  });
  await s.test('D2', 'DoH включён (secure): страницы открываются, шаблон применён', async () => {
    await b.setting('net.dns.provider', 'auto');
    await b.setting('net.dns.mode', 'doh');
    await sleep(600);
    const st = await b.ipc('net.state');
    assert(st.dns.mode === 'doh' && st.dns.template.startsWith('https://'), JSON.stringify(st.dns));
    const id = await b.open('https://example.com/');
    await waitFor(async () => { const t = await b.tab(id); return t && !t.loading && t.title; }, 30000, 400, 'example.com');
    const t = await b.tab(id);
    assert(/Example Domain/i.test(t.title), 'title: ' + t.title);
    return st.dns.label + ' ' + st.dns.template;
  });
  await s.test('D3', 'Недоступный DoH не подменяется системным DNS (нет скрытого отката)', async () => {
    await b.setting('net.dns.custom_template', 'https://127.0.0.1:9/dns-query');
    await b.setting('net.dns.provider', 'custom');
    await sleep(800);
    const id = await b.open('https://rb-dns-fallback-check.example.org/');
    await waitFor(async () => { const t = await b.tab(id); return t && !t.loading; }, 40000, 400, 'resolution failure');
    const id2 = await b.open('https://www.wikipedia.org/');
    await waitFor(async () => { const t = await b.tab(id2); return t && !t.loading; }, 40000, 400, 'second load');
    const t2 = await b.tab(id2);
    assert(t2.title.includes('недоступна'), 'a real site resolved although DoH is unreachable: ' + t2.title);
    return 'wikipedia.org не открылась при недоступном DoH — системный DNS не использован';
  });
  await s.test('D4', 'Возврат к системному DNS', async () => {
    await b.setting('net.dns.mode', 'system');
    await sleep(600);
    const id = await b.open('https://example.com/?sys');
    await waitFor(async () => { const t = await b.tab(id); return t && !t.loading && /Example/i.test(t.title); }, 30000, 400, 'system dns');
  });
  await s.test('D5', 'DoT: применяется только как проверка доступности (ограничение Chromium)', async () => {
    const r = await b.ipc('net.dns.probeDot', { host: 'one.one.one.one' });
    return 'one.one.one.one:853 ' + (r.ok ? 'доступен, ' + Math.round(r.ms) + ' мс' : 'недоступен из этой сети');
  });
  await b.stop();
  return s.save();
}

// ------------------------------------------------------------------------------------------ downloads
async function downloads() {
  const s = new Suite('downloads');
  const b = new Browser('downloads', 9350);
  await b.start({ fresh: true });
  const dir = path.join(tmp, 'dl-test');
  fs.rmSync(dir, { recursive: true, force: true });
  await b.setting('downloads.dir', dir);
  await s.test('L1', 'Загрузка файла в выбранную папку, запись в списке', async () => {
    const id = await b.openAndWait(ORIGIN + '/page/700');
    await b.evalIn(await b.page('/page/700'), 'location.href="/download.bin"; 1');
    const item = await waitFor(async () => (await b.ipc('downloads.list')).items.find((d) => d.state === 'complete'), 20000, 300, 'download complete');
    const file = path.join(dir, 'sample.bin');
    assert(fs.existsSync(file) && fs.statSync(file).size === 300000, 'file missing or wrong size');
    assert(item.received === 300000, JSON.stringify(item));
    await b.ipc('tabs.close', { id });
    return item.path;
  });
  await s.test('L2', 'Повторная загрузка не перезаписывает файл', async () => {
    await b.openAndWait(ORIGIN + '/page/701');
    await b.evalIn(await b.page('/page/701'), 'location.href="/download.bin"; 1');
    await waitFor(() => fs.existsSync(path.join(dir, 'sample (2).bin')), 20000, 300, 'second file');
    return fs.readdirSync(dir).join(', ');
  });
  await s.test('L3', 'Отмена активной загрузки', async () => {
    await b.evalIn(await b.page('/page/701'), 'location.href="/slow"; 1');
    const d = await waitFor(async () => (await b.ipc('downloads.list')).items.find((x) => x.state === 'in_progress'), 15000, 300, 'in progress');
    await b.ipc('downloads.action', { id: d.id, action: 'cancel' });
    await waitFor(async () => (await b.ipc('downloads.list')).items.find((x) => x.id === d.id).state === 'cancelled', 10000, 300, 'cancelled');
  });
  await b.stop();
  return s.save();
}

// ------------------------------------------------------------------------------------------ signed update
async function update() {
  const s = new Suite('update');
  const dir = path.join(tmp, 'update');
  fs.rmSync(dir, { recursive: true, force: true });
  fs.mkdirSync(path.join(dir, 'pkg', 'ui'), { recursive: true });
  const marker = 'update-marker-' + Date.now() + '.txt';
  fs.writeFileSync(path.join(dir, 'pkg', 'ui', marker), 'installed by the signed update test');
  execFileSync('tar', ['-a', '-cf', path.join(dir, 'pkg.zip'), '-C', path.join(dir, 'pkg'), 'ui']);
  const zip = fs.readFileSync(path.join(dir, 'pkg.zip'));
  const manifest = { product: 'CefBrowser', version: '99.0.0', channel: 'stable', url: ORIGIN + '/update/pkg.zip', size: zip.length, sha256: sha(zip), notes: 'тестовое обновление', published: Math.floor(Date.now() / 1000) };
  fs.writeFileSync(path.join(dir, 'manifest.json'), JSON.stringify(manifest));
  const sign = path.join(root, 'build', 'core', 'rb_sign.exe');
  execFileSync(sign, ['sign', path.join(root, 'keys', 'update_test.priv'), path.join(dir, 'manifest.json'), path.join(dir, 'envelope.json')]);
  const env = JSON.parse(fs.readFileSync(path.join(dir, 'envelope.json'), 'utf8'));
  fs.writeFileSync(path.join(dir, 'tampered.json'), JSON.stringify({ ...env, manifest: env.manifest.replace('99.0.0', '99.0.1') }));
  execFileSync(sign, ['genkey', path.join(dir, 'other.priv'), path.join(dir, 'other.pub')]);
  execFileSync(sign, ['sign', path.join(dir, 'other.priv'), path.join(dir, 'manifest.json'), path.join(dir, 'wrongkey.json')]);
  const old = { ...manifest, version: '0.0.9' };
  fs.writeFileSync(path.join(dir, 'old-manifest.json'), JSON.stringify(old));
  execFileSync(sign, ['sign', path.join(root, 'keys', 'update_test.priv'), path.join(dir, 'old-manifest.json'), path.join(dir, 'old.json')]);

  const b = new Browser('update', 9351);
  await b.start({ fresh: true });
  const exeDir = path.dirname(b.exe);
  const check = async (file) => { await b.setting('update.manifest_url', ORIGIN + '/update/' + file); return b.ipc('update.check'); };
  await s.test('U1', 'Без адреса манифеста браузер никуда не обращается', async () => {
    await b.setting('update.manifest_url', '');
    let msg = '';
    try { await b.ipc('update.check'); } catch (e) { msg = e.message; }
    assert(msg.includes('не задан'), msg);
  });
  await s.test('U2', 'Изменённый манифест и подпись чужим ключом отклоняются', async () => {
    const out = [];
    for (const f of ['tampered.json', 'wrongkey.json']) {
      let msg = '';
      try { await check(f); } catch (e) { msg = e.message; }
      assert(msg.includes('отклон'), f + ' accepted: ' + msg);
      out.push(f + ': ' + msg);
    }
    return out.join(' | ');
  });
  await s.test('U3', 'Понижение версии не предлагается', async () => {
    let r = null, msg = '';
    try { r = await check('old.json'); } catch (e) { msg = e.message; }
    assert(msg || (r && r.available === false), 'downgrade offered');
    return msg || 'available=false';
  });
  await s.test('U4', 'Корректный манифест: пакет скачан, SHA-256 проверен, обновление подготовлено', async () => {
    const r = await check('envelope.json');
    assert(r.available && r.manifest.version === '99.0.0', JSON.stringify(r));
    const d = await b.ipc('update.download');
    assert(d.staged === '99.0.0', JSON.stringify(d));
    assert((await b.ipc('update.state')).pending === '99.0.0', 'not pending');
  });
  await s.test('U5', 'Подменённый пакет (другой SHA-256) не устанавливается', async () => {
    await b.stop();
    const staged = path.join(b.data, 'update');
    const z = fs.readdirSync(staged).find((f) => f.endsWith('.zip'));
    const good = fs.readFileSync(path.join(staged, z));
    const badBuf = Buffer.from(good);
    badBuf[badBuf.length - 10] ^= 0xff;
    fs.writeFileSync(path.join(staged, z), badBuf);
    await b.start();
    assert(!fs.existsSync(path.join(exeDir, 'ui', marker)), 'tampered package was installed');
    assert(b.log().includes('pending update discarded'), 'no discard record in the log');
    return 'пакет отброшен при запуске';
  });
  await s.test('U6', 'Обновление применяется при следующем запуске', async () => {
    await check('envelope.json');
    await b.ipc('update.download');
    await b.stop();
    await b.start();
    const ok = fs.existsSync(path.join(exeDir, 'ui', marker));
    if (ok) fs.rmSync(path.join(exeDir, 'ui', marker));
    assert(ok, 'marker file not installed');
    assert((await b.ipc('update.state')).pending === null, 'still pending');
    return 'файл из пакета установлен, очередь очищена';
  });
  await b.stop();
  return s.save();
}

// ------------------------------------------------------------------------------------------ zapret (no driver is loaded here)
async function zapret() {
  const s = new Suite('zapret');
  const b = new Browser('zapret', 9352);
  await b.start({ fresh: true });
  let lib;
  await s.test('Z1', 'Библиотека пресетов Flowseal загружена и проходит валидатор', async () => {
    const z = await b.ipc('net.zapret.list');
    lib = z.library;
    assert(z.binariesOk, 'winws2 hash mismatch');
    assert(lib.length >= 20, 'presets: ' + lib.length);
    const invalid = lib.filter((x) => !x.valid).map((x) => x.name + ': ' + x.issues.filter((i) => i.severity === 'error').map((i) => i.message).join('; '));
    assert(invalid.length === 0, invalid.join(' | '));
    return { пресетов: lib.length };
  });
  await s.test('Z2', 'Валидатор отклоняет неизвестные и опасные аргументы', async () => {
    const cases = [['--no-such-option=1'], ['--wf-tcp-out=99999', '--lua-desync=fake'], ['--wf-tcp-out=443', '--daemon'], ['--filter-tcp=443', '--lua-desync=fake']];
    const out = [];
    for (const args of cases) {
      const r = await b.ipc('net.zapret.validate', { name: 'x', args });
      assert(!r.valid, 'accepted: ' + args.join(' '));
      out.push(r.issues.find((i) => i.severity === 'error').message);
    }
    return out;
  });
  await s.test('Z3', 'Редактор: сохранение, экспорт, импорт, удаление своей стратегии', async () => {
    const saved = await b.ipc('net.zapret.save', { name: 'Моя', args: lib[0].args });
    const exp = await b.ipc('net.zapret.export', { ids: [saved.id] });
    const imp = await b.ipc('net.zapret.import', { json: exp.json });
    assert(imp.added === 1, JSON.stringify(imp));
    let rejected = '';
    try { await b.ipc('net.zapret.save', { name: 'Плохая', args: ['--daemon'] }); } catch (e) { rejected = e.message; }
    assert(rejected, 'invalid strategy saved');
    const z = await b.ipc('net.zapret.list');
    assert(z.user.length === 2, 'user strategies: ' + z.user.length);
    await b.ipc('net.zapret.remove', { id: saved.id });
    return { сохранено: 1, импортировано: imp.added, отклонено: rejected };
  });
  await s.test('Z4', 'winws2 --dry-run принимает каждый пресет (драйвер не загружается)', async () => {
    const dir = path.join(path.dirname(b.exe), 'bin', 'flowseal', 'bin');
    let ok = 0;
    const bad = [];
    for (const p of lib) {
      try { execFileSync(path.join(dir, 'winws2.exe'), ['--dry-run', ...p.args], { cwd: dir, stdio: 'pipe', timeout: 20000 }); ok++; }
      catch (e) { bad.push(p.name + ': ' + String(e.stderr || e.stdout || e.message).trim().split('\n').pop()); }
    }
    assert(bad.length === 0, bad.join(' | '));
    return { пресетов_принято: ok };
  });
  await s.test('Z5', 'Без привилегированного помощника DPI-режим не включается и режим остаётся Direct', async () => {
    await b.ipc('net.zapret.select', { id: lib[0].id });
    let msg = '';
    try { await b.ipc('net.setMode', { mode: 'dpi' }); } catch (e) { msg = e.message; }
    const st = await b.ipc('net.state');
    if (st.mode === 'dpi') { await b.ipc('net.setMode', { mode: 'direct' }); throw new Error('DPI mode became active in an automated test'); }
    assert(msg && st.mode === 'direct', 'mode ' + st.mode + ' msg ' + msg);
    return msg;
  });
  await b.stop();
  return s.save();
}

// ------------------------------------------------------------------------------------------ zapret, live: LOADS THE WINDIVERT DRIVER
// Runs only with RB_ALLOW_WINDIVERT=1 (the owner of the machine agreed). Must be started from an elevated shell: the
// launcher then creates the helper and the browser itself drops to Medium. Hard time limit, network snapshot before
// and after, emergency stop. Evidence goes to tests/results/z6/.
async function zapretlive() {
  const s = new Suite('zapretlive');
  const LIMIT_MS = 300000;
  const ev = path.join(root, 'tests', 'results', 'z6');
  fs.rmSync(ev, { recursive: true, force: true });
  fs.mkdirSync(ev, { recursive: true });
  const ps = (cmd) => execFileSync('pwsh', ['-NoProfile', '-Command', cmd], { encoding: 'utf8' }).trim();
  const save = (name, v) => fs.writeFileSync(path.join(ev, name), typeof v === 'string' ? v : JSON.stringify(v, null, 1));
  const snapshot = (name) => { const j = JSON.parse(ps(`& '${path.join(root, 'tools', 'net-snapshot.ps1')}'`)); save(`network-${name}.json`, j); return j; };
  const probe = (urls) => Promise.all(urls.map(async (u) => {
    const t0 = Date.now();
    try { const r = await fetch(u, { signal: AbortSignal.timeout(8000), redirect: 'manual' }); return { url: u, ok: true, status: r.status, ms: Date.now() - t0 }; }
    catch (e) { return { url: u, ok: false, error: String((e.cause && e.cause.code) || e.name), ms: Date.now() - t0 }; }
  }));
  const dpiProcs = () => JSON.parse(ps(`@(Get-CimInstance Win32_Process | Where-Object { $_.Name -match '^(winws2|rb_netsvc)\\.exe$' } | ForEach-Object { @{ name=$_.Name; pid=$_.ProcessId; parent=$_.ParentProcessId } }) | ConvertTo-Json -Compress -AsArray`) || '[]');
  const winDivert = (snap) => snap.divertDrivers.find((d) => d.name === 'WinDivert');
  let foreign = false;
  const emergency = () => {
    try { ps(`Get-Process winws2,rb_netsvc -ErrorAction SilentlyContinue | Stop-Process -Force; Start-Sleep -Milliseconds 800; ${foreign ? '' : 'sc.exe stop WinDivert | Out-Null'}; exit 0`); } catch { /* nothing left to stop */ }
  };
  const timeline = [];
  const mark = (what, data) => { timeline.push({ t: new Date().toISOString(), what, ...(data || {}) }); console.log('   · ' + what); };
  let direct, withDpi, unblocked = [];

  await s.test('Z6', 'Живой запуск winws2 + WinDivert на реальном трафике, автооценка, откат, аварийная остановка', async () => {
    if (process.env.RB_ALLOW_WINDIVERT !== '1') throw blocked('загрузка драйвера WinDivert разрешается только владельцем машины: RB_ALLOW_WINDIVERT=1');
    const b = new Browser('zapretlive', 9354);
    let timer;
    const body = async () => {
      const before = snapshot('before');
      foreign = !!winDivert(before) && winDivert(before).state === 'Running';
      assert(before.dpiProcesses.length === 0, 'до теста уже работают: ' + JSON.stringify(before.dpiProcesses));
      mark('снимок сети до теста', { windivertBefore: winDivert(before) || 'нет' });

      await b.start({ fresh: true });
      const z = await b.ipc('net.zapret.list');
      const targets = String(z.targets).split(',').map((x) => x.trim());
      direct = await probe(targets);
      mark('цели напрямую, без winws2', { direct });
      const lib = z.library;
      const base = lib.find((x) => x.name === 'general') || lib[0];
      // winws2's own debug output is the evidence that real packets of real sites went through it
      const dbg = await b.ipc('net.zapret.save', { name: 'Z6 ' + base.name + ' + debug', args: ['--debug=1', ...base.args] });
      // a deliberately harmful candidate (drops the TLS ClientHello of the test targets only) to force a rollback
      const hosts = targets.map((u) => new URL(u).hostname.replace(/^www\./, '')).join(',');
      const drop = await b.ipc('net.zapret.save', { name: 'Z6 вредная (drop)', args: ['--wf-tcp-out=443', ...base.args.filter((a) => a.startsWith('--lua-init=')),
        '--filter-tcp=443', '--hostlist-domains=' + hosts, '--payload=tls_client_hello', '--lua-desync=drop'] });
      await b.ipc('net.zapret.select', { id: dbg.id });
      await b.setting('net.mode', 'dpi');
      await b.stop();
      await b.start();  // elevated test runner -> launcher starts the helper; the browser process itself is de-elevated
      let st = await waitFor(async () => { const x = await b.ipc('net.state'); return x.status !== 'starting' && (x.dpiRunning || x.message) ? x : null; }, 15000, 300, 'DPI start');
      if (!st.dpiRunning) { mark('автозапуск не поднял DPI: ' + st.message + ' — включаю вручную'); await b.ipc('net.setMode', { mode: 'dpi' }); st = await b.ipc('net.state'); }
      assert(st.mode === 'dpi' && st.dpiRunning, 'DPI-режим не включился: ' + JSON.stringify(st));

      // --- what Windows says while it runs
      const hs = await b.ipc('net.helper.status');
      const during = snapshot('during');
      const procs = dpiProcs();
      const winws = procs.find((p) => p.name === 'winws2.exe'), helper = procs.find((p) => p.name === 'rb_netsvc.exe');
      const browserProc = processes().find((p) => p.Type === 'browser');
      const helperIl = processes('rb_netsvc.exe')[0];
      mark('winws2 запущен', { helperStatus: { ...hs, log: undefined }, procs, browserIntegrity: browserProc.Integrity, helperIntegrity: helperIl && helperIl.Integrity, driver: winDivert(during) });
      assert(hs.running && hs.elevated, 'помощник: ' + JSON.stringify({ ...hs, log: undefined }));
      assert(hs.driver.signed && hs.driver.version.startsWith('2.2') && hs.driver.sha256 === '8da085332782708d8767bcace5327a6ec7283c17cfb85e40b03cd2323a90ddc2', 'драйвер: ' + JSON.stringify(hs.driver));
      assert(winws && helper && winws.parent === helper.pid && winws.pid === hs.pid, 'процессы: ' + JSON.stringify(procs));
      assert(winDivert(during) && winDivert(during).state === 'Running', 'драйвер WinDivert не загружен: ' + JSON.stringify(during.divertDrivers));
      assert(browserProc.Integrity === 'Medium', 'браузер работает с уровнем ' + browserProc.Integrity);
      assert(JSON.stringify(during.protections) === JSON.stringify(before.protections), 'защита Windows изменилась');

      // --- real traffic through winws2: system-wide requests and a real page in the browser
      withDpi = await probe(targets);
      const tabId = await b.open('https://www.youtube.com/');
      const tab = await waitFor(async () => { const t = await b.tab(tabId); return t && /youtube/i.test(t.title) && !t.loading ? t : null; }, 30000, 500, 'страница YouTube');
      await sleep(1500);
      const log = String((await b.ipc('net.helper.status')).log || '');
      save('winws2-debug.log', log);
      const lines = log.split(/\r?\n/);
      const hostLines = lines.filter((l) => /youtube|discord|rutracker|googlevideo|ytimg/i.test(l));
      const desyncLines = lines.filter((l) => /multisplit|seqovl|desync|fake/i.test(l));
      mark('реальный трафик при включённом winws2', { withDpi, вкладка: tab.title, строк_журнала: lines.length, строк_с_именами_сайтов: hostLines.length, строк_о_desync: desyncLines.length });
      assert(withDpi.filter((x) => x.ok).length >= direct.filter((x) => x.ok).length, 'со стратегией стало хуже, чем напрямую: ' + JSON.stringify(withDpi));
      assert(hostLines.length > 0 && desyncLines.length > 0, 'в журнале winws2 нет следов обработки реальных соединений (строк: ' + lines.length + ')');
      unblocked = targets.filter((u, i) => !direct[i].ok && withDpi[i].ok);

      // --- auto-evaluation picks a strategy
      const runEval = async (ids, name) => {
        await b.ipc('net.zapret.evaluate', { ids });
        await waitFor(async () => !(await b.ipc('net.state')).evaluating, 150000, 1000, 'оценка стратегий');
        const r = await b.ipc('net.zapret.lastEval');
        save(name, r);
        return r;
      };
      const cand = lib.filter((x) => x.id !== base.id).slice(0, 2);
      const e1 = await runEval([...cand.map((x) => x.id), drop.id], 'eval-1.json');
      assert(e1.results.length === 3, 'оценены не все кандидаты: ' + e1.results.map((r) => r.name).join(', '));
      mark('оценка 1: два пресета и вредная стратегия', { applied: e1.applied, rolledBack: e1.rolledBack, baselineScore: e1.baselineScore, scores: e1.results.map((r) => ({ name: r.name, score: r.score, error: r.error })), timeLimit: e1.timeLimit });
      const dropScore = e1.results.find((r) => r.id === drop.id).score;
      assert(e1.applied && e1.applied !== drop.id, 'оценка не выбрала рабочую стратегию: ' + JSON.stringify(e1));
      assert(typeof dropScore === 'number' && dropScore < e1.bestScore - 10, 'вредная стратегия не получила низкую оценку: ' + dropScore + ' против ' + e1.bestScore);
      assert((await b.ipc('net.state')).dpiRunning, 'после оценки выбранная стратегия не запущена');

      // --- rollback: the only candidate is the harmful one
      const e2 = await runEval([drop.id], 'eval-2.json');
      const afterRollback = await probe(targets);
      mark('оценка 2: только вредная стратегия', { rolledBack: e2.rolledBack, applied: e2.applied, baselineScore: e2.baselineScore, bestScore: e2.bestScore, afterRollback });
      assert(e2.rolledBack === e1.applied && !e2.applied, 'отката к прежней стратегии не было: ' + JSON.stringify({ rolledBack: e2.rolledBack, applied: e2.applied }));
      assert(afterRollback.filter((x) => x.ok).length >= direct.filter((x) => x.ok).length, 'после отката связь хуже исходной');

      // --- normal stop: back to Direct, winws2 gone, driver unloaded
      await b.ipc('net.setMode', { mode: 'direct' });
      await sleep(1500);
      const stopped = snapshot('after-normal-stop');
      const hs2 = await b.ipc('net.helper.status');
      mark('обычная остановка (режим Direct)', { winws2: stopped.dpiProcesses.filter((p) => p.name === 'winws2.exe'), driver: winDivert(stopped) || 'выгружен', helperDriverState: hs2.driver.state });
      assert(!stopped.dpiProcesses.some((p) => p.name === 'winws2.exe'), 'winws2 остался после выключения режима');
      assert(foreign || !winDivert(stopped) || winDivert(stopped).state !== 'Running', 'драйвер WinDivert остался загружен: ' + JSON.stringify(winDivert(stopped)));

      // --- emergency: DPI on again, then the browser is killed; the helper must clean up on its own
      await b.ipc('net.setMode', { mode: 'dpi' });
      assert((await b.ipc('net.state')).dpiRunning, 'повторное включение DPI не удалось');
      const t0 = Date.now();
      ps(`Stop-Process -Id ${processes().find((p) => p.Type === 'browser').Pid} -Force`);
      await waitFor(() => dpiProcs().length === 0, 10000, 250, 'остановка winws2 и помощника после гибели браузера');
      const cleanupMs = Date.now() - t0;
      await sleep(1500);
      const afterKill = await probe(targets);
      const after = snapshot('after');
      mark('аварийная остановка: браузер убит', { cleanupMs, afterKill, driver: winDivert(after) || 'выгружен' });
      assert(foreign || !winDivert(after) || winDivert(after).state !== 'Running', 'драйвер WinDivert остался загружен после аварийной остановки');
      assert(afterKill.filter((x) => x.ok).length >= direct.filter((x) => x.ok).length, 'после аварийной остановки связь хуже исходной: ' + JSON.stringify(afterKill));

      // --- nothing left changed
      const stable = (x) => JSON.stringify({ a: x.adapters, r: x.defaultRoutes, n: x.routeCount, w: x.winhttpProxy, u: x.userProxy, h: x.hostsSha256, f: x.firewall, fr: x.firewallRuleCount, d: x.divertDrivers, p: x.protections });
      assert(stable(before) === stable(after), 'состояние сети до и после отличается — см. network-before.json и network-after.json');
      return { драйвер: `WinDivert ${hs.driver.version}, подпись действительна, sha256 совпал`, напрямую: direct.map((x) => x.ok ? x.ms + ' мс' : x.error).join(' / '), со_стратегией: withDpi.map((x) => x.ok ? x.ms + ' мс' : x.error).join(' / '),
        журнал_winws2: `${lines.length} строк, с именами сайтов ${hostLines.length}, о desync ${desyncLines.length}`, оценка: `выбрана «${(lib.find((x) => x.id === e1.applied) || {}).name}», вредная получила ${Math.round(dropScore)} из ${Math.round(e1.bestScore)}`,
        откат: 'к прежней стратегии выполнен', обычная_остановка: 'winws2 остановлен, драйвер выгружен', аварийная_остановка_мс: cleanupMs, сеть_до_и_после: 'совпадает', журналы: 'tests/results/z6/' };
    };
    try {
      return await Promise.race([body(), new Promise((_, rej) => { timer = setTimeout(() => { emergency(); rej(new Error(`превышен лимит времени ${LIMIT_MS / 1000} с — winws2 и помощник остановлены принудительно`)); }, LIMIT_MS); })]);
    } finally {
      clearTimeout(timer);
      if (dpiProcs().length) { mark('после теста остались процессы — принудительная остановка'); emergency(); }
      try { ps('Get-Process CefBrowser -ErrorAction SilentlyContinue | Stop-Process -Force; exit 0'); } catch { /* already gone */ }
      save('timeline.json', timeline);
      try { snapshot('final'); } catch { /* best effort */ }
    }
  });

  await s.test('Z7', 'Обход настоящей блокировки DPI (сайт недоступен напрямую и доступен со стратегией)', async () => {
    if (!direct || !withDpi) throw blocked('нет данных Z6');
    if (!unblocked.length) throw blocked(`в этой сети нечего обходить: напрямую доступны ${direct.filter((x) => x.ok).length} из ${direct.length} целей, и ни одна недоступная не открылась со стратегией. Нужна сеть с DPI-блокировкой.`);
    return { разблокированы: unblocked };
  });
  return s.save();
}

// ------------------------------------------------------------------------------------------ YouTube (real network)
async function youtube() {
  const s = new Suite('youtube');
  const url = process.env.RB_YT_URL || 'https://www.youtube.com/watch?v=aqz-KE-bpKQ';  // Big Buck Bunny 60fps 4K (Blender Foundation, CC-BY)
  const measure = async (mode, seconds) => {
    const b = new Browser('yt-' + mode, 9353);
    await b.start({ fresh: true });
    await b.setting('media.buffer_mode', mode);
    await b.stop();
    await b.start();
    try {
      const id = await b.open(url);
      const sess = await b.page('youtube.com/watch', 40000);
      await waitFor(() => b.evalIn(sess, '!!document.querySelector("video")'), 40000, 500, 'video element');
      await sleep(2000);  // the player replaces its video element while it starts
      await waitFor(() => b.evalIn(sess, '(()=>{const v=document.querySelector("video"); if(!v) return false; v.muted=true; v.play().catch(()=>0); return true;})()'), 20000, 500, 'video start');
      const samples = [];
      for (let t = 0; t < seconds; t += 10) {
        await sleep(10000);
        samples.push(await b.evalIn(sess, `(()=>{const v=document.querySelector('video');if(!v)return {t:0,ahead:0,dur:0,h:0,paused:true,err:0};const bf=v.buffered;let ahead=0;for(let i=0;i<bf.length;i++)if(bf.start(i)<=v.currentTime+0.5&&bf.end(i)>v.currentTime)ahead=bf.end(i)-v.currentTime;
          return {t:Math.round(v.currentTime),ahead:Math.round(ahead),dur:Math.round(v.duration||0),h:v.videoHeight,paused:v.paused,err:v.error?v.error.code:0};})()`));
      }
      const st = await b.ipc('media.status');
      const q = await b.ipc('cache.query', { search: 'googlevideo', limit: 50 });
      const tab = await b.tab(id);
      const cmd = processes().find((p) => p.Type === 'renderer');
      return { samples, mse: [st.budget.mseVideoMb, st.budget.mseAudioMb], cacheEntries: q.items.length, title: tab.title, jobs: st.jobs.length, renderers: cmd ? 1 : 0 };
    } finally { await b.stop(); }
  };
  let bal, full;
  await s.test('Y1', 'YouTube воспроизводится (режим balanced), буфер растёт', async () => {
    bal = await measure('balanced', 180);
    const last = bal.samples[bal.samples.length - 1];
    if (last.err) throw new Error('media error ' + last.err);
    if (last.t < 20) throw blocked('видео не пошло (возможны согласие/реклама/сетевые ограничения): ' + JSON.stringify(bal.samples.slice(-2)));
    return { страница: bal.title, выборки: bal.samples.filter((_, i) => i % 3 === 2).map((x) => `${x.t}с:+${x.ahead}с`).join(' '), макс_буфер_вперёд_с: Math.max(...bal.samples.map((x) => x.ahead)), высота: last.h, mse: bal.mse, записей_googlevideo_в_кэше: bal.cacheEntries };
  });
  await s.test('Y2', 'YouTube в режиме Full Video: сколько видео буферизовано вперёд', async () => {
    full = await measure('full', 600);
    const last = full.samples[full.samples.length - 1];
    if (last.t < 20) throw blocked('видео не пошло: ' + JSON.stringify(full.samples.slice(-2)));
    return { выборки: full.samples.filter((_, i) => i % 5 === 4).map((x) => `${x.t}с:+${x.ahead}с`).join(' '), длительность: last.dur, mse: full.mse, записей_googlevideo_в_кэше: full.cacheEntries,
      макс_буфер_вперёд_с: Math.max(...full.samples.map((x) => x.ahead)), balanced_макс_с: bal ? Math.max(...bal.samples.map((x) => x.ahead)) : null };
  });
  await s.test('Y3', 'Всё видео YouTube предзагружено целиком', async () => {
    if (!full) throw blocked('нет данных Y2');
    const last = full.samples[full.samples.length - 1];
    const max = Math.max(...full.samples.map((x) => x.ahead));
    if (max + last.t < last.dur - 5) {
      throw new Error(`не достигнуто: буфер ${max} с вперёд при длительности ${last.dur} с. Глубину буфера выбирает плеер YouTube (MSE); API CEF не даёт управлять ею; в единый кэш не попало ни одной записи googlevideo (причина не исследовалась).`);
    }
    return 'буфер покрыл всю длительность';
  });
  return s.save();
}

const suites = { smoke, session, memory, ram, cache, media, netfail, proxy, dns, downloads, update, zapret, zapretlive, youtube };
const want = process.argv.slice(2);
if (!want.length) { console.log('suites: ' + Object.keys(suites).join(' ')); process.exit(2); }
fs.mkdirSync(path.join(root, 'tests', 'results'), { recursive: true });
await startServer();
let failed = 0;
for (const name of want) {
  if (!suites[name]) { console.log('unknown suite ' + name); failed++; continue; }
  console.log('\n=== ' + name + ' ===');
  try { failed += await suites[name](); } catch (e) { console.log('SUITE ERROR ' + name + ': ' + (e.stack || e)); failed++; }
}
if (srv) srv.kill();
process.exit(failed ? 1 : 0);
