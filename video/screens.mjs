// Saves what the laptops show as pictures for Blender, painted by screens.html in Chrome or Edge.
//   node screens.mjs <folder>
import { spawn } from 'node:child_process';
import { existsSync, mkdirSync, rmSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const out = resolve(process.argv[2]), here = fileURLToPath(new URL('.', import.meta.url)), FPS = 60, profile = join(out, 'browser');
const browser = [process.env.BROWSER, 'C:/Program Files/Google/Chrome/Application/chrome.exe', 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', '/usr/bin/google-chrome', '/usr/bin/chromium', '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome'].find((p) => p && existsSync(p));
mkdirSync(out, { recursive: true });
const app = spawn(browser, ['--headless=new', '--remote-debugging-port=0', '--user-data-dir=' + profile, '--allow-file-access-from-files', '--force-color-profile=srgb', '--no-first-run', '--disable-extensions', 'about:blank'], { stdio: ['ignore', 'ignore', 'pipe'] });
const address = await new Promise((ok, no) => { let s = ''; app.stderr.on('data', (d) => { s += d; const m = s.match(/ws:\/\/\S+/); if (m) ok(m[0]); }); app.on('exit', () => no(new Error('the browser closed: ' + s))); });
const pages = await (await fetch('http://' + new URL(address).host + '/json')).json();
const socket = new WebSocket(pages.find((p) => p.type === 'page').webSocketDebuggerUrl);
await new Promise((ok) => { socket.onopen = ok; });
let id = 0; const waiting = new Map(), loaded = new Promise((ok) => socket.addEventListener('message', ({ data }) => { if (data.includes('"Page.loadEventFired"')) ok(); }));
socket.onmessage = ({ data }) => { const m = JSON.parse(data), w = waiting.get(m.id); if (w) { waiting.delete(m.id); m.error ? w[1](new Error(m.error.message)) : w[0](m.result); } };
const send = (method, params = {}) => new Promise((ok, no) => { waiting.set(++id, [ok, no]); socket.send(JSON.stringify({ id, method, params })); });
const run = async (expression) => { const r = await send('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true }); if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description || r.exceptionDetails.text); return r.result.value; };
await send('Page.enable'); await send('Page.navigate', { url: pathToFileURL(join(here, 'screens.html')).href }); await loaded; await run('window.ready');
const save = async (file, paint) => writeFileSync(join(out, file), Buffer.from(await run(paint + ',page.toDataURL("image/png").split(",")[1]'), 'base64'));

for (const n of ['home', 'session', 'office', 'tabs', 'deskpal', 'filesdone', 'termdone']) await save(n + '.png', 'paint.screen("' + n + '",0)');
for (const n of ['text', 'table', 'photo', 'zip']) await save('sheet-' + n + '.png', 'paint.sheet("' + n + '")');
for (const n of ['deskpal', 'name']) await save('note-' + n + '.png', 'paint.note("' + n + '")');
// name, first second, last second
for (const [n, a, b] of [['type', 19, 22], ['files', 30, 33.5], ['term', 37.5, 40.5], ['pal', 40.5, 46.5]]) {
  mkdirSync(join(out, n), { recursive: true });
  for (let f = Math.round(a * FPS); f <= Math.round(b * FPS); f++) await save(join(n, String(f).padStart(5, '0') + '.png'), 'paint.screen("' + n + '",' + f / FPS + ')');
  console.log(n);
}
await send('Browser.close').catch(() => {}); await new Promise((ok) => { if (app.exitCode !== null) ok(); else app.on('exit', ok); });
rmSync(profile, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 });
