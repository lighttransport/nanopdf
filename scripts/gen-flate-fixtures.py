#!/usr/bin/env python3
"""Generate tests/fixtures/flate/* for tests/c/test_nanopdf_flate.c.

zeros16m.zlib  16 MiB of zero bytes at zlib level 9 (ratio ~1000:1, the most
               compressible real input; must still decode).
corrupt.zlib   42-byte zlib stream with an out-of-window distance (found by
               fuzzing); miniz loops producing output forever on it, so the
               decoder must stop at the deflate expansion bound and fail.
"""
import os
import zlib

here = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "fixtures", "flate")
os.makedirs(here, exist_ok=True)
with open(os.path.join(here, "zeros16m.zlib"), "wb") as f:
    f.write(zlib.compress(bytes(16 * 1024 * 1024), 9))
corrupt = bytes.fromhex(
    "68de32533050305730b450b0b1d1cd2b0d062d718ef7148262edec8022c1fa2e7676000106008d850837")
try:
    zlib.decompress(corrupt)
    raise SystemExit("corrupt.zlib unexpectedly decodes")
except zlib.error:
    pass
with open(os.path.join(here, "corrupt.zlib"), "wb") as f:
    f.write(corrupt)
