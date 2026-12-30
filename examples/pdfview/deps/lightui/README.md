# lightui

Lightweight UI library built on LightVG.

The [editor toolkit and GPU canvas guide](docs/editor-gpu.md) covers the modern
dark widgets, native editor demo, and runtime-loaded OpenGL/Vulkan canvases.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build --target editor_demo
./build/editor_demo --backend auto
```

## Hosting an external renderer, file drops

A window can be drawn by something other than lightui (for example a Direct3D 12
swapchain):

* `lui_window_native_handle(window, &kind)` returns the platform handle (an
  `HWND` when `kind == LUI_NATIVE_WIN32`; X11 and Wayland report their handles
  too where the backend provides them).
* `lui_window_set_external_render(window, true)` stops lightui painting the CPU
  surface to the window (`lui_window_present*` become no-ops and the Win32
  `WM_PAINT` handler only validates). `lui_window_get_surface()` stays usable as
  an off-screen buffer for UI that the caller composites itself.
* `lui_window_set_file_drop(window, true)` accepts files dragged from the OS file
  manager (Win32 only for now). Each file queues a `LUI_EVENT_FILE_DROP` event;
  fetch the UTF-8 path with `lui_window_take_dropped_file()` (release with
  `free()`), once per event.

## WebAssembly

The supported browser build uses Emscripten and CMake:

```sh
emcmake cmake -S . -B build-wasm -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-wasm --target lightui_wasm_demo
python3 -m http.server --directory build-wasm 8000
```

Open `http://localhost:8000/lightui_wasm_demo.html`. The default renderer is
LightVG's deterministic software rasterizer, presented through a cached HTML5
Canvas `ImageData`. Add `?backend=canvas2d` to exercise the experimental,
browser-managed Canvas2D backend.

Browser applications must yield control with `emscripten_set_main_loop()` (or
its `_arg` variant); blocking desktop loops and `lui_window_wait_event()` are
not supported on the browser main thread. `lui_window_poll_event()` remains
non-blocking. Canvas2D canvases must be flushed before window presentation and
destroyed when no longer needed:

```c
lvg_canvas_t canvas;
lvg_canvas_init_backend(&canvas, surface, LVG_CANVAS_BACKEND_CANVAS2D);
/* draw */
lvg_canvas_flush(&canvas);
lui_window_present(window);
lvg_canvas_destroy(&canvas);
```

Canvas2D uses an `OffscreenCanvas` when available and synchronizes with the
ARGB surface around software fallbacks and direct pixel writers. It is opt-in
because browser implementations and readback costs vary; software remains the
compatibility default.
