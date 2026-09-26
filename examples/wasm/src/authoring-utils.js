// Convert a human page list to zero-based indices. An empty list means all
// pages; a missing maximum lets the PDF importer validate external sources.
export function parsePageSelection(text, maxPages = null) {
  const value = String(text ?? '').trim();
  if (!value || value.toLowerCase() === 'all') return null;
  const pages = [];
  for (const part of value.split(',')) {
    const match = /^\s*(\d+)(?:\s*-\s*(\d+))?\s*$/.exec(part);
    if (!match) throw new Error(`Invalid page range: ${part.trim() || '(empty)'}`);
    const first = Number(match[1]);
    const last = match[2] ? Number(match[2]) : first;
    if (!Number.isSafeInteger(first) || !Number.isSafeInteger(last) ||
        first < 1 || last < first || last - first > 100000 ||
        (maxPages !== null && last > maxPages)) {
      throw new Error(`Page range out of bounds: ${part.trim()}`);
    }
    for (let page = first; page <= last; page++) pages.push(page - 1);
  }
  return pages;
}

export function targetMiBToBytes(value) {
  if (String(value ?? '').trim() === '') return 0;
  const mib = Number(value);
  if (!Number.isFinite(mib) || mib <= 0) throw new Error('Enter a positive target size');
  const bytes = Math.round(mib * 1048576);
  if (!Number.isSafeInteger(bytes) || bytes < 1 || bytes > 0xffffffff) {
    throw new Error('Target size is out of range');
  }
  return bytes;
}
