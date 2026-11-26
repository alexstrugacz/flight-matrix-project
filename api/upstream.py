import json
import math
from http.client import HTTPException
from urllib.request import Request, urlopen


UPSTREAM_ERRORS = (OSError, HTTPException, ValueError)


def fetch_json(url, headers=None):
    request = Request(url, headers=headers or {})
    with urlopen(request, timeout=4) as response:
        return json.load(response)


def is_number(value):
    return type(value) in (int, float) and math.isfinite(value)
