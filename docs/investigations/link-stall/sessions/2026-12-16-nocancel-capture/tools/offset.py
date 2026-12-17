import sys, struct
sys.path.insert(0, __import__('os').path.dirname(__file__))
from loss_scan import records, local, MAGIC
path, dev = sys.argv[1], int(sys.argv[2])
last_seq = None; last_t = None; prev_off = None; changes = []; pairs = 0
for r in records(path):
    if r['dev'] != dev: continue
    p = r['payload']
    if r['ep'] == 0x82 and r['typ'] == 'C' and len(p) >= 32 and p[:8] == MAGIC and struct.unpack('<H', p[10:12])[0] == 1:
        last_seq = struct.unpack('<Q', p[24:32])[0]; last_t = r['t']
    elif r['ep'] == 0x01 and r['typ'] == 'S' and len(p) >= 4 and last_seq is not None:
        off = struct.unpack('<I', p[:4])[0] - last_seq; pairs += 1
        if prev_off is not None and off != prev_off:
            changes.append('%s offset %d -> %d (seq %d)' % (local(r['t']), prev_off, off, last_seq))
        prev_off = off; last_seq = None
print(pairs, 'completion/submit pairs'); print('\n'.join(changes) or 'offset constant')
