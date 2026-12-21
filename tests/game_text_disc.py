"""Regression on a user-provided GS-9183 ISO. No reference frames required."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def check(exe, disc, menu):
    frames = 1000 if menu else 5300
    script = ('480 489 64,560 569 1,620 629 128' if menu else ','.join(
        f'{i} {i+9} {128 if i % 40 else 64}' for i in range(460, frames+1, 20)))
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        for name in ['config.toml', 'game.cfg']:
            shutil.copy(name, root)
        shutil.copytree('strings', root / 'strings')
        images = []
        for locale in ['ja-JP', 'pt-BR']:
            (root / 'saves/backup_ram.bin').unlink(missing_ok=True)
            subprocess.run([exe, '--headless', '--config', root / 'config.toml', '--disc', disc,
                            '--language', locale, '--frames', str(frames), '--screenshot', 'frame.ppm',
                            '--fallback-log', 'log', '--trace-out', locale], cwd=root, check=True,
                           env=dict(os.environ, WACH_PAD_SCRIPT=script), stdout=subprocess.DEVNULL)
            images.append((root / 'frame.ppm').read_bytes().split(b'\n', 3)[3])
        assert (root/'ja-JP').read_bytes() == (root/'pt-BR').read_bytes(), 'guest state changed'
        assert images[0] != images[1], 'no localized menu' if menu else 'no localized dialogue'
        assert images[0][:320*48*3] == images[1][:320*48*3], 'unrelated pixels changed'


if __name__ == '__main__':
    for menu in (True, False):
        check(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), menu)
