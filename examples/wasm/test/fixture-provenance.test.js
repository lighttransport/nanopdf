import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import test from 'node:test';

// These reviewed, tracked PDFs are deliberately small synthetic fixtures.
// Pinning their complete contents prevents a local corpus or customer document
// from silently replacing a fixture used by CI.
const FIXTURES = [
  {
    name: 'synthetic_text_search_selection.pdf',
    sha256: '8e1d0da2072bca41ad9d7a8b026914dbf1c63101ac60a47ccfe153bc4bb84175',
  },
  {
    name: 'test_winding.pdf',
    sha256: '7fb97007f3d0f950b7128869b4b9a5b692a1f534d97bfdec938802616caa9240',
  },
  {
    name: 'test_cmyk.pdf',
    sha256: '7581f4c763a21a49285bb3d41f5edef872c5af1bda5c872d68183d26b7810923',
  },
  {
    name: 'test_image_transform.pdf',
    sha256: 'a733afb1550d0503bb154d1d9cb949f580fcd8e9496eb3f49b868b08ecabee27',
  },
];

test('CI PDF fixtures match reviewed synthetic content', () => {
  for (const fixture of FIXTURES) {
    const bytes = fs.readFileSync(new URL(
      `../../../tests/fixtures/visual/${fixture.name}`, import.meta.url));
    assert.match(bytes.subarray(0, 8).toString('latin1'), /^%PDF-/,
      `${fixture.name} must remain a PDF`);
    const digest = createHash('sha256').update(bytes).digest('hex');
    assert.equal(digest, fixture.sha256,
      `${fixture.name} changed; review its provenance and visible content`);
  }
});
