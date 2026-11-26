import base64
import json
import os
import re
import subprocess
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
from functools import lru_cache
from pathlib import Path
from threading import Lock
from time import time
from xml.etree import ElementTree

from flights import distance_nm


MAX_AGE = 150
MAX_MESSAGE_BYTES = 2_000_000
CLIENT = Path(__file__).resolve().parents[1] / "swim" / "FlightMatrixSwim.java"
SETTINGS = ("url", "username", "password", "vpn", "factory", "queue")


@dataclass(frozen=True)
class Track:
    callsign: str
    flight_ref: str
    origin: str
    destination: str
    position: tuple[float, float]
    observed: float


def dms(element, positive, negative, maximum):
    if element is None:
        raise ValueError("Missing position")
    degrees, minutes, seconds = (float(element.get(field, "nan")) for field in ("degrees", "minutes", "seconds"))
    direction = element.get("direction")
    total = degrees + (minutes + seconds / 60) / 60
    if direction not in (positive, negative) or not (0 <= degrees <= total <= maximum and 0 <= minutes < 60 and 0 <= seconds < 60):
        raise ValueError("Invalid position")
    return -total if direction == negative else total


def parse_tracks(payload):
    if len(payload) > MAX_MESSAGE_BYTES:
        return
    root = ElementTree.fromstring(payload)
    for message in root.findall(".//{*}fltdMessage"):
        report = message.find("{*}trackInformation")
        if report is None:
            continue
        identity = report.find("{*}qualifiedAircraftId")
        if identity is None:
            continue
        callsign = identity.findtext("{*}aircraftId", "").strip().upper()
        flight_ref = (identity.findtext("{*}gufi") or message.get("flightRef", "")).strip()
        if not flight_ref or callsign != message.get("acid", "").strip().upper():
            continue
        origin = identity.findtext("{*}departurePoint/{*}airport", "").strip().upper()
        destination = identity.findtext("{*}arrivalPoint/{*}airport", "").strip().upper()
        if origin != message.get("depArpt", "").strip().upper() or destination != message.get("arrArpt", "").strip().upper():
            continue
        if origin == destination or not all(re.fullmatch(r"[A-Z0-9]{3,4}", code) and code != "ZZZZ" for code in (origin, destination)):
            continue
        try:
            timestamp = report.findtext("{*}timeAtPosition", "")
            observed = datetime.fromisoformat(timestamp.replace("Z", "+00:00"))
            if observed.tzinfo is None:
                continue
            latitude = dms(report.find("{*}position/{*}latitude/{*}latitudeDMS"), "NORTH", "SOUTH", 90)
            longitude = dms(report.find("{*}position/{*}longitude/{*}longitudeDMS"), "EAST", "WEST", 180)
        except ValueError:
            continue
        yield Track(callsign, flight_ref, origin, destination, (latitude, longitude), observed.timestamp())


def first_thursday(day):
    first = day.replace(day=1)
    return first + timedelta(days=(3 - first.weekday()) % 7)


@lru_cache(maxsize=4)
def read_blocklist(path, _mtime, today):
    with path.open(encoding="utf-8") as handle:
        data = json.load(handle)
    published = datetime.strptime(data["published"], "%Y-%m-%d").date()
    release = first_thursday(today)
    if today < release + timedelta(days=7):
        release = first_thursday(today.replace(day=1) - timedelta(days=1))
    identifiers = data["identifiers"]
    if not release <= published <= today or not isinstance(identifiers, list) or not identifiers:
        return None
    if not all(isinstance(value, str) and re.fullmatch(r"[A-Z0-9]{2,12}", value) for value in identifiers):
        return None
    return frozenset(identifiers)


class SwimFeed:
    source = "tfms-r14"

    def __init__(self, config_path, center, radius_nm):
        config_path = Path(config_path).resolve()
        config = json.loads(config_path.read_text(encoding="utf-8"))
        self.env = {f"FLIGHT_MATRIX_SWIM_{key.upper()}": config[key] for key in SETTINGS}
        if not all(isinstance(value, str) and value for value in self.env.values()):
            raise ValueError("SWIM configuration is incomplete")
        self.jar = config_path.parent / "solace-jms.jar"
        self.blocklist = config_path.parent / "industry-ladd.json"
        self.center = center
        self.radius_nm = radius_nm
        self._lock = Lock()
        self._process = None
        self._tracks = {}

    def blocklist_ids(self):
        try:
            return read_blocklist(self.blocklist, self.blocklist.stat().st_mtime_ns, datetime.now(timezone.utc).date())
        except (OSError, KeyError, TypeError, ValueError):
            return None

    def accept(self, packet):
        now = time()
        updates = [report for report in parse_tracks(packet)
                   if -15 <= now - report.observed <= MAX_AGE
                   and distance_nm(self.center, report.position) <= self.radius_nm + 25]
        with self._lock:
            self._tracks = {key: report for key, report in self._tracks.items() if now - report.observed <= MAX_AGE}
            for report in updates:
                key = report.callsign, report.flight_ref
                old = self._tracks.get(key)
                if old is None or report.observed >= old.observed:
                    self._tracks[key] = report
        return len(updates)

    @staticmethod
    def is_blocked(plane, callsign, blocked):
        registration = str(plane.get("r") or "").replace("-", "").strip().upper()
        address = str(plane.get("hex") or "").strip().upper()
        return bool(blocked.intersection((callsign, registration, address)))

    def match(self, plane, callsign, observed, *, blocked=None):
        now = time()
        if blocked is None or not -15 <= now - observed <= MAX_AGE:
            return None
        registration = str(plane.get("r") or "").replace("-", "").strip().upper()
        address = str(plane.get("hex") or "").strip().upper()
        if not registration or not re.fullmatch(r"[A-F0-9]{6}", address) or self.is_blocked(plane, callsign, blocked):
            return None
        with self._lock:
            reports = tuple(report for report in self._tracks.values() if report.callsign == callsign)
        matches = []
        for report in reports:
            delta = abs(report.observed - observed)
            if -15 <= now - report.observed <= MAX_AGE and delta <= 90:
                if distance_nm((plane["lat"], plane["lon"]), report.position) <= 2 + 650 * delta / 3600:
                    matches.append(report)
        if len(matches) == 1:
            return {"code": matches[0].origin}, {"code": matches[0].destination}
        return None

    def start_receiver(self):
        return subprocess.Popen(
            ["java", "-cp", str(self.jar), str(CLIENT)],
            cwd=self.jar.parent,
            env={**os.environ, **self.env}, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
        )

    def run(self, stop):
        while not stop.is_set():
            if self.blocklist_ids() is None:
                stop.wait(30)
                continue
            process = None
            try:
                with self._lock:
                    if stop.is_set():
                        return
                    process = self._process = self.start_receiver()
                with process.stdout:
                    for line in process.stdout:
                        if stop.is_set():
                            break
                        try:
                            packet = base64.b64decode(line.strip(), validate=True)
                            self.accept(packet)
                        except (ValueError, ElementTree.ParseError):
                            continue
            except OSError:
                print("TFMS receiver could not start.", flush=True)
            finally:
                self.close()
                if process is not None:
                    process.wait()
            if not stop.is_set():
                print("TFMS receiver disconnected. Retrying in 30 seconds.", flush=True)
                stop.wait(30)

    def close(self):
        with self._lock:
            process = self._process
            self._process = None
            self._tracks.clear()
            if process is not None and process.poll() is None:
                process.terminate()
