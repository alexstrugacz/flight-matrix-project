import math
import re
from collections import deque
from datetime import datetime, timezone
from email.utils import parsedate_to_datetime
from threading import Lock
from time import monotonic, time
from unicodedata import normalize
from urllib.error import HTTPError
from urllib.parse import urlencode

from airlines import AIRLINES, FALLBACK_ICON
from upstream import UPSTREAM_ERRORS, fetch_json, is_number


ADSB_URL = "https://api.adsb.lol/v2/point"
AIRLABS_URL = "https://airlabs.co/api/v9/flights"
REFRESH_SECONDS = 300
ROTATION_SECONDS = 30
FLIGHTS_PER_SNAPSHOT = REFRESH_SECONDS // ROTATION_SECONDS
FIRST_RETRY_SECONDS = 30
MAX_POSITION_AGE_SECONDS = 30
ROUTE_MAX_AGE_SECONDS = 120
ROUTE_RETRY_SECONDS = 900
FEED_SOURCE = "adsb.lol"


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


def airport_code(row, prefix):
    for suffix, pattern in (("iata", r"[A-Z]{3}"), ("icao", r"[A-Z0-9]{4}")):
        value = row.get(f"{prefix}_{suffix}")
        if isinstance(value, str):
            code = value.strip().upper()
            if re.fullmatch(pattern, code):
                return code
    return None


def match_live_route(plane, callsign, position_time, route_rows):
    hex_address = str(plane.get("hex", "")).strip().lower()
    now = time()
    if not re.fullmatch(r"[0-9a-f]{6}", hex_address) or not -15 <= now - position_time <= ROUTE_MAX_AGE_SECONDS:
        return None

    routes = set()
    for row in route_rows:
        if not isinstance(row, dict) or row.get("status") != "en-route":
            continue
        if (str(row.get("hex", "")).strip().lower() != hex_address
                or str(row.get("flight_icao", "")).strip().upper() != callsign):
            continue

        lat, lon, updated = (row.get(field) for field in ("lat", "lng", "updated"))
        if not all(is_number(value) for value in (lat, lon, updated)):
            continue
        if not (-90 <= lat <= 90 and -180 <= lon <= 180 and -15 <= now - updated <= ROUTE_MAX_AGE_SECONDS):
            continue
        # Two receivers can report the same aircraft at slightly different times.
        max_distance = 3 + 650 * abs(updated - position_time) / 3600
        if distance_nm((plane["lat"], plane["lon"]), (lat, lon)) > max_distance:
            continue

        origin, destination = airport_code(row, "dep"), airport_code(row, "arr")
        if origin and destination and origin != destination:
            routes.add((origin, destination))

    if len(routes) == 1:
        origin, destination = routes.pop()
        return {"code": origin}, {"code": destination}
    return None


def build_live_card(candidate, snapshot_ms, route_rows=(), *, swim=None, blocked=None):
    plane, callsign, distance = candidate
    speed = plane.get("gs")
    observed_at = None
    route = None
    route_source = None
    if is_number(snapshot_ms):
        position_time = snapshot_ms / 1000 - plane["seen_pos"]
        observed_at = datetime.fromtimestamp(position_time, timezone.utc).isoformat(timespec="seconds")
        if swim is not None and blocked is not None:
            route = swim.match(plane, callsign, position_time, blocked=blocked)
            if route:
                route_source = swim.source
        if not route and route_rows:
            route = match_live_route(plane, callsign, position_time, route_rows)
            if route:
                route_source = "airlabs"

    return flight_card(
        callsign, plane.get("t") or None, plane["alt_baro"], round(speed) if is_number(speed) else None,
        source=FEED_SOURCE, observed_at=observed_at, distance_nm=round(distance, 1),
        route=route, route_source=route_source,
    )


