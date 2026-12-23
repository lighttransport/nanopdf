// Keeping signatures checkable after their certificates have expired: collect revocation
// data, store it in the PDF and add a timestamp for the whole document. The timestamp alone
// shows when a PDF without signatures existed. Browsers block many
// of the services involved, so everything can also be done with files.

import { readWasmString, withWasmBytes } from './viewer-utils.js';

const MAX_ANSWER = 32 * 1024 * 1024;
const KINDS = {
  certificate: 'Certificate of an issuer', crl: 'Revocation list', ocsp: 'Revocation status (OCSP)',
};

const fromHex = (hex) => Uint8Array.from(hex.match(/../g) || [], (b) => parseInt(b, 16));
const toBase64 = (bytes) => btoa(String.fromCharCode(...bytes));

/** What is still to be downloaded: [{ kind, url, body }]. */
export function longTermRequests(Module) {
  return JSON.parse(readWasmString(Module, Module._nanopdf_keep_requests()))
    .map((r) => ({ ...r, key: r.kind + r.url + r.body, body: fromHex(r.body) }));
}

/** An address that gives the answer when it is opened (RFC 6960 A.1 for OCSP). */
export function requestLink(request) {
  if (request.kind !== 'ocsp') return request.url;
  return `${request.url.replace(/\/$/, '')}/${encodeURIComponent(toBase64(request.body))}`;
}

/** The parts of a file, which may be in PEM form. */
export function derParts(bytes) {
  if (bytes[0] === 0x30) return [bytes];
  const text = new TextDecoder().decode(bytes);
  const parts = [];
  for (const m of text.matchAll(/-----BEGIN ([A-Z0-9 ]+)-----([\s\S]*?)-----END \1-----/g)) {
    try {
      parts.push(Uint8Array.from(atob(m[2].replace(/\s+/g, '')), (c) => c.charCodeAt(0)));
    } catch { /* not base64 */ }
  }
  return parts;
}

/** Add a downloaded file. Returns whether all of it was usable. */
export function addAnswer(Module, bytes) {
  const parts = derParts(bytes);
  let used = 0;
  for (const part of parts) {
    used += withWasmBytes(Module, part, (ptr, size) => Module._nanopdf_keep_add(ptr, size),
      { label: 'revocation data' }) ? 1 : 0;
  }
  return parts.length > 0 && used === parts.length;
}

/** Download at most MAX_ANSWER bytes, without telling the server where we come from. */
export async function download(url, body, type, signal) {
  const signals = [AbortSignal.timeout(20000), ...(signal ? [signal] : [])];
  const response = await fetch(url, {
    ...(body ? { method: 'POST', body, headers: { 'Content-Type': type } } : {}),
    credentials: 'omit',
    referrerPolicy: 'no-referrer',
    signal: AbortSignal.any(signals),
  });
  if (!response.ok) throw new Error(`the server answered ${response.status}`);
  const chunks = [];
  let size = 0;
  const reader = response.body.getReader();
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    size += value.length;
    if (size > MAX_ANSWER) {
      await reader.cancel();
      throw new Error('the answer is too large');
    }
    chunks.push(value);
  }
  const all = new Uint8Array(size);
  let at = 0;
  for (const chunk of chunks) { all.set(chunk, at); at += chunk.length; }
  return all;
}

/**
 * Download everything that is listed, and what that leads to. `failed` maps the keys of
 * requests that did not work to the reason. Those with their key in `skip` are left out.
 */
export async function downloadAll(Module, failed, onProgress = () => {}, signal = undefined,
  skip = []) {
  const tried = new Set(skip);
  for (;;) {
    const next = longTermRequests(Module).find((r) => !tried.has(r.key));
    if (!next || signal?.aborted) return;
    tried.add(next.key);
    onProgress(next);
    try {
      const bytes = await download(next.url, next.kind === 'ocsp' ? next.body : null,
        'application/ocsp-request', signal);
      if (signal?.aborted) return;
      if (addAnswer(Module, bytes)) failed.set(next.key, 'the answer did not help');
      else failed.set(next.key, 'the answer cannot be used');
    } catch (e) {
      failed.set(next.key, e instanceof TypeError ? 'blocked by the browser or not reachable'
        : e.name === 'TimeoutError' ? 'no answer in time' : e.message);
    }
  }
}

