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

/**
 * Sign the loaded document. `rect` is { x, y, width, height } on `page` in points, or left out
 * for an invisible signature; `pdfPassword` opens the original of an unlocked document.
 * Returns { pdf, request }: the signed PDF, and with `timestamp` the request for a timestamp
 * service. Pass its answer to addSignatureTimestamp.
 */
export function signPdf(Module, {
  p12, password, pdfPassword, reason, location, page = 0, rect = null, timestamp = false,
}) {
  const [lo, hi] = globalThis.crypto.getRandomValues(new Uint32Array(2));
  const { x, y, width, height } = rect || { x: 0, y: 0, width: 0, height: 0 };
  const ok = withWasmBytes(Module, p12, (ptr, size) => {
    try {
      return withStrings(Module, [password, pdfPassword, reason, location], (...strings) =>
        Module._nanopdf_sign_pdf(ptr, size, ...strings, page, x, y, width, height,
          timestamp ? 1 : 0, lo || 1, hi));
    } finally {
      Module.HEAPU8.fill(0, ptr, ptr + size);
    }
  }, { label: 'certificate file' });
  if (!ok) throw new Error(lastError(Module));
  return {
    pdf: output(Module),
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
