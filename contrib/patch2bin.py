#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Turn the BCM4773 patch into memory images: patch2bin.py PATCH OUTDIR
Writes one ADDRESS.bin per continuous region and prints the map."""
import re, sys, os
t = open(sys.argv[1], 'rb').read()
b = bytes.fromhex(re.search(rb'<Blob=([0-9A-Fa-f\s]+)>', t)[1].decode())
o, recs = 0, []
while o < len(b):
    kind, n = b[o], int.from_bytes(b[o + 1:o + 3], 'little')
    d = b[o + 3:o + 3 + n]; o += 3 + n
    if kind == 0xf1:
        recs.append((int.from_bytes(d[:4], 'little'), d[4:]))
    else:
        print('record %#x: %s' % (kind, ' '.join('%08x' % int.from_bytes(d[i:i + 4], 'little') for i in range(0, n, 4))))
regions = []
for a, d in sorted(recs):
    if regions and regions[-1][0] + len(regions[-1][1]) == a: regions[-1][1] += d
    else: regions.append([a, bytearray(d)])
for a, d in regions:
    open(os.path.join(sys.argv[2], '%08x.bin' % a), 'wb').write(d)
    print('%08x-%08x %7d bytes' % (a, a + len(d), len(d)))
