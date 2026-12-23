"""The client's own lobby code (client/loader/LobbySession.cs, ArenaPack.cs)
against the C++ lobby:

- Ana and Bea join through the client's join body and answer rules, take a
  team each, and play the draft as the panel's buttons would (the first
  offered pick or claim), open a hull's equipment and ready up;
- both are handed the same battle, with host, port, password parts and their
  lobby name, each hand-off once;
- the arena pack downloads from the joined server, decodes, and a second
  client takes it from the cache;
- an admin kick ends Ana's session and her client says so; Bea leaves and
  her old session is refused.

    python3 tools/client_session.py    (from server/; builds client/tests first)

Needs gamedata/, arenas/, native/bin/promod-battle and lobby/bin/promod-server.
"""
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]
CLIENT_TESTS = SERVER.parent / 'client' / 'tests'
sys.path.insert(0, str(SERVER / 'tools'))

from e2e_round import config  # noqa: E402
from lobby_process import Lobby  # noqa: E402


def run(label, command, port, results):
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        cfg = config(folder, port, SERVER / 'native/bin/promod-battle', maps='santos@coastal')
        lobby = Lobby(label, command + ['-c', str(cfg)], port, folder)
        token = folder / 'state' / 'admin.token'
        try:
            done = subprocess.run(['dotnet', str(CLIENT_TESTS / 'bin' / 'promod-client-tests.dll'),
                                   '--lobby', f'http://127.0.0.1:{port}', '--admin', f'http://127.0.0.1:{port + 9}']
                                  # The lobby's admin port wants the host's token.
                                  + (['--admin-token', token.read_text().strip()] if token.exists() else []),
                                  capture_output=True, text=True, timeout=400)
            output = '\n'.join(line for line in done.stdout.splitlines() if not line.startswith('log: '))
            results[label] = (done.returncode, output + done.stderr,
                              (folder / 'log.txt').read_text(errors='replace')[-3000:] if done.returncode else '')
        finally:
            lobby.stop()


def main():
    build = subprocess.run(['dotnet', 'build', str(CLIENT_TESTS / 'Promod.Client.Tests.csproj'), '-c', 'Release',
                            '-o', str(CLIENT_TESTS / 'bin'), '-v', 'quiet', '-nologo'], capture_output=True, text=True)
    if build.returncode:
        print(build.stdout + build.stderr, file=sys.stderr)
        return 1
    results = {}
    lobbies = [('c++', [str(SERVER / 'lobby/bin/promod-server')], 29600)]
    threads = [threading.Thread(target=run, args=(label, command, port, results)) for label, command, port in lobbies]
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join()
    failed = 0
    for label, _, _ in lobbies:
        code, output, log = results.get(label, (1, 'did not run', ''))
        print(f'--- {label}\n{output.strip()}')
        if code:
            failed += 1
            print(f'--- {label} lobby log\n{log}', file=sys.stderr)
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
