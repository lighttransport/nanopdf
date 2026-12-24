// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.
//
// Drives the viewer in an installed Chrome without a window, over its DevTools protocol.
// Nothing is downloaded. Environment:
//   CHROME                 the browser, if it is none of the usual names
//   NANOPDF_TEST_TMP       where profiles and saved files go for the time of the test
//   NANOPDF_NEED_CHROME=1  fail instead of skipping the tests if there is no browser

import { spawn, spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { createServer } from 'vite';

const NAMES = ['google-chrome', 'google-chrome-stable', 'chromium', 'chromium-browser',
  '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome'];
const later = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

export function findChrome() {
  const found = (process.env.CHROME ? [process.env.CHROME] : NAMES)
    .find((name) => spawnSync(name, ['--version'], { stdio: 'ignore' }).status === 0);
  if (!found && (process.env.CHROME || process.env.NANOPDF_NEED_CHROME)) {
    throw new Error('No Chrome that can be started');
  }
  return found ?? null;
}

/** The viewer on a port of its own: { url, close }. */
export async function serveViewer() {
  const server = await createServer({
    root: fileURLToPath(new URL('../..', import.meta.url)),
    logLevel: 'error',
    server: { host: '127.0.0.1', port: 0, hmr: false, watch: null },
  });
  await server.listen();
  return {
    url: `http://127.0.0.1:${server.httpServer.address().port}/`,
    close: () => server.close(),
  };
}

/** A new browser with the viewer in it. `before` is a script to run ahead of the page's own. */
export async function openViewer(chrome, url, { before = '' } = {}) {
  const dir = fs.mkdtempSync(path.join(process.env.NANOPDF_TEST_TMP || os.tmpdir(), 'nanopdf-viewer-'));
  const saved = path.join(dir, 'saved');
  fs.mkdirSync(saved);
  const browser = spawn(chrome, ['--headless=new', '--no-first-run', '--no-default-browser-check',
    '--disable-gpu', '--disable-dev-shm-usage', '--window-size=1300,900', '--remote-debugging-port=0',
    ...(process.env.CI ? ['--no-sandbox'] : []), // it cannot be used on some CI machines
    `--user-data-dir=${path.join(dir, 'profile')}`, 'about:blank'], { stdio: ['ignore', 'ignore', 'pipe'] });
  const gone = new Promise((resolve) => browser.on('exit', resolve));

  let quit = () => browser.kill();
  async function close() {
    await quit();
    await Promise.race([gone, later(5000).then(() => browser.kill('SIGKILL'))]);
    await gone;
    // Some of its processes can still be writing for a moment.
    for (let tries = 1; ; tries++) {
      try {
        fs.rmSync(dir, { recursive: true, force: true });
        return;
      } catch (e) {
        if (tries === 20) throw e;
        await later(200);
      }
    }
  }

  try {
    const endpoint = await new Promise((resolve, reject) => {
      let text = '';
      browser.stderr.on('data', (data) => {
        text += data;
        const match = text.match(/ws:\/\/\S+/);
        if (match) resolve(match[0]);
      });
      gone.then(() => reject(new Error(`Chrome stopped: ${text}`)));
      setTimeout(() => reject(new Error(`Chrome did not start: ${text}`)), 20000).unref();
    });
    const tabs = await (await fetch(`http://${new URL(endpoint).host}/json`)).json();
    const socket = new WebSocket(tabs.find((tab) => tab.type === 'page').webSocketDebuggerUrl);
    await new Promise((resolve, reject) => { socket.onopen = resolve; socket.onerror = reject; });

    const waiting = new Map();
    const problems = []; // uncaught errors in the page
    let lastId = 0;
    socket.onmessage = ({ data }) => {
      const message = JSON.parse(data);
      if (message.id) {
        waiting.get(message.id)(message);
        waiting.delete(message.id);
      } else if (message.method === 'Runtime.exceptionThrown') {
        const { exception, text } = message.params.exceptionDetails;
        problems.push(exception?.description || text);
      }
    };
    const send = (method, params = {}) => new Promise((resolve, reject) => {
      waiting.set(++lastId, ({ result, error }) => (error ? reject(new Error(`${method}: ${error.message}`)) : resolve(result)));
      socket.send(JSON.stringify({ id: lastId, method, params }));
    });

    quit = () => Promise.race([send('Browser.close').catch(() => browser.kill()), later(2000)]);

    /** Call `code`, a function, in the page. The arguments and the result go as JSON. */
    async function run(code, ...args) {
      const { result, exceptionDetails } = await send('Runtime.evaluate', {
        expression: `(${code})(...${JSON.stringify(args)})`, awaitPromise: true, returnByValue: true,
      });
      if (exceptionDetails) throw new Error(exceptionDetails.exception?.description || exceptionDetails.text);
      return result.value;
    }
    async function until(what, code, ...args) {
      for (const start = Date.now(); Date.now() - start < 20000; await later(50)) {
        const value = await run(code, ...args);
        if (value) return value;
      }
      const status = await run(() => document.getElementById('status-text')?.textContent);
      throw new Error(`Waited too long for ${what}; the viewer says: ${status}`);
    }

    const page = {
      run, until, problems, close,
      click: (id) => run((i) => { document.getElementById(i).click(); }, id),
      status: () => run(() => document.getElementById('status-text').textContent),
      async key(key, code) {
        for (const type of ['keyDown', 'keyUp']) {
          await send('Input.dispatchKeyEvent', { type, key, code: key, windowsVirtualKeyCode: code });
        }
      },
      type: (text) => send('Input.insertText', { text }),
      async files(selector, ...names) {
        const { root } = await send('DOM.getDocument');
        const { nodeId } = await send('DOM.querySelector', { nodeId: root.nodeId, selector });
        await send('DOM.setFileInputFiles', { nodeId, files: names });
      },
      /** Drag from one point to another, in points of a page from its lower left. */
      async drag(from, to) {
        const at = (point) => run(([x, y]) => {
          const box = document.getElementById('annot-svg').getBoundingClientRect();
          const width = Number(document.getElementById('status-text').textContent.match(/\| (\d+) x/)[1]);
          const scale = box.width / width;
          return { x: box.left + x * scale, y: box.bottom - y * scale };
        }, point);
        const [a, b] = [await at(from), await at(to)];
        const mouse = (type, { x, y }, buttons) =>
          send('Input.dispatchMouseEvent', { type, x, y, button: 'left', buttons, clickCount: 1 });
        await mouse('mousePressed', a, 1);
        await mouse('mouseMoved', { x: (a.x + b.x) / 2, y: (a.y + b.y) / 2 }, 1);
        await mouse('mouseMoved', b, 1);
        await mouse('mouseReleased', b, 0);
      },
      /** The bytes of the file that `action` makes the viewer save. */
      async save(action) {
        const before_ = new Set(fs.readdirSync(saved));
        await action();
        for (const start = Date.now(); Date.now() - start < 20000; await later(50)) {
          const name = fs.readdirSync(saved).find((n) => !before_.has(n) && n.endsWith('.pdf'));
          if (!name) continue;
          const size = fs.statSync(path.join(saved, name)).size;
          await later(100);
          if (size && size === fs.statSync(path.join(saved, name)).size) {
            return new Uint8Array(fs.readFileSync(path.join(saved, name)));
          }
        }
        throw new Error(`Nothing was saved; the viewer says: ${await page.status()}`);
      },
      /** Wait until the page with this number, from 1, is drawn on the main canvas. */
      drawn: (number) => until(`page ${number}`, (n) => document.getElementById('status-text')
        .textContent.match(new RegExp(`^Page ${n} /.*drawn in`)), number),
    };

    await send('Runtime.enable');
    await send('Page.enable');
    await send('Browser.setDownloadBehavior', { behavior: 'allow', downloadPath: saved });
    // Dialogs would stop the page.
    await send('Page.addScriptToEvaluateOnNewDocument', {
      source: `window.confirm = () => true; window.alert = () => {}; ${before}`,
    });
    await send('Page.navigate', { url });
    await until('the viewer', () => document.readyState === 'complete' &&
      document.getElementById('loading-overlay')?.classList.contains('hidden'));
    return page;
  } catch (e) {
    await close();
    throw e;
  }
}
