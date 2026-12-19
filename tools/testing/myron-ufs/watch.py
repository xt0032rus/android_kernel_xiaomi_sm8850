#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Record one selected device's ADB and fastboot USB state during a manually started test."""
import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import shutil
import subprocess
import time


def device_state(tool, serial):
    try:
        result = subprocess.run([tool, 'devices'], capture_output=True, text=True, errors='replace', timeout=4)
    except subprocess.TimeoutExpired:
        return 'query-timeout'
    if result.returncode:
        return 'query-error'
    for line in result.stdout.splitlines():
        row = line.split()
        if len(row) >= 2 and row[0] == serial:
            return row[1]
    return 'absent'


def fastboot_transitions(events):
    initial, departed, returned = None, None, None
    for e in events:
        state = e['fastboot']
        if initial is None and state == 'fastboot':
            initial = e['seconds']
        elif initial is not None and departed is None and state == 'absent':
            departed = e['seconds']
        elif departed is not None and state == 'fastboot':
            returned = e['seconds']
            break
    return {'fastboot_seen_s': initial, 'fastboot_departed_s': departed, 'fastboot_returned_s': returned,
            'time_away_s': None if returned is None else round(returned-departed, 2)}


def observe(args):
    if not 5 <= args.seconds <= 600:
        raise ValueError('--seconds must be from 5 to 600')
    for tool in (args.adb, args.fastboot):
        if not shutil.which(tool):
            raise ValueError(f'{tool}: not found in PATH')
    serial2 = args.fastboot_serial or args.serial
    start = time.monotonic()
    events = []
    last = None
    print('Start this watcher before leaving bootloader fastboot. Boot recovery manually in the other window.', flush=True)
    with args.out.open('x', encoding='utf-8', buffering=1) as output:
        def write(record):
            output.write(json.dumps(record, ensure_ascii=False)+'\n')
        write({'type':'start', 'time_utc': datetime.now(timezone.utc).isoformat(), 'duration_s':args.seconds,
               'scope':'host USB polling; no reboot or flash commands sent'})
        try:
            while time.monotonic() - start < args.seconds:
                fb = device_state(args.fastboot, serial2)
                adb = device_state(args.adb, args.serial)
                state = (fb,adb)
                if state != last:
                    event = {'type':'state','seconds':round(time.monotonic()-start,2),'fastboot':fb,'adb':adb}
                    events.append(event)
                    write(event)
                    print(f"{event['seconds']:7.2f}s  fastboot={fb}  adb={adb}",flush=True)
                    last = state
                time.sleep(0.5)
        except KeyboardInterrupt:
            print('Observation stopped by user.',flush=True)
        summary = fastboot_transitions(events)
        write({'type':'summary',**summary})
    print('USB observations saved to', args.out, flush=True)
    if summary['fastboot_returned_s'] is not None:
        print(f"Fastboot disappeared and was seen again after {summary['time_away_s']} s.",flush=True)
    else:
        print('No complete fastboot-present / absent / present sequence was observed.',flush=True)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--serial', required=True, help='exact myron ADB serial')
    p.add_argument('--fastboot-serial', help='if different from the ADB serial')
    p.add_argument('--adb', default='adb')
    p.add_argument('--fastboot', default='fastboot')
    p.add_argument('--seconds', type=int, default=120)
    p.add_argument('--out', type=Path, required=True, help='new local JSONL file')
    try:
        observe(p.parse_args())
    except (ValueError,OSError) as e:
        p.exit(1,f'watch: {e}\n')
