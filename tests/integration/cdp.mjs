// Minimal Chrome DevTools Protocol driver for the integration tests (Node 22+, no dependencies).
// The browser exposes the port only when started with --rb-test-port (see tools/run-dev.ps1).
import { spawn, execFileSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

export const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
export const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
export const ORIGIN = 'http://127.0.0.1:8765';

export async function waitFor(fn, timeoutMs = 15000, stepMs = 200, what = 'condition') {
  const end = Date.now() + timeoutMs;
  let last;
  while (Date.now() < end) {
    try { last = await fn(); if (last) return last; } catch (e) { last = e; }
    await sleep(stepMs);
  }
  throw new Error('timeout waiting for ' + what + (last instanceof Error ? ': ' + last.message : ''));
}

export class Browser {
  constructor(name, port) {
    this.name = name;
    this.port = port;
    this.data = path.join(root, 'tests', 'tmp', 'data-' + name);
    this.exe = process.env.RB_EXE || path.join(root, 'build', 'app', 'out', 'CefBrowser.exe');
    this.next = 1;
    this.pending = new Map();
    this.sessions = new Map();
  }

  async start({ fresh = false, args = [] } = {}) {
    if (fresh) fs.rmSync(this.data, { recursive: true, force: true });
    const child = spawn(this.exe, ['--rb-data-dir=' + this.data, '--rb-test-port=' + this.port, ...args], { detached: true, stdio: 'ignore' });
    child.unref();
    const version = await waitFor(async () => (await fetch(`http://127.0.0.1:${this.port}/json/version`)).json(), 30000, 300, 'devtools port');
    this.ws = new WebSocket(version.webSocketDebuggerUrl);
    await new Promise((res, rej) => { this.ws.onopen = res; this.ws.onerror = () => rej(new Error('ws error')); });
    this.ws.onmessage = (ev) => {
      const m = JSON.parse(ev.data);
      if (m.id && this.pending.has(m.id)) {
        const { resolve, reject } = this.pending.get(m.id);
        this.pending.delete(m.id);
        m.error ? reject(new Error(m.error.message)) : resolve(m.result);
      }
    };
    this.shellSession = await waitFor(() => this.sessionFor((t) => t.url.startsWith('rb://app/shell.html?role=top')), 20000, 300, 'shell');
    await waitFor(() => this.evalIn(this.shellSession, 'typeof rb === "object" && typeof cefQuery === "function"'), 15000, 200, 'shell ipc');
    return this;
  }

  send(method, params = {}, sessionId) {
    const id = this.next++;
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.ws.send(JSON.stringify({ id, method, params, sessionId }));
      setTimeout(() => { if (this.pending.delete(id)) reject(new Error('CDP timeout: ' + method)); }, 60000);
    });
  }

  async targets() { return (await this.send('Target.getTargets')).targetInfos.filter((t) => t.type === 'page'); }

  async sessionFor(pred) {
    const t = (await this.targets()).find(pred);
    if (!t) return null;
    if (!this.sessions.has(t.targetId)) {
      const { sessionId } = await this.send('Target.attachToTarget', { targetId: t.targetId, flatten: true });
      this.sessions.set(t.targetId, sessionId);
    }
    return this.sessions.get(t.targetId);
  }

  async evalIn(sessionId, expression, awaitPromise = true) {
    const r = await this.send('Runtime.evaluate', { expression, awaitPromise, returnByValue: true, userGesture: true }, sessionId);
    if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description || r.exceptionDetails.text);
    return r.result.value;
  }

  // Calls the browser's own IPC exactly like its UI does.
  ipc(cmd, args = {}) {
    return this.evalIn(this.shellSession, `rb.call(${JSON.stringify(cmd)}, ${JSON.stringify(args)})`);
  }

  async tabs() { return (await this.ipc('tabs.list')).tabs; }
  async tab(id) { return (await this.tabs()).find((t) => t.id === id); }

  async open(url, opts = {}) {
    const { id } = await this.ipc('tabs.new', { url, ...opts });
    return id;
  }

  // Session of the page whose URL contains |fragment|.
  page(fragment, timeoutMs = 15000) {
    return waitFor(() => this.sessionFor((t) => t.url.includes(fragment)), timeoutMs, 250, 'page ' + fragment);
  }

  async openAndWait(url, opts = {}) {
    const id = await this.open(url, opts);
    await waitFor(async () => { const t = await this.tab(id); return t && !t.loading && t.url !== ''; }, 30000, 250, 'load ' + url);
    return id;
  }

  setting(path_, value) { return this.ipc('settings.set', { path: path_, value }); }

  async stop() {
    try { await this.ipc('cmd.run', { name: 'close-window' }); } catch { /* socket closes during shutdown */ }
    await waitFor(async () => { try { await fetch(`http://127.0.0.1:${this.port}/json/version`); return false; } catch { return true; } }, 20000, 300, 'browser exit');
    try { this.ws.close(); } catch { /* already closed */ }
    this.sessions.clear();
    await sleep(800);
  }

  log() {
    try { return fs.readFileSync(path.join(this.data, 'profiles', 'Default', 'logs', 'browser.log'), 'utf8'); } catch { return ''; }
  }
}

// Processes of the browser as Windows sees them (independent of the browser's own numbers).
export function processes(image = 'CefBrowser.exe') {
  const out = execFileSync('pwsh', ['-NoProfile', '-Command',
    `& '${path.join(root, 'tools', 'proc-integrity.ps1')}' -Name ${image} | ConvertTo-Json -Compress`], { encoding: 'utf8' });
  if (!out.trim()) return [];
  const v = JSON.parse(out);
  return Array.isArray(v) ? v : [v];
}

export async function server(pathAndQuery) { return (await fetch(ORIGIN + pathAndQuery)).json(); }

// Tiny test harness: PASS / FAIL / BLOCKED with details, results saved for TEST_REPORT.md.
export class Suite {
  constructor(name) { this.name = name; this.results = []; }
  async test(id, title, fn) {
    const t0 = Date.now();
    let status = 'PASS', detail = '';
    try { const d = await fn(); if (d !== undefined) detail = typeof d === 'string' ? d : JSON.stringify(d); }
    catch (e) {
      if (e && e.blocked) { status = 'BLOCKED'; detail = e.message; }
      else { status = 'FAIL'; detail = (e && e.message) || String(e); }
    }
    const r = { id, title, status, detail, ms: Date.now() - t0 };
    this.results.push(r);
    console.log(`${status.padEnd(7)} ${id} ${title}${detail ? '\n          ' + detail : ''}`);
    return r;
  }
  save() {
    const dir = path.join(root, 'tests', 'results');
    fs.mkdirSync(dir, { recursive: true });
    fs.writeFileSync(path.join(dir, this.name + '.json'), JSON.stringify({ suite: this.name, at: new Date().toISOString(), results: this.results }, null, 1));
    const bad = this.results.filter((r) => r.status === 'FAIL').length;
    console.log(`\n${this.name}: ${this.results.length} tests, ${bad} failed, ${this.results.filter((r) => r.status === 'BLOCKED').length} blocked`);
    return bad;
  }
}
export function blocked(msg) { const e = new Error(msg); e.blocked = true; return e; }
export function assert(cond, msg) { if (!cond) throw new Error(msg); }
