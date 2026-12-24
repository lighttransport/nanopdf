// Signing the viewed PDF with a certificate file (.p12, .pfx).

import { readWasmString, withWasmBytes } from './viewer-utils.js';

function withStrings(Module, values, callback) {
  const pointers = [];
  try {
    for (const value of values) {
      const ptr = Module.stringToNewUTF8(value || '');
      if (!ptr) throw new Error('Out of memory');
      pointers.push(ptr);
    }
    return callback(...pointers);
  } finally {
    values.forEach((value, i) => {
      if (!pointers[i]) return;
      // Some of them are passwords.
      Module.HEAPU8.fill(0, pointers[i],
        pointers[i] + new TextEncoder().encode(value || '').length);
      Module._free(pointers[i]);
    });
  }
}

const copyOut = (Module, ptr, size) =>
  new Uint8Array(Module.HEAPU8.buffer, ptr, size).slice();
const lastError = (Module) => readWasmString(Module, Module._nanopdf_get_last_error());
const output = (Module) => copyOut(Module, Module._nanopdf_sign_get_buffer(),
  Module._nanopdf_sign_get_size());

// Run callback(ptr, size, ...strings) with the certificate file, and wipe it afterwards.
const withCertificate = (Module, p12, strings, callback) =>
  withWasmBytes(Module, p12, (ptr, size) => {
    try {
      return withStrings(Module, strings, (...pointers) => callback(ptr, size, ...pointers));
    } finally {
      Module.HEAPU8.fill(0, ptr, ptr + size);
    }
  }, { label: 'certificate file' });

/** Whether text has characters that the standard PDF fonts do not show. */
export const textNeedsFont = (text) => /[^\x20-\x7e\xa0-\xff]/.test(text || '');

/**
 * Whether the visible signature needs a font: without one it can only show Latin-1 characters.
 * Throws if the certificate file cannot be used.
 */
export function signatureNeedsFont(Module, { p12, password, reason, location }) {
  const name = withCertificate(Module, p12, [password], (ptr, size, pass) =>
    Module._nanopdf_sign_signer_name(ptr, size, pass));
  if (!name) throw new Error(lastError(Module));
  return [readWasmString(Module, name), reason, location]
    .some(textNeedsFont);
}

/**
 * Sign the loaded document. `rect` is { x, y, width, height } on `page` in points, or left out
 * for an invisible signature; `pdfPassword` opens the original of an unlocked document.
 * `font` is a font file for the visible text, see signatureNeedsFont.
 * `certify` limits later changes: 1 none, 2 forms and signatures, 3 comments as well; only the
 * first signature can do that.
 * Returns { pdf, request, missing }: the signed PDF, how many characters the font does not
 * have, and with `timestamp` the request for a timestamp
 * service. Pass its answer to addSignatureTimestamp.
 */
export function signPdf(Module, {
  p12, password, pdfPassword, reason, location, page = 0, rect = null, timestamp = false,
  font = null, certify = 0,
}) {
  const [lo, hi] = globalThis.crypto.getRandomValues(new Uint32Array(2));
  const { x, y, width, height } = rect || { x: 0, y: 0, width: 0, height: 0 };
  const sign = (fontPtr, fontSize) =>
    withCertificate(Module, p12, [password, pdfPassword, reason, location], (...args) =>
      Module._nanopdf_sign_pdf(...args, page, x, y, width, height,
        timestamp ? 1 : 0, lo || 1, hi, fontPtr, fontSize, certify));
  const ok = font ? withWasmBytes(Module, font, sign, { label: 'font' }) : sign(0, 0);
  if (!ok) throw new Error(lastError(Module));
  return {
    pdf: output(Module),
    missing: Module._nanopdf_sign_missing_glyphs(),
    request: timestamp ? copyOut(Module, Module._nanopdf_sign_tsreq_buffer(),
      Module._nanopdf_sign_tsreq_size()) : null,
  };
}

/** The PDF from signPdf with the timestamp in the service's answer. */
export function addSignatureTimestamp(Module, answer) {
  if (!answer.length || !withWasmBytes(Module, answer,
    (ptr, size) => Module._nanopdf_sign_finalize(ptr, size), { label: 'timestamp' })) {
    throw new Error(answer.length ? lastError(Module) : 'the answer is empty');
  }
  return output(Module);
}
