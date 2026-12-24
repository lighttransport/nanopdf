// The viewer in a real browser: npm run test:browser. See chrome.js.
import assert from 'node:assert/strict';
import { after, before, test } from 'node:test';
import { fileURLToPath } from 'node:url';

import createModule from '../../src/nanopdf.js';
import { unlockPdf, withWasmBytes } from '../../src/viewer-utils.js';
import { findChrome, openViewer, serveViewer } from './chrome.js';

const fixture = (name) => fileURLToPath(new URL(`../../../../tests/fixtures/${name}`, import.meta.url));
const chrome = findChrome();
const options = { skip: chrome ? false : 'no Chrome is installed', timeout: 90000 };
let server;
before(async () => { if (chrome) server = await serveViewer(); });
after(() => server?.close());

function browserTest(name, body, settings) {
  test(name, options, async () => {
    const page = await openViewer(chrome, server.url, settings);
    try {
      await body(page);
      assert.deepEqual(page.problems, []);
    } finally {
      await page.close();
    }
  });
}

// What is in a saved file, by the library itself.
async function read(bytes, password = null) {
  const Module = await createModule();
  Module._nanopdf_init();
  let plain = bytes;
  if (password !== null) {
    assert.equal(unlockPdf(Module, bytes, '').status, -1);
    const unlocked = unlockPdf(Module, bytes, password);
    assert.equal(unlocked.status, 1);
    plain = unlocked.bytes;
  }
  const pages = withWasmBytes(Module, plain, (p, n) => Module._nanopdf_load_pdf(p, n));
  assert.ok(pages > 0);
  const json = (f) => JSON.parse(Module.UTF8ToString(Module[f]()));
  return {
    pages,
    text: (page) => Module.UTF8ToString(Module._nanopdf_extract_text(page)),
    values: Object.fromEntries(json('_nanopdf_get_form_fields').fields.map((f) => [f.fullName, f.value])),
    signatures: json('_nanopdf_get_signatures').signatures,
    module: Module,
  };
}

const openFile = (page, name) => page.files('#pdf-input', fixture(name));

// How many pixels of the main canvas are dark.
const darkPixels = (page) => page.run(() => {
  const canvas = document.getElementById('pdf-canvas');
  const { data } = canvas.getContext('2d').getImageData(0, 0, canvas.width, canvas.height);
  let count = 0;
  for (let i = 0; i < data.length; i += 4) count += data[i] + data[i + 1] + data[i + 2] < 200;
  return count;
});

async function fillField(page, name, value) {
  await page.until(`the field ${name}`, (n) => [...document.querySelectorAll('.annot-formfield')]
    .some((e) => e.title.startsWith(n)), name);
  await page.run((n, v) => {
    const field = [...document.querySelectorAll('.annot-formfield')].find((e) => e.title.startsWith(n));
    field.focus();
    field.value = v;
    for (const type of ['input', 'change']) field.dispatchEvent(new Event(type, { bubbles: true }));
    field.blur();
  }, name, value);
}

browserTest('pages are drawn in the background, also after turning, zooming and with thumbnails', async (page) => {
  await openFile(page, 'forms/redact.pdf');
  await page.drawn(1);
  assert.ok(await darkPixels(page) > 100);
  await page.click('next-btn');
  await page.click('next-btn');
  await page.drawn(3);
  await page.click('prev-btn');
  await page.drawn(2);
  await page.click('zoom-in-btn');
  await page.until('the zoom', () => /^Page 2 .*125%.*drawn in/.test(document.getElementById('status-text').textContent));
  await page.run(() => {
    document.getElementById('sidebar').classList.contains('hidden') && document.getElementById('sidebar-toggle-btn').click();
    document.querySelector('.sidebar-tabs [data-tab=thumbs]').click();
  });
  await page.until('the thumbnails', () => {
    const all = [...document.querySelectorAll('.thumb-canvas')].slice(0, 2);
    return all.length === 2 && all.every((c) =>
      c.getContext('2d').getImageData(0, 0, c.width, c.height).data.some((v, i) => i % 4 === 3 && v));
  });
  assert.equal(await page.run(() => window.workersStarted), 1);
}, { before: 'window.workersStarted = 0; window.Worker = class extends Worker { constructor(...a) { super(...a); window.workersStarted++; } };' });

