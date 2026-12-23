// Placing the visible signature on a preview of the page. Boxes are { x, y, width, height } in
// points of the page as shown, from its top left corner.

import { readWasmString } from './viewer-utils.js';

export const MIN_BOX = { width: 40, height: 16 };
const DEFAULT_BOX = { width: 200, height: 48 };
const MARGIN = 36;

const clamp = (value, low, high) => Math.max(low, Math.min(high, value));

/** The box moved and, if it is too large, made smaller so that it lies on the page. */
export function fitBox(box, page) {
  const width = clamp(box.width, Math.min(MIN_BOX.width, page.width), page.width);
  const height = clamp(box.height, Math.min(MIN_BOX.height, page.height), page.height);
  return {
    x: clamp(box.x, 0, page.width - width),
    y: clamp(box.y, 0, page.height - height),
    width,
    height,
  };
}

/** At the bottom left. */
export function defaultBox(page) {
  const margin = Math.min(MARGIN, page.width / 10, page.height / 10);
  const width = Math.min(DEFAULT_BOX.width, page.width - 2 * margin);
  const height = Math.min(DEFAULT_BOX.height, page.height - 2 * margin);
  return fitBox({ x: margin, y: page.height - margin - height, width, height }, page);
}

/** The box with its lower right corner moved; the upper left one stays. */
export function resizeBox(box, dx, dy, page) {
  return fitBox({
    x: box.x,
    y: box.y,
    width: Math.min(box.width + dx, page.width - box.x),
    height: Math.min(box.height + dy, page.height - box.y),
  }, page);
}

/** The rectangle in the page's own coordinates, for signPdf. */
export function boxToRect(box, page) {
  const [a, b, c, d, e, f] = page.toPage;
  const at = (x, y) => [a * x + c * y + e, b * x + d * y + f];
  const [x0, y0] = at(box.x, box.y);
  const [x1, y1] = at(box.x + box.width, box.y + box.height);
  return {
    x: Math.min(x0, x1), y: Math.min(y0, y1), width: Math.abs(x1 - x0), height: Math.abs(y1 - y0),
  };
}

/** Size and picture of a page: { width, height, toPage, image }. `image` is null if the page
 * cannot be drawn. Returns null if there is no such page. */
export function pagePreview(Module, pageIndex, maxPixels) {
  const text = readWasmString(Module, Module._nanopdf_sign_page_view(pageIndex, maxPixels));
  if (!text) return null;
  const { pixelWidth, pixelHeight, ...page } = JSON.parse(text);
  if (!pixelWidth) return { ...page, image: null };
  const pixels = new Uint8ClampedArray(Module.HEAPU8.buffer, Module._nanopdf_sign_page_pixels(),
    pixelWidth * pixelHeight * 4).slice();
  Module._nanopdf_sign_page_release();
  return { ...page, image: { pixels, width: pixelWidth, height: pixelHeight } };
}

/**
 * The preview with the box, in `container`. show(page) draws a page from pagePreview; the box
 * keeps its place from page to page as far as it fits. `box` is the current one.
 */
export function createBoxPlacer(container) {
  container.innerHTML = `
    <div class="sign-page">
      <canvas aria-hidden="true"></canvas>
      <div class="sign-box" tabindex="0" role="group">
        <span>Signature</span>
        <div class="sign-box-handle" tabindex="0" role="group"></div>
      </div>
    </div>`;
  const sheet = container.querySelector('.sign-page');
  const canvas = container.querySelector('canvas');
  const element = container.querySelector('.sign-box');
  const handle = container.querySelector('.sign-box-handle');
  let page = null;
  let box = null;

  const update = (next) => {
    box = next;
    const percent = (value, whole) => `${(100 * value) / whole}%`;
    element.style.left = percent(box.x, page.width);
    element.style.top = percent(box.y, page.height);
    element.style.width = percent(box.width, page.width);
    element.style.height = percent(box.height, page.height);
    const size = `${Math.round(box.width)} by ${Math.round(box.height)} points`;
    element.setAttribute('aria-label', `Place of the signature: ${Math.round(box.x)} points ` +
      `from the left, ${Math.round(box.y)} from the top. Move with the arrow keys.`);
    handle.setAttribute('aria-label', `Size of the signature: ${size}. Change with the arrow keys.`);
  };

  const change = (from, dx, dy, resizing) => update(resizing
    ? resizeBox(from, dx, dy, page)
    : fitBox({ ...from, x: from.x + dx, y: from.y + dy }, page));

  let drag = null;
  element.addEventListener('pointerdown', (e) => {
    if (e.button !== 0 || !page || drag) return;
    e.preventDefault();
    const resizing = e.target === handle;
    (resizing ? handle : element).focus();
    element.setPointerCapture(e.pointerId);
    drag = { id: e.pointerId, x: e.clientX, y: e.clientY, box, resizing };
  });
  element.addEventListener('pointermove', (e) => {
    if (!drag || e.pointerId !== drag.id) return;
    const scale = page.width / sheet.clientWidth;
    change(drag.box, (e.clientX - drag.x) * scale, (e.clientY - drag.y) * scale, drag.resizing);
  });
  const stop = (e) => { if (drag && e.pointerId === drag.id) drag = null; };
  element.addEventListener('pointerup', stop);
  element.addEventListener('pointercancel', stop);
  element.addEventListener('keydown', (e) => {
    const step = e.shiftKey ? 10 : 1;
    const by = { ArrowLeft: [-step, 0], ArrowRight: [step, 0], ArrowUp: [0, -step],
      ArrowDown: [0, step] }[e.key];
    if (!by || !page || e.ctrlKey || e.metaKey || e.altKey) return;
    e.preventDefault();
    e.stopPropagation();
    change(box, ...by, e.target === handle);
  });

  return {
    get box() { return box; },
    get page() { return page; },
    show(next) {
      drag = null;
      page = next;
      sheet.style.aspectRatio = `${page.width} / ${page.height}`;
      // As wide as fits, but not taller than the space for it.
      sheet.style.width = `min(100%, calc(var(--sign-preview-height) * ${page.width / page.height}))`;
      canvas.width = page.image?.width || 1;
      canvas.height = page.image?.height || 1;
      if (page.image) {
        canvas.getContext('2d').putImageData(
          new ImageData(page.image.pixels, page.image.width, page.image.height), 0, 0);
      }
      update(box ? fitBox(box, page) : defaultBox(page));
    },
    reset() { page = null; box = null; drag = null; },
  };
}
