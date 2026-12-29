"""Check the complete embedded page and initial API request without logging in."""

import argparse
import gzip
import json
import time
import urllib.request
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--url', required=True)
    parser.add_argument('--count', type=int, default=5)
    args = parser.parse_args()
    if args.count < 1:
        parser.error('--count must be positive')
    expected = (Path(__file__).resolve().parents[1] / 'ui/dist/index.html').read_bytes()
    base = args.url.rstrip('/')
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    for i in range(args.count):
        start = time.monotonic()
        with opener.open(base + '/', timeout=8) as response:
            if response.status != 200 or response.headers.get('Content-Encoding') != 'gzip':
                raise RuntimeError('Expected gzip HTML')
            body = response.read()
        if gzip.decompress(body) != expected:
            raise RuntimeError('Page differs from ui/dist/index.html')
        with opener.open(base + '/api/auth/status', timeout=8) as response:
            if 'initialized' not in json.load(response):
                raise RuntimeError('Missing initialization status')
        print(f'PASS {i + 1}/{args.count}: {len(body)} gzip bytes, HTML and auth status, {time.monotonic() - start:.3f}s')


if __name__ == '__main__':
    main()
