import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import test from 'node:test';

import createModule from '../src/nanopdf.js';
import {
  lockWithPassword, mentionsEncryption, describeSignature, describeTrust, readLayers, readWasmString, renderPageIntoImageData, unlockPdf, withWasmBytes,
} from '../src/viewer-utils.js';

const fixture = (name) => new Uint8Array(fs.readFileSync(
  new URL(`../../../tests/fixtures/${name}`, import.meta.url)));

async function start() {
  const Module = await createModule();
  assert.equal(Module._nanopdf_init(), 1);
  return Module;
}

const load = (Module, bytes) => withWasmBytes(Module, bytes,
  (ptr, size) => Module._nanopdf_load_pdf(ptr, size));

globalThis.ImageData ??= class {
  constructor(data, width, height) { Object.assign(this, { data, width, height }); }
};

function draw(Module) {
  const result = renderPageIntoImageData(Module, 0, 200, 200, 72);
  assert.equal(result.ok, true);
  return createHash('sha256').update(result.imageData.data).digest('hex');
}

test('locked PDFs open with the user or owner password only', async () => {
  const Module = await start();
  const pages = new Set();
  for (const name of ['locked-rc4-40-r2', 'locked-rc4-128-r3', 'locked-aes-128-r4',
    'locked-aes-256-r5', 'locked-r6']) {
    const bytes = fixture(`encryption/${name}.pdf`);
    assert.equal(mentionsEncryption(bytes), true, name);
    assert.equal(unlockPdf(Module, bytes, '').status, -1, name);
    assert.equal(unlockPdf(Module, bytes, 'wrong').status, -1, name);
    for (const password of ['usr', 'own']) {
      const { status, bytes: plain } = unlockPdf(Module, bytes, password);
      assert.equal(status, 1, `${name} ${password}`);
      assert.equal(mentionsEncryption(plain), false);
      assert.equal(load(Module, plain), 1);
      pages.add(draw(Module));
    }
  }
  assert.equal(load(Module, fixture('encryption/plain.pdf')), 1);
  pages.add(draw(Module));
  assert.equal(pages.size, 1); // all look like the file that was never encrypted
});

test('signatures of a locked PDF are checked against the original', async () => {
  const Module = await start();
  const validate = () => JSON.parse(readWasmString(Module, Module._nanopdf_validate_signature(0)));
  const setOriginal = (bytes) => withWasmBytes(Module, bytes,
    (ptr, size) => Module._nanopdf_set_signed_original(ptr, size), { transferOwnership: true });
  const locked = fixture('encryption/locked-signed-r6.pdf');
  const { status, bytes: plain } = unlockPdf(Module, locked, 'usr');
  assert.equal(status, 1);
  assert.equal(load(Module, plain), 2);
  assert.equal(validate().success, false); // the copy is not what was signed

  assert.equal(setOriginal(locked), 1);
  const good = validate();
  assert.deepEqual([good.success, good.integrityValid, good.coversWholeFile], [true, true, true]);

  const added = new Uint8Array([...locked, 0x25, 0x0a]);
  assert.equal(setOriginal(added), 1);
  assert.deepEqual([validate().success, validate().coversWholeFile], [true, false]);

  const changed = locked.slice();
  changed[200] ^= 1;
  assert.equal(setOriginal(changed), 1);
  assert.equal(validate().success, false);

  assert.equal(load(Module, plain), 2); // which forgets the original
  assert.equal(validate().success, false);
});

test('signatures are checked with the key of the signer', async () => {
  const Module = await start();
  const check = (name) => {
    assert.ok(load(Module, fixture(`signatures/${name}.pdf`)) > 0);
    return JSON.parse(readWasmString(Module, Module._nanopdf_validate_signature(0)));
  };
  const trust = () => withWasmBytes(Module, fixture('signatures/test-root.pem'), (ptr, size) =>
    JSON.parse(readWasmString(Module, Module._nanopdf_verify_trust(0, ptr, size))));

  const good = check('p384-sha384');
  assert.deepEqual([good.status, good.signerName, good.keyAlgorithm, good.digestAlgorithm],
    ['valid', 'P-384 Signer', 'ECDSA', 'SHA-384']);
  assert.match(good.signingTime, /^20\d\d-\d\d-\d\d \d\d:\d\d:\d\d UTC$/);
  assert.match(describeSignature(good)[0], /^Signature valid/);
  assert.equal(trust().trusted, true);

  for (const name of ['bad-key', 'bad-digest-replaced', 'bad-content', 'bad-gap']) {
    const bad = check(name);
    assert.deepEqual([bad.status, bad.success], ['invalid', false], name);
    assert.match(describeSignature(bad)[0], /NOT valid/);
    assert.notEqual(trust().trusted, true, name);
  }
  const unknown = check('unsupported-p521');
  assert.deepEqual([unknown.status, unknown.success], ['unknown', false]);
  assert.match(describeSignature(unknown)[0], /could not be checked/);

  // Signed by someone with a certificate of their own making, next to a trusted one.
  assert.equal(check('impostor').status, 'valid');
  const impostor = trust();
  assert.deepEqual([impostor.trustChecked, impostor.trusted], [true, false]);

  assert.equal(check('timestamped').timestampValid, true);
  assert.equal(check('timestamp-of-another').timestampValid, false);
  assert.equal(check('document-timestamp').isTimestamp, true);
});

