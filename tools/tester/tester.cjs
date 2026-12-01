// tester.exe: field test of the DPI mode (Z6 + Z7) on a network where blocking is real.
// Lives next to CefBrowser.exe in the portable build; starts the browser with a separate profile
// (tester-data), drives it through the same IPC as its UI and writes evidence to tester-results\<time>\.
// Built as a Node single executable (tools\build-tester.ps1): no Node or PowerShell 7 on the target machine.
// Same scenario as the `zapretlive` suite in tests/integration/run.mjs, but every step is its own check so
// one failure in the field does not hide the rest.
'use strict';
const { spawn, execFileSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');
const readline = require('node:readline');
const sea = require('node:sea');

const flags = process.argv.slice(1).filter((a) => a.startsWith('--'));
const flag = (name) => flags.includes('--' + name);
const opt = (name, def) => { const f = flags.find((a) => a.startsWith('--' + name + '=')); return f ? f.slice(name.length + 3) : def; };
const DRY = flag('dry');
const LIMIT_MS = (Number(opt('limit', 900)) || 900) * 1000;
const DRIVER_SHA256 = '8da085332782708d8767bcace5327a6ec7283c17cfb85e40b03cd2323a90ddc2';  // WinDivert64.sys 2.2.2-A, src/core/net/pins.h
const PORT = 9354;

const repo = path.resolve(__dirname, '..', '..');
const home = sea.isSea() ? path.dirname(process.execPath) : path.dirname(path.resolve(opt('exe', path.join(repo, 'build', 'app', 'out', 'CefBrowser.exe'))));
const exe = path.join(home, 'CefBrowser.exe');
const dataDir = path.join(home, 'tester-data');
const asset = (name) => (sea.isSea() ? sea.getAsset(name, 'utf8') : fs.readFileSync(path.join(repo, 'tools', name), 'utf8'));

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const assert = (cond, msg) => { if (!cond) throw new Error(msg); };
const blocked = (msg) => Object.assign(new Error(msg), { blocked: true });
async function waitFor(fn, timeoutMs, stepMs, what) {
  const end = Date.now() + timeoutMs;
  let last;
  while (Date.now() < end) {
    try { last = await fn(); if (last) return last; } catch (e) { last = e; }
    await sleep(stepMs);
  }
  throw new Error('не дождался: ' + what + (last instanceof Error ? ' (' + last.message + ')' : ''));
}

// Windows PowerShell 5.1 is on every Windows 10/11. -EncodedCommand runs a command, not a script file, so the
// execution policy of the machine is neither needed nor touched.
// Started from PowerShell 7, the inherited PSModulePath makes 5.1 fail to load its own modules: drop it.
const psEnv = Object.fromEntries(Object.entries(process.env).filter(([k]) => k.toLowerCase() !== 'psmodulepath'));
const ps = (script) => {
  try {
    return execFileSync('powershell.exe', ['-NoProfile', '-NonInteractive', '-EncodedCommand',
      Buffer.from("[Console]::OutputEncoding=[Text.Encoding]::UTF8;$ProgressPreference='SilentlyContinue';" + script, 'utf16le').toString('base64')],
      { encoding: 'utf8', windowsHide: true, maxBuffer: 32 * 1024 * 1024, stdio: ['ignore', 'pipe', 'pipe'], env: psEnv }).trim();
  } catch (e) {
    throw new Error(`PowerShell завершился с кодом ${e.status}: ${String(e.stderr || e.message).replace(/\s+/g, ' ').slice(0, 300)} | команда: ${script.replace(/\s+/g, ' ').slice(0, 80)}…`);
  }
};
const list = (s) => { if (!s) return []; const v = typeof s === 'string' ? JSON.parse(s) : s; return Array.isArray(v) ? v : [v]; };
const elevated = () => ps('([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)') === 'True';
const processes = (image) => list(ps(`& {${asset('proc-integrity.ps1')}} -Name ${image} | ConvertTo-Json -Compress`));
const dpiProcs = () => list(ps("Get-CimInstance Win32_Process | Where-Object { $_.Name -match '^(winws2|rb_netsvc)\\.exe$' } | ForEach-Object { [pscustomobject]@{ name=$_.Name; pid=$_.ProcessId; parent=$_.ParentProcessId } } | ConvertTo-Json -Compress"));
const killBrowser = () => { try { ps('Get-Process CefBrowser -ErrorAction SilentlyContinue | Stop-Process -Force; exit 0'); } catch { /* already gone */ } };

// Same driver as tests/integration/cdp.mjs.
class Browser {
  constructor() { this.next = 1; this.pending = new Map(); this.sessions = new Map(); }
  async start(fresh) {
    if (over) throw new Error('тест уже остановлен');  // a step still running after the time limit must not bring the browser back
    if (fresh) fs.rmSync(dataDir, { recursive: true, force: true });
    spawn(exe, ['--rb-data-dir=' + dataDir, '--rb-test-port=' + PORT], { detached: true, stdio: 'ignore' }).unref();
    const version = await waitFor(async () => (await fetch(`http://127.0.0.1:${PORT}/json/version`)).json(), 40000, 300, 'запуск браузера');
    this.ws = new WebSocket(version.webSocketDebuggerUrl);
    await new Promise((res, rej) => { this.ws.onopen = res; this.ws.onerror = () => rej(new Error('ws error')); });
    this.ws.onmessage = (ev) => {
      const m = JSON.parse(ev.data);
      if (!m.id || !this.pending.has(m.id)) return;
      const { resolve, reject } = this.pending.get(m.id);
      this.pending.delete(m.id);
      m.error ? reject(new Error(m.error.message)) : resolve(m.result);
    };
    this.sessions.clear();
    this.shell = await waitFor(() => this.sessionFor((t) => t.url.startsWith('rb://app/shell.html?role=top')), 20000, 300, 'оболочка браузера');
    await waitFor(() => this.evalIn(this.shell, 'typeof rb === "object" && typeof cefQuery === "function"'), 15000, 200, 'IPC оболочки');
  }
  send(method, params = {}, sessionId) {
    const id = this.next++;
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.ws.send(JSON.stringify({ id, method, params, sessionId }));
      setTimeout(() => { if (this.pending.delete(id)) reject(new Error('CDP timeout: ' + method)); }, 60000);
    });
  }
  async sessionFor(pred) {
    const t = (await this.send('Target.getTargets')).targetInfos.filter((x) => x.type === 'page').find(pred);
    if (!t) return null;
    if (!this.sessions.has(t.targetId)) this.sessions.set(t.targetId, (await this.send('Target.attachToTarget', { targetId: t.targetId, flatten: true })).sessionId);
    return this.sessions.get(t.targetId);
  }
  async evalIn(sessionId, expression) {
    const r = await this.send('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true, userGesture: true }, sessionId);
    if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description || r.exceptionDetails.text);
    return r.result.value;
  }
  ipc(cmd, args = {}) { return this.evalIn(this.shell, `rb.call(${JSON.stringify(cmd)}, ${JSON.stringify(args)})`); }
  async tab(id) { return (await this.ipc('tabs.list')).tabs.find((t) => t.id === id); }
  async stop() {
    try { await this.ipc('cmd.run', { name: 'close-window' }); } catch { /* socket closes during shutdown */ }
    await waitFor(async () => { try { await fetch(`http://127.0.0.1:${PORT}/json/version`); return false; } catch { return true; } }, 20000, 300, 'выход браузера');
    try { this.ws.close(); } catch { /* already closed */ }
    await sleep(800);
  }
}

