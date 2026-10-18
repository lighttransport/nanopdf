#!/usr/bin/env python3
"""Local full-corpus UTF-8/JSON/layout/provenance gate; fixture PDFs stay local."""
import json
import pathlib
import subprocess
import sys
exe = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else 'build-c11/npdf-extract-text').resolve()
for name, count in [('A64FX_Microarchitecture_Manual_en_1.8.1.pdf', 136), ('dcsdd.pdf', 14)]:
    result = subprocess.run([str(exe), '--format', 'jsonl', 'data/' + name], capture_output=True, check=True)
    records = [json.loads(line) for line in result.stdout.decode('utf-8', errors='strict').splitlines()]
    metadata, *pages = records
    assert len(pages) == count == metadata['page_count']
    for index, page in enumerate(pages):
        assert page['page_index'] == index and page['raw_text'].strip()
        for block in page['blocks']:
            assert all(0 <= span < len(page['spans']) for span in block['span_indices'])
        assert sum(b['kind'] == 'table' for b in page['blocks']) == len(page['tables'])
        for block in page['blocks']:
            if block['kind'] == 'table':
                assert 0 <= block['table_index'] < len(page['tables'])
        for table in page['tables']:
            assert all(0 <= cell['row'] < table['rows'] and 0 <= cell['column'] < table['columns'] for cell in table['cells'])
    if name.startswith('A64'):
        assert any(t['rows'] == 12 and t['columns'] == 2 for t in pages[12]['tables'])
        assert any(t['columns'] == 12 for t in pages[91]['tables'])
        assert any(t['continued'] and t['columns'] == 12 for t in pages[92]['tables'])
        assert sum(p['unmapped_characters'] for p in pages) == 0
    else:
        assert sum(p['unmapped_characters'] for p in pages) == 0
        assert not pages[6]['tables'], 'plots must not be classified as tables'
        assert len(pages[13]['tables']) == 2
        assert all(t['columns'] == 6 for t in pages[13]['tables'])
        assert sorted(t['rows'] for t in pages[13]['tables']) == [20, 25]
        first = next(t for t in pages[13]['tables'] if t['rows'] == 25)
        assert any(c['row'] == 2 and c['column'] == 1 and c['text'] == '7.586' for c in first['cells'])
    print(name, count, 'pages passed;', sum(p['unmapped_characters'] for p in pages), 'unmapped characters')
