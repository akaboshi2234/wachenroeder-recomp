"""Optional portable integration: python3 tests/saves_disc.py EXE PREPARED_DATA.
Use a disposable directory; never run with the player's saves.
"""
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

exe, data = map(Path, sys.argv[1:])
with tempfile.TemporaryDirectory() as scratch:
    root = Path(scratch)
    for name in ('complete', 'track1.iso', 'libwachblocks.so', 'wachblocks.dll', 'disc.json'):
        if (data / name).exists():
            (root / name).symlink_to((data / name).resolve())

    def run(tag, start, stop, *args):
        script = ','.join(f'{max(1, i-start)} {i+9-start} {128 if i % 40 == 20 else 64}'
                          for i in range(460, stop, 20) if i+9 > start)
        trace = root / (tag + '.jsonl')
        image = root / (tag + '.ppm')
        subprocess.run([exe, '--play', '--data', root, '--headless', '--frames', str(stop-start),
                        '--screenshot', image, '--trace-out', trace, *args], check=True,
                       env=dict(os.environ, WACH_PAD_SCRIPT=script), stdout=subprocess.DEVNULL)
        return trace.read_bytes().splitlines(), image.read_bytes()

    ref, image = run('ref', 0, 920, '--autosave', '--save-slot', '2')
    auto = root / 'saves/1/current.lstr'
    frame = struct.unpack_from('<Q', auto.read_bytes(), 24)[0]
    assert 460 < frame < 920
    resumed, picture = run('resume', frame, 920, '--load-slot', '1')
    assert image == picture
    assert ref[frame:] == resumed, [i+frame+1 for i, (x,y) in enumerate(zip(ref[frame:], resumed)) if x != y][:10]
    manual = run('manual', 920, 930, '--load-slot', '2', '--save-slot', '2')
    (root / 'saves/2/current.lstr').write_bytes(b'broken')
    assert run('fallback', 920, 930, '--load-slot', '2') == manual
    print('PASS: auto frame', frame, 'resumed frames', len(resumed), 'manual fallback OK')
