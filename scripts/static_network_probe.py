#!/usr/bin/env python3
"""Verify static IPv4 on the connected board, then restore its original network mode.

Uses the existing private admin login. Optional OTA preserves device configuration.
No passwords or device secrets are written to the report.
"""
import argparse
import copy
import hashlib
import http.client
import json
import time
from pathlib import Path

from manage_probe import Client

ROOT = Path(__file__).resolve().parents[1]


def wait_ready(client, version=None):
    print('Waiting for device:', version or 'current firmware', flush=True)
    deadline = time.monotonic() + 75
    while time.monotonic() < deadline:
        try:
            code, state = client.request('/api/status', timeout=4)
            if code == 401:
                client.login(timeout=15)
                code, state = client.request('/api/status', timeout=4)
            if code == 200 and state['network']['connected'] and not state['maintenance'] and (not version or state['version'] == version):
                return state
            if version and code == 200 and state['version'] != version and state['uptime'] > 15:
                raise AssertionError('OTA did not remain on the requested firmware; inspect boot logs')
        except (OSError, RuntimeError, http.client.HTTPException):
            pass
        time.sleep(1)
    raise TimeoutError('Device did not return to a connected, ready state')


def apply(client, candidate, expected='completed'):
    code, job = client.request('/api/network/apply', candidate, timeout=5)
    assert code == 202, job
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline:
        try:
            code, state = client.request('/api/jobs/' + job['jobId'], timeout=3)
            if code == 200 and state['state'] in ('completed', 'failed'):
                assert state['state'] == expected, state.get('error')
                return state
        except (OSError, http.client.HTTPException):
            pass
        time.sleep(1)
    raise TimeoutError('Network job did not return at the original address')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--url', required=True)
    parser.add_argument('--ota', type=Path)
    args = parser.parse_args()
    client = Client(args.url)
    before = wait_ready(client)
    original = client.request('/api/config')[1]
    report = {}
    report_path = ROOT / 'artifacts/static-network-report.json'

    def record(name):
        report[name] = True
        report_path.write_text(json.dumps(report, indent=2) + '\n')
        print('PASS:', name, flush=True)

    if args.ota:
        print('Uploading signed OTA image', flush=True)
        image = args.ota.read_bytes()
        code, result = client.upload(image, 'completed')
        assert code == 202, result
        print('OTA accepted; checking startup', flush=True)
        time.sleep(4)
        current = wait_ready(client, 's3-16m-v1.0.5')
        assert current['partition'] != before['partition'] and current['otaState'] == 'valid'
        saved = client.request('/api/config')[1]
        assert saved['device'] == original['device']
        assert all(saved['network'][key] == value for key, value in original['network'].items())
        report['ota_sha256'] = hashlib.sha256(image).hexdigest()
        record('signed_ota_preserves_existing_configuration')

    current = wait_ready(client)
    original = client.request('/api/config')[1]
    network = current['network']
    # Reuse the board's current lease, avoiding assignment of an unknown host's address.
    fixed = dict(ssid=original['network']['ssid'], ipMode='static', ip=network['ip'],
                 netmask=network['netmask'], gateway=network['gateway'],
                 dns=network['dns'] or network['gateway'], dns2='')
    changed = False
    try:
        invalid = {**fixed, 'netmask': '255.0.255.0'}
        result = apply(client, invalid, 'failed')
        assert result['error'] == 'INVALID_STATIC_IP_CONFIG'
        assert client.request('/api/config')[1] == original
        record('invalid_static_settings_do_not_change_configuration')

        changed = True
        apply(client, fixed)
        current = wait_ready(client)
        assert all(current['network'][key] == fixed[key] for key in ('ipMode', 'ip', 'netmask', 'gateway', 'dns', 'dns2'))
        saved = client.request('/api/config')[1]
        assert saved['network']['hasPassword'] == original['network']['hasPassword']
        assert 'password' not in saved['network']
        record('dhcp_to_static_applies_ip_gateway_dns_and_retains_password')

        code, result = client.request('/api/system/reboot', {})
        assert code == 202, result
        time.sleep(4)
        current = wait_ready(client)
        assert current['network']['ipMode'] == 'static' and current['network']['ip'] == fixed['ip']
        assert client.request('/api/config')[1] == saved
        record('static_configuration_survives_reboot')

        result = apply(client, {**fixed, 'password': 'deliberately-wrong-static-network-test'}, 'failed')
        assert result['error'] == 'WIFI_CONNECTION_FAILED'
        current = wait_ready(client)
        assert all(current['network'][key] == fixed[key] for key in ('ipMode', 'ip', 'netmask', 'gateway', 'dns', 'dns2'))
        assert client.request('/api/config')[1] == saved
        record('failed_wifi_candidate_restores_static_address_and_dns')
    finally:
        if changed:
            restore = copy.deepcopy(original['network'])
            apply(client, restore)
            current = wait_ready(client)
            restored = client.request('/api/config')[1]
            assert restored['network'] == original['network']
            assert current['network']['ipMode'] == original['network'].get('ipMode', 'dhcp')
            record('original_network_configuration_restored')
    print('Report:', report_path, flush=True)


if __name__ == '__main__':
    main()
