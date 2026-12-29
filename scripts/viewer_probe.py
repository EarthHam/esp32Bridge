#!/usr/bin/env python3
"""Run read-only K5Viewer/audio concurrency checks, preserving credentials and settings."""
import argparse
import copy
import os
import subprocess
from manage_probe import Client, ROOT


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--url', default='http://192.168.10.113:18080')
    args = parser.parse_args()
    client = Client(args.url)
    client.login()
    original = client.request('/api/config')[1]
    assert original['device']['serial']['readOnly'] is False
    assert original['device']['audio']['input'] != 'none'
    temporary = copy.deepcopy(original)
    temporary['device']['authEnabled'] = False
    try:
        client.save(temporary)
        env = {**os.environ, 'ESP32_TEST_URL': args.url}
        subprocess.run(['npx', 'vitest', 'run', '--config', 'test/remote/vitest.config.mjs',
                        'test/remote/esp32ViewerIntegration.spec.js'], cwd=ROOT.parent, env=env, check=True)
    finally:
        current = client.request('/api/config')[1]
        current['device'] = original['device']
        restored = client.save(current)
        assert restored['device'] == original['device']
        assert restored['network'] == original['network']
        print('PASS: original authentication, secret and device/network settings preserved', flush=True)


if __name__ == '__main__':
    main()
