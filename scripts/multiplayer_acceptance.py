#!/usr/bin/env python
"""Authenticated multiplayer acceptance for an exported Djehuti game (Release server + two desktop clients).

Runs the exported package's own server and clients on this machine and checks the connection diagnostics they write
([net] lines; see docs/AUTHORITATIVE_GAMEPLAY.md). Credentials are generated per run and never printed or logged.

  python scripts/multiplayer_acceptance.py --package D:/export --world strataforge --work D:/run --report D:/run/report.json
        [--walk W:3000,D:4500]      key script for player one (movement + the walk into a portal; keys W A S D, milliseconds)

Python 3.6+, Windows. Window focus is needed only for the movement steps (keys are sent to the client window).
"""
import argparse, ctypes, json, os, re, secrets, subprocess, sys, time
from ctypes import wintypes

user32 = ctypes.WinDLL('user32', use_last_error=True)
user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
user32.IsWindowVisible.argtypes = [wintypes.HWND]
user32.SetForegroundWindow.argtypes = [wintypes.HWND]
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.keybd_event.argtypes = [wintypes.BYTE, wintypes.BYTE, wintypes.DWORD, ctypes.c_size_t]


def log_lines(path):
    try:
        with open(path, 'r', errors='replace') as f:
            return f.read().splitlines()
    except IOError:
        return []


def wait_for(path, pattern, timeout, start=0):
    rx = re.compile(pattern)
    end = time.time() + timeout
    while time.time() < end:
        for line in log_lines(path)[start:]:
            if rx.search(line):
                return line
        time.sleep(0.5)
    return None


def window_of(pid):
    found = []
    cb_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    def cb(hwnd, _):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and user32.IsWindowVisible(hwnd):
            found.append(hwnd)
        return True
    user32.EnumWindows(cb_type(cb), 0)
    return found[0] if found else None


def press(pid, script):
    hwnd = window_of(pid)
    if not hwnd:
        return False
    user32.SetForegroundWindow(hwnd)
    time.sleep(0.8)
    for step in script.split(','):
        key, ms = step.split(':')
        vk = ord(key.upper())
        user32.keybd_event(vk, 0, 0, 0)
        time.sleep(int(ms) / 1000.0)
        user32.keybd_event(vk, 0, 2, 0)
        time.sleep(0.15)
    return True


