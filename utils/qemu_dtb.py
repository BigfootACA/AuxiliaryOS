import subprocess
from pathlib import Path


def dump(command, path):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    work = path.parent / (path.name + '.tmp')
    subprocess.run(command + ['-machine', f'dumpdtb={work}'], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(['dtc', '-I', 'dtb', '-O', 'dtb', '-o', str(path), str(work)],
                   check=True, stderr=subprocess.DEVNULL)
