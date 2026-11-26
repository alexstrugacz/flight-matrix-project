from datetime import datetime, timedelta
from urllib.error import HTTPError
from urllib.parse import urlencode

from upstream import UPSTREAM_ERRORS, fetch_json, is_number


FORECAST_URL = "https://api.open-meteo.com/v1/forecast"
WEATHER_SOURCE = "open-meteo"
WEATHER_REFRESH_SECONDS = 600
WEATHER_RETRY_SECONDS = 60
FORECAST_HOURS = 6

CONDITIONS = {
    0: "Clear", 1: "Mostly clear", 2: "Partly cloudy", 3: "Overcast",
    45: "Fog", 48: "Freezing fog",
    51: "Light drizzle", 53: "Drizzle", 55: "Heavy drizzle",
    56: "Freezing drizzle", 57: "Freezing drizzle",
    61: "Light rain", 63: "Rain", 65: "Heavy rain",
    66: "Freezing rain", 67: "Freezing rain",
    71: "Light snow", 73: "Snow", 75: "Heavy snow", 77: "Snow grains",
    80: "Rain showers", 81: "Rain showers", 82: "Heavy showers",
    85: "Snow showers", 86: "Heavy snow", 95: "Thunderstorm",
    96: "Storm with hail", 99: "Storm with hail",
}

MOCK_WEATHER = {
    "status": "weather", "source": "mock", "condition": "Partly cloudy",
    "weather_code": 2, "is_day": 1,
    "temperature_f": 48, "feels_like_f": 43, "humidity_pct": 64, "wind_mph": 12,
    "high_f": 51, "low_f": 37, "precip_chance_pct": 20,
    "observed_at": None, "forecast_date": None,
    "hourly": [
        {"hour": hour, "temperature_f": temperature, "precip_chance_pct": chance,
         "condition": CONDITIONS[code], "weather_code": code, "is_day": int(hour < 18), "wind_mph": wind}
        for hour, temperature, chance, code, wind in [(16, 48, 0, 2, 9), (17, 47, 5, 3, 10), (18, 45, 55, 61, 13),
                                                      (19, 41, 80, 63, 16), (20, 34, 65, 71, 15), (21, 31, 10, 0, 8)]
    ],
}


def rounded(value):
    return round(value) if is_number(value) else None


def first_daily_value(daily, field):
    values = daily.get(field)
    return values[0] if isinstance(values, list) and values else None


def hourly_value(hourly, field, index):
    values = hourly.get(field)
    return rounded(values[index]) if isinstance(values, list) and index < len(values) else None


def upcoming_hours(hourly, observed_at):
    if not isinstance(hourly, dict) or not isinstance(observed_at, str):
        return []
    try:
        start = datetime.fromisoformat(observed_at)
    except ValueError:
        return []
    end = start + timedelta(hours=FORECAST_HOURS)
    times = hourly.get("time")
    temperatures = hourly.get("temperature_2m")
    chances = hourly.get("precipitation_probability")
    if not all(isinstance(values, list) for values in (times, temperatures, chances)):
        return []

    points = []
    for index, (timestamp, temperature, chance) in enumerate(zip(times, temperatures, chances)):
        if not isinstance(timestamp, str) or not is_number(temperature):
            continue
        try:
            time = datetime.fromisoformat(timestamp)
            if not start < time <= end:
                continue
        except (ValueError, TypeError):
            continue
        code = hourly_value(hourly, "weather_code", index)
        points.append({
            "time": timestamp, "hour": time.hour, "temperature_f": round(temperature),
            "precip_chance_pct": rounded(chance), "weather_code": code, "condition": CONDITIONS.get(code),
            "is_day": hourly_value(hourly, "is_day", index), "wind_mph": hourly_value(hourly, "wind_speed_10m", index),
        })
        if len(points) == FORECAST_HOURS:
            break
    return points


def weather_card(payload):
    current = payload.get("current") if isinstance(payload, dict) else None
    daily = payload.get("daily") if isinstance(payload, dict) else None
    if not isinstance(current, dict) or not isinstance(daily, dict):
        raise ValueError("Forecast response is missing current conditions or the daily forecast")

    temperature = rounded(current.get("temperature_2m"))
    if temperature is None:
        raise ValueError("Forecast response is missing the current temperature")

    code = rounded(current.get("weather_code"))
    return {
        "status": "weather",
        "source": WEATHER_SOURCE,
        "condition": CONDITIONS.get(code, "Unknown"),
        "weather_code": code,
        "is_day": rounded(current.get("is_day")),
        "temperature_f": temperature,
        "feels_like_f": rounded(current.get("apparent_temperature")),
        "humidity_pct": rounded(current.get("relative_humidity_2m")),
        "wind_mph": rounded(current.get("wind_speed_10m")),
        "high_f": rounded(first_daily_value(daily, "temperature_2m_max")),
        "low_f": rounded(first_daily_value(daily, "temperature_2m_min")),
        "precip_chance_pct": rounded(first_daily_value(daily, "precipitation_probability_max")),
        "observed_at": current.get("time"),
        "forecast_date": first_daily_value(daily, "time"),
        "hourly": upcoming_hours(payload.get("hourly"), current.get("time")),
    }


class LiveWeather:
    def __init__(self, center):
        lat, lon = center
        # A neighborhood-sized point is sufficient for the weather model.
        query = urlencode({
            "latitude": f"{lat:.2f}",
            "longitude": f"{lon:.2f}",
            "current": "temperature_2m,relative_humidity_2m,apparent_temperature,weather_code,wind_speed_10m,is_day",
            "daily": "temperature_2m_max,temperature_2m_min,precipitation_probability_max",
            "hourly": "temperature_2m,precipitation_probability,weather_code,is_day,wind_speed_10m",
            "temperature_unit": "fahrenheit",
            "wind_speed_unit": "mph",
            "timezone": "auto",
            "forecast_days": 2,  # Cover the next six hours even just before local midnight.
        })
        self.url = f"{FORECAST_URL}?{query}"
        self.card = {"status": "warming_up", "source": WEATHER_SOURCE}

    def run(self, stop):
        while not stop.is_set():
            delay = WEATHER_REFRESH_SECONDS
            try:
                self.card = weather_card(fetch_json(self.url))
            except UPSTREAM_ERRORS as error:
                self.card = {"status": "feed_unavailable", "source": WEATHER_SOURCE}
                print(f"Weather refresh failed: {error}", flush=True)
                if not isinstance(error, HTTPError) or error.code != 429:
                    delay = WEATHER_RETRY_SECONDS
            stop.wait(delay)
