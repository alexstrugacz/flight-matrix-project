import argparse
import json
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


MOCK_FLIGHT = {
    "callsign": "UAL123",
    "origin": "ORD",
    "destination": "SFO",
    "altitude_ft": 28000,
    "groundspeed_kt": 462,
}


class FlightRequestHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        path = self.path.partition("?")[0]
        if path != "/api/current-flight":
            self.send_error(HTTPStatus.NOT_FOUND)
            return

        body = json.dumps(MOCK_FLIGHT).encode("utf-8")
        self.send_response(HTTPStatus.OK)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)


def main():
    parser = argparse.ArgumentParser(description="Serve sample flight data.")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8000)
    args = parser.parse_args()

    with ThreadingHTTPServer((args.host, args.port), FlightRequestHandler) as server:
        print(f"Serving sample flight data on {args.host}:{server.server_port}", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
