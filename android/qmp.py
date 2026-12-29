"""Looks at and touches a T399 that run-test.sh started with -qmp tcp:127.0.0.1:4444,server,nowait.

  qmp.py shot <file.png>          save the screen
  qmp.py tap <x> <y>              touch a point
  qmp.py swipe <x1> <y1> <x2> <y2>
  qmp.py key <name>               home, ac_back, menu, power, volumeup, ...
Needs `adb forward tcp:4444 tcp:4444`; ADB holds the adb command to use.
"""
import json, os, shlex, socket, struct, subprocess, sys, time, zlib

W, H, DIR = 480, 800, '/data/local/tmp/le/'
sock = socket.create_connection(('127.0.0.1', 4444), 10)
lines = sock.makefile('r', encoding='utf8')

def cmd(name, **args):
    sock.sendall(json.dumps({'execute': name, 'arguments': args}).encode() + b'\n')
    while True:
        r = json.loads(lines.readline())
        if 'error' in r: sys.exit(r['error']['desc'])
        if 'return' in r: return r['return']

def move(x, y, *more):
    axis = lambda a, v, n: {'type': 'abs', 'data': {'axis': a, 'value': round(v * 32767 / (n - 1))}}
    cmd('input-send-event', events=[axis('x', x, W), axis('y', y, H), *more])

def finger(down): return {'type': 'btn', 'data': {'button': 'left', 'down': down}}

def shot(out):
    """Reads the file named by the board's frames= option, laid out as in qemu/frames.h."""
    subprocess.run([*shlex.split(os.environ['ADB']), 'pull', DIR + 'frames', out + '.raw'], check=True, stdout=subprocess.DEVNULL)
    with open(out + '.raw', 'rb') as f: d = f.read()
    os.remove(out + '.raw')
    magic, w, h, count = struct.unpack_from('<4I', d)
    if magic != 0x4246454c: sys.exit('no frame yet')
    chunk = lambda k, b: struct.pack('>I', len(b)) + k + b + struct.pack('>I', zlib.crc32(k + b))
    rows = b''.join(b'\0' + d[4096 + y * w * 4:4096 + (y + 1) * w * 4] for y in range(h))
    with open(out, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))
    print('changes so far:', count // 2)

json.loads(lines.readline())
cmd('qmp_capabilities')
what, *a = sys.argv[1:]
if what == 'shot': shot(a[0])
elif what == 'key':
    for down in (True, False):
        cmd('input-send-event', events=[{'type': 'key', 'data': {'down': down, 'key': {'type': 'qcode', 'data': a[0]}}}])
        time.sleep(.1)
else:
    p = list(map(float, a))
    x, y, x2, y2 = p if what == 'swipe' else p * 2
    move(x, y, finger(True))
    steps = 20 if what == 'swipe' else 1
    for i in range(1, steps + 1):
        time.sleep(.02 if steps > 1 else .1)
        if steps > 1: move(x + (x2 - x) * i / steps, y + (y2 - y) * i / steps)
    move(x2, y2, finger(False))