def build_flight_map(center, radius_nm, candidates, snapshot_ms):
    map_center = tuple(round(value, 2) for value in center)
    home_lat, home_lon = map(math.radians, map_center)
    aircraft = []
    for plane, callsign, _ in candidates:
        coordinates = (plane["lat"], plane["lon"])
        latitude, longitude = map(math.radians, coordinates)
        delta_lon = longitude - home_lon
        bearing = math.atan2(math.sin(delta_lon) * math.cos(latitude),
                             math.cos(home_lat) * math.sin(latitude)
                             - math.sin(home_lat) * math.cos(latitude) * math.cos(delta_lon))
        scale = min(1, distance_nm(map_center, coordinates) / radius_nm) * 1000
        track = plane.get("track")
        heading = plane.get("true_heading")
        if not is_number(heading):
            heading = track
        aircraft.append({"callsign": callsign, "east": round(math.sin(bearing) * scale),
                         "north": round(math.cos(bearing) * scale),
                         "track": round(track) % 360 if is_number(track) else None,
                         "heading": round(heading) % 360 if is_number(heading) else None})
    return {"source": FEED_SOURCE, "radius_nm": radius_nm,
            "observed": round(snapshot_ms / 1000) if is_number(snapshot_ms) else None, "aircraft": aircraft}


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
    def __init__(self, center, radius_nm, api_key=None, *, airlabs_key=None, swim=None):
        self.center = center
        self.radius_nm = radius_nm
        self.headers = {"x-api-key": api_key} if api_key else {}
        self._airlabs_key = airlabs_key
        self._swim = swim
        self._route_retry_at = 0
        self._lock = Lock()
        self._cards = deque()
        self._card = {"status": "warming_up", "source": FEED_SOURCE}
        self._flight_map = None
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
            card = self._card
        position = card.get("map_position")
        if not position:
            return card
        age = max(0, round(time() - position["observed"])) if position["observed"] is not None else None
        return {**card, "map_position": {**position, "age_seconds": age}}

    @property
    def flight_map(self):
        with self._lock:
            snapshot = self._flight_map
        if snapshot is None:
            return None
        observed = snapshot["observed"]
        age = max(0, round(time() - observed)) if observed is not None else None
        return {**snapshot, "age_seconds": age}

    def _publish(self, cards, flight_map=None, empty_status="no_flight"):
        with self._lock:
            self._cards = deque(cards)
            self._flight_map = flight_map
            if not self._cards:
                self._card = {"status": empty_status, "source": FEED_SOURCE}
                self._rotate_at = 0

    def run(self, stop):
        # One shared upstream refresh serves every poll from every display.
        retry_seconds = FIRST_RETRY_SECONDS
        while not stop.is_set():
            delay = REFRESH_SECONDS
            try:
                self._publish(*self.fetch_snapshot())
                retry_seconds = FIRST_RETRY_SECONDS
            except UPSTREAM_ERRORS as error:
                self._publish((), empty_status="feed_unavailable")
                print(f"ADS-B refresh failed: {error}", flush=True)
                if isinstance(error, HTTPError) and error.code == 429:
                    delay = retry_delay(error)
                elif not isinstance(error, HTTPError) or error.code == 408 or error.code >= 500:
                    # Try promptly after a brief outage, then slow down if the feed stays down.
                    delay = retry_seconds
                    retry_seconds = min(retry_seconds * 2, REFRESH_SECONDS)
            stop.wait(delay)

    def fetch_snapshot(self):
        lat, lon = self.center
        payload = fetch_json(f"{ADSB_URL}/{lat}/{lon}/{self.radius_nm}", self.headers)
        aircraft = payload.get("ac") if isinstance(payload, dict) else None
        if not isinstance(aircraft, list):
            raise ValueError("ADS-B response is missing its aircraft list")

        unique = {}
        blocked = self._swim.blocklist_ids() if self._swim is not None else None
        for candidate in nearby_airliners(aircraft, self.center, self.radius_nm):
            if blocked is not None and self._swim.is_blocked(candidate[0], candidate[1], blocked):
                continue
            unique.setdefault(candidate[1], candidate)
            if len(unique) == FLIGHTS_PER_SNAPSHOT:
                break
        snapshot_ms = payload.get("now")
        candidates = list(unique.values())
        route_rows = self.fetch_route_rows(candidates) if candidates and self._airlabs_key else ()
        cards = [build_live_card(candidate, snapshot_ms, route_rows, swim=self._swim, blocked=blocked)
                 for candidate in candidates]
        flight_map = build_flight_map(self.center, self.radius_nm, candidates, snapshot_ms)
        for card, (plane, _, _), target in zip(cards, candidates, flight_map["aircraft"]):
            # The preview and detail card should survive a feed refresh as one selection.
            card["map_position"] = {
                "east": target["east"], "north": target["north"], "heading": target["heading"],
                "radius_nm": self.radius_nm,
                "observed": snapshot_ms / 1000 - plane["seen_pos"] if is_number(snapshot_ms) else None,
            }
        return cards, flight_map

    def fetch_route_rows(self, candidates):
        if monotonic() < self._route_retry_at:
            return ()

        # Query a whole-degree box around public aircraft positions, without sending the search center.
        latitudes = [plane["lat"] for plane, _, _ in candidates]
        longitudes = [plane["lon"] for plane, _, _ in candidates]
        bounds = (min(89, math.floor(min(latitudes))), min(179, math.floor(min(longitudes))),
                  min(90, math.floor(max(latitudes)) + 1), min(180, math.floor(max(longitudes)) + 1))
        query = urlencode({
            "api_key": self._airlabs_key,
            "bbox": ",".join(map(str, bounds)),
            "_fields": "hex,flight_icao,status,lat,lng,updated,dep_iata,dep_icao,arr_iata,arr_icao",
        })
        try:
            payload = fetch_json(f"{AIRLABS_URL}?{query}")
            rows = payload.get("response") if isinstance(payload, dict) else None
            if not isinstance(rows, list):
                raise ValueError("Missing flight list")
            return rows
        except UPSTREAM_ERRORS as error:
            delay = ROUTE_RETRY_SECONDS
            detail = type(error).__name__
            if isinstance(error, HTTPError):
                detail = f"HTTP {error.code}"
                if error.code == 429:
                    delay = max(delay, retry_delay(error))
            self._route_retry_at = monotonic() + delay
            # Error bodies and URLs can include the API key.
            print(f"AirLabs route refresh failed ({detail}). Retrying in {round(delay)} seconds.", flush=True)
            return ()
