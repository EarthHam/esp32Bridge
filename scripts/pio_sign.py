Import("env")
from pathlib import Path
import subprocess
root = Path(env.subst("$PROJECT_DIR"))

def sign(source, target, env):
    python = str(root / '.venv/bin/python')
    image = root / '.pio/build/esp32s3/firmware.bin'
    output = image.with_name('firmware.signed.bin')
    key = root / 'private/ota-signing-key.pem'
    if not key.exists():
        raise RuntimeError('Missing private/ota-signing-key.pem; preserve your signing key when rebuilding')
    subprocess.run([python, '-m', 'espsecure', 'sign-data', '--version', '2', '--keyfile', str(key), '--output', str(output), str(image)], check=True)
    print('Signed OTA image: firmware.signed.bin (hardware Secure Boot remains disabled)')
env.AddPostAction('buildprog', sign)
