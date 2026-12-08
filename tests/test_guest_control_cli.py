"""Invalid routing syntax must fail before the host opens a guest socket."""
import argparse
import json
import pathlib
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--exe', type=pathlib.Path, required=True)
parser.add_argument('--out', type=pathlib.Path, required=True)
options = parser.parse_args()
vm = '22222222-2222-2222-2222-222222222222'
cases = [
    ['--vmid', 'not-a-guid', '--info'],
    ['--vmid', '00000000-0000-0000-0000-000000000000', '--info'],
    ['--vmid', vm, '--vmid', vm, '--info'],
    ['--write-config', 'unused.xml'],
    ['--accept-timeout-ms', '-1', '--info'],
    ['--service', 'not-a-guid', '--info'],
    ['--info', '--vmid', vm],
    ['--vmid', vm, '--info', '--register'],
    ['--vmid', vm, '--capture'],
    ['--vmid', vm, '--move', '10', '--info'],
    ['--vmid', vm, '--key', '256'],
    ['--vmid', vm, '--setres', '0', '1080'],
]
results = []
for args in cases:
    p = subprocess.run([str(options.exe.resolve()), *args], capture_output=True,
                       encoding='utf-8', timeout=3)
    output = json.loads(p.stdout)
    if p.returncode != 2 or 'error' not in output:
        raise AssertionError((args, p.returncode, p.stdout, p.stderr))
    results.append({'args': args, 'returncode': p.returncode, 'output': output})
options.out.parent.mkdir(parents=True, exist_ok=True)
options.out.write_text(json.dumps(results, indent=2), encoding='utf-8')
print(f'GuestControl invalid syntax: {len(results)}/{len(cases)} passed')
