// Form fields and signatures inside other fields, in an encrypted PDF.
// Fixture: scripts/gen-nested-form-fixture.py.
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import createModule from '../src/nanopdf.js';
import { withWasmBytes } from '../src/viewer-utils.js';

const fixture = (name) => new Uint8Array(fs.readFileSync(
  new URL(`../../../tests/fixtures/${name}`, import.meta.url)));

async function open(bytes) {
  const Module = await createModule();
  Module._nanopdf_init();
  assert.ok(withWasmBytes(Module, bytes, (ptr, size) => Module._nanopdf_load_pdf(ptr, size)) > 0);
  const json = (f) => JSON.parse(Module.UTF8ToString(Module[f]()));
  const fill = (set) => {
    assert.equal(withWasmBytes(Module, bytes, (p, n) => Module._nanopdf_form_load(p, n)), 1);
    const text = (s) => Module.stringToNewUTF8(s);
    set({
      text: (name, value) => Module._nanopdf_form_set_text(text(name), text(value)),
      choice: (name, value) => Module._nanopdf_form_set_choice(text(name), text(value)),
      check: (name, on) => Module._nanopdf_form_set_checkbox(text(name), on),
    });
    assert.equal(Module._nanopdf_form_save(), 1);
    const at = Module._nanopdf_form_get_buffer();
    return Module.HEAPU8.slice(at, at + Module._nanopdf_form_get_size());
  };
  return { json, fill };
}

const values = (json) => Object.fromEntries(
  json('_nanopdf_get_form_fields').fields.map((f) => [f.fullName, f.value]));

test('fields inside other fields are listed with their names and values', async () => {
  const { json } = await open(fixture('encryption/nested-form-r6.pdf'));
  const { fields, count } = json('_nanopdf_get_form_fields');
  assert.equal(count, 5);
  assert.deepEqual(fields.map((f) => [f.fullName, f.name, f.type, f.value, f.required]), [
    ['申請者.name', 'name', 'text', '山田', true],
    ['申請者.住所', '住所', 'text', 'Tokyo', false],
    ['申請者.approval', 'approval', 'signature', '', false],
    ['size', 'size', 'choice', '大', false],
    ['agree', 'agree', 'button', 'Off', false],
  ]);
  assert.deepEqual([fields[1].multiline, fields[1].maxLength], [true, 40]);
  assert.deepEqual(fields[3].options, ['小', '大']);
  // Some widgets do not say which page they are on.
  assert.deepEqual(fields.map((f) => f.widgets.map((w) => w.page)), [[0], [1], [1], [0], [0]]);
  assert.deepEqual(fields[0].widgets[0].rect, { x: 10, y: 200, width: 140, height: 20 });
});

test('a signature inside another field is listed', async () => {
  const { json } = await open(fixture('encryption/nested-form-r6.pdf'));
  const { signatures } = json('_nanopdf_get_signatures');
  assert.equal(signatures.length, 1);
  assert.deepEqual([signatures[0].name, signatures[0].signed, signatures[0].reason],
    ['申請者.approval', true, '承認']);
  assert.deepEqual(signatures[0].rect, [10, 20, 110, 60]);
  assert.deepEqual(signatures[0].byteRange, [0, 100, 200, 9]);
});

test('filled values are stored in an encrypted form', async () => {
  const bytes = fixture('encryption/nested-form-r6.pdf');
  const { fill } = await open(bytes);
  const filled = fill((set) => {
    assert.equal(set.text('申請者.name', '佐藤 (花子)'), 1);
    assert.equal(set.choice('size', '小'), 1);
    assert.equal(set.check('agree', 1), 1);
    assert.equal(set.text('name', 'x'), 0); // not its full name
    assert.equal(set.text('申請者.approval', 'x'), 0);
  });
  assert.deepEqual(filled.subarray(0, bytes.length), bytes); // only added to
  const { json } = await open(filled);
  assert.deepEqual(values(json), {
    '申請者.name': '佐藤 (花子)', '申請者.住所': 'Tokyo', '申請者.approval': '', size: '小', agree: 'Accepted',
  });
  assert.equal(json('_nanopdf_get_signatures').signatures[0].reason, '承認');
  assert.deepEqual(fill(() => {}), bytes);
  if (process.env.FILLED_FORM) fs.writeFileSync(process.env.FILLED_FORM, filled);
});

test('forms of PDFs that are not encrypted can be filled', async () => {
  const { json, fill } = await open(fixture('forms/form.pdf'));
  assert.deepEqual(Object.keys(values(json)), ['name', 'addr.city', 'agree', 'color']);
  const filled = fill((set) => {
    assert.equal(set.text('addr.city', '東京'), 1);
    assert.equal(set.check('agree', 1), 1);
  });
  const after = values((await open(filled)).json);
  assert.deepEqual([after['addr.city'], after.agree, after.name], ['東京', 'Yes', 'old']);
});
