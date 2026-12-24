// New PDFs from pages of others: Create PDF, Organize and Extract.
// Fixtures: scripts/gen-page-copy-fixtures.py.
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import createModule from '../src/nanopdf.js';
import { describeLeftOut, renderPageIntoImageData, withWasmBytes } from '../src/viewer-utils.js';

const fixture = (name) => new Uint8Array(fs.readFileSync(
  new URL(`../../../tests/fixtures/${name}`, import.meta.url)));
const form = fixture('forms/copy-form.pdf');
const other = fixture('forms/copy-other.pdf');

async function open(bytes) {
  const Module = await createModule();
  Module._nanopdf_init();
  const pages = withWasmBytes(Module, bytes, (p, n) => Module._nanopdf_load_pdf(p, n));
  assert.ok(pages > 0, Module.UTF8ToString(Module._nanopdf_get_last_error()));
  const json = (f) => JSON.parse(Module.UTF8ToString(Module[f]()));
  return { Module, pages, json, fields: () => json('_nanopdf_get_form_fields').fields };
}

const error = (Module) => Module.UTF8ToString(Module._nanopdf_get_last_error());
const source = (Module, bytes) =>
  withWasmBytes(Module, bytes, (p, n) => Module._nanopdf_merge_add_source(p, n));

function finish(Module) {
  assert.equal(Module._nanopdf_merge_finish(), 1, error(Module));
  const at = Module._nanopdf_merge_get_buffer();
  const bytes = Module.HEAPU8.slice(at, at + Module._nanopdf_merge_get_size());
  const report = JSON.parse(Module.UTF8ToString(Module._nanopdf_merge_get_report()));
  return { bytes, report };
}

const picture = (Module, page) => {
  const w = Math.round(Module._nanopdf_get_page_width(page));
  const h = Math.round(Module._nanopdf_get_page_height(page));
  return { w, h, data: renderPageIntoImageData(Module, page, w, h, 72).imageData.data };
};

test('joined PDFs keep their forms, and each field can be filled in by itself', async () => {
  const a = await open(form);
  const { Module } = a;
  Module._nanopdf_merge_start();
  const first = source(Module, form), second = source(Module, other);
  assert.deepEqual([first, second], [0, 1]);
  for (let p = 0; p < a.pages; ++p) assert.equal(Module._nanopdf_merge_add_page(first, p, 0), 1);
  assert.equal(Module._nanopdf_merge_add_page(second, 0, 0), 1);
  const { bytes, report } = finish(Module);
  assert.equal(report.pages, a.pages + 1);
  assert.ok(report.renamedFields > 0);
  const joined = await open(bytes);
  assert.equal(joined.pages, a.pages + 1);
  const names = joined.fields().map((f) => f.fullName);
  assert.equal(new Set(names).size, names.length);
  // A field that is on no page stays behind; one that the form did not list is found.
  assert.deepEqual(joined.fields().map((f) => [f.fullName, f.value]), [
    ['address.street', 'Main St'], ['address.secret', 'Hidden value'], ['pick', '1'],
    ['own', 'abc'], ['own_2', 'xyz'], ['signed', ''], ['direct', 'here']]);
  assert.deepEqual(joined.fields().map((f) => f.widgets.map((w) => w.page)),
    [[0], [2], [2, 0, 0], [0], [4], [4], [4]]);
});

test('values that were typed in are in the pages copied afterwards', async () => {
  const { Module, fields } = await open(form);
  const field = fields().find((f) => f.type === 'text');
  const page = field.widgets[0].page;
  assert.equal(withWasmBytes(Module, form, (p, n) => Module._nanopdf_form_load(p, n)), 1);
  Module._nanopdf_form_set_text(Module.stringToNewUTF8(field.fullName),
    Module.stringToNewUTF8('typed in'));
  assert.equal(Module._nanopdf_form_save(), 1);
  const at = Module._nanopdf_form_get_buffer();
  const filled = Module.HEAPU8.slice(at, at + Module._nanopdf_form_get_size());
  Module._nanopdf_merge_start();
  assert.equal(source(Module, filled), 0);
  Module._nanopdf_merge_add_page(0, page, 0);
  const copy = await open(finish(Module).bytes);
  assert.equal(copy.fields().find((f) => f.fullName === field.fullName).value, 'typed in');
});

test('turned pages stay pages', async () => {
  const { Module } = await open(form);
  Module._nanopdf_merge_start();
  source(Module, form);
  for (const turn of [0, 90, 270, -90]) assert.equal(Module._nanopdf_merge_add_page(0, 0, turn), 1);
  const { Module: copy } = await open(finish(Module).bytes);
  const upright = picture(copy, 0), right = picture(copy, 1);
  assert.deepEqual([right.w, right.h], [upright.h, upright.w]);
  let differ = 0;
  for (let y = 0; y < upright.h; ++y) {
    for (let x = 0; x < upright.w; ++x) { // the top left corner gets to the top right
      const from = (y * upright.w + x) * 4;
      const to = (x * right.w + (right.w - 1 - y)) * 4;
      if (Math.abs(upright.data[from] - right.data[to]) > 128) ++differ;
    }
  }
  assert.ok(differ < upright.w * upright.h * 0.01, `${differ} pixels differ`);
  assert.deepEqual(picture(copy, 2).data, picture(copy, 3).data);
});

test('images and pages can be mixed, and wrong input is refused', async () => {
  const { Module } = await open(other);
  const pixels = new Uint8Array([255, 0, 0, 255]);
  assert.equal(source(Module, other), -1); // nothing was started
  Module._nanopdf_merge_start();
  assert.equal(Module._nanopdf_merge_finish(), 0);
  Module._nanopdf_merge_start();
  assert.equal(source(Module, new Uint8Array([1, 2, 3])), -1);
  assert.equal(source(Module, fixture('encryption/form-aes-256-r6.pdf')), -1);
  assert.match(error(Module), /password/);
  assert.equal(source(Module, other), 0);
  assert.equal(Module._nanopdf_merge_add_page(0, 99, 0), 0);
  assert.equal(Module._nanopdf_merge_add_page(0, 0, 45), 0);
  assert.equal(Module._nanopdf_merge_add_page(1, 0, 0), 0);
  assert.equal(withWasmBytes(Module, pixels, (p) => Module._nanopdf_merge_add_image(p, 4)), 0);
  assert.equal(withWasmBytes(Module, pixels, (p) => Module._nanopdf_merge_add_pixels(p, 1, 1)), 1);
  assert.equal(Module._nanopdf_merge_add_page(0, 0, 0), 1);
  const { bytes, report } = finish(Module);
  assert.equal(report.pages, 2);
  assert.equal((await open(bytes)).pages, 2);
});

test('the message says what a new PDF does without', () => {
  assert.equal(describeLeftOut({ renamedFields: 0, droppedLinks: 0, unreadable: 0 }), '');
  assert.equal(describeLeftOut({ signatures: true, attachments: true, droppedLinks: 2, renamedFields: 1 }),
    '. Not included: signatures, attached files, 2 link(s) to pages that are not in it' +
    '. 1 form field(s) got a new name, as theirs was taken');
});
