import json
import math
import re
from collections import deque
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
from email.utils import parsedate_to_datetime
from http.client import HTTPException
from threading import Lock
from time import monotonic
from unicodedata import normalize
from urllib.error import HTTPError
from urllib.request import Request, urlopen

from airlines import AIRLINES, FALLBACK_ICON


ADSB_URL = "https://api.adsb.lol/v2/point"
ROUTE_URL = "https://api.adsbdb.com/v0/callsign"
REFRESH_SECONDS = 300
ROTATION_SECONDS = 30
FLIGHTS_PER_SNAPSHOT = REFRESH_SECONDS // ROTATION_SECONDS
ROUTE_LOOKUP_WORKERS = 3
FIRST_RETRY_SECONDS = 30
MAX_POSITION_AGE_SECONDS = 30
FEED_SOURCE = "adsb.lol"
UPSTREAM_ERRORS = (OSError, HTTPException, ValueError)


def airport_display_name(name, city):
    """Keep the full name in the API and supply a short label for the LED card."""
    name = (name or "").removesuffix(" Airport").replace("International", "Intl")
    name = normalize("NFKD", name).encode("ascii", "ignore").decode().strip()
    city = normalize("NFKD", city or "").encode("ascii", "ignore").decode().strip()
    if city and (not name or len(name) > 19):
        return city
    return name or None


def flight_card(callsign, aircraft_type, altitude_ft, groundspeed_kt, *,
                source, observed_at=None, distance_nm=None, route=None, route_source=None):
    airline_id = callsign[:3]
    icon_id = airline_id if airline_id in AIRLINES else FALLBACK_ICON
    origin, destination = route or ({}, {})
    return {
        "status": "flight",
        "source": source,
        "observed_at": observed_at,
        "callsign": callsign,
        "airline_icao": airline_id,
        "airline_name": AIRLINES[icon_id]["name"] if icon_id != FALLBACK_ICON else airline_id,
        "aircraft_type": aircraft_type,
        "origin": origin.get("code"),
        "origin_name": origin.get("name"),
        "origin_display_name": airport_display_name(origin.get("name"), origin.get("city")),
        "destination": destination.get("code"),
        "destination_name": destination.get("name"),
        "destination_display_name": airport_display_name(destination.get("name"), destination.get("city")),
        "route_source": route_source,
        "altitude_ft": altitude_ft,
        "groundspeed_kt": groundspeed_kt,
        "distance_nm": distance_nm,
        "icon_url": f"/api/airline-icons/{icon_id}.rgb565",
        "icon_preview_url": f"/api/airline-icons/{icon_id}.png",
    }


MOCK_FLIGHT = flight_card(
    "UAL123", "B738", 28000, 462, source="mock", route_source="mock",
    route=(
        {"code": "ORD", "name": "Chicago O'Hare"},
        {"code": "SFO", "name": "San Francisco International"},
    ),
)


def fetch_json(url, headers=None):
    request = Request(url, headers=headers or {})
    with urlopen(request, timeout=4) as response:
        return json.load(response)


def is_number(value):
    return type(value) in (int, float) and math.isfinite(value)


def distance_nm(start, end):
    """Great-circle distance using the haversine formula."""
    lat1, lon1 = map(math.radians, start)
    lat2, lon2 = map(math.radians, end)
    haversine = (math.sin((lat2 - lat1) / 2) ** 2
                 + math.cos(lat1) * math.cos(lat2) * math.sin((lon2 - lon1) / 2) ** 2)
    return 3440.065 * 2 * math.asin(math.sqrt(min(1, haversine)))


def nearby_airliners(aircraft, center, radius_nm):
    candidates = []
    for plane in aircraft:
        if not isinstance(plane, dict):
            continue

        callsign = str(plane.get("flight", "")).strip().upper()
        if not re.fullmatch(r"[A-Z]{3}[0-9][0-9A-Z]{0,4}", callsign):
            continue
        if callsign[:3] not in AIRLINES or callsign[:3] == FALLBACK_ICON:
            continue
        if not is_number(plane.get("alt_baro")):
            continue  # Ground targets have alt_baro == "ground".

        lat, lon, age = (plane.get(field) for field in ("lat", "lon", "seen_pos"))
        if not all(is_number(value) for value in (lat, lon, age)):
            continue
        if not (-90 <= lat <= 90 and -180 <= lon <= 180 and 0 <= age <= MAX_POSITION_AGE_SECONDS):
            continue

        distance = distance_nm(center, (lat, lon))
        if distance <= radius_nm:
            candidates.append((plane, callsign, distance))
    return sorted(candidates, key=lambda candidate: candidate[2])


