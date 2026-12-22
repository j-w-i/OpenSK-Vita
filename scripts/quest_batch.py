#!/usr/bin/env python3
"""quest_batch.py --out DIR [--sim SIM] [--save SAVE] [--frames N] [--jobs 2] QUEST... (or --list FILE of names)

Plays each quest in a run of its own with the test player (OSK_BOT=mq:QUEST) and prints one line per quest: what began it,
how many stages were forced, what was handed to the player, and why it stood still. Logs stay in DIR/QUEST.log."""
import argparse
import concurrent.futures as cf
import os
import re
import subprocess


def summary(log, quest):
    s = open(log, errors='replace').read()
    n = lambda p: len(re.findall(p, s))
    done = 'done' if 'MAIN QUEST COMPLETE' in s else 'not done'
    secs = re.findall(r'mq: (?:MAIN QUEST COMPLETE after )?(\d+) s', s)
    forced = re.findall(r'mq: FORCED \S+ ([^:(\n]+?)(?: \(|:)', s)
    lost = n(r'\bFELL out of the world')
    return '\t'.join(map(str, (quest, done, 'started by the run' if n('mq: STARTS') else 'by itself', 'forced %d' % n('mq: FORCED'), ' '.join(x.replace(' -> ', '>') for x in forced),
                               'rests' if n('mq: RESTS') else 'no start' if n('does not start\\b(?!:)') else '', 'gives %d' % n('mq: GIVES'), 'assists %d' % n('mq: ASSIST'), 'fell %d' % lost, '%s s' % (secs[-1] if secs else '?'))))


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--out', required=True)
    p.add_argument('--sim', default='build/host/engine/app/osk-sim')
    p.add_argument('--save', default=os.path.expanduser('~/.opensk/saves/after_dragon_rising.sav'))
    p.add_argument('--data', default=os.path.expanduser('~/OpenSK-Vita-data-v10/'))
    p.add_argument('--frames', type=int, default=150000)
    p.add_argument('--jobs', type=int, default=2)
    p.add_argument('--timeout', type=int, default=600)
    p.add_argument('--list')
    p.add_argument('quests', nargs='*')
    a = p.parse_args()
    quests = a.quests + (open(a.list).read().split() if a.list else [])
    os.makedirs(a.out, exist_ok=True)

    def run(q):
        log = os.path.join(a.out, q + '.log')
        env = dict(os.environ, OSK_BOT='mq:' + q, OSK_VISUAL_TIMEOUT_S='0.05', OSK_MQ_QUIT='1', OSK_QUEST_TRACE='1')
        with open(log, 'wb') as f:
            try:
                rc = subprocess.run(['nice', '-n', '5', a.sim, '--data', a.data, '--load', a.save, '--frames', str(a.frames), '--fast', '--audio-volume', '0'],
                                    env=env, stdout=f, stderr=subprocess.STDOUT, timeout=a.timeout).returncode
            except subprocess.TimeoutExpired:
                rc = 'timeout'
        return summary(log, q) + ('' if rc == 0 else '\trc %s' % rc)

    with cf.ThreadPoolExecutor(a.jobs) as ex, open(os.path.join(a.out, 'summary.tsv'), 'a') as f:
        for line in ex.map(run, quests):
            print(line, flush=True)
            f.write(line + '\n')


if __name__ == '__main__':
    main()
