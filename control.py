#!/usr/bin/python3
"""Clevo P751DM2. Pair updates are valid for six seconds in the driver."""
import json
import os
import signal
import socket
import sys
import time
from pathlib import Path

DEVICE = Path('/sys/devices/platform/clevo_p751dm2_fan')
CONFIG = Path('/etc/p751-fan/curves.json')
CHANNELS = ('cpu', 'gpu')


def validate(cfg):
    if set(cfg) != set(CHANNELS):
        raise ValueError('expected cpu and gpu')
    for key, limit in zip(CHANNELS, (88, 82)):
        c = cfg[key]
        if set(c) != {'enabled', 'release_c', 'points'} or type(c['enabled']) is not bool:
            raise ValueError(key)
        points = c['points']
        if type(c['release_c']) is not int or not 2 <= len(points) <= 20:
            raise ValueError(key)
        last, duty = c['release_c'], 31
        if not 35 <= last <= 65:
            raise ValueError('unsafe release threshold')
        for t, p in points:
            if type(t) is not int or type(p) is not int or not (last < t <= limit and duty <= p <= 100 and p >= 32):
                raise ValueError('invalid temperature or duty curve: ' + key)
            last, duty = t, p
        if duty != 100 or points[0][0] > limit - 10:
            raise ValueError('curve must reach 100% and start early enough')
    return cfg


def target(c, temp, previous):
    if not c['enabled'] or temp <= c['release_c']:
        return 0
    pts = c['points']
    if temp < pts[0][0]:
        return previous
    duty = pts[-1][1]
    for (a, p), (b, q) in zip(pts, pts[1:]):
        if temp <= b:
            duty = p + (q - p) * (temp - a) / (b - a)
            break
    # Only raise a manual setpoint. The EC handles the descent.
    return max(previous, round(duty * 255 / 100))


def sensors():
    paths = {}
    for d in Path('/sys/class/hwmon').glob('hwmon*'):
        name = (d / 'name').read_text().strip()
        if name in ('coretemp', 'nouveau', 'clevo_p751dm2'):
            if name in paths:
                raise RuntimeError('ambiguous sensor ' + name)
            paths[name] = d
    cpu, gpu = paths['coretemp'], paths['nouveau']
    if (cpu / 'temp1_label').read_text().strip() != 'Package id 0' or (gpu / 'device').resolve().name != '0000:01:00.0':
        raise RuntimeError('unexpected sensor identity')
    return cpu, gpu, paths['clevo_p751dm2']


def read(paths):
    cpu, gpu, fans = paths
    temps = [int((d / 'temp1_input').read_text()) / 1000 for d in (cpu, gpu)]
    rpm = [int((fans / f'fan{i}_input').read_text()) for i in (1, 2)]
    pwm = [int((fans / f'pwm{i}').read_text()) for i in (1, 2)]
    if not (all(5 <= t <= 110 for t in temps) and all(500 <= x <= 8000 for x in rpm)
            and all(20 <= x <= 255 for x in pwm)):
        raise RuntimeError(f'invalid sensors {temps=} {rpm=} {pwm=}')
    return temps, rpm, pwm


def send(pair):
    (DEVICE / 'lease').write_text('%d %d\n' % tuple(pair))


def notify(message):
    address = os.getenv('NOTIFY_SOCKET')
    if address:
        if address.startswith('@'):
            address = '\0' + address[1:]
        with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as sock:
            sock.sendto(message.encode(), address)


def run():
    cfg = validate(json.loads(CONFIG.read_text()))
    paths = sensors()
    previous = [0, 0]
    low = [0, 0]
    last = time.monotonic()
    print('Sensors validated', read(paths), flush=True)
    while True:
        now = time.monotonic()
        if now - last > 4:
            raise RuntimeError('stale sampling interval')
        last = now
        temps, rpm, pwm = read(paths)
        pair = [target(cfg[k], temps[i], previous[i]) for i, k in enumerate(CHANNELS)]
        for i in range(2):
            low[i] = low[i] + 1 if pwm[i] + 5 < previous[i] else 0
            if low[i] >= 3:
                raise RuntimeError('EC duty did not track target')
        if pair != previous:
            print(f'{temps=} {rpm=} {pwm=} requested={pair}', flush=True)
        if any(pair) or any(previous):
            send(pair)
        notify('READY=1\nWATCHDOG=1\nSTATUS=CPU %.1f C %d RPM, GPU %.1f C %d RPM, requested PWM %s'
               % (temps[0], rpm[0], temps[1], rpm[1], pair))
        previous = pair
        time.sleep(1)


def stop(*_):
    raise SystemExit(0)


if __name__ == '__main__':
    if sys.argv[1:] == ['--auto']:
        send([0, 0])
    elif sys.argv[1:] == ['--check']:
        print(validate(json.loads(CONFIG.read_text())), read(sensors()))
    elif len(sys.argv) == 1:
        signal.signal(signal.SIGTERM, stop)
        try:
            run()
        finally:
            send([0, 0])
    else:
        raise SystemExit('expected --auto, --check or no arguments')
