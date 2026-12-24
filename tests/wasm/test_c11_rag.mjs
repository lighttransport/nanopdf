// SPDX-License-Identifier: Apache-2.0
// node tests/wasm/test_c11_rag.mjs build-c11-wasm
import fs from 'node:fs/promises';
import path from 'node:path';
import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';
import {NanoPDF} from '../../npdf/wasm/nanopdf.mjs';
const directory = path.resolve(process.argv[2] || 'build-c11-wasm');
for (const [profile, budget] of [['extract', 512 * 1024], ['c', 1024 * 1024]]) {
  const stem = path.join(directory, `nanopdf-${profile}`);
  const wasm = await fs.readFile(`${stem}.wasm`);
  assert(wasm.length < budget, `${profile} exceeds WASM budget`);
  // Explicit extension avoids dependence on a consuming application's package type.
  await fs.copyFile(`${stem}.js`, `${stem}.mjs`);
  const factory = (await import(pathToFileURL(`${stem}.mjs`))).default;
  const module = await factory({wasmBinary: wasm});
  const pdf = new NanoPDF(module);
  for (const [file, pages, index, columns] of [
    ['data/A64FX_Microarchitecture_Manual_en_1.8.1.pdf', 136, 12, 2],
    ['data/dcsdd.pdf', 14, 13, 6],
  ]) {
    pdf.open(await fs.readFile(file));
    const metadata = pdf.metadata();
    assert.equal(metadata.page_count, pages);
    assert.match(metadata.document_id, /^[a-f0-9]{64}$/);
    const page = pdf.page(index);
    assert(page.raw_text.length > 100);
    assert.equal(page.unmapped_characters, 0);
    assert.equal(page.blocks.filter(block => block.kind === 'table').length, page.tables.length);
    assert(page.tables.some(table => table.columns === columns));
    assert(pdf.markdown(index).length > 100);
    const chunks = pdf.chunks(index, {characters: 2000, overlap: 200});
    assert(chunks.length > 0);
    assert(chunks.every(chunk => chunk.document_id === metadata.document_id));
    assert(chunks.every(chunk => chunk.block_index < page.blocks.length));
    assert(chunks.every((chunk, i) => i === 0 || chunks[i - 1].block_index <= chunk.block_index));
    if (pages === 14) assert.equal(pdf.page(3).unmapped_characters, 0);
    if (profile === 'c') {
      const image = pdf.render(index, {maxDimension: 512});
      assert(image.width <= 512 && image.height <= 512);
      assert.equal(image.rgba.length, image.width * image.height * 4);
      assert(image.rgba.some(value => value < 128));
      const again = pdf.render(index, {maxDimension: 512});
      assert.deepEqual(again.rgba, image.rgba);
    } else assert.throws(() => pdf.render(index), /unavailable/);
    pdf.close();
    assert.throws(() => pdf.page(0));
  }
  console.log(`${profile}: corpus API/lifecycle/size checks passed (${wasm.length} bytes)`);
}
