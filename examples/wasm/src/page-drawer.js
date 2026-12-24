// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.
//
// Draws pages in the background, the most urgent first. The worker does one page at a time and
// cannot be interrupted, so if something urgent has to wait too long, it is replaced.

const PRIORITY = { main: 0, next: 1, prev: 2, organize: 3, thumb: 3 };
const MANY = new Set(['organize', 'thumb']); // others are only for one page at a time
const PATIENCE_MS = 700;
const MOST_FAILURES = 3; // in a row, before pages are drawn without a worker

/**
 * @param {() => Worker} createWorker  Starts page-worker.js
 * @param {(job) => Object} drawHere   Draws in this thread, if there cannot be a worker
 */
export function createPageDrawer(createWorker, drawHere, patience = PATIENCE_MS) {
  let worker = null;
  let failures = 0;
  let works = false; // whether a worker has ever started its module
  let doc = null; // { bytes, layers }
  const fonts = new Map(); // face -> file
  let waiting = [];
  let running = null;
  let timer = 0;
  let lastId = 0;

  const faces = () => [...fonts.keys()].reduce((all, face) => all | 1 << face, 0);

  function start() {
    try {
      worker = createWorker();
    } catch (e) {
      failures = MOST_FAILURES;
      console.warn('Pages are drawn without a worker:', e);
      return;
    }
    worker.onmessage = ({ data }) => finish(data);
    worker.onerror = (e) => {
      e.preventDefault?.();
      failed(e.message || 'the worker stopped');
    };
    for (const [face, bytes] of fonts) worker.postMessage({ type: 'font', face, bytes });
    if (doc) worker.postMessage({ type: 'open', ...doc });
  }

  function stop() {
    if (worker) {
      worker.onmessage = worker.onerror = null;
      worker.terminate();
    }
    worker = null;
    clearTimeout(timer);
    timer = 0;
  }

  function failed(error) {
    const job = running;
    running = null;
    failures = works || failures === 0 ? failures + 1 : MOST_FAILURES;
    stop();
    if (failures >= MOST_FAILURES) console.warn('Pages are drawn without a worker:', error);
    if (job && !job.dropped) {
      // Once more in a new worker, in case it was the fault of a page before.
      if (job.tries++ < 1 || failures >= MOST_FAILURES) waiting.unshift(job);
      else job.resolve({ ok: false, error });
    }
    pump();
  }

  function finish(answer) {
    if (!running || answer.id !== running.id) return;
    works ||= !answer.crashed || answer.started;
    if (answer.crashed) {
      failed(answer.error);
      return;
    }
    const job = running;
    running = null;
    failures = 0;
    clearTimeout(timer);
    timer = 0;
    if (!job.dropped) {
      if (answer.missing & faces() & ~job.faces) waiting.unshift(job); // they came meanwhile
      else job.resolve(answer);
    }
    setTimeout(pump, 0); // after the receiver had the chance to ask for more
  }

  // Do not let `running` keep what is more urgent waiting for long.
  function watch() {
    if (!running || timer) return;
    const urgent = () => running.dropped ? waiting.length > 0
      : waiting.some((job) => PRIORITY[job.kind] < PRIORITY[running.kind]);
    if (!urgent()) return;
    timer = setTimeout(() => {
      timer = 0;
      if (!running || !urgent()) return;
      const job = running;
      running = null;
      stop();
      if (!job.dropped) waiting.push(job);
      pump();
    }, Math.max(0, patience - (performance.now() - running.since)));
  }

  function pump() {
    if (running || !waiting.length) {
      watch();
      return;
    }
    const job = waiting.reduce((best, j) => (PRIORITY[j.kind] < PRIORITY[best.kind] ? j : best));
    waiting = waiting.filter((j) => j !== job);
    if (!worker && failures < MOST_FAILURES) start();
    if (!worker) {
      setTimeout(() => {
        if (!job.dropped) job.resolve(drawHere(job));
        pump();
      }, 0);
      return;
    }
    running = Object.assign(job, { id: ++lastId, since: performance.now(), faces: faces() });
    const { id, page, width, height, dpi } = job;
    worker.postMessage({ type: 'draw', id, page, width, height, dpi });
    watch();
  }

  function drop(which) {
    for (const job of [...waiting, running]) {
      if (!job || job.dropped || !which(job)) continue;
      job.dropped = true;
      job.resolve(null);
    }
    waiting = waiting.filter((job) => !job.dropped);
  }

  const send = (message) => worker?.postMessage(message);

  if (createWorker) start(); // so that it is ready when a document is opened
  else failures = MOST_FAILURES;

  return {
    /** Show this document, which must not change, in place of the one before. */
    open(bytes, layers = []) {
      drop(() => true);
      doc = { bytes, layers };
      send({ type: 'open', ...doc });
    },
    close() {
      drop(() => true);
      if (doc) send({ type: 'close' });
      doc = null;
    },
    /** Which layers are visible, as { index, visible }. */
    setLayers(layers) {
      if (!doc) return;
      doc.layers = layers;
      send({ type: 'layers', layers });
    },
    /** A font for text whose font is not in the PDF. */
    setFont(face, bytes) {
      fonts.set(face, bytes);
      send({ type: 'font', face, bytes });
    },
    /**
     * Draw a page for `kind`, a key of PRIORITY. A new page takes the place of the one before,
     * except for those of MANY. Resolves to { ok, w, h, pixels, missing, renderMs, error }, or to
     * null if it is no longer wanted.
     */
    draw(kind, { page, width, height, dpi }) {
      if (!MANY.has(kind)) drop((job) => job.kind === kind);
      return new Promise((resolve) => {
        waiting.push({ kind, page, width, height, dpi, resolve, tries: 0, dropped: false });
        pump();
      });
    },
    /** Forget about the drawings of this kind. */
    cancel(kind) { drop((job) => job.kind === kind); },
  };
}
