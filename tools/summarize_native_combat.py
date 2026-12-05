"""Summarize existing native co-op logs without opening or controlling a game."""
import argparse
from collections import Counter
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import re

DEV = Path(__file__).resolve().parents[3]
FAULT_SITES = {
    'bb05f0': 'native reliable expiry writer boundary',
    'c076b0': 'native receive capacity fault writer boundary',
    **{s: 'native packet decoder fault writer boundary' for s in
       ('bafcc0', 'bafd30', 'bafd80', 'c04340', 'c04440', 'c04490', 'c044e0')},
    **{s: 'native manager fault writer boundary' for s in
       ('bea120', 'bea710', 'beb000', 'beb3f0', 'beb650')},
}


def summarize(text):
    jobs = Counter()
    amounts = Counter()
    fx = Counter()
    refusals = Counter()
    applied = []
    health = []
    faults = []
    endings = []
    for number, line in enumerate(text.splitlines(), 1):
        match = re.search(r'native combat job: ms \d+ trace \d+ source (\S+).*? amount (-?\d+) ', line)
        if match:
            jobs[match[1]] += 1
            amounts[match[1]] += int(match[2])
        match = re.search(r'native remote enemy: native HP applied (-?\d+) -> (-?\d+)', line)
        if match:
            applied.append((int(match[1]), int(match[2])))
        match = re.search(r'native enemy received damage later HP:.*? hp-previous (-?\d+) hp-now (-?\d+)', line)
        if match:
            health.append((int(match[1]), int(match[2])))
        match = re.search(r'native player FX observe:.*? site activate .*? source (local|remote).*? descriptor (\d+) ', line)
        if match:
            fx[f'{match[1]} descriptor {match[2]}'] += 1
        match = re.search(r'property gate held (inbound|outbound) bytes \d+: ([^;]+)', line)
        if match:
            refusals[f'{match[1]}: {match[2]}'] += 1
        match = re.search(r'native peer fault writer: ms (\d+) role ([12]) site ([0-9a-f]+).*? destination ([0-9a-f]+) peer-register ([0-9a-f]+).*? caller ([0-9a-f]+)', line)
        if match:
            faults.append(dict(line=number, ms=int(match[1]), role=int(match[2]),
                               site=match[3], boundary=FAULT_SITES.get(match[3], 'unclassified writer boundary'),
                               destination=match[4], peer_register=match[5], caller=match[6]))
        if 'first native close' in line or 'quarantined:' in line or 'FATAL:' in line:
            endings.append(dict(line=number, text=line))
    return dict(
        player_damage_job_observations={key: dict(count=jobs[key], amount=amounts[key]) for key in jobs},
        remote_enemy_hp_applications=len(applied),
        remote_enemy_hp_drop_sum=sum(max(0, before-after) for before, after in applied),
        remote_enemy_hp_increase_sum=sum(max(0, after-before) for before, after in applied),
        last_remote_enemy_hp=applied[-1][1] if applied else None,
        local_player_hp_observations=len(health),
        local_player_hp_drop_sum=sum(max(0, before-after) for before, after in health),
        local_player_hp_increase_sum=sum(max(0, after-before) for before, after in health),
        last_local_player_hp=health[-1][1] if health else None,
        native_fx_activation_observations=dict(fx),
        logged_property_refusals=dict(refusals), peer_fault_writers=faults, termination_diagnostics=endings)


def read_session(prefix):
    if not re.fullmatch(r'(native-manual-v\d+-\d{8}-\d{9}-\d+|native-session-v\d+-local-\d{8}-\d{6})', prefix):
        raise ValueError('Use an exact existing native manual or automated session name.')
    roles = {}
    for role in ('host', 'guest'):
        receipt_path = DEV/'logs'/f'{prefix}-{role}-process.json'
        log_path = DEV/'logs'/f'{prefix}-{role}.log'
        if not receipt_path.exists():
            roles[role] = dict(status='no_process_receipt', qualification='This is not proof of a running process.')
            continue
        # A launcher may be writing a final receipt. Let the caller retry a
        # partial read; do not silently classify it as a crash or restart.
        receipt_bytes = receipt_path.read_bytes()
        receipt = json.loads(receipt_bytes.decode('utf-8-sig'))
        if receipt['name'] != f'{prefix}-{role}' or receipt['role'] != role:
            raise ValueError('Process receipt identity mismatch.')
        log_exists = log_path.exists()
        log_bytes = log_path.read_bytes() if log_exists else b''
        rows = summarize(log_bytes.decode('utf-8-sig', errors='replace'))
        roles[role] = dict(status='final_receipt' if receipt.get('exit_code') is not None else 'receipt_not_final',
                           process_id=receipt.get('process_id'), exit_code=receipt.get('exit_code'),
                           exited_utc=receipt.get('exited_utc'), build=receipt['build'],
                           source_commit=receipt['source_commit'], metrics=rows,
                           inputs=[dict(path=str(p), exists=exists,
                                        bytes=len(b) if exists else None,
                                        sha256=hashlib.sha256(b).hexdigest() if exists else None)
                                   for p, b, exists in ((receipt_path, receipt_bytes, True),
                                                       (log_path, log_bytes, log_exists))])
    return dict(run=prefix, observed_utc=datetime.now(timezone.utc).isoformat(), roles=roles,
                qualification='Read-only log snapshot. Nonfinal receipts do not prove a process is live. '
                'Job and FX entries are capped pre-enqueue/callback observations, not complete damage or visual receipts. '
                'HP samples are later native observations, not unique per-job attribution. Refusal counts are logged '
                'samples, not all rejected packets. Fault entries precede original writes; they identify code '
                'boundaries, not verified peer ownership or the complete cause. Missing lines do not prove absence.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--run-prefix')
    parser.add_argument('--save', action='store_true', help='Save a uniquely named JSON snapshot on D:.')
    args = parser.parse_args()
    prefix = args.run_prefix
    if not prefix:
        prefix = json.loads((DEV/'manual-native-next-session.json').read_text(encoding='utf-8-sig'))['name']
    report = read_session(prefix)
    if args.save:
        stamp = datetime.now(timezone.utc).strftime('%Y%m%d-%H%M%S-%f')
        path = DEV/'logs'/f'{prefix}-numerical-summary-{stamp}.json'
        with path.open('x', encoding='utf-8') as stream:
            json.dump(report, stream, indent=2)
            stream.write('\n')
        report['saved_to'] = str(path)
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
