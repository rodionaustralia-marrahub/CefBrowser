// Debug helper: attach to a running test browser and dump what each page shows.
//   node tests/integration/peek.mjs <port> [screenshot-dir] [js-to-eval-in-shell]
import fs from 'node:fs';
import path from 'node:path';

const port = Number(process.argv[2] || 9333);
const dir = process.argv[3];
const version = await (await fetch(`http://127.0.0.1:${port}/json/version`)).json();
const ws = new WebSocket(version.webSocketDebuggerUrl);
await new Promise((r) => (ws.onopen = r));
let next = 1;
const pending = new Map();
ws.onmessage = (ev) => { const m = JSON.parse(ev.data); if (m.id && pending.has(m.id)) { pending.get(m.id)(m); pending.delete(m.id); } };
const send = (method, params = {}, sessionId) => new Promise((res) => { const id = next++; pending.set(id, res); ws.send(JSON.stringify({ id, method, params, sessionId })); });
const targets = (await send('Target.getTargets')).result.targetInfos.filter((t) => t.type === 'page');
for (const t of targets) {
  const { sessionId } = (await send('Target.attachToTarget', { targetId: t.targetId, flatten: true })).result;
  const ev = async (expression) => { const r = (await send('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true }, sessionId)).result; return r.exceptionDetails ? 'EXC ' + (r.exceptionDetails.exception?.description || r.exceptionDetails.text) : r.result.value; };
  console.log('---', t.url, await ev('innerWidth+"x"+innerHeight+" "+document.visibilityState+" theme="+document.documentElement.dataset.theme'));
  console.log(String(await ev('document.title + " | " + document.body.innerText.replace(/\\s+/g," ").slice(0, 400)')));
  if (process.argv[4] && t.url.includes('shell.html?role=top')) console.log('eval:', JSON.stringify(await ev(process.argv[4])));
  if (dir) {
    const shot = (await send('Page.captureScreenshot', { format: 'png' }, sessionId)).result;
    if (shot && shot.data) fs.writeFileSync(path.join(dir, (t.url.replace(/[^a-z0-9]+/gi, '_').slice(0, 60)) + '.png'), Buffer.from(shot.data, 'base64'));
  }
}
ws.close();
