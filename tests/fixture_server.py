"""Loopback fixtures for exercising the Windows executable."""
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import sys


class FixtureHandler(SimpleHTTPRequestHandler):
    def do_GET(self):
        if self.path != "/download":
            return super().do_GET()
        body = b"Vibe Browser smoke fixture"
        filename = f"vibe-smoke-{self.server.server_port}.txt"
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Content-Disposition", f'attachment; filename="{filename}"')
        self.end_headers()
        self.wfile.write(body)

    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        super().end_headers()


if __name__ == "__main__":
    root = Path(__file__).parent / "fixtures"
    handler = partial(FixtureHandler, directory=root)
    with ThreadingHTTPServer(("127.0.0.1", int(sys.argv[1])), handler) as server:
        server.serve_forever()
