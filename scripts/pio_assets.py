"""PlatformIO hooks: generate embedded resources and sign software-verified OTA images."""
Import("env")
from pathlib import Path
import subprocess
import sys
root = Path(env.subst('$PROJECT_DIR'))
header = root / '.pio/generated/web_assets.h'
inputs = list((root / 'ui/src').glob('*')) + [root / 'ui/package-lock.json', root / 'ui/vite.config.mjs', root / 'scripts/build_ui.py']
if not header.exists() or any(p.stat().st_mtime > header.stat().st_mtime for p in inputs):
    subprocess.run([sys.executable, str(root / 'scripts/build_ui.py')], check=True, cwd=root)
