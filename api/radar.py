import math
from datetime import datetime, timezone
from io import BytesIO
from time import time
from urllib.parse import urlencode
from urllib.request import urlopen

from airlines import rgb565
from upstream import UPSTREAM_ERRORS

try:
    from PIL import Image
except ImportError:
    Image = None


WMS_URL = "https://mesonet.agron.iastate.edu/cgi-bin/wms/nexrad/n0q-t.cgi"
WIDTH, HEIGHT = 64, 23
FRAME_COUNT = 4
FRAME_SPACING = 600
PUBLICATION_LAG = 300
MAX_SCAN_AGE = 1200
MAP_WIDTH_MI = 160


def radar_bounds(center):
    latitude, longitude = center
    # Use a public quarter-degree grid for imagery requests.
    grid_lat, grid_lon = (round(value * 4) / 4 for value in center)
    half_width = MAP_WIDTH_MI / (2 * 69 * math.cos(math.radians(grid_lat)))
    half_height = MAP_WIDTH_MI * HEIGHT / (2 * 69 * WIDTH)
    west, south = grid_lon - half_width, grid_lat - half_height
    east, north = grid_lon + half_width, grid_lat + half_height
    x = int((round(longitude, 2) - west) / (east - west) * WIDTH)
    y = int((north - round(latitude, 2)) / (north - south) * HEIGHT)
    return (west, south, east, north), (x, y)


class LiveRadar:
    def __init__(self, center):
        self.frames = {}
        # The mosaic combines continental US radars.
        self.available = Image is not None and 24 <= center[0] <= 50 and -125 <= center[1] <= -66
        if self.available:
            self.bounds, self.home = radar_bounds(center)

    def fetch_frame(self, timestamp):
        date = datetime.fromtimestamp(timestamp, timezone.utc)
        query = urlencode({
            "SERVICE": "WMS", "VERSION": "1.1.1", "REQUEST": "GetMap",
            "LAYERS": "nexrad-n0q-wmst", "STYLES": "", "FORMAT": "image/png",
            "TRANSPARENT": "TRUE", "SRS": "EPSG:4326",
            "BBOX": ",".join(f"{value:.5f}" for value in self.bounds),
            "WIDTH": WIDTH, "HEIGHT": HEIGHT, "TIME": date.strftime("%Y-%m-%dT%H:%M:%SZ"),
        })
        with urlopen(f"{WMS_URL}?{query}", timeout=5) as response:
            body = response.read(65_537)
            if response.headers.get_content_type() != "image/png" or len(body) > 65_536:
                raise ValueError("Expected a small NEXRAD PNG")
        with Image.open(BytesIO(body)) as image:
            if image.size != (WIDTH, HEIGHT):
                raise ValueError("Unexpected NEXRAD dimensions")
            rgba = iter(image.convert("RGBA").tobytes())
            return rgb565((r, g, b, a) if a else (0, 0, 0, 0) for r, g, b, a in zip(rgba, rgba, rgba, rgba))

    def refresh(self):
        latest = (int(time()) - PUBLICATION_LAG) // FRAME_SPACING * FRAME_SPACING
        frames = {}
        error = None
        for i in reversed(range(FRAME_COUNT)):
            timestamp = latest - i * FRAME_SPACING
            try:
                frames[timestamp] = self.frames.get(timestamp) or self.fetch_frame(timestamp)
            except UPSTREAM_ERRORS as failure:
                error = failure
        if error:
            print(f"NEXRAD refresh incomplete ({type(error).__name__}).", flush=True)
        self.frames = frames

    def run(self, stop):
        while not stop.is_set():
            self.refresh()
            stop.wait(300)

    @property
    def body(self):
        frames = self.frames
        now = int(time())
        if not frames or now - max(frames) > MAX_SCAN_AGE:
            return None
        # RGB565 frames are oldest first, each preceded by its age in minutes.
        header = b"RDR1" + bytes((len(frames), *self.home))
        return header + b"".join(bytes((max(0, (now - stamp) // 60),)) + pixels for stamp, pixels in frames.items())
