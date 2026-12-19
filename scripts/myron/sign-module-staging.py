#!/usr/bin/env python3
"""Sign a copy of partial staging with the matching kernel build key."""
import argparse
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

MAGIC = b'~Module signature appended~\n'


def run(*args, capture=False):
    return subprocess.run([str(x) for x in args], check=True,
                          stdout=subprocess.PIPE if capture else subprocess.DEVNULL,
                          stderr=subprocess.PIPE).stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kernel-out', type=Path, required=True)
    parser.add_argument('--staging', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    if args.output.exists() or args.output.resolve().is_relative_to(args.staging.resolve()):
        parser.error('Output must be a new directory outside the input staging')
    out = args.kernel_out.resolve()
    cert = out / 'certs/signing_key.x509'
    sign = out / 'scripts/sign-file'
    config = (out / '.config').read_text().splitlines()
    keys = [line.split('=', 1)[1].strip('"') for line in config
            if line.startswith('CONFIG_MODULE_SIG_KEY=')]
    if len(keys) != 1 or not keys[0]:
        parser.error('Kernel signature key not found')
    key = Path(keys[0])
    if not key.is_absolute():
        key = out / key
    hashes = [line.split('=', 1)[1].strip('"') for line in config
              if line.startswith('CONFIG_MODULE_SIG_HASH=')]
    if len(hashes) != 1:
        parser.error('Kernel signature hash not found')
    if run('openssl', 'pkey', '-in', key, '-pubout', capture=True) != run(
            'openssl', 'x509', '-inform', 'DER', '-in', cert, '-pubkey', '-noout', capture=True):
        parser.error('Kernel build key and certificate do not match')

    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent, prefix='.sign-staging-') as tmp:
        tmp = Path(tmp)
        stage = tmp / 'stage'
        shutil.copytree(args.staging, stage)
        modules = sorted(stage.rglob('*.ko'))
        if not modules:
            parser.error('No modules to sign')
        pem = tmp / 'cert.pem'
        run('openssl', 'x509', '-inform', 'DER', '-in', cert, '-out', pem)
        payload, signature = tmp / 'payload', tmp / 'signature.der'
        for module in modules:
            data = module.read_bytes()
            if data.endswith(MAGIC):
                raise ValueError(f'Already signed: {module}')
            run(sign, hashes[0], key, cert, module)
            signed = module.read_bytes()
            if not signed.endswith(MAGIC):
                raise ValueError(f'Missing signature: {module}')
            end = len(signed) - len(MAGIC)
            fields = struct.unpack('>BBBBB3xI', signed[end - 12:end])
            size = fields[-1]
            if fields[:5] != (0, 0, 2, 0, 0) or size > end - 12:
                raise ValueError(f'Unexpected signature format: {module}')
            if signed[:end - 12 - size] != data:
                raise ValueError(f'Payload changed: {module}')
            payload.write_bytes(data)
            signature.write_bytes(signed[end - 12 - size:end - 12])
            run('openssl', 'cms', '-verify', '-binary', '-inform', 'DER',
                '-in', signature, '-content', payload, '-certfile', pem,
                '-noverify', '-out', '/dev/null')
        (stage / 'signature-verification.json').write_text(json.dumps({
            'verified_modules': len(modules), 'hash': hashes[0],
            'scope': 'CMS signatures verified with kernel build certificate; partial staging only',
        }, indent=2) + '\n')
        stage.rename(args.output)
    print(f'Verified {len(modules)} signed modules in partial staging')


if __name__ == '__main__':
    main()
