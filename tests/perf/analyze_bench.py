# Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
#
# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program; if not, write to the Free Software Foundation, Inc.,
# 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
#

import re
import sys

PATH = sys.argv[1] if len(sys.argv) > 1 else r'build\Debug\ad\benchmark.log'
COUNT = int(sys.argv[2]) if len(sys.argv) > 2 else 4

HEAD = re.compile(r'^#\s*rt_bench\s+(.*?)\s+demo=(\S+)\s+frames=(\d+)\s+seconds=([0-9.]+)\s+fps=([0-9.]+)\s+interrupted=(\d+)')
SLOT = re.compile(r'^cpu\.slot\s+(.+?)\s+avg_ms=([0-9.]+)\s+max_ms=([0-9.]+)')
SET = re.compile(r'^settings\s+(.*)$')

SLOTS = ['frame', 'qrDrawFrame']

blocks = []
cur = None

try:
    handle = open(PATH, 'r', encoding='utf-8', errors='replace')
except OSError as error:
    sys.exit(f'cannot open {PATH}: {error}')

with handle:
    for line in handle:
        m = HEAD.match(line)
        if m:
            if cur:
                blocks.append(cur)
            cur = {
                'stamp': m.group(1), 'demo': m.group(2), 'frames': int(m.group(3)),
                'seconds': float(m.group(4)), 'fps': float(m.group(5)),
                'reach': '?', 'reach_dynamic': '?', 'vid': '?',
                'gi': '?', 'dtal_groups': '?', 'dtal_spacing': '?', 'dtal_maxgroups': '?',
                'slots': {},
            }
            continue
        if cur is None:
            continue
        m = SET.match(line)
        if m:
            body = m.group(1)
            for key, pattern in (('reach', r'rt_light_reach_static=(\S+)'),
                                 ('reach_dynamic', r'rt_light_reach_dynamic=(\S+)'),
                                 ('gi', r'rt_gi_level=(\S+)'),
                                 ('dtal_groups', r'rt_dtal_groups=(\S+)'),
                                 ('dtal_spacing', r'rt_dtal_spacing=(\S+)'),
                                 ('dtal_maxgroups', r'rt_dtal_maxgroups=(\S+)'),
                                 ('vid', r'vid=(\S+)')):
                mm = re.search(pattern, body)
                if mm:
                    cur[key] = mm.group(1)
            continue
        m = SLOT.match(line)
        if m:
            cur['slots'][m.group(1).strip()] = (float(m.group(2)), float(m.group(3)))

if cur:
    blocks.append(cur)

if not blocks:
    sys.exit(f'no rt_bench blocks in {PATH}')

print(f'{PATH}: {len(blocks)} block(s), showing the last {min(COUNT, len(blocks))}')
print()

header = f"{'#':>3} {'stamp':19} {'demo':18} {'reach':>5} {'gi':>4} {'dtal':>12} {'frames':>7} {'sec':>6} {'wallfps':>7} " + \
         ' '.join(f'{name[:12]:>12}' for name in SLOTS)

print(header)
for i, b in enumerate(blocks[-COUNT:], start=len(blocks) - min(COUNT, len(blocks))):
    dtal = f"{b['dtal_groups']}/{b['dtal_spacing']}/{b['dtal_maxgroups']}"
    row = (f"{i:>3} {b['stamp']:19} {b['demo'][:18]:18} {b['reach']:>5} {b['gi']:>4} {dtal:>12} "
           f"{b['frames']:>7} {b['seconds']:>6.1f} {b['fps']:>7.1f} ")
    for name in SLOTS:
        value = b['slots'].get(name)
        row += f"{(value[0] if value else float('nan')):>12.2f} "
    print(row)

print()
print('columns are cpu.slot averages, ms; "reach" is rt_light_reach_static; compare blocks with the same')
print('demo, vid, reach, GI level and DTAL settings only.')
