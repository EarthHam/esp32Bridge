#!/usr/bin/env python3
"""Build a self-contained, reproducibly gzipped UI embedded in the application."""
import gzip
import pathlib
import subprocess
root = pathlib.Path(__file__).resolve().parents[1]
subprocess.run(['npm', 'run', 'build'], cwd=root / 'ui', check=True)
data = gzip.compress((root / 'ui/dist/index.html').read_bytes(), compresslevel=9, mtime=0)
output = root / '.pio/generated/web_assets.h'
output.parent.mkdir(parents=True, exist_ok=True)
output.write_text('#pragma once\nstatic const unsigned char web_assets[] = {\n' + '\n'.join(','.join(str(b) for b in data[i:i+32])+',' for i in range(0, len(data), 32)) + '\n};\n')
print(f'Embedded offline UI: {len(data)} bytes')