const lastError = (Module) => readWasmString(Module, Module._nanopdf_get_last_error());
const copyOut = (Module, ptr, size) =>
  new Uint8Array(Module.HEAPU8.buffer, ptr, size).slice();
const result = (Module) => copyOut(Module, Module._nanopdf_sign_get_buffer(),
  Module._nanopdf_sign_get_size());

/**
 * The PDF with the data, or null if there was nothing to add. After finishTimestamp, that
 * is the one with the timestamp.
 */
export function saveWithoutTimestamp(Module, password = '') {
  return save(Module, password, 0) === 2 ? null : result(Module);
}

/** Prepare the PDF for a timestamp. Returns the request for the service. */
export function prepareTimestamp(Module, password = '') {
  save(Module, password, 1);
  return copyOut(Module, Module._nanopdf_sign_tsreq_buffer(), Module._nanopdf_sign_tsreq_size());
}

function save(Module, password, timestamp) {
  const [lo, hi] = globalThis.crypto.getRandomValues(new Uint32Array(2));
  const ptr = Module.stringToNewUTF8(password);
  if (!ptr) throw new Error('Out of memory');
  try {
    // Never without a nonce.
    const status = Module._nanopdf_keep_save(ptr, timestamp, lo || 1, hi);
    if (!status) throw new Error(lastError(Module));
    return status;
  } finally {
    Module.HEAPU8.fill(0, ptr, ptr + new TextEncoder().encode(password).length);
    Module._free(ptr);
  }
}

/** The PDF with the timestamp in the service's answer. */
export function finishTimestamp(Module, answer) {
  if (!answer.length || !withWasmBytes(Module, answer,
    (ptr, size) => Module._nanopdf_keep_finish(ptr, size), { label: 'timestamp' })) {
    throw new Error(answer.length ? lastError(Module) : 'The answer is empty');
  }
  return result(Module);
}

/**
 * The same, with the revocation data for the certificates of the timestamp as far as it
 * can be downloaded. Only addresses that came up with the timestamp are contacted.
 */
export async function finishWithData(Module, answer, password, failed, onProgress, signal) {
  const known = longTermRequests(Module).map((r) => r.key);
  const pdf = finishTimestamp(Module, answer);
  try {
    await downloadAll(Module, failed, onProgress, signal, known);
    return saveWithoutTimestamp(Module, password) || pdf;
  } catch (e) {
    console.warn('Data about the timestamp was not stored:', e);
    return pdf; // which is good without it
  }
}

export function webAddress(text) {
  try {
    const url = new URL(text);
    if (url.protocol === 'https:' || url.protocol === 'http:') return url.href;
  } catch { /* below */ }
  throw new Error('Enter the web address of a timestamp service');
}

function makeDialog() {
  const el = document.createElement('div');
  el.id = 'long-term-dialog';
  el.className = 'organize-overlay';
  el.setAttribute('role', 'dialog');
  el.setAttribute('aria-modal', 'true');
  el.setAttribute('aria-label', 'Keep signatures checkable');
  el.innerHTML = `
    <div class="organize-panel">
      <div class="organize-header">
        <div class="organize-title">Keep signatures checkable for years</div>
        <button type="button" data-id="close">Close</button>
      </div>
      <div class="long-term-body">
        <p data-id="intro">Certificates expire, and then nobody can tell any more whether a signature was good.
          This saves a copy of the PDF with the proof inside. The signatures stay as they are.</p>
        <p>Changes that you have not saved yet are not included.</p>
        <p data-id="warning" hidden></p>
        <section data-id="revocation">
          <h3>1. Were the certificates revoked?</h3>
          <p data-id="summary"></p>
          <ul data-id="requests"></ul>
          <div>
            <button type="button" data-id="download">Download</button>
            <button type="button" data-id="load">Load files…</button>
            <input type="file" data-id="files" multiple hidden />
          </div>
        </section>
        <h3 data-id="when">2. When was that?</h3>
        <label><input type="checkbox" data-id="stamp" checked /> Add a timestamp from this service
          (it receives a checksum, not the document). The addresses named in its certificates
          are then asked whether they were revoked:</label>
        <input type="text" data-id="url" value="https://freetsa.org/tsr" aria-label="Timestamp service" />
        <div data-id="manual" hidden>
          <p>To do this without the browser: save the request, send it with the command below,
            and load the answer.</p>
          <code data-id="command"></code>
          <button type="button" data-id="save-request">Save request</button>
          <button type="button" data-id="load-answer">Load answer…</button>
          <input type="file" data-id="answer" hidden />
        </div>
        <div id="long-term-status" role="status"></div>
      </div>
      <div class="organize-footer">
        <button type="button" data-id="by-file">Timestamp with files…</button>
        <button type="button" class="primary" data-id="save">Save PDF</button>
      </div>
    </div>`;
  return el;
}

