// SPDX-License-Identifier: Apache-2.0
// One document per module instance. Returned objects and pixels are JS-owned.
export class NanoPDF {
  constructor(module) { this.module = module; this.opened = false; }
  error() { return this.module.UTF8ToString(this.module._nanopdf_get_last_error()); }
  open(bytes) {
    const m = this.module;
    if (!(bytes instanceof Uint8Array)) throw new TypeError('Expected Uint8Array');
    const pointer = m._malloc(bytes.byteLength);
    if (!pointer) throw new Error('PDF allocation failed');
    try {
      m.HEAPU8.set(bytes, pointer);
      this.opened = !!m._nanopdf_load_pdf(pointer, bytes.byteLength);
      if (!this.opened) throw new Error(this.error());
    } finally { m._free(pointer); }
    return this;
  }
  close() { this.module._nanopdf_close_pdf(); this.opened = false; }
  read(pointer, json = true) {
    if (!pointer) throw new Error(this.error() || 'No result');
    const value = this.module.UTF8ToString(pointer);
    return json ? JSON.parse(value) : value;
  }
  metadata() { return this.read(this.module._nanopdf_extract_metadata_json()); }
  page(index) { return this.read(this.module._nanopdf_extract_page_json(index)); }
  markdown(index) { return this.read(this.module._nanopdf_extract_page_markdown(index), false); }
  chunks(index, {characters = 2000, overlap = 200} = {}) {
    if (!Number.isInteger(characters) || !Number.isInteger(overlap) || characters < 1 || overlap < 0 || overlap >= characters)
      throw new RangeError('Invalid chunk character limits');
    return this.read(this.module._nanopdf_extract_chunks_json(index, characters, overlap));
  }
  *pages() {
    if (!this.module._nanopdf_rag_begin()) throw new Error(this.error());
    for (;;) {
      const pointer = this.module._nanopdf_rag_next_page_json();
      if (!pointer) { if (this.error()) throw new Error(this.error()); return; }
      yield this.read(pointer);
    }
  }
  render(index, {maxDimension = 1536} = {}) {
    const m = this.module;
    if (!m._nanopdf_has_rendering()) throw new Error('Rendering is unavailable in the extraction profile');
    if (!Number.isInteger(maxDimension) || maxDimension < 1 || maxDimension > 65536) throw new RangeError('Invalid maximum dimension');
    if (!m._nanopdf_render_page(index, maxDimension, maxDimension, 72)) throw new Error(this.error());
    try {
      const pointer = m._nanopdf_get_render_buffer(), size = m._nanopdf_get_render_buffer_size();
      return {width: m._nanopdf_get_render_width(), height: m._nanopdf_get_render_height(),
        rgba: m.HEAPU8.slice(pointer, pointer + size)};
    } finally { m._nanopdf_release_render_buffer(); }
  }
}
