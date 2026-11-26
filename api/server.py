import argparse
import json
import os
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from threading import Event, Thread

from airlines import build_icons
from flights import LiveFlights, MOCK_FLIGHT
from radar import LiveRadar
from swim import SwimFeed
from weather import LiveWeather, MOCK_WEATHER


ICON_PATH = "/api/airline-icons/"
ICONS = build_icons()


class FlightRequestHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        path = self.path.partition("?")[0]
        if path == "/healthz":
            # The HTTP server can be healthy while the upstream feed is unavailable.
            self.send_bytes(HTTPStatus.OK, "application/json", b'{"status":"ok"}')
            return

        if path == "/api/current-flight":
            live = self.server.live_flights
            self.send_card(live.card if live else MOCK_FLIGHT)
            return

        if path == "/api/weather":
            live = self.server.live_weather
            self.send_card(live.card if live else MOCK_WEATHER)
            return

        if path == "/api/flight-map":
            live = self.server.live_flights
            snapshot = live.flight_map if live else None
            if snapshot is None:
                self.send_card({"status": "feed_unavailable"})
            else:
                self.send_bytes(HTTPStatus.OK, "application/json", json.dumps(snapshot).encode("utf-8"))
            return

        if path == "/api/radar":
            radar = self.server.live_radar
            body = radar.body if radar else None
            if body is None:
                self.send_card({"status": "feed_unavailable"})
            else:
                self.send_bytes(HTTPStatus.OK, "application/octet-stream", body)
            return

        if path.startswith(ICON_PATH):
            icon = ICONS.get(path[len(ICON_PATH):])
            if icon:
                content_type, pixels = icon
                self.send_bytes(HTTPStatus.OK, content_type, pixels)
                return

        self.send_error(HTTPStatus.NOT_FOUND)

    def send_card(self, card):
        status = HTTPStatus.OK
        if card["status"] in ("warming_up", "feed_unavailable"):
            status = HTTPStatus.SERVICE_UNAVAILABLE
        self.send_bytes(status, "application/json", json.dumps(card).encode("utf-8"))

    def send_bytes(self, status, content_type, body):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)


def main():
    parser = argparse.ArgumentParser(description="Serve flight cards, airline icons and weather.")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=os.getenv("PORT", "8000"))
    parser.add_argument("--live", action="store_true", help="Fetch flights and weather for the configured area.")
    parser.add_argument("--swim-config", type=Path, help="Optional private connection settings for FAA SWIM.")
    parser.add_argument("--lat", type=float, default=os.getenv("FLIGHT_LAT", "41.9786"),
                        help="Latitude (default: FLIGHT_LAT or ORD).")
    parser.add_argument("--lon", type=float, default=os.getenv("FLIGHT_LON", "-87.9048"),
                        help="Longitude (default: FLIGHT_LON or ORD).")
    parser.add_argument("--radius-nm", type=int, default=os.getenv("FLIGHT_RADIUS_NM", "75"),
                        help="Search radius (default: FLIGHT_RADIUS_NM or 75 nautical miles).")
    args = parser.parse_args()

    if not (-90 <= args.lat <= 90 and -180 <= args.lon <= 180):
        parser.error("latitude must be within [-90, 90] and longitude within [-180, 180]")
    if not 1 <= args.radius_nm <= 250:
        parser.error("radius must be between 1 and 250 nautical miles")

    live_flights = None
    live_weather = None
    live_radar = None
    swim = None
    if args.live:
        center = args.lat, args.lon
        if args.swim_config:
            try:
                swim = SwimFeed(args.swim_config, center, args.radius_nm)
            except (OSError, KeyError, TypeError, ValueError):
                parser.error("Could not load SWIM connection settings")
            if not swim.jar.is_file():
                parser.error("Place the FAA JumpStart JAR beside the SWIM config as solace-jms.jar")
            if swim.blocklist_ids() is None:
                print("TFMS routes are waiting for the current IndustryLADD list.", flush=True)
        live_flights = LiveFlights(center, args.radius_nm, os.getenv("ADSB_LOL_API_KEY"),
                                   airlabs_key=os.getenv("AIRLABS_API_KEY"), swim=swim)
        live_weather = LiveWeather(center)
        live_radar = LiveRadar(center)
    with ThreadingHTTPServer((args.host, args.port), FlightRequestHandler) as server:
        server.live_flights = live_flights
        server.live_weather = live_weather
        server.live_radar = live_radar
        stop = Event()
        mode = "live" if args.live else "mock"
        print(f"Serving {mode} flights and weather on {args.host}:{server.server_port}", flush=True)
        if args.live:
            if swim is not None:
                Thread(target=swim.run, args=(stop,), daemon=True).start()
            Thread(target=live_flights.run, args=(stop,), daemon=True).start()
            Thread(target=live_weather.run, args=(stop,), daemon=True).start()
            if live_radar.available:
                Thread(target=live_radar.run, args=(stop,), daemon=True).start()
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
        finally:
            stop.set()
            if swim is not None:
                swim.close()


if __name__ == "__main__":
    main()