function saveFile(bytes, name) {
  const url = URL.createObjectURL(new Blob([bytes], { type: 'application/octet-stream' }));
  const a = document.createElement('a');
  a.href = url;
  a.download = name;
  a.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

/** For a PDF without signatures, only the timestamp is left. */
function withoutSignatures(el) {
  const $ = (id) => el.querySelector(`[data-id="${id}"]`);
  const title = 'Prove when this PDF existed';
  el.setAttribute('aria-label', title);
  el.querySelector('.organize-title').textContent = title;
  $('intro').textContent = 'This saves a copy of the PDF with a timestamp. It proves that the '
    + 'PDF existed at that time and shows later changes, but not who wrote it.';
  $('revocation').hidden = true;
  $('revocation').querySelector('h3').textContent = 'Were the certificates of the timestamp revoked?';
  $('when').hidden = true;
  $('stamp').hidden = true;
}

/**
 * `signed` tells whether the PDF has signatures; `save(bytes, name)` receives the finished
 * PDF.
 */
export function openLongTermDialog({ Module, name, password, signed, save: deliver }) {
  document.getElementById('long-term-dialog')?.remove();
  const before = document.activeElement;
  const el = makeDialog();
  if (!signed) withoutSignatures(el);
  const $ = (id) => el.querySelector(`[data-id="${id}"]`);
  const failed = new Map();
  const closing = new AbortController();
  let request = null; // the timestamp request that is waiting for an answer
  let stamped = false; // more data now goes behind the timestamp

  const say = (text, kind = '') => {
    const status = el.querySelector('#long-term-status');
    status.textContent = text;
    status.className = kind;
  };
  const close = () => {
    closing.abort();
    el.remove();
    before?.focus?.();
  };
  const listRequests = () => {
    const requests = longTermRequests(Module);
    $('summary').textContent = requests.length
      ? 'These addresses, which are named in the certificates, can tell. For the same '
        + 'certificate, a list or a status will do:'
      : 'Nothing to download: the PDF has the answers, or the certificates name no address to ask.';
    $('requests').replaceChildren(...requests.map((r) => {
      const item = document.createElement('li');
      const link = document.createElement('a');
      link.href = requestLink(r);
      link.target = '_blank';
      link.rel = 'noopener noreferrer';
      link.textContent = r.url;
      item.append(`${KINDS[r.kind]}: `, link);
      if (failed.has(r.key)) item.append(` (${failed.get(r.key)})`);
      return item;
    }));
    $('download').disabled = !requests.length;
  };
  // One thing at a time; errors go to the status line.
  const run = async (work) => {
    const buttons = [...el.querySelectorAll('button:not([data-id="close"])')];
    buttons.forEach((b) => { b.disabled = true; });
    try {
      await work();
    } catch (e) {
      say(e.message, 'error');
    }
    if (closing.signal.aborted) return;
    buttons.forEach((b) => { b.disabled = false; });
    listRequests();
  };
  const dropRequest = () => {
    request = null;
    $('manual').hidden = true;
  };
  const askWithFiles = () => {
    const url = webAddress($('url').value.trim());
    request ||= prepareTimestamp(Module, password);
    $('command').textContent = 'curl -H "Content-Type: application/timestamp-query" '
      + `--data-binary @request.tsq -o answer.tsr '${url.replaceAll("'", '%27')}'`;
    $('manual').hidden = false;
  };
  const done = (pdf) => {
    dropRequest();
    deliver(pdf, name);
    if (stamped && longTermRequests(Module).length) {
      say('Saved with the timestamp. Some revocation data is still missing: download or load '
        + 'what is listed above, and save again to replace the file.');
    } else {
      say(`Saved. Open the new file to check it.${stamped
        ? ' Add another timestamp before this one expires.' : ''}`, 'success');
    }
  };
  const doneWithTimestamp = (pdf) => {
    stamped = true;
    $('stamp').disabled = true;
    $('url').disabled = true;
    $('by-file').hidden = true;
    if (longTermRequests(Module).length) $('revocation').hidden = false;
    done(pdf);
  };

  $('close').addEventListener('click', close);
  el.addEventListener('keydown', (e) => { if (e.key === 'Escape') close(); });
  $('download').addEventListener('click', () => run(async () => {
    dropRequest();
    failed.clear();
    await downloadAll(Module, failed, (r) => say(`Asking ${new URL(r.url).host}…`), closing.signal);
    const left = longTermRequests(Module).length;
    say(left ? 'Not everything could be downloaded. Open the links that are left, save the '
      + 'answers and load them here.' : 'All downloaded.', left ? '' : 'success');
  }));
  $('load').addEventListener('click', () => $('files').click());
  $('files').addEventListener('change', () => run(async () => {
    const files = [...$('files').files];
    if (!files.length) return;
    dropRequest();
    const bad = [];
    for (const file of files) {
      const bytes = file.size <= MAX_ANSWER ? new Uint8Array(await file.arrayBuffer()) : null;
      if (closing.signal.aborted) return;
      if (!bytes || !addAnswer(Module, bytes)) bad.push(file.name);
    }
    $('files').value = '';
    if (bad.length) say(`Not a certificate, revocation list or status: ${bad.join(', ')}`, 'error');
    else say(`Loaded ${files.length} file${files.length === 1 ? '' : 's'}.`, 'success');
  }));
  $('stamp').addEventListener('change', () => {
    dropRequest();
    $('url').disabled = !$('stamp').checked;
    $('by-file').hidden = !$('stamp').checked;
  });
  $('by-file').addEventListener('click', () => run(async () => {
    askWithFiles();
    say('');
  }));
  $('save').addEventListener('click', () => run(async () => {
    if (stamped || !$('stamp').checked) {
      const pdf = saveWithoutTimestamp(Module, password);
      if (pdf) done(pdf);
      else say('There is nothing to add: the PDF has all the data that was loaded.');
      return;
    }
    const url = webAddress($('url').value.trim());
    request = prepareTimestamp(Module, password);
    say(`Asking ${new URL(url).host} for a timestamp…`);
    let answer;
    try {
      answer = await download(url, request, 'application/timestamp-query', closing.signal);
    } catch (e) {
      if (closing.signal.aborted) return;
      askWithFiles();
      say(`No timestamp from ${new URL(url).host}: ${e instanceof TypeError
        ? 'the browser blocked it or it is not reachable' : e.message}. You can use files instead.`,
      'error');
      return;
    }
    if (closing.signal.aborted) return;
    const pdf = await finishWithData(Module, answer, password, failed,
      (r) => say(`Asking ${new URL(r.url).host}…`), closing.signal);
    if (!closing.signal.aborted) doneWithTimestamp(pdf);
  }));
  $('save-request').addEventListener('click', () => saveFile(request, 'request.tsq'));
  $('load-answer').addEventListener('click', () => $('answer').click());
  $('answer').addEventListener('change', () => run(async () => {
    const file = $('answer').files[0];
    if (!file) return;
    const bytes = new Uint8Array(await file.arrayBuffer());
    $('answer').value = '';
    if (!closing.signal.aborted) doneWithTimestamp(finishTimestamp(Module, bytes));
  }));

  const valid = Module._nanopdf_keep_start();
  if (valid < 0) throw new Error(lastError(Module));
  if (signed && !valid) {
    $('warning').textContent = 'None of the signatures in this PDF is valid, so there is no '
      + 'proof to collect for them.';
    $('warning').hidden = false;
  }
  document.body.appendChild(el);
  listRequests();
  $('close').focus();
}
