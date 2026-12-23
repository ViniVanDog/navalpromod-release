"""A lobby process for the tests: started with its command, waited for
until /promod/info answers, asked over HTTP from any 127.x.y.z address,
stopped with SIGTERM (killed after 15 s)."""
import http.client
import json
import signal
import subprocess
import time
from pathlib import Path

SERVER = Path(__file__).resolve().parents[1]


class Lobby:
    def __init__(self, label, command, port, folder, cwd=SERVER, wait=60):
        self.label, self.port = label, port
        self.log = open(folder / 'log.txt', 'w')
        self.process = subprocess.Popen(command, cwd=cwd, stdout=self.log, stderr=subprocess.STDOUT)
        deadline = time.monotonic() + wait
        while True:
            try:
                if self.request('GET', '/promod/info', ip='127.0.0.1')[0] == 200:
                    return
            except OSError:
                pass
            if self.process.poll() is not None or time.monotonic() > deadline:
                raise SystemExit(f'{label} did not start; see {folder / "log.txt"}')
            time.sleep(0.2)

    def request(self, method, path, body=None, *, ip, token=None, raw=None, headers=None, timeout=10):
        connection = http.client.HTTPConnection('127.0.0.1', self.port, timeout=timeout, source_address=(ip, 0))
        sent = dict(headers or {})
        if token is not None:
            sent['X-Promod-Session'] = token
        data = raw if raw is not None else (json.dumps(body).encode() if body is not None else None)
        connection.request(method, path, data, sent)
        response = connection.getresponse()
        payload = response.read()
        connection.close()
        kind = response.getheader('Content-Type', '')
        value = json.loads(payload) if kind.startswith('application/json') and payload else payload
        return response.status, value, response.headers.get_all('Cache-Control')

    def stop(self):
        self.process.send_signal(signal.SIGTERM)
        try:
            self.process.wait(15)
        except subprocess.TimeoutExpired:
            self.process.kill()
        self.log.close()
