"""A sparring captain for testing the client alone (development only).

A round needs a captain on each team. This joins a Promod server over HTTP,
takes the team with fewer captains, claims a drafted hull and readies up, so
one real client can play a round. It never connects to the battle, so its
ship keeps its helm and drifts.

    python3 client/dev/dummy_captain.py [http://127.0.0.1:27960] [--password X]
"""
from __future__ import annotations

import argparse
import json
import secrets
import time
import urllib.error
import urllib.request


def post(base: str, path: str, body: dict, token: str | None = None) -> dict:
    headers = {'Content-Type': 'application/json'}
    if token:
        headers['X-Promod-Session'] = token
    request = urllib.request.Request(base + path, json.dumps(body).encode(), headers, method='POST')
    try:
        with urllib.request.urlopen(request, timeout=10) as reply:
            return json.loads(reply.read())
    except urllib.error.HTTPError as error:
        return json.loads(error.read() or b'{}')


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    parser.add_argument('server', nargs='?', default='http://127.0.0.1:27960')
    parser.add_argument('--name', default='Sparring dummy')
    parser.add_argument('--password', default='')
    args = parser.parse_args()
    base = args.server.rstrip('/')
    key = 'dummy-' + secrets.token_hex(8)
    token, team, last = None, None, None
    while True:
        if token is None:
            body = dict(protocol=3, name=args.name, flag=0, key=key)
            if args.password:
                body['password'] = args.password
            joined = post(base, '/promod/join', body)
            if not joined.get('ok'):
                print('join refused:', joined.get('error'))
                time.sleep(5)
                continue
            token, team = joined['token'], None
            print('joined as', joined['name'])
        state = post(base, '/promod/call', dict(action='state'), token)
        if not state.get('ok', True) or 'phase' not in state:
            print('session ended:', state.get('error'))
            token = None
            continue
        if state.get('seat') is None:
            seated = [t.get('seated', 0) for t in state.get('teams', [{}, {}])]
            team = 0 if seated[0] < seated[1] else 1
            post(base, '/promod/call', dict(action='seat', team=team), token)
        phase = state['phase']
        if phase != last:
            print(time.strftime('%H:%M:%S'), 'phase', phase, 'team', state.get('seat'))
            last = phase
        if phase == 'loadout':
            picks = ((state.get('draft') or {}).get('picks') or [[], []])[state.get('seat') or 0]
            if picks:
                hull = picks[-1] if isinstance(picks[-1], str) else picks[-1].get('preset')
                post(base, '/promod/call', dict(action='claim', hull=hull), token)
            post(base, '/promod/call', dict(action='ready'), token)
        time.sleep(1)


if __name__ == '__main__':
    main()
