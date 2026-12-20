"""Run the Linux title -> prologue regression with a local, user-provided disc."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=Path('build/linux-release/wach'))
    parser.add_argument('--disc', type=Path, required=True)
    parser.add_argument('--frames', type=int, default=3100)
    parser.add_argument('--screenshot', type=Path, required=True)
    args = parser.parse_args()
    # Match the live polling loop: Start and A for ten frames each, staggered.
    events = [f'{i} {i+9} {128 if i % 40 else 64}' for i in range(460, args.frames+1, 20)]
    args.screenshot.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.screenshot.parent) as tmp:
        root = Path(tmp)
        for name in ['config.toml', 'game.cfg']:
            shutil.copy(name, root)
        shutil.copytree('strings', root / 'strings')
        subprocess.run([args.exe.resolve(), '--headless', '--config', root.resolve() / 'config.toml',
                        '--disc', args.disc.resolve(), '--frames', str(args.frames),
                        '--screenshot', args.screenshot.resolve(), '--fallback-log', root.resolve() / 'log'],
                       env=dict(os.environ, WACH_PAD_SCRIPT=','.join(events)), check=True)
        if (root / 'saves/backup_ram.bin').stat().st_size != 32768:
            raise SystemExit('bad backup RAM size')
    raw = args.screenshot.read_bytes()
    if not raw.startswith(b'P6\n'):
        raise SystemExit('missing PPM')
    print(hashlib.sha256(raw).hexdigest(), args.screenshot)


if __name__ == '__main__':
    main()
