import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

import createModule from '../src/nanopdf.js';
import { createFontSupply } from '../src/fallback-fonts.js';
import { createPageDrawer } from '../src/page-drawer.js';
import { createPageServer } from '../src/page-server.js';

const fixture = (name) => new Uint8Array(
  fs.readFileSync(new URL(`../../../tests/fixtures/${name}`, import.meta.url)));
const later = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

// A worker whose answers the test gives by hand.
function fakeWorkers() {
  const all = [];
  const create = () => {
    const worker = {
      messages: [],
      terminated: false,
      postMessage(message) { this.messages.push(message); },
      terminate() { this.terminated = true; },
      drawing() { return this.messages.filter((m) => m.type === 'draw'); },
      answer(more = {}) {
        const { id, page } = this.drawing().at(-1);
        this.onmessage({ data: { id, ok: true, page, missing: 0, ...more } });
        return later(5);
      },
    };
    all.push(worker);
    return worker;
  };
  return { all, create };
}
const size = { width: 10, height: 10, dpi: 72 };
const never = () => { throw new Error('drawn in the wrong thread'); };

test('the most urgent page is drawn first, and those no longer wanted are not', async () => {
  const { all, create } = fakeWorkers();
  const drawer = createPageDrawer(create, never, 10000);
  drawer.open(new Uint8Array(1));
  const order = [];
  const draw = (kind, page) => drawer.draw(kind, { page, ...size })
    .then((r) => order.push(`${kind} ${page} ${r ? 'drawn' : 'dropped'}`));
  draw('thumb', 0);
  draw('thumb', 1);
  draw('thumb', 2);
  draw('next', 3);
  draw('main', 4);
  draw('main', 5); // takes the place of page 4
  await all[0].answer();
  await all[0].answer();
  await all[0].answer();
  drawer.cancel('thumb');
  await all[0].answer();
  assert.deepEqual(order, ['main 4 dropped', 'thumb 0 drawn', 'main 5 drawn', 'next 3 drawn',
    'thumb 2 dropped', 'thumb 1 dropped']);
  assert.deepEqual(all[0].drawing().map((m) => m.page), [0, 5, 3, 1]);
  assert.equal(all.length, 1);
});

test('a drawing that keeps an urgent one waiting is stopped, and done after it', async () => {
  const { all, create } = fakeWorkers();
  const drawer = createPageDrawer(create, never, 20);
  drawer.setFont(3, new Uint8Array(3));
  drawer.open(new Uint8Array(1));
  drawer.setLayers([{ index: 0, visible: 0 }]);
  const slow = drawer.draw('thumb', { page: 0, ...size });
  const urgent = drawer.draw('main', { page: 1, ...size });
  await later(60);
  assert.equal(all.length, 2);
  assert.equal(all[0].terminated, true);
  // The new worker knows what the first one knew.
  assert.deepEqual(all[1].messages.map((m) => m.type), ['font', 'open', 'draw']);
  assert.deepEqual(all[1].messages[1].layers, [{ index: 0, visible: 0 }]);
  await all[1].answer();
  assert.equal((await urgent).page, 1);
  await all[1].answer();
  assert.equal((await slow).page, 0);
  assert.equal(all.length, 2);
});

test('a crash costs only the page that caused it', async () => {
  const { all, create } = fakeWorkers();
  const drawer = createPageDrawer(create, never, 10000);
  drawer.open(new Uint8Array(1));
  const bad = drawer.draw('main', { page: 0, ...size });
  const good = drawer.draw('next', { page: 1, ...size });
  await all[0].answer({ ok: false, crashed: true, started: true, error: 'first' });
  await all[1].answer({ ok: false, crashed: true, started: true, error: 'second' });
  assert.deepEqual(await bad, { ok: false, error: 'second' });
  await all[2].answer();
  assert.equal((await good).ok, true);
  assert.deepEqual(all.map((w) => w.terminated), [true, true, false]);
});

test('without workers the pages are drawn here', async () => {
  const here = ({ page }) => ({ ok: true, page });
  const warn = console.warn;
  console.warn = () => {};
  try {
    const { all, create } = fakeWorkers();
    const broken = createPageDrawer(create, here);
    broken.open(new Uint8Array(1));
    const job = broken.draw('main', { page: 7, ...size });
    for (let i = 0; i < 2; i++) all[i].onerror({ message: 'not found' });
    for (const drawer of [broken, createPageDrawer(null, here),
      createPageDrawer(() => { throw new Error('not allowed'); }, here)]) {
      assert.equal((await drawer.draw('main', { page: 2, ...size })).page, 2);
    }
    assert.equal((await job).page, 7);
  } finally {
    console.warn = warn;
  }
});

test('closing drops everything, and a page is drawn again if its font came meanwhile', async () => {
  const { all, create } = fakeWorkers();
  const drawer = createPageDrawer(create, never, 10000);
  drawer.open(new Uint8Array(1));
  const page = drawer.draw('main', { page: 0, ...size });
  drawer.setFont(2, new Uint8Array(1));
  await all[0].answer({ missing: 1 << 2 });
  assert.equal(all[0].drawing().length, 2);
  await all[0].answer({ missing: 1 << 2 }); // the font does not help
  assert.equal((await page).missing, 1 << 2);
  const dropped = drawer.draw('main', { page: 0, ...size });
  drawer.close();
  assert.equal(await dropped, null);
  assert.equal(all[0].messages.at(-1).type, 'close');
});

// The real module behind the real protocol, with messages copied as for a worker.
function serverWorker() {
  const serve = createPageServer(() => createModule());
  let turn = Promise.resolve();
  const worker = {
    postMessage(message) {
      const copy = structuredClone(message);
      turn = turn.then(() => serve(copy)).then((answer) => answer && worker.onmessage?.({ data: answer }));
    },
    terminate() {},
  };
  return worker;
}

test('pages, layers and fonts come out as in the viewer\'s own module', async () => {
  const Module = await createModule();
  Module._nanopdf_init();
  const drawer = createPageDrawer(serverWorker, never, 60000);
  const picture = async () => {
    const r = await drawer.draw('main', { page: 0, width: 200, height: 200, dpi: 72 });
    assert.equal(r.ok, true, r.error);
    assert.equal(r.pixels.byteLength, r.w * r.h * 4);
    return { ...r, pixels: Buffer.from(r.pixels) };
  };

  drawer.open(fixture('visual/test_layers.pdf'));
  const all = await picture();
  drawer.setLayers([{ index: 0, visible: 0 }]);
  const fewer = await picture();
  assert.notDeepEqual(fewer.pixels, all.pixels);
  drawer.setLayers([{ index: 0, visible: 1 }]);
  assert.deepEqual((await picture()).pixels, all.pixels);

  drawer.open(fixture('visual/test_fallback_fonts.pdf'));
  const bare = await picture();
  assert.notEqual(bare.missing, 0);
  const read = async ([url]) => new Uint8Array(fs.readFileSync(new URL(url, import.meta.url)));
  await createFontSupply(Module, '../public/fonts', read, (face, data) => drawer.setFont(face, data))
    .load(bare.missing);
  const complete = await picture();
  assert.equal(complete.missing, 0);
  assert.notDeepEqual(complete.pixels, bare.pixels);

  drawer.open(new Uint8Array([1, 2, 3]));
  const broken = await drawer.draw('main', { page: 0, ...size });
  assert.equal(broken.ok, false);
  assert.notEqual(broken.error, '');
});
