import sys, struct, time
sys.path.insert(0, __import__('os').path.dirname(__file__))
from loss_scan import records, describe, local, MAGIC
path, dev, t0, t1 = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
def secs(hms):
    h, m, s = hms.split(':'); return int(h)*3600 + int(m)*60 + float(s)
lo, hi = secs(t0), secs(t1)
prev_cmd = None; prev_seq = None; n = 0; odd = []
for r in records(path):
    if r['dev'] != dev: continue
    lt = time.localtime(r['t']); s = lt.tm_hour*3600 + lt.tm_min*60 + lt.tm_sec + r['t'] % 1
    if s < lo: continue
    if s > hi: break
    n += 1
    p = r['payload']
    if r['ep'] == 0x01 and r['typ'] == 'S' and len(p) >= 4:
        c = struct.unpack('<I', p[:4])[0]
        if prev_cmd is not None and c != prev_cmd + 1: odd.append('session cmd counter %x -> %x at %s' % (prev_cmd, c, local(r['t'])))
        prev_cmd = c
    if r['ep'] == 0x82 and r['typ'] == 'C':
        if r['length'] != 4096 or r['status'] != 0: odd.append('IN completion ' + describe(r))
        if len(p) >= 32 and p[:8] == MAGIC:
            t = struct.unpack('<H', p[10:12])[0]; seq = struct.unpack('<Q', p[24:32])[0]
            if t != 1: odd.append('non-DATA frame ' + describe(r))
            elif prev_seq is not None and seq != prev_seq + 1: odd.append('seq %d -> %d at %s' % (prev_seq, seq, local(r['t'])))
            if t == 1: prev_seq = seq
        else: odd.append('IN without frame header ' + describe(r))
    if r['ep'] not in (0x01, 0x82): odd.append('other endpoint ' + describe(r))
print(n, 'records in window'); print('\n'.join(odd[:40]) or 'nothing odd')