def lookup_route(callsign, position):
    try:
        payload = fetch_json(f"{ROUTE_URL}/{callsign}")
    except UPSTREAM_ERRORS:
        return None

    response = payload.get("response") if isinstance(payload, dict) else None
    route = response.get("flightroute") if isinstance(response, dict) else None
    if not isinstance(route, dict) or route.get("callsign_icao") != callsign:
        return None
    origin, destination = route.get("origin"), route.get("destination")
    if not isinstance(origin, dict) or not isinstance(destination, dict):
        return None

    start = origin.get("latitude"), origin.get("longitude")
    end = destination.get("latitude"), destination.get("longitude")
    if not all(is_number(coordinate) for coordinate in (*start, *end)):
        return None

    # A reused callsign can map to an old route. Reject large geographic detours.
    direct = distance_nm(start, end)
    via_aircraft = distance_nm(start, position) + distance_nm(position, end)
    if via_aircraft > direct * 1.10 + 30:
        return None

    origin_code = origin.get("iata_code") or origin.get("icao_code")
    destination_code = destination.get("iata_code") or destination.get("icao_code")
    if not origin_code or not destination_code:
        return None
    return (
        {"code": origin_code, "name": origin.get("name"), "city": origin.get("municipality")},
        {"code": destination_code, "name": destination.get("name"), "city": destination.get("municipality")},
    )


def build_live_card(candidate, snapshot_ms):
    plane, callsign, distance = candidate
    speed = plane.get("gs")
    observed_at = None
    if is_number(snapshot_ms):
        position_time = snapshot_ms / 1000 - plane["seen_pos"]
        observed_at = datetime.fromtimestamp(position_time, timezone.utc).isoformat(timespec="seconds")

    route = lookup_route(callsign, (plane["lat"], plane["lon"]))
    return flight_card(
        callsign, plane.get("t") or None, plane["alt_baro"], round(speed) if is_number(speed) else None,
        source=FEED_SOURCE, observed_at=observed_at, distance_nm=round(distance, 1), route=route,
        route_source="adsbdb" if route else None,
    )


def retry_delay(error):
    value = error.headers.get("Retry-After", "")
    if value.isdecimal():
        return max(REFRESH_SECONDS, int(value))
    try:
        retry_at = parsedate_to_datetime(value)
        return max(REFRESH_SECONDS, (retry_at - datetime.now(timezone.utc)).total_seconds())
    except (TypeError, ValueError):
        return REFRESH_SECONDS


class LiveFlights:
    def __init__(self, center, radius_nm, api_key=None):
        self.center = center
        self.radius_nm = radius_nm
        self.headers = {"x-api-key": api_key} if api_key else {}
        self._lock = Lock()
        self._cards = deque()
        self._card = {"status": "warming_up", "source": FEED_SOURCE}
        self._rotate_at = 0

    @property
    def card(self):
        # Concurrent clients share a rotation; polling faster cannot advance it.
        with self._lock:
            now = monotonic()
            if self._cards and now >= self._rotate_at:
                if len(self._cards) > 1 and self._cards[0]["callsign"] == self._card.get("callsign"):
                    # A refreshed snapshot can start with the currently displayed flight.
                    self._cards.rotate(-1)
                self._card = self._cards[0]
                self._cards.rotate(-1)
                self._rotate_at = now + ROTATION_SECONDS
            return self._card

    def _publish(self, cards, empty_status="no_flight"):
        with self._lock:
            self._cards = deque(cards)
            if not self._cards:
                self._card = {"status": empty_status, "source": FEED_SOURCE}
                self._rotate_at = 0

    def run(self, stop):
        # One shared upstream refresh serves every poll from every display.
        retry_seconds = FIRST_RETRY_SECONDS
        while not stop.is_set():
            delay = REFRESH_SECONDS
            try:
                self._publish(self.fetch_cards())
                retry_seconds = FIRST_RETRY_SECONDS
            except UPSTREAM_ERRORS as error:
                self._publish((), "feed_unavailable")
                print(f"ADS-B refresh failed: {error}", flush=True)
                if isinstance(error, HTTPError) and error.code == 429:
                    delay = retry_delay(error)
                elif not isinstance(error, HTTPError) or error.code == 408 or error.code >= 500:
                    # Try promptly after a brief outage, then slow down if the feed stays down.
                    delay = retry_seconds
                    retry_seconds = min(retry_seconds * 2, REFRESH_SECONDS)
            stop.wait(delay)

    def fetch_cards(self):
        lat, lon = self.center
        payload = fetch_json(f"{ADSB_URL}/{lat}/{lon}/{self.radius_nm}", self.headers)
        aircraft = payload.get("ac") if isinstance(payload, dict) else None
        if not isinstance(aircraft, list):
            raise ValueError("ADS-B response is missing its aircraft list")

        unique = {}
        for candidate in nearby_airliners(aircraft, self.center, self.radius_nm):
            unique.setdefault(candidate[1], candidate)
            if len(unique) == FLIGHTS_PER_SNAPSHOT:
                break
        if not unique:
            return []

        snapshot_ms = payload.get("now")
        with ThreadPoolExecutor(max_workers=ROUTE_LOOKUP_WORKERS) as pool:
            return list(pool.map(lambda candidate: build_live_card(candidate, snapshot_ms), unique.values()))
