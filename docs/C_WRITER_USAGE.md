# C writer usage

`examples/c_writer/c_writer_demo.c` is the reference example for the public C writer API. It shows:

- page authoring with vector shapes and text
- config-based links, bookmarks, page labels, named destinations, open actions, page layout/mode, viewer preferences, document language, XMP metadata, output intents, MarkInfo, custom Info metadata, layers, and attachments
- styled table rows, rich header rows, and cells through the C table builder
- writing the final PDF to disk with only the public C headers

Build the main library first, then build the example:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target nanopdf-capi
cmake -S examples/c_writer -B build/examples/c_writer
cmake --build build/examples/c_writer
./build/examples/c_writer/nanopdf_c_writer_demo demo.pdf
```

> Note: the example links the C++-backed C API wrapper, target `nanopdf-capi`
> (`libnanopdf-capi.a`). The pure-C11 core is built as `nanopdf-c`
> (`libnanopdf-c.a`).

The example intentionally uses only in-memory data and standard fonts so it can run without extra assets. For fuller API coverage, `tests/c/test_nanopdf_c.c` contains the writer smoke tests for signatures, encryption, incremental updates, object authoring, images, embedded fonts, metadata round-trips, and catalog preference round-trips through the parse API.