const results = [];
let over = false;  // time limit hit: nothing may start or be recorded any more
async function test(id, title, fn) {
  if (over) return false;
  const t0 = Date.now();
  let status = 'PASS', detail = '';
  try { const d = await fn(); if (d !== undefined) detail = typeof d === 'string' ? d : JSON.stringify(d); }
  catch (e) { status = e && e.blocked ? 'BLOCKED' : 'FAIL'; detail = (e && e.message) || String(e); }
  if (over) return false;
  results.push({ id, title, status, detail, ms: Date.now() - t0 });
  console.log(`${status.padEnd(7)} ${id} ${title}${detail ? '\n          ' + detail : ''}`);
  return status === 'PASS';
}

async function run(ev) {
  const save = (name, v) => fs.writeFileSync(path.join(ev, name), typeof v === 'string' ? v : JSON.stringify(v, null, 1));
  // PowerShell came back empty once in testing, hence one retry
  const snapshot = (name) => { const j = JSON.parse(ps(asset('net-snapshot.ps1')) || ps(asset('net-snapshot.ps1'))); save(`network-${name}.json`, j); return j; };
  const probe = (urls) => Promise.all(urls.map(async (u) => {
    const t0 = Date.now();
    try { const r = await fetch(u, { signal: AbortSignal.timeout(8000), redirect: 'manual' }); return { url: u, ok: true, status: r.status, ms: Date.now() - t0 }; }
    catch (e) { return { url: u, ok: false, error: String((e.cause && e.cause.code) || e.name), ms: Date.now() - t0 }; }
  }));
  const show = (p) => p.map((x) => new URL(x.url).hostname + ' ' + (x.ok ? x.status + ' за ' + x.ms + ' мс' : 'НЕТ (' + x.error + ')')).join('; ');
  const okCount = (p) => p.filter((x) => x.ok).length;
  const winDivert = (snap) => list(snap.divertDrivers).find((d) => d.name === 'WinDivert');
  const stable = (x) => JSON.stringify({ a: x.adapters, r: x.defaultRoutes, n: x.routeCount, w: x.winhttpProxy, u: x.userProxy, h: x.hostsSha256, f: x.firewall, fr: x.firewallRuleCount, d: x.divertDrivers, p: x.protections });
  const timeline = [];
  const mark = (what, data) => { timeline.push({ t: new Date().toISOString(), what, ...(data || {}) }); save('timeline.json', timeline); };
  const b = new Browser();
  // owned: T0 found no browser and no DPI tool running, so whatever runs from here on is ours to stop.
  // Before that, cleanup would kill the user's own browser or their own zapret.
  let owned = false, foreign = false, before, targets, lib, base, dbg, drop, direct, withDpi, afterEval, e1, chosen, dpiUp = false;
  const emergency = () => {
    try { ps(`Get-Process winws2,rb_netsvc -ErrorAction SilentlyContinue | Stop-Process -Force; Start-Sleep -Milliseconds 800; ${foreign ? '' : 'sc.exe stop WinDivert | Out-Null'}; exit 0`); } catch { /* nothing left to stop */ }
  };
  const abort = () => { emergency(); killBrowser(); };
  for (const sig of ['SIGINT', 'SIGBREAK', 'SIGHUP']) process.on(sig, () => { if (owned) { console.log('\nПрервано: останавливаю winws2, помощника и браузер.'); abort(); } process.exit(130); });
  const needDpi = () => { if (!dpiUp) throw blocked('режим DPI не запущен (см. Z6.1)'); };

  const body = async () => {
    if (!await test('T0', 'Состояние машины и сети до теста', async () => {
      before = snapshot('before');
      foreign = !!winDivert(before) && winDivert(before).state === 'Running';
      assert(list(before.dpiProcesses).length === 0, 'уже работают: ' + JSON.stringify(before.dpiProcesses) + ' — закройте браузер и другие программы обхода и запустите тест снова');
      assert(processes('CefBrowser.exe').length === 0, 'CefBrowser уже запущен — закройте его и запустите тест снова');
      mark('снимок сети до теста', { windivertBefore: winDivert(before) || 'нет' });
      return { windivert_до_теста: winDivert(before) ? winDivert(before).state : 'не установлен', uac: before.protections.uacEnableLUA, defender: before.protections.winDefendService };
    })) return;
    owned = true;

    if (!await test('T1', 'Цели напрямую, без обхода', async () => {
      await b.start(true);
      const z = await b.ipc('net.zapret.list');
      assert(z.binariesOk, 'хэши winws2/WinDivert не совпали с закреплёнными');
      targets = String(z.targets).split(',').map((x) => x.trim());
      lib = z.library;
      direct = await probe(targets);
      mark('цели напрямую', { direct });
      return show(direct) + ` | пресетов в библиотеке: ${lib.length}`;
    })) return;
    if (DRY) { await b.stop(); return; }

    base = lib.find((x) => x.name === 'general') || lib[0];
    await test('Z6.1', 'Запуск winws2 + WinDivert: проверка драйвера, права процессов, защита Windows', async () => {
      // winws2's own debug output is the evidence that real packets of real sites went through it
      dbg = await b.ipc('net.zapret.save', { name: 'T ' + base.name + ' + debug', args: ['--debug=1', ...base.args] });
      // a deliberately harmful candidate (drops the TLS ClientHello of the test targets only) to force a rollback
      const hosts = targets.map((u) => new URL(u).hostname.replace(/^www\./, '')).join(',');
      drop = await b.ipc('net.zapret.save', { name: 'T вредная (drop)', args: ['--wf-tcp-out=443', ...base.args.filter((a) => a.startsWith('--lua-init=')),
        '--filter-tcp=443', '--hostlist-domains=' + hosts, '--payload=tls_client_hello', '--lua-desync=drop'] });
      await b.ipc('net.zapret.select', { id: dbg.id });
      await b.ipc('settings.set', { path: 'net.mode', value: 'dpi' });
      await b.stop();
      await b.start(false);  // elevated tester -> the launcher starts the helper; the browser process itself drops to Medium
      let st = await waitFor(async () => { const x = await b.ipc('net.state'); return x.status !== 'starting' && (x.dpiRunning || x.message) ? x : null; }, 20000, 300, 'запуск DPI');
      if (!st.dpiRunning) { mark('автозапуск не поднял DPI: ' + st.message + ' — включаю вручную'); await b.ipc('net.setMode', { mode: 'dpi' }); st = await b.ipc('net.state'); }
      assert(st.mode === 'dpi' && st.dpiRunning, 'DPI-режим не включился: ' + JSON.stringify(st));
      dpiUp = true;
      const hs = await b.ipc('net.helper.status');
      const during = snapshot('during');
      const procs = dpiProcs();
      const winws = procs.find((p) => p.name === 'winws2.exe'), helper = procs.find((p) => p.name === 'rb_netsvc.exe');
      const browserProc = processes('CefBrowser.exe').find((p) => p.Type === 'browser');
      const helperIl = processes('rb_netsvc.exe')[0];
      mark('winws2 запущен', { helperStatus: { ...hs, log: undefined }, procs, browserIntegrity: browserProc && browserProc.Integrity, helperIntegrity: helperIl && helperIl.Integrity, driver: winDivert(during) });
      assert(hs.running && hs.elevated, 'помощник: ' + JSON.stringify({ ...hs, log: undefined }));
      assert(hs.driver.signed && hs.driver.version.startsWith('2.2') && hs.driver.sha256 === DRIVER_SHA256, 'драйвер: ' + JSON.stringify(hs.driver));
      assert(winws && helper && winws.parent === helper.pid && winws.pid === hs.pid, 'процессы: ' + JSON.stringify(procs));
      assert(winDivert(during) && winDivert(during).state === 'Running', 'драйвер WinDivert не загружен: ' + JSON.stringify(during.divertDrivers));
      assert(browserProc && browserProc.Integrity === 'Medium', 'браузер работает с уровнем ' + (browserProc && browserProc.Integrity));
      assert(JSON.stringify(during.protections) === JSON.stringify(before.protections), 'защита Windows изменилась');
      return { драйвер: `WinDivert ${hs.driver.version}, подпись действительна, sha256 совпал`, помощник: helperIl && helperIl.Integrity, браузер: browserProc.Integrity, стратегия: base.name };
    });

    await test('Z6.2', 'Реальный трафик через winws2 (стратегия ' + base.name + ')', async () => {
      needDpi();
      withDpi = await probe(targets);
      const { id } = await b.ipc('tabs.new', { url: 'https://www.youtube.com/' });
      let tab = null;
      try { tab = await waitFor(async () => { const t = await b.tab(id); return t && /youtube/i.test(t.title) && !t.loading ? t : null; }, 30000, 500, 'страница YouTube'); } catch { tab = await b.tab(id); }
      await sleep(1500);
      const log = String((await b.ipc('net.helper.status')).log || '');
      save('winws2-debug.log', log);
      const lines = log.split(/\r?\n/);
      const desync = lines.filter((l) => /multisplit|seqovl|desync|fake/i.test(l)).length;
      mark('трафик при включённом winws2', { withDpi, вкладка: tab && { title: tab.title, url: tab.url, loading: tab.loading }, строк_журнала: lines.length, строк_о_desync: desync });
      assert(desync > 0, 'в журнале winws2 нет следов обработки соединений (строк: ' + lines.length + ')');
      assert(okCount(withDpi) >= okCount(direct), 'со стратегией стало хуже, чем напрямую: ' + show(withDpi));
      return show(withDpi) + ` | вкладка YouTube: «${tab ? tab.title : 'нет'}»${tab && tab.loading ? ' (не догрузилась)' : ''} | журнал winws2: ${lines.length} строк, о desync ${desync}`;
    });

    const runEval = async (ids, name) => {
      await b.ipc('net.zapret.evaluate', { ids });
      // the browser's own worst case: baseline 18 s + 300 s limit + last candidate ~25 s + final probe 18 s
      await waitFor(async () => !(await b.ipc('net.state')).evaluating, 420000, 1000, 'оценка стратегий');
      const r = await b.ipc('net.zapret.lastEval');
      save(name, r);
      return r;
    };
    const nameOf = (id) => ([...lib, dbg, drop].find((x) => x && x.id === id) || {}).name || id;
    await test('Z6.3', 'Автооценка стратегий: выбирается рабочая, вредная получает низкую оценку', async () => {
      needDpi();
      // the harmful one goes second so that it is evaluated even if the browser's own 300 s limit cuts the list
      const cand = lib.filter((x) => x.id !== base.id).slice(0, Number(opt('candidates', lib.length))).map((x) => x.id);
      const ids = [...cand.slice(0, 1), drop.id, ...cand.slice(1)];
      e1 = await runEval(ids, 'eval-1.json');
      const scores = e1.results.map((r) => ({ name: r.name, score: r.score, error: r.error }));
      mark('оценка 1', { applied: e1.applied, rolledBack: e1.rolledBack, baselineScore: e1.baselineScore, scores, timeLimit: e1.timeLimit });
      afterEval = await probe(targets);
      mark('цели с выбранной стратегией', { afterEval });
      const dropRes = e1.results.find((r) => r.id === drop.id);
      assert(e1.results.length === ids.length || e1.timeLimit, `оценено ${e1.results.length} из ${ids.length} без отметки о лимите времени`);
      // staying on the current strategy because no candidate beat it is as valid an outcome as switching
      chosen = e1.applied || e1.rolledBack;
      assert(chosen && chosen !== drop.id, 'оценка не выбрала рабочую стратегию: ' + JSON.stringify({ applied: e1.applied, rolledBack: e1.rolledBack, error: e1.error }));
      assert(dropRes && typeof dropRes.score === 'number' && dropRes.score < e1.bestScore - 10, 'вредная стратегия не получила низкую оценку: ' + (dropRes && dropRes.score) + ' против ' + e1.bestScore);
      assert((await b.ipc('net.state')).dpiRunning, 'после оценки выбранная стратегия не запущена');
      return `оценено ${e1.results.length} из ${ids.length}${e1.timeLimit ? ' (сработал лимит времени)' : ''}; ${e1.applied ? 'выбрана' : 'оставлена прежняя'} «${nameOf(chosen)}» (лучшая оценка ${Math.round(e1.bestScore)}), вредная ${Math.round(dropRes.score)}, исходная ${Math.round(e1.baselineScore)} | ${show(afterEval)}`;
    });

    await test('Z7', 'Обход настоящей блокировки: сайт недоступен напрямую и доступен со стратегией', async () => {
      if (!withDpi && !afterEval) throw blocked('нет замеров со стратегией (см. Z6.2, Z6.3)');
      const down = targets.filter((u, i) => !direct[i].ok);
      if (!down.length) throw blocked(`в этой сети нечего обходить: напрямую доступны все ${direct.length} целей. Нужна сеть с DPI-блокировкой.`);
      const by = (p, label) => (p ? targets.filter((u, i) => !direct[i].ok && p[i].ok).map((u) => `${u} — «${label}»`) : []);
      const unblocked = [...by(withDpi, base.name), ...by(afterEval, chosen ? nameOf(chosen) : '?')];
      // the same sites in the real browser, as evidence; not asserted
      const tabs = [];
      for (const u of down) {
        const { id } = await b.ipc('tabs.new', { url: u });
        try { await waitFor(async () => { const t = await b.tab(id); return t && !t.loading && t.url; }, 20000, 500, u); } catch { /* recorded as loading */ }
        const t = await b.tab(id);
        tabs.push({ target: u, title: t && t.title, url: t && t.url, loading: t && t.loading });
      }
      mark('заблокированные цели в браузере', { tabs });
      assert(unblocked.length > 0, `напрямую недоступны ${down.join(', ')}; ни одна не открылась ни с одной стратегией`);
      return { напрямую_недоступны: down, разблокированы: unblocked, вкладки: tabs };
    });

    await test('Z6.4', 'Откат: единственный кандидат вредный, остаётся прежняя стратегия', async () => {
      needDpi();
      if (!chosen) throw blocked('оценка 1 не выбрала стратегию (см. Z6.3)');
      const e2 = await runEval([drop.id], 'eval-2.json');
      const afterRollback = await probe(targets);
      mark('оценка 2: только вредная', { rolledBack: e2.rolledBack, applied: e2.applied, baselineScore: e2.baselineScore, bestScore: e2.bestScore, afterRollback });
      assert(e2.rolledBack === chosen && !e2.applied, 'отката к прежней стратегии не было: ' + JSON.stringify({ rolledBack: e2.rolledBack, applied: e2.applied }));
      assert(okCount(afterRollback) >= okCount(direct), 'после отката связь хуже исходной: ' + show(afterRollback));
      return `возврат к «${nameOf(e2.rolledBack)}» | ${show(afterRollback)}`;
    });

    await test('Z6.5', 'Обычная остановка: режим Direct, winws2 остановлен, драйвер выгружен', async () => {
      needDpi();
      await b.ipc('net.setMode', { mode: 'direct' });
      await sleep(1500);
      const stopped = snapshot('after-normal-stop');
      mark('обычная остановка', { winws2: list(stopped.dpiProcesses).filter((p) => p.name === 'winws2.exe'), driver: winDivert(stopped) || 'выгружен' });
      assert(!list(stopped.dpiProcesses).some((p) => p.name === 'winws2.exe'), 'winws2 остался после выключения режима');
      assert(foreign || !winDivert(stopped) || winDivert(stopped).state !== 'Running', 'драйвер WinDivert остался загружен: ' + JSON.stringify(winDivert(stopped)));
      return foreign ? 'winws2 остановлен; драйвер был загружен до теста и оставлен' : 'winws2 остановлен, драйвер выгружен';
    });

    await test('Z6.6', 'Аварийная остановка: браузер убит, помощник сам останавливает winws2 и выгружает драйвер', async () => {
      needDpi();
      await b.ipc('net.setMode', { mode: 'dpi' });
      assert((await b.ipc('net.state')).dpiRunning, 'повторное включение DPI не удалось');
      const t0 = Date.now();
      ps(`Stop-Process -Id ${processes('CefBrowser.exe').find((p) => p.Type === 'browser').Pid} -Force`);
      await waitFor(() => dpiProcs().length === 0, 15000, 250, 'остановка winws2 и помощника после гибели браузера');
      const cleanupMs = Date.now() - t0;
      await sleep(1500);
      const afterKill = await probe(targets);
      const after = snapshot('after-kill');
      mark('аварийная остановка', { cleanupMs, afterKill, driver: winDivert(after) || 'выгружен' });
      assert(foreign || !winDivert(after) || winDivert(after).state !== 'Running', 'драйвер WinDivert остался загружен после аварийной остановки');
      assert(okCount(afterKill) >= okCount(direct), 'после аварийной остановки связь хуже исходной: ' + show(afterKill));
      return `процессы исчезли за ${cleanupMs} мс | ${show(afterKill)}`;
    });
  };

  let timer;
  try {
    await Promise.race([body(), new Promise((_, rej) => { timer = setTimeout(() => rej(new Error('limit')), LIMIT_MS); })]);
  } catch (e) {
    over = true;
    results.push({ id: 'LIMIT', title: 'Лимит времени теста', status: 'FAIL', detail: e.message === 'limit' ? `превышен лимит ${LIMIT_MS / 1000} с — всё остановлено принудительно` : String(e.stack || e), ms: 0 });
    console.log('FAIL    ' + results.at(-1).detail);
  } finally {
    clearTimeout(timer);
    // always, not only when processes are left: the driver must not stay loaded after the test
    if (owned && !DRY) emergency();
    if (owned) killBrowser();
    await sleep(1000);
    try { fs.copyFileSync(path.join(dataDir, 'profiles', 'Default', 'logs', 'browser.log'), path.join(ev, 'browser.log')); } catch { /* no log */ }
  }
  if (before) await test('T9', 'Состояние сети и защиты после теста совпадает с исходным', async () => {
    const final = snapshot('final');
    assert(list(final.dpiProcesses).length === 0, 'остались процессы: ' + JSON.stringify(final.dpiProcesses));
    assert(stable(before) === stable(final), 'состояние до и после отличается — сравните network-before.json и network-final.json');
    return 'адаптеры, маршруты, DNS, прокси, hosts, брандмауэр, драйверы, защита — без изменений';
  });
}

