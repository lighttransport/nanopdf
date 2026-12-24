const HTML_ESCAPE = {
  '&': '&amp;',
  '<': '&lt;',
  '>': '&gt;',
  '"': '&quot;',
  "'": '&#39;',
};

export function escapeHtml(value) {
  return String(value ?? '').replace(/[&<>"']/g, (ch) => HTML_ESCAPE[ch]);
}

export function formatFileSize(bytes) {
  const size = Number.isFinite(Number(bytes)) && Number(bytes) > 0 ? Number(bytes) : 0;
  if (size < 1024) return size + ' B';
  if (size < 1024 * 1024) return (size / 1024).toFixed(1) + ' KB';
  return (size / (1024 * 1024)).toFixed(1) + ' MB';
}

export function formatPdfDate(value) {
  if (!value) return '';
  const match = /^D:(\d{4})(\d{2})?(\d{2})?(\d{2})?(\d{2})?(\d{2})?/.exec(value);
  if (!match) return String(value);
  const [, year, month = '01', day = '01', hour = '00', minute = '00', second = '00'] = match;
  return `${year}-${month}-${day} ${hour}:${minute}:${second}`;
}

export function getMdpPermissionLabel(value) {
  const permission = Number(value);
  switch (permission) {
    case 1: return 'No changes allowed';
    case 2: return 'Form fill and sign only';
    case 3: return 'Form fill, sign, annotate';
    default: return Number.isFinite(permission) && permission !== 0
      ? `Unknown (${permission})`
      : 'Not specified';
  }
}

export function computeRenderSize(pageWidth, pageHeight, scale, maxDim = 4096) {
  const safeWidth = Number.isFinite(pageWidth) && pageWidth > 0 ? pageWidth : 1;
  const safeHeight = Number.isFinite(pageHeight) && pageHeight > 0 ? pageHeight : 1;
  const safeScale = Number.isFinite(scale) && scale > 0 ? scale : 1;
  const safeMaxDim = Number.isFinite(maxDim) && maxDim > 0 ? maxDim : 4096;
  const rawWidth = Math.max(1, Math.round(safeWidth * safeScale));
  const rawHeight = Math.max(1, Math.round(safeHeight * safeScale));
  const capScale = Math.min(1, safeMaxDim / rawWidth, safeMaxDim / rawHeight);
  return {
    width: Math.max(1, Math.round(rawWidth * capScale)),
    height: Math.max(1, Math.round(rawHeight * capScale)),
  };
}

// Remove what is in areas of a PDF, [page, x, y, width, height] in points of the shown page
// from its lower left corner. Returns { bytes, refused, glyphs, images, shapes, annotations };
// the pages in `refused` are as they were.
export function redactPdf(module, bytes, areas) {
  const numbers = new Float64Array(areas.flat());
  const report = withWasmBytes(module, new Uint8Array(numbers.buffer),
    (at) => withWasmBytes(module, bytes,
      (ptr, size) => module._nanopdf_redact(ptr, size, at, areas.length), { label: 'PDF data' }),
    { label: 'areas' });
  if (!report) {
    throw new Error(module.UTF8ToString(module._nanopdf_get_last_error()) || 'Could not redact');
  }
  const result = JSON.parse(module.UTF8ToString(report));
  const ptr = module._nanopdf_export_get_buffer();
  const out = module.HEAPU8.slice(ptr, ptr + module._nanopdf_export_get_size());
  module._nanopdf_export_clear_buffer();
  return { ...result, bytes: out };
}

const MARK_KINDS = { rect: 0, oval: 1, line: 2, arrow: 3, ink: 4, highlight: 5, underline: 6,
  squiggly: 7, strike: 8, text: 9, note: 10, image: 11, link: 12 };
const MARK_DASHES = { dashed: [6, 3], dotted: [2, 4] };

// Add marks to a PDF as comments that programs can still move, change and delete, each with
// its picture. `marks` are the viewer's, each with its `page`; an image has its pixels in
// `pixels`, { width, height, data }. `password` opens an encrypted file, which stays
// encrypted. `font` is a font file for text beyond Latin letters. Returns { bytes, missing },
// where `missing` is the number of characters that no font has.
export function addMarks(module, bytes, marks, { password = '', font = null, draw = false } = {}) {
  const failed = () => new Error(
    module.UTF8ToString(module._nanopdf_get_last_error()) || 'Could not add the marks');
  const text = (s, use) => {
    const ptr = module.stringToNewUTF8(s);
    try { return use(ptr); } finally { module._free(ptr); }
  };
  const optional = (data, use) => (data ? withWasmBytes(module, data, use) : use(0, 0));
  module._nanopdf_marks_clear();
  try {
    for (const a of marks) {
      const kind = MARK_KINDS[a.markupKind || a.type];
      if (kind === undefined) throw new Error(`Cannot save a mark of type ${a.type}`);
      let points;
      if (a.type === 'highlight' || a.markupKind) {
        const { x, y, w, h } = a.quad || a;
        points = [x, y + h, x + w, y + h, x, y, x + w, y];
      } else if (a.type === 'line' || a.type === 'arrow') {
        points = [a.x1, a.y1, a.x2, a.y2];
      } else if (a.type === 'ink') {
        points = a.points.flatMap((p) => [p.x, p.y]);
        if (points.length === 2) points.push(points[0] + 0.01, points[1]); // a dot
      } else if (a.type === 'text') {
        // The text starts 2 points inside of its box, and must not be cut off if it is
        // broken into lines a little differently.
        const size = a.fontSize || 14;
        points = [a.x - 2, a.y - size * 1.2, a.x + a.w + 4, a.y + a.h + 2];
      } else {
        points = [a.x, a.y, a.x + a.w, a.y + a.h];
      }
      const c = a.color || { r: 1, g: 1, b: 0 };
      const style = [c.r, c.g, c.b, a.alpha ?? (a.type === 'highlight' ? 0.4 : 1),
        a.lineWidth || 2, ...(MARK_DASHES[a.dash] || [0, 0]), a.filled ? 1 : 0, a.fontSize || 14];
      const doubles = (list, use) =>
        withWasmBytes(module, new Uint8Array(new Float64Array(list).buffer), use);
      const ok = doubles(points, (at) => doubles(style, (styleAt) => text(a.text || '', (textAt) =>
        optional(a.pixels?.data, (pixelsAt) => module._nanopdf_marks_add(kind, a.page, at,
          points.length / 2, styleAt, textAt, pixelsAt, a.pixels?.width || 0,
          a.pixels?.height || 0, a.destPage || 0)))));
      if (ok !== 1) throw failed();
    }
    const result = text(password, (passwordAt) => optional(font, (fontAt, fontSize) =>
      withWasmBytes(module, bytes, (ptr, size) =>
        module._nanopdf_marks_write(ptr, size, passwordAt, fontAt, fontSize, draw ? 1 : 0),
      { label: 'PDF data' })));
    if (!result) throw failed();
    const ptr = module._nanopdf_export_get_buffer();
    const out = module.HEAPU8.slice(ptr, ptr + module._nanopdf_export_get_size());
    module._nanopdf_export_clear_buffer();
    return { bytes: out, missing: result - 1 };
  } finally {
    module._nanopdf_marks_clear();
  }
}

export function resolvePdfDeepLink(search, hash) {
  const params = new URLSearchParams(search || '');
  const hashText = (hash || '').replace(/^#/, '');
  const hashParams = new URLSearchParams(hashText);
  return params.get('pdf') || hashParams.get('pdf') || hashParams.get('url') || '';
}

export function normalizePdfUrl(value, baseUrl) {
  const input = String(value ?? '').trim();
  if (!input) throw new Error('Enter a PDF URL');
  let parsed;
  try {
    parsed = new URL(input, baseUrl);
  } catch {
    throw new Error('Invalid URL');
  }
  if (parsed.protocol !== 'http:' && parsed.protocol !== 'https:') {
    throw new Error('Only HTTP and HTTPS URLs are supported');
  }
  return parsed.href;
}

export function fileNameFromPdfUrl(value, baseUrl) {
  try {
    const path = new URL(value, baseUrl).pathname;
    const last = decodeURIComponent(path.split('/').pop() || '');
    if (last) return last.toLowerCase().endsWith('.pdf') ? last : `${last}.pdf`;
  } catch { /* use the fallback below */ }
  return 'document.pdf';
}

export function looksLikePdf(data) {
  const bytes = data instanceof Uint8Array ? data : new Uint8Array(data || 0);
  const limit = Math.min(bytes.length - 4, 1024);
  for (let i = 0; i < limit; i++) {
    if (bytes[i] === 0x25 && bytes[i + 1] === 0x50 && bytes[i + 2] === 0x44
        && bytes[i + 3] === 0x46 && bytes[i + 4] === 0x2d) return true;
  }
  return false;
}

export function shouldRenderPageStatus(now, holdUntil) {
  const current = Number.isFinite(now) ? now : 0;
  const hold = Number.isFinite(holdUntil) ? holdUntil : 0;
  return current >= hold;
}

// Emscripten's UTF8ToString(0) is undefined behavior; treat a null/falsy ptr
// as the empty string. Centralized here so all WASM string reads are safe.
export function readWasmString(Module, ptr) {
  return ptr ? Module.UTF8ToString(ptr) : '';
}

function wasmBytes(data) {
  if (data instanceof Uint8Array) return data;
  if (data instanceof ArrayBuffer) return new Uint8Array(data);
  if (ArrayBuffer.isView(data)) {
    return new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
  }
  throw new TypeError('WASM input must be an ArrayBuffer or typed array');
}

// Copy bytes into a temporary WASM allocation, run a synchronous native call,
// and release the allocation exactly once.  Keeping the callback synchronous is
// important: the pointer is invalid as soon as this function returns.
export function withWasmBytes(Module, data, callback, options = {}) {
  if (!Module || typeof callback !== 'function') {
    throw new TypeError('A WASM module and callback are required');
  }
  const bytes = wasmBytes(data);
  if (bytes.byteLength === 0) throw new Error('Cannot upload an empty WASM buffer');
  const malloc = options.malloc || Module._nanopdf_malloc || Module._malloc;
  const free = options.free || Module._nanopdf_free || Module._free;
  const label = options.label || 'data';
  const transferOwnership = options.transferOwnership === true;
  if (typeof malloc !== 'function' || typeof free !== 'function') {
    throw new Error(`WASM allocator is unavailable for ${label}`);
  }

  let ptr = 0;
  let shouldFree = false;
  try {
    ptr = malloc(bytes.byteLength);
    shouldFree = Number.isSafeInteger(ptr) && ptr > 0;
    if (!shouldFree) throw new Error(`Out of WASM memory while allocating ${label}`);
    const heap = Module.HEAPU8;
    const heapLength = heap && Number.isFinite(heap.byteLength)
      ? heap.byteLength
      : heap && heap.buffer && Number.isFinite(heap.buffer.byteLength)
        ? heap.buffer.byteLength : 0;
    const end = ptr + bytes.byteLength;
    if (!Number.isSafeInteger(end) || end > heapLength || typeof heap.set !== 'function') {
      throw new Error(`Invalid WASM allocation for ${label}`);
    }
    heap.set(bytes, ptr);
    // Owned native entry points consume the allocation on every return path.
    // Relinquish it immediately before entering native code so the finally
    // block cannot double-free the document buffer.
    if (transferOwnership) shouldFree = false;
    const result = callback(ptr, bytes.byteLength);
    if (result && typeof result.then === 'function') {
      throw new Error(`WASM callback for ${label} must be synchronous`);
    }
    return result;
  } finally {
    if (shouldFree) free(ptr);
  }
}

export function createLatestRequestGate() {
  let current = 0;
  return {
    begin() { current += 1; return current; },
    isCurrent(id) { return id === current; },
    invalidate() { current += 1; return current; },
    current() { return current; },
  };
}

// Read a render page into a fresh ImageData. Centralizes the
// "render -> copy HEAPU8 -> ImageData" sequence used by viewer render paths.
// Returns { ok, imageData, w, h, error }. On failure imageData is null and
// error carries the C-side message (or thrown message).
// `budgetMs` (optional, >0): bound the render's wall-clock; if it runs longer
// it is interrupted and the result has { interrupted: true } so the caller can
// keep its current bitmap and re-render later without a budget. Requires the
// _nanopdf_render_page_budget export (falls back to a normal render otherwise).
export function renderPageIntoImageData(Module, pageIdx, width, height, dpi, budgetMs = 0) {
  const now = typeof performance !== 'undefined' && typeof performance.now === 'function'
    ? () => performance.now()
    : () => Date.now();
  const totalStart = now();
  let renderMs = 0;
  let copyMs = 0;
  let ok = 0;
  try {
    const renderStart = now();
    if (budgetMs > 0 && Module._nanopdf_render_page_budget) {
      ok = Module._nanopdf_render_page_budget(pageIdx, width, height, dpi, budgetMs);
    } else {
      ok = Module._nanopdf_render_page(pageIdx, width, height, dpi);
    }
    renderMs = now() - renderStart;
  } catch (e) {
    if (Module._nanopdf_release_render_buffer) Module._nanopdf_release_render_buffer();
    return { ok: false, imageData: null, w: 0, h: 0, error: e?.message || String(e), renderMs, copyMs, totalMs: now() - totalStart };
  }
  if (ok === 2) {
    // Budget exceeded — not an error; caller keeps its current bitmap.
    if (Module._nanopdf_release_render_buffer) Module._nanopdf_release_render_buffer();
    return { ok: false, interrupted: true, imageData: null, w: 0, h: 0, error: '', renderMs, copyMs, totalMs: now() - totalStart };
  }
  if (ok !== 1) {
    const error = Module._nanopdf_get_last_error
      ? readWasmString(Module, Module._nanopdf_get_last_error())
      : '';
    if (Module._nanopdf_release_render_buffer) Module._nanopdf_release_render_buffer();
    return { ok: false, imageData: null, w: 0, h: 0, error, renderMs, copyMs, totalMs: now() - totalStart };
  }
  let w = 0;
  let h = 0;
  try {
    const ptr = Module._nanopdf_get_render_buffer();
    const size = Module._nanopdf_get_render_buffer_size();
    w = Module._nanopdf_get_render_width();
    h = Module._nanopdf_get_render_height();
    const error = validateRenderBuffer(Module, ptr, size, w, h);
    if (error) {
      return { ok: false, imageData: null, w, h, error, renderMs, copyMs, totalMs: now() - totalStart };
    }
    // Detach from the WASM heap so subsequent renders cannot clobber us.
    const copyStart = now();
    const data = new Uint8ClampedArray(size);
    data.set(new Uint8ClampedArray(Module.HEAPU8.buffer, ptr, size));
    const imageData = typeof ImageData === 'function'
      ? new ImageData(data, w, h)
      : { data, width: w, height: h, w, h };
    copyMs = now() - copyStart;
    return { ok: true, imageData, w, h, error: '', renderMs, copyMs, totalMs: now() - totalStart };
  } catch (e) {
    return { ok: false, imageData: null, w, h, error: e?.message || String(e), renderMs, copyMs, totalMs: now() - totalStart };
  } finally {
    if (Module._nanopdf_release_render_buffer) Module._nanopdf_release_render_buffer();
  }
}

// Render directly into a canvas without first detaching a full copy of the
// WASM pixel buffer. The caller must not retain the returned pixel data; it is
// released immediately after putImageData().
const canvas2DContexts = new WeakMap();

function fastCanvas2DContext(canvas) {
  let context = canvas2DContexts.get(canvas);
  if (!context) {
    // Opaque output lets browsers skip alpha compositing. `desynchronized` is
    // a hint only; browsers that do not implement it safely ignore it.
    context = canvas.getContext('2d', { alpha: false, desynchronized: true });
    if (context) canvas2DContexts.set(canvas, context);
  }
  return context;
}

function validateRenderBuffer(Module, ptr, size, width, height) {
  if (!Number.isSafeInteger(ptr) || ptr <= 0 ||
      !Number.isSafeInteger(size) || size <= 0) return 'empty render buffer';
  if (!Number.isSafeInteger(width) || width <= 0 ||
      !Number.isSafeInteger(height) || height <= 0) return 'invalid render dimensions';
  const expected = width * height * 4;
  if (!Number.isSafeInteger(expected) || size !== expected) return 'invalid render buffer size';
  const heapLength = Module.HEAPU8 && Number.isFinite(Module.HEAPU8.byteLength)
    ? Module.HEAPU8.byteLength
    : Module.HEAPU8 && Module.HEAPU8.buffer && Number.isFinite(Module.HEAPU8.buffer.byteLength)
      ? Module.HEAPU8.buffer.byteLength : 0;
  const end = ptr + size;
  if (!Number.isSafeInteger(end) || end > heapLength) return 'render buffer is outside WASM memory';
  return '';
}

export function renderPageIntoCanvas(Module, pageIdx, width, height, dpi, canvas, budgetMs = 0) {
  const now = typeof performance !== 'undefined' && typeof performance.now === 'function'
    ? () => performance.now()
    : () => Date.now();
  const totalStart = now();
  let renderMs = 0;
  let paintMs = 0;
  let ok = 0;
  try {
    const renderStart = now();
    if (budgetMs > 0 && Module._nanopdf_render_page_budget) {
      ok = Module._nanopdf_render_page_budget(pageIdx, width, height, dpi, budgetMs);
    } else {
      ok = Module._nanopdf_render_page(pageIdx, width, height, dpi);
    }
    renderMs = now() - renderStart;
  } catch (e) {
    if (Module._nanopdf_release_render_buffer) Module._nanopdf_release_render_buffer();
    return { ok: false, w: 0, h: 0, error: e?.message || String(e), renderMs, paintMs, totalMs: now() - totalStart };
  }
  if (ok === 2) {
    if (Module._nanopdf_release_render_buffer) Module._nanopdf_release_render_buffer();
    return { ok: false, interrupted: true, w: 0, h: 0, error: '', renderMs, paintMs, totalMs: now() - totalStart };
  }
  if (ok !== 1) {
    const error = Module._nanopdf_get_last_error
      ? readWasmString(Module, Module._nanopdf_get_last_error())
      : '';
    if (Module._nanopdf_release_render_buffer) Module._nanopdf_release_render_buffer();
    return { ok: false, w: 0, h: 0, error, renderMs, paintMs, totalMs: now() - totalStart };
  }
  let w = 0;
  let h = 0;
  try {
    const ptr = Module._nanopdf_get_render_buffer();
    const size = Module._nanopdf_get_render_buffer_size();
    w = Module._nanopdf_get_render_width();
    h = Module._nanopdf_get_render_height();
    const error = validateRenderBuffer(Module, ptr, size, w, h);
    if (error) return { ok: false, w, h, error, renderMs, paintMs, totalMs: now() - totalStart };
    const paintStart = now();
    // Assigning width/height resets the entire 2D context and backing store.
    // Keep it intact when a same-size page is repainted.
    if (canvas.width !== w) canvas.width = w;
    if (canvas.height !== h) canvas.height = h;
    const pixels = new Uint8ClampedArray(Module.HEAPU8.buffer, ptr, size);
    const imageData = typeof ImageData === 'function'
      ? new ImageData(pixels, w, h)
      : { data: pixels, width: w, height: h, w, h };
    const context = fastCanvas2DContext(canvas);
    if (!context) throw new Error('2D canvas context is unavailable');
    context.putImageData(imageData, 0, 0);
    paintMs = now() - paintStart;
  } catch (e) {
    return { ok: false, w, h, error: e?.message || String(e), renderMs, paintMs, totalMs: now() - totalStart };
  } finally {
    if (Module._nanopdf_release_render_buffer) {
      Module._nanopdf_release_render_buffer();
    }
  }

  return { ok: true, w, h, error: '', renderMs, paintMs, totalMs: now() - totalStart };
}

// Validate a WASM operation's ok flag and throw with the C-side error
// message. Use before reading any *_get_buffer / *_get_size pair, since those
// output pointers are documented as valid only on success.
export function assertOkOrThrow(ok, opName, Module) {
  if (ok === 1 || ok === true) return;
  const detail = Module && Module._nanopdf_get_last_error
    ? Module.UTF8ToString(Module._nanopdf_get_last_error())
    : '';
  throw new Error(detail ? `${opName}: ${detail}` : `${opName} failed`);
}

// Escape a literal string for use inside a RegExp constructor.
export function escapeRegExp(s) {
  return String(s ?? '').replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
}

// Wrap occurrences of `term` (case-insensitive) in a string with <mark> tags.
// The input is HTML-escaped first so the output is safe to drop into innerHTML.
export function highlightContext(context, term) {
  const safe = escapeHtml(context || '');
  if (!term) return safe;
  const re = new RegExp(escapeRegExp(escapeHtml(term)), 'gi');
  return safe.replace(re, (m) => `<mark>${m}</mark>`);
}

// Human-friendly "X min ago" formatter for the auto-recovery banner. Inputs
// outside the expected range fall through to the closest unit.
export function formatRecoveryAge(ms) {
  if (!Number.isFinite(ms) || ms < 0) return '';
  if (ms < 60_000) return 'just now';
  if (ms < 3_600_000) return `${Math.round(ms / 60_000)} min ago`;
  if (ms < 86_400_000) return `${Math.round(ms / 3_600_000)} h ago`;
  return `${Math.round(ms / 86_400_000)} d ago`;
}

// Returns true if any item in the outline branch (this item or any
// descendant) has a title containing `q` (case-insensitive). Used to keep
// ancestor entries visible when a descendant matches a filter.
export function outlineBranchMatches(items, q) {
  if (!Array.isArray(items) || !q) return true;
  const needle = String(q).toLowerCase();
  for (const it of items) {
    if (it && it.title && String(it.title).toLowerCase().includes(needle)) return true;
    if (it && Array.isArray(it.children) && it.children.length &&
        outlineBranchMatches(it.children, needle)) return true;
  }
  return false;
}

// Short, human-readable label for an annotation, used by the Marks list
// and elsewhere. Truncates long text annotation bodies to ~40 chars.
export function annotLabel(a) {
  if (!a || typeof a !== 'object') return '';
  switch (a.type) {
    case 'highlight': return 'Highlight';
    case 'text': {
      const t = a.text && a.text.trim();
      return t ? `\u201c${t.slice(0, 40)}${t.length > 40 ? '\u2026' : ''}\u201d` : 'Text';
    }
    case 'rect':      return 'Rectangle';
    case 'oval':      return 'Oval';
    case 'line':      return 'Line';
    case 'arrow':     return 'Arrow';
    case 'ink':       return 'Drawing';
    case 'redact':    return 'Redaction';
    case 'link':      return Number.isInteger(a.destPage) ? `Link \u2192 p.${a.destPage + 1}` : 'Link';
    case 'image':     return 'Image';
    default:          return a.type || 'Annotation';
  }
}

// Convert an annotation's `dash` value to the SVG `stroke-dasharray` string.
// Returns null for solid/no-dash so the attribute is omitted.
export function dashToStrokeDasharray(dash) {
  switch (dash) {
    case 'dashed': return '6 3';
    case 'dotted': return '2 4';
    case 'solid':  // fallthrough
    case null:
    case undefined: return null;
    default: return null;
  }
}

// Clamp a value into [lo, hi]. Returns lo for non-finite input.
export function clamp(value, lo, hi) {
  const n = Number(value);
  if (!Number.isFinite(n)) return lo;
  if (n < lo) return lo;
  if (n > hi) return hi;
  return n;
}

// Convert a PDF text quad (bottom-left origin) to SVG screen coordinates.
// Older WASM builds may only provide an axis-aligned rectangle, so retain a
// rectangle fallback while preferring the four transformed glyph points.
export function pdfQuadToScreenPoints(quad, pageHeight, scale) {
  if (!quad || !Number.isFinite(pageHeight) || !Number.isFinite(scale) || scale <= 0) {
    return [];
  }
  const source = Array.isArray(quad.points) && quad.points.length === 4
    ? quad.points
    : [
        { x: quad.x, y: quad.y },
        { x: quad.x + quad.width, y: quad.y },
        { x: quad.x + quad.width, y: quad.y + quad.height },
        { x: quad.x, y: quad.y + quad.height },
      ];
  if (source.some((p) => !p || !Number.isFinite(p.x) || !Number.isFinite(p.y))) {
    return [];
  }
  return source.map((p) => ({
    x: p.x * scale,
    y: (pageHeight - p.y) * scale,
  }));
}
export function createByteBoundedLruCache(maxBytes, sizeOf = (value) =>
  value?.data?.byteLength || 0) {
  const byteLimit = Math.max(0, Number(maxBytes) || 0);
  const entries = new Map();
  let bytes = 0;
  return {
    get(key) {
      const value = entries.get(key);
      if (value === undefined) return undefined;
      entries.delete(key);
      entries.set(key, value);
      return value;
    },
    set(key, value) {
      const previous = entries.get(key);
      if (previous !== undefined) {
        bytes -= Math.max(0, Number(sizeOf(previous)) || 0);
        entries.delete(key);
      }
      entries.set(key, value);
      bytes += Math.max(0, Number(sizeOf(value)) || 0);
      // Preserve one oversize item: callers can still display the most recent
      // result, but the next insertion will evict it.
      while (bytes > byteLimit && entries.size > 1) {
        const oldestKey = entries.keys().next().value;
        const oldest = entries.get(oldestKey);
        entries.delete(oldestKey);
        bytes -= Math.max(0, Number(sizeOf(oldest)) || 0);
      }
      return value;
    },
    clear() {
      entries.clear();
      bytes = 0;
    },
    get size() { return entries.size; },
    get bytes() { return bytes; },
  };
}

// Whether a PDF may be encrypted: the reference to the encryption dictionary is
// never compressed or encrypted itself.
export function mentionsEncryption(bytes) {
  const mark = [0x2f, 0x45, 0x6e, 0x63, 0x72, 0x79, 0x70, 0x74]; // "/Encrypt"
  for (let i = bytes.indexOf(0x2f); i >= 0; i = bytes.indexOf(0x2f, i + 1)) {
    if (mark.every((c, k) => bytes[i + k] === c)) return true;
  }
  return false;
}

// Try a password on a PDF with the full module. `status` is 1: unlocked, with the
// plain PDF in `bytes`; 2: it opens as it is; -1: wrong password; 0: failed.
export function unlockPdf(module, bytes, password) {
  const passwordPtr = module.stringToNewUTF8(password);
  let status;
  try {
    status = withWasmBytes(module, bytes,
      (ptr, size) => module._nanopdf_unlock_pdf(ptr, size, passwordPtr),
      { malloc: module._nanopdf_malloc, free: module._nanopdf_free, label: 'PDF data' });
  } finally {
    module._free(passwordPtr);
  }
  if (status !== 1) return { status, bytes: null };
  const ptr = module._nanopdf_export_get_buffer();
  const size = module._nanopdf_export_get_size();
  return { status, bytes: module.HEAPU8.slice(ptr, ptr + size) };
}

// Encrypt a PDF as the original is, with the same passwords. One that is encrypted
// already comes back as it is. Throws on failure.
export function lockLikeOriginal(module, bytes, original, password) {
  const alloc = { malloc: module._nanopdf_malloc, free: module._nanopdf_free, label: 'PDF data' };
  const passwordPtr = module.stringToNewUTF8(password);
  let status;
  try {
    status = withWasmBytes(module, bytes, (ptr, size) =>
      withWasmBytes(module, original, (originalPtr, originalSize) =>
        module._nanopdf_lock_like(ptr, size, originalPtr, originalSize, passwordPtr), alloc), alloc);
  } finally {
    module._free(passwordPtr);
  }
  if (status === 2) return bytes;
  if (status !== 1) {
    throw new Error(`Not saved, because the password could not be kept: ${
      readWasmString(module, module._nanopdf_get_last_error())}`);
  }
  const ptr = module._nanopdf_export_get_buffer();
  const locked = module.HEAPU8.slice(ptr, ptr + module._nanopdf_export_get_size());
  module._nanopdf_export_clear_buffer?.();
  return locked;
}

// `bytes` encrypted with new passwords (AES-256). Whoever opens it with the user's may print, but
// not copy or change it. Without an owner's password, it is the same.
export function lockWithPassword(module, bytes, user, owner = '') {
  const userPtr = module.stringToNewUTF8(user);
  const ownerPtr = module.stringToNewUTF8(owner);
  try {
    if (withWasmBytes(module, bytes,
      (ptr, size) => module._nanopdf_lock_new(ptr, size, userPtr, ownerPtr), { label: 'PDF data' }) !== 1) {
      throw new Error(`Not saved, because no password could be set: ${
        readWasmString(module, module._nanopdf_get_last_error())}`);
    }
  } finally {
    module._free(userPtr);
    module._free(ownerPtr);
  }
  const ptr = module._nanopdf_export_get_buffer();
  const locked = module.HEAPU8.slice(ptr, ptr + module._nanopdf_export_get_size());
  module._nanopdf_export_clear_buffer();
  return locked;
}

// The layers to offer, in the author's order. Entries not meant for users are out.
export function readLayers(module) {
  if (!module || !module._nanopdf_get_layer_count) return [];
  const layers = [];
  const count = module._nanopdf_get_layer_count();
  for (let index = 0; index < count; index++) {
    const state = module._nanopdf_get_layer_state(index);
    if (state < 0 || (state & 8)) continue;
    layers.push({
      index,
      name: readWasmString(module, module._nanopdf_get_layer_name(index)) || `Layer ${index + 1}`,
      depth: state >> 4,
      visible: (state & 1) !== 0,
      heading: (state & 2) !== 0,
      locked: (state & 4) !== 0,
    });
  }
  return layers;
}

// What nanopdf_validate_signature() found, as short statements.
export function describeSignature(result) {
  const what = result.isTimestamp ? 'Timestamp' : 'Signature';
  const parts = [];
  if (result.status === 'valid') {
    parts.push(`${what} valid: the signed content is unchanged`);
    parts.push(`Signed with the key of the certificate for: ${result.signerName || 'no name'}`);
    parts.push('Whether that certificate is genuine: see "Check trust"');
  } else {
    parts.push(result.status === 'invalid' ? `${what} NOT valid` : `${what} could not be checked`);
    if (result.reason) parts.push(result.reason);
    if (result.signerName) parts.push(`Name in the certificate, not confirmed: ${result.signerName}`);
  }
  if (result.coversWholeFile === false) parts.push('The file was added to after signing');
  if (result.weak) parts.push('Uses SHA-1, which is no longer secure');
  if (result.signingTime) {
    parts.push(result.isTimestamp ? `Time: ${result.signingTime}`
      : `Time according to the signer: ${result.signingTime}`);
  }
  if (result.timestampValid !== undefined) {
    parts.push(result.timestampValid
      ? `Timestamp: ${result.timestampTime} by ${result.timestampAuthority || 'no name'}`
      : 'Its timestamp is not valid or could not be checked');
  }
  const methods = [result.keyAlgorithm, result.digestAlgorithm].filter(Boolean);
  if (methods.length) parts.push(methods.join(', '));
  return parts;
}

// What was changed after signature `index`, see nanopdf_signature_changes(). `password` opens
// the original of an unlocked document.
export function signatureChanges(Module, index, password) {
  if (!Module._nanopdf_signature_changes) return null;
  const ptr = Module.stringToNewUTF8(password || '');
  try {
    return JSON.parse(readWasmString(Module, Module._nanopdf_signature_changes(index, ptr)));
  } finally {
    Module._free(ptr);
  }
}

const CHANGE_NAMES = {
  content: 'pages or other content',
  locked: 'form fields that this signature locks',
  comments: 'comments or drawings',
  signatures: 'signatures',
  fields: 'form values',
  metadata: 'document properties',
  validation: 'data for checking signatures',
};

// The same as short statements; `bad` if changes were made that are not allowed, or that
// change what was signed.
export function describeChanges(changes) {
  if (!changes) return { lines: [], bad: false };
  if (!changes.checked) return { lines: ['What was changed after signing could not be checked'], bad: false };
  const lines = [];
  const names = Object.keys(CHANGE_NAMES).filter((k) => changes.changes.includes(k))
    .map((k) => CHANGE_NAMES[k]);
  if (changes.certification) {
    lines.push(`${changes.certifies ? 'Certifies the document' : 'The document was certified'}: ${
      getMdpPermissionLabel(changes.certification).toLowerCase()}`);
  }
  if (names.length) {
    lines.push(`Changed after signing: ${names.join(', ')}${
      changes.allowed ? '' : ' - NOT ALLOWED'}`);
  }
  return { lines, bad: !changes.allowed || changes.changes.includes('content') };
}

// What nanopdf_verify_trust() found, as short statements.
export function describeTrust(result) {
  const parts = [];
  if (result.trusted) {
    parts.push(`Trusted through: ${result.rootCN || 'no name'}`);
  } else {
    parts.push('NOT trusted');
    if (result.error) parts.push(result.error);
  }
  parts.push(result.timeProven
    ? `Certificates judged on the day of signing or of a timestamp, ${result.judgedAt}`
    : 'Certificates judged as of today: no trusted timestamp shows when it was signed');
  if (result.timestampError) parts.push(`Timestamp not used: ${result.timestampError}`);
  if (result.revocation === 'none') {
    parts.push('Not revoked at that time, according to the data in the file');
    if (result.revocationNote) parts.push(`Note: ${result.revocationNote}`);
  } else if (result.trusted) {
    parts.push(`Not known whether a certificate was revoked: ${result.revocationNote}`);
  }
  return parts;
}

// Says which pages (from 0) search could not read, '' if it read them all.
export function describeUnreadablePages(pages) {
  if (!pages || !pages.length) return '';
  const shown = pages.slice(0, 5).map((p) => p + 1).join(', ');
  const more = pages.length > 5 ? ` and ${pages.length - 5} more` : '';
  return `Can't search the text on page${pages.length > 1 ? 's' : ''} ${shown}${more}: ` +
    'the PDF doesn\'t say which characters it shows';
}

// What to add to the message that a PDF was made from pages of others, from the report of
// nanopdf_merge_get_report(): what the new file does without. Empty if nothing is missing.
export function describeLeftOut(report) {
  const missing = [
    report.signatures && 'signatures',
    report.structure && 'tags for screen readers',
    report.attachments && 'attached files',
    report.scripts && 'document scripts',
    report.xfa && 'the XFA form',
    report.droppedLinks > 0 && `${report.droppedLinks} link(s) to pages that are not in it`,
    report.unreadable > 0 && `${report.unreadable} damaged part(s)`,
  ].filter(Boolean);
  return (missing.length ? `. Not included: ${missing.join(', ')}` : '') +
    (report.renamedFields > 0
      ? `. ${report.renamedFields} form field(s) got a new name, as theirs was taken` : '');
}

// Where to scroll to show the top or bottom of a page, or a rectangle on it. All sizes are
// in CSS pixels, pageTop and pageLeft from the start of the scrolled content.
export function pageScrollTarget({
  mode, rect, pageTop, pageLeft, pageHeight, scrollTop, scrollLeft, viewWidth, viewHeight,
  maxTop, maxLeft,
}) {
  const margin = 12;
  const clamp = (value, max) => Math.max(0, Math.min(Math.round(value), max));
  let top = pageTop - margin;
  let left = scrollLeft;
  if (mode === 'bottom') top = Math.max(top, pageTop + pageHeight + margin - viewHeight);
  if (mode === 'rect' && rect) {
    // Leave the view alone if the rectangle is in it already.
    const y = pageTop + rect.y;
    const x = pageLeft + rect.x;
    const seen = y >= scrollTop + margin && y + rect.height <= scrollTop + viewHeight - margin;
    top = seen ? scrollTop : y + rect.height / 2 - viewHeight / 3;
    if (x < scrollLeft + margin || x + rect.width > scrollLeft + viewWidth - margin) {
      left = Math.min(x - margin, x + rect.width / 2 - viewWidth / 2);
    }
  }
  return { top: clamp(top, maxTop), left: clamp(left, maxLeft) };
}