browserTest('a browser without workers draws the pages too', async (page) => {
  await openFile(page, 'forms/redact.pdf');
  await page.drawn(1);
  assert.ok(await darkPixels(page) > 100);
  await page.click('next-btn');
  await page.drawn(2);
}, { before: 'window.Worker = class { constructor() { throw new Error("no workers"); } };' });

browserTest('switching off a layer changes the page', async (page) => {
  await openFile(page, 'visual/test_layers_switch.pdf');
  await page.drawn(1);
  const picture = () => page.run(() => document.getElementById('pdf-canvas').toDataURL());
  const all = await picture();
  await page.run(() => {
    document.getElementById('sidebar').classList.contains('hidden') && document.getElementById('sidebar-toggle-btn').click();
    document.getElementById('layers-tab').click();
    document.querySelector('[data-layer]:not(:disabled)').click();
  });
  await page.until('the other picture', (old) =>
    document.getElementById('pdf-canvas').toDataURL() !== old, all);
});

browserTest('a locked PDF opens with its password only, and is saved with it', async (page) => {
  await openFile(page, 'encryption/locked-r6.pdf');
  await page.until('the password dialog', () => document.getElementById('password-dialog').open);
  await page.type('wrong');
  await page.run(() => document.getElementById('password-form').requestSubmit());
  await page.until('the complaint', () => document.getElementById('password-message').textContent);
  assert.equal(await page.run(() => document.getElementById('password-dialog').open), true);
  await page.run(() => { document.getElementById('password-input').value = 'usr'; });
  await page.run(() => document.getElementById('password-form').requestSubmit());
  await page.until('the document', () => !document.getElementById('password-dialog').open);
  await page.drawn(1);
  const { pages } = await read(await page.save(() => page.click('save-annot-btn')), 'usr');
  assert.ok(pages > 0);
});

browserTest('a form keeps what was entered when it is saved, organized and signed', async (page) => {
  await openFile(page, 'forms/copy-form.pdf');
  await page.drawn(1);
  const name = await page.until('a text field', () => [...document.querySelectorAll('.annot-formfield')]
    .find((e) => e.tagName === 'INPUT' && e.type === 'text' && !e.readOnly)?.title.split(' ')[0]);
  await fillField(page, name, 'Entered 42');
  const has = ({ values }) => assert.ok(Object.values(values).includes('Entered 42'), JSON.stringify(values));

  has(await read(await page.save(() => page.click('save-form-btn'))));
  await page.click('organize-btn');
  await page.until('the page list', () => document.getElementById('organize-save') &&
    !document.getElementById('organize-overlay').classList.contains('hidden'));
  const organized = await read(await page.save(() => page.click('organize-save')));
  assert.equal(organized.pages, 4);
  has(organized);

  await page.run(() => document.getElementById('organize-overlay').classList.add('hidden'));
  await page.click('sign-btn');
  await page.until('the signing dialog', () => document.getElementById('sign-go'));
  await page.files('#sign-p12', fixture('forms/signer.p12'));
  await page.run(() => {
    document.getElementById('sign-pass').value = 'test';
    document.getElementById('sign-visible').checked = false;
    document.getElementById('sign-tsa').checked = false; // tests do not go online
  });
  const signed = await read(await page.save(() => page.click('sign-go')));
  has(signed);
  assert.equal(signed.signatures.filter((s) => s.signed).length, 1);
});

browserTest('text under a redaction box is gone from the saved file', async (page) => {
  await openFile(page, 'forms/redact.pdf');
  await page.drawn(1);
  await page.click('fit-mode-btn'); // so that all of it is in view
  await page.drawn(1);
  await page.run(() => document.querySelector('.annot-tool[data-tool=redact]').click());
  await page.drag([100, 100], [200, 200]);
  await page.until('the box', () => !document.getElementById('undo-btn').disabled);
  const { pages, text } = await read(await page.save(() => page.click('save-annot-btn')));
  assert.equal(pages, 5);
  assert.doesNotMatch(text(0), /SECRET/);
  assert.match(text(0), /after/);
});