test('certificates are judged at the time of signing if that is proven', async () => {
  const Module = await start();
  const realNow = Date.now;
  const trust = (name, year) => {
    assert.ok(load(Module, fixture(`signatures/${name}.pdf`)) > 0);
    Date.now = () => Date.UTC(year, 0, 1);
    try {
      return withWasmBytes(Module, fixture('signatures/trust-root.pem'), (ptr, size) =>
        JSON.parse(readWasmString(Module, Module._nanopdf_verify_trust(0, ptr, size))));
    } finally {
      Date.now = realNow;
    }
  };
  // The signer's certificate ends in 2030, that of one timestamp in 2035.
  const now = trust('trust-no-timestamp', 2029);
  assert.deepEqual([now.trusted, now.timeProven, now.judgedAt], [true, false, '2029-01-01']);
  assert.equal(trust('trust-no-timestamp', 2031).trusted, false);
  const proven = trust('trust-timestamp', 2031);
  assert.deepEqual([proven.trusted, proven.timeProven, proven.rootCN], [true, true, 'Test Root']);
  assert.match(proven.judgedAt, /^202\d-/);
  assert.match(describeTrust(proven)[0], /^Trusted through: Test Root/);
  const fake = trust('trust-fake-timestamp', 2031);
  assert.equal(fake.trusted, false);
  assert.match(describeTrust(fake).join(), /^NOT trusted.*not meant for timestamps/);
  assert.equal(trust('trust-short-timestamp', 2036).trusted, false);
  assert.equal(trust('trust-renewed', 2036).trusted, true);
});

test('revoked certificates are found with the data in the file', async () => {
  const Module = await start();
  const trust = (name) => {
    assert.ok(load(Module, fixture(`signatures/${name}.pdf`)) > 0);
    return withWasmBytes(Module, fixture('signatures/revocation-root.pem'), (ptr, size) =>
      JSON.parse(readWasmString(Module, Module._nanopdf_verify_trust(0, ptr, size))));
  };
  const good = trust('revocation-dss');
  assert.deepEqual([good.trusted, good.revocation], [true, 'none']);
  assert.match(describeTrust(good).join(), /Not revoked at that time/);
  const revoked = trust('revocation-dss-revoked');
  assert.deepEqual([revoked.trusted, revoked.revocation], [false, 'revoked']);
  assert.match(describeTrust(revoked).join(), /^NOT trusted.*Test Authority was revoked on 2026/);
  const unknown = trust('revocation-no-timestamp');
  assert.deepEqual([unknown.trusted, unknown.revocation], [true, 'unknown']);
  assert.match(describeTrust(unknown).join(), /Not known whether.*Short Signer/);
});

test('PDFs that open without a password are left as they are', async () => {
  const Module = await start();
  assert.equal(mentionsEncryption(fixture('encryption/plain.pdf')), false);
  assert.equal(unlockPdf(Module, fixture('encryption/plain.pdf'), '').status, 2);
  const open = fixture('encryption/aes-256-r6.pdf');
  assert.equal(mentionsEncryption(open), true);
  assert.equal(unlockPdf(Module, open, '').status, 2);
  assert.equal(unlockPdf(Module, new Uint8Array([1, 2, 3]), '').status, 0);
});

test('layers are listed, and switching one changes the page', async () => {
  const Module = await start();
  assert.deepEqual(readLayers(Module), []);
  assert.equal(load(Module, fixture('visual/test_layers_switch.pdf')), 1);
  const layers = readLayers(Module);
  assert.ok(layers.length > 2);
  assert.ok(layers.every((l) => l.name && l.depth >= 0));
  assert.ok(layers.some((l) => l.locked));
  const before = draw(Module);
  const visible = (name) => readLayers(Module).find((l) => l.name === name).visible;
  const set = (name, on) => assert.equal(Module._nanopdf_set_layer_visible(
    layers.find((l) => l.name === name).index, on), 1);
  assert.equal(visible('図'), false);
  set('図', 1);
  assert.equal(visible('図'), true);
  assert.notEqual(draw(Module), before);
  set('図', 0);
  assert.equal(draw(Module), before);
  // only one language at a time
  assert.deepEqual([visible('English'), visible('German')], [true, false]);
  set('German', 1);
  assert.deepEqual([visible('English'), visible('German')], [false, true]);
});

test('new passwords open the file as the user or the owner', async () => {
  const Module = await start();
  const plain = fixture('encryption/plain.pdf');
  assert.equal(load(Module, plain), 1);
  const looks = draw(Module);
  for (const [name, owner] of [['plain', 'boss'], ['plain', ''], ['locked-aes-128-r4', 'boss']]) {
    let bytes = fixture(`encryption/${name}.pdf`);
    if (name !== 'plain') bytes = unlockPdf(Module, bytes, 'usr').bytes;
    const locked = lockWithPassword(Module, bytes, 'café', owner);
    assert.equal(mentionsEncryption(locked), true);
    assert.equal(unlockPdf(Module, locked, 'usr').status, -1);
    assert.equal(load(Module, locked), 0);
    for (const password of ['café', owner || 'café']) {
      const { status, bytes: open } = unlockPdf(Module, locked, password);
      assert.equal(status, 1, password);
      assert.equal(load(Module, open), 1);
      assert.equal(draw(Module), looks);
    }
    // Each file has its own key.
    assert.notDeepEqual(lockWithPassword(Module, bytes, 'café', owner), locked);
  }
  assert.throws(() => lockWithPassword(Module, plain, ''), /password/);
});
