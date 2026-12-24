// SPDX-License-Identifier: Apache 2.0
// Copyright 2024 - Present, Light Transport Entertainment Inc.
//
// The worker that draws pages for page-drawer.js.

import createModule from 'nanopdf-wasm';
import wasmUrl from 'nanopdf-wasm-bin';
import { createPageServer } from './page-server.js';

const serve = createPageServer(() => createModule({
  locateFile: (path) => (path.endsWith('.wasm') ? wasmUrl : path),
}));

self.onmessage = async ({ data }) => {
  const answer = await serve(data);
  if (answer) self.postMessage(answer, answer.pixels ? [answer.pixels] : []);
};
