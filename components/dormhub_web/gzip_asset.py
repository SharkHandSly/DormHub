#!/usr/bin/env python3
"""Create an embedded gzip asset with no timestamp or source filename."""

import gzip
import io
from pathlib import Path
import sys


def main() -> None:
    if len(sys.argv) != 3:
        raise SystemExit("usage: gzip_asset.py SOURCE OUTPUT")
    source, output = map(Path, sys.argv[1:])
    compressed = io.BytesIO()
    # GzipFile also fixes the OS header byte across supported Python versions;
    # gzip.compress(..., mtime=0) delegates to platform zlib in Python 3.11/3.12.
    with gzip.GzipFile(filename="", mode="wb", fileobj=compressed,
                       compresslevel=9, mtime=0) as stream:
        stream.write(source.read_bytes())
    payload = compressed.getvalue()
    if output.exists() and output.read_bytes() == payload:
        return
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = output.with_name(output.name + ".tmp")
    temporary.write_bytes(payload)
    temporary.replace(output)


if __name__ == "__main__":
    main()
