# Third-Party Notices

## Adobe Glyph List
- **Component**: data/adobe_glyph_list.txt (embedded as src/adobe_glyph_list.inc)
- **Source**: Adobe (https://github.com/adobe-type-tools/agl-aglfn)
- **License**: Permissive license included at the top of the data file (see data/adobe_glyph_list.txt)

## Encodings and character tables of Chinese, Japanese and Korean fonts
- **Component**: npdf/internal/npdf-cmap-data.h (written by scripts/gen-cmap-tables.py)
- **Source**: Adobe CMap resources (https://github.com/adobe-type-tools/cmap-resources and https://github.com/adobe-type-tools/mapping-resources-pdf)
- **License**: BSD 3-Clause, Copyright 1990-2023 Adobe; the full text is at the top of the file

## Sample PDFs
- **Component**: data/standardencoding/*.pdf
- **Sources**:
  - PDF Association (`pdfa_font_encoding.pdf`, not in git; tests skip it if it is missing) — https://pdfa.org/wp-content/uploads/2018/06/1530_Seggern.pdf
  - SAS Global Forum 2020 Proceedings — https://support.sas.com/resources/papers/proceedings20/4561-2020.pdf
  - National Institute of Standards and Technology — https://www.nist.gov/system/files/documents/2021/03/23/ansi-nist_2010_traditional_encoding.pdf
- **License**: Refer to the respective publishers’ terms; files are archived for internal regression testing only.

## Resolution test chart
- **Component**: data/iso-12233-resolution-chart-a4.pdf (not in git; download it to run tests/c/test_nanopdf_resolution_chart.c, which is skipped without it)
- **Source**: CamTestKit — https://camtestkit.com/test-patterns/iso-12233-chart/
- **License**: Creative Commons Attribution 4.0 International (CC BY 4.0, https://creativecommons.org/licenses/by/4.0/); the file is unmodified.
