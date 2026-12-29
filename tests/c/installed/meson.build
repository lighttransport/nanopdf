project('npdf_consumer', 'c', default_options: ['c_std=c11'])
core = executable('core', 'consumer.c', c_args: ['-DNPDF_CORE_ONLY'],
  dependencies: dependency('nanopdf-c', method: 'pkg-config', static: true))
reader = executable('reader', 'reader.c',
  dependencies: dependency('nanopdf-extract-core', method: 'pkg-config', static: true))
test('installed_core', core)
test('installed_reader', reader, args: [meson.current_source_dir() / '../../fixtures/textpage.pdf'])