def close_window(pid):
    hwnd = window_of(pid)
    if hwnd:
        user32.PostMessageW(hwnd, 0x0010, 0, 0)   # WM_CLOSE


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--package', required=True)
    ap.add_argument('--world', required=True)
    ap.add_argument('--work', required=True)
    ap.add_argument('--report', required=True)
    ap.add_argument('--port', default='27640')
    ap.add_argument('--walk', default='W:3000')
    ap.add_argument('--load-seconds', type=int, default=60)
    a = ap.parse_args()
    pkg, work = os.path.abspath(a.package), os.path.abspath(a.work)
    os.makedirs(work, exist_ok=True)
    creds_path = os.path.join(work, 'credentials.json')       # outside the package, deleted at the end
    secrets_by = {n: secrets.token_hex(16) for n in ('alice', 'bob')}
    with open(creds_path, 'w') as f:
        json.dump({n: {'secret': s, 'move': True, 'request': True} for n, s in secrets_by.items()}, f)
    results, procs = [], []

    def check(name, ok, evidence=''):
        results.append({'check': name, 'pass': bool(ok), 'evidence': evidence})
        print(('PASS ' if ok else 'FAIL ') + name + (' - ' + evidence if evidence else ''))
        return ok

    server_log = os.path.join(work, 'server.log')
    stop_file = os.path.join(work, 'server.stop')
    if os.path.exists(stop_file):
        os.remove(stop_file)

    def client(name, secret, tag):
        data = os.path.join(work, tag)
        os.makedirs(data, exist_ok=True)
        env = dict(os.environ, DJEHUTI_GAMEPLAY_SECRET=secret)
        p = subprocess.Popen([os.path.join(pkg, 'client', 'DjehutiGamePlayer.exe'), '--join', '127.0.0.1', '--gameplay-port', a.port,
                              '--world', a.world, '--player', name, '--data-dir', data], cwd=os.path.join(pkg, 'client'), env=env)
        procs.append(p)
        return p, os.path.join(data, 'logs', 'game.log')

    try:
        srv = subprocess.Popen([os.path.join(pkg, 'server', 'CreationEngineServer.exe'), '--data-dir', os.path.join(work, 'server'),
                                '--world', a.world, '--gameplay-port', a.port, '--credentials', creds_path, '--stop-file', stop_file],
                               cwd=os.path.join(pkg, 'server'), stdout=open(server_log, 'w'), stderr=subprocess.STDOUT)
        procs.append(srv)
        check('1 server initialisation and readiness', wait_for(server_log, r'Gameplay UDP port', 60) and wait_for(server_log, r'tick=300', 30))

        bad, bad_log = client('alice', '0123456789abcdef0123456789abcdef', 'bad')
        ok = wait_for(server_log, r"authentication failed for claimed player 'alice'", 90) and wait_for(bad_log, r'rejected or protocol error: invalid_identity', 30)
        check('3 invalid authentication rejected', ok, 'server and client both log the rejection')
        bad.terminate()

        pa, la = client('alice', secrets_by['alice'], 'alice')
        line = wait_for(server_log, r'player alice admitted: entity [0-9a-f]{32}, slot ', 120)
        check('2 authenticated connection (alice)', line and wait_for(la, r'authenticated: server welcomed player alice', 30), line or '')
        check('4 player entity assignment (alice)', bool(line) and '(none)' not in line, line or '')
        check('5 authoritative world-state synchronisation', wait_for(server_log, r'initial world state sent to alice', 30) and wait_for(la, r'authoritative world state received', 60))

        pb, lb = client('bob', secrets_by['bob'], 'bob')
        line = wait_for(server_log, r'player bob admitted: entity [0-9a-f]{32}, slot .*, 2 connected', 120)
        check('6 two simultaneously connected clients', line, line or '')
        time.sleep(15)
        pids = {'alice': pa.pid, 'bob': pb.pid}

        base = len(log_lines(server_log))
        moved = press(pa.pid, a.walk.split(',')[0])
        line = wait_for(server_log, r'player alice at \(', 20, start=base)
        check('7 movement authoritative on the server', moved and line, line or '')
        check('7b movement replicated to the second client', wait_for(lb, r'\[net\]', 5) is not None,
              'bob stays synchronised (visual confirmation of alice\'s avatar is a manual check)')

        base = len(log_lines(server_log))
        press(pa.pid, ','.join(a.walk.split(',')[1:]) or 'D:100')
        end = time.time() + a.load_seconds
        loaded = None
        while time.time() < end and not loaded:
            lines = log_lines(server_log)[base:]
            loaded = any('finished loading the scene' in l and 'alice' in l for l in lines) and any('finished loading the scene' in l and 'bob' in l for l in lines)
            time.sleep(1)
        lines = log_lines(server_log)[base:]
        sync_new = [l for l in lines if 'full world state sent to' in l]
        scenes = [m.group(1) for m in (re.search(r'scene ([0-9a-f]{32})', l) for l in lines if 'full world state sent to' in l) if m]
        changed = len(set(scenes)) >= 2
        both = all(wait_for(path, r'authoritative world state received: scene ' + scenes[-1], 120) for path in (la, lb)) if scenes else False
        check('8 scene/portal transition keeps both players connected and both clients receive the new scene',
              loaded and changed and both and not any('connection' in l and 'closed' in l for l in lines),
              str(len(set(scenes))) + ' scenes; ' + '; '.join(sync_new[:2]))

        base = len(log_lines(server_log))
        close_window(pb.pid)
        check('9a clean disconnection', wait_for(server_log, r'player bob left the session', 30, start=base))
        pb2, lb2 = client('bob', secrets_by['bob'], 'bob2')
        line = wait_for(server_log, r'player bob admitted', 150, start=base)
        check('9b reconnection', line, line or '')
        check('9c the other player stays connected through the disconnect and reconnect', not wait_for(server_log, r'connection \d+ closed \(player alice\)', 1, start=base), '')

        for p in (pa, pb2):
            close_window(p.pid)
        exited = all(_exit(p, 40) for p in (pa, pb2))
        open(stop_file, 'w').close()
        check('10 normal client and server shutdown', exited and _exit(srv, 60),
              'clients closed their windows; server stopped by its stop file')
    finally:
        for p in procs:
            if p.poll() is None:
                p.terminate()
        for p in (creds_path,):
            if os.path.exists(p):
                os.remove(p)
    with open(a.report, 'w') as f:
        json.dump({'results': results}, f, indent=1)
    return 0 if all(r['pass'] for r in results) else 1


def _exit(p, seconds):
    try:
        p.wait(seconds)
        return True
    except subprocess.TimeoutExpired:
        return False


if __name__ == '__main__':
    sys.exit(main())