async function main() {
  console.log(`CefBrowser tester — проверка обхода DPI (Z6, Z7)${DRY ? ' — режим --dry: драйвер НЕ загружается' : ''}\nПапка браузера: ${home}\n`);
  for (const f of ['CefBrowser.exe', 'rb_netsvc.exe', 'bin\\flowseal\\bin\\winws2.exe', 'bin\\flowseal\\bin\\WinDivert64.sys']) {
    if (!fs.existsSync(path.join(home, f))) throw new Error(`не найден ${f}: tester.exe должен лежать в папке браузера рядом с CefBrowser.exe`);
  }
  if (!DRY) {
    if (!elevated()) {
      if (flag('elevated')) throw new Error('нет прав администратора — драйвер WinDivert загрузить нельзя');
      console.log('Нужны права администратора (для загрузки драйвера WinDivert). Сейчас появится запрос UAC…');
      const args = [...(sea.isSea() ? [] : [__filename]), ...flags, '--elevated'].map((a) => '"' + a + '"').join(' ').replace(/'/g, "''");
      try { ps(`Start-Process -FilePath '${process.execPath.replace(/'/g, "''")}' -ArgumentList '${args}' -Verb RunAs`); } catch { throw new Error('запрос UAC отклонён — тест не запущен'); }
      return false;  // the elevated copy has its own window
    }
    console.log(`Тест на ${LIMIT_MS / 1000} секунд (не дольше) загрузит драйвер ядра WinDivert и запустит winws2 — трафик всей машины\n` +
      'пойдёт через него. Подпись, версия и SHA-256 драйвера проверяются до загрузки. Защита Windows не отключается.\n' +
      'По окончании процессы останавливаются, драйвер выгружается. Прервать в любой момент: Ctrl+C.\n' +
      'В папку результатов попадут локальные IP-адреса, имена адаптеров и адреса DNS этой машины.\n');
    if (!flag('yes')) {
      const rl = readline.createInterface({ input: process.stdin, output: process.stdout });
      // no console to answer from: counts as "no"
      const a = await new Promise((res) => { rl.on('close', () => res('')); rl.question('Продолжить? Введите y (или д) и Enter: ', res); });
      rl.close();
      if (!/^(y|yes|д|да)$/i.test(a.trim())) { console.log('Отменено, ничего не запущено.'); return true; }
    }
  }
  const ev = path.join(home, 'tester-results', new Date().toISOString().slice(0, 19).replace(/[:T]/g, '-'));
  fs.mkdirSync(ev, { recursive: true });
  await run(ev);

  const count = (st) => results.filter((r) => r.status === st).length;
  const summary = `Итог: ${count('PASS')} PASS, ${count('FAIL')} FAIL, ${count('BLOCKED')} BLOCKED${DRY ? ' (режим --dry: Z6 и Z7 не выполнялись)' : ''}`;
  fs.writeFileSync(path.join(ev, 'results.json'), JSON.stringify({ at: new Date().toISOString(), dry: DRY, limitSeconds: LIMIT_MS / 1000, results }, null, 1));
  fs.writeFileSync(path.join(ev, 'report.txt'), `CefBrowser tester, ${new Date().toISOString()}\n${summary}\n\n` +
    results.map((r) => `${r.status.padEnd(7)} ${r.id}  ${r.title}  (${Math.round(r.ms / 1000)} с)\n        ${r.detail}`).join('\n\n') + '\n');
  console.log(`\n${summary}\nРезультаты и журналы: ${ev}\nПришлите эту папку целиком (в ней есть локальные IP-адреса и DNS этой машины).`);
  return true;
}

main().then(async (pause) => pause, (e) => { console.error('\nОшибка: ' + (e.message || e)); return true; }).then(async (pause) => {
  if (pause && !flag('no-pause') && process.stdin.isTTY) {
    const rl = readline.createInterface({ input: process.stdin, output: process.stdout });
    await new Promise((res) => rl.question('\nНажмите Enter, чтобы закрыть окно.', res));
    rl.close();
  }
  process.exit(results.some((r) => r.status === 'FAIL') ? 1 : 0);
});
