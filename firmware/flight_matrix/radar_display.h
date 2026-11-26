#pragma once

#include <Adafruit_GFX.h>
#include <Fonts/TomThumb.h>
#include <math.h>

namespace radar_display {

constexpr int mapHeight = 46;
constexpr int weatherWidth = 64;
constexpr int weatherHeight = mapHeight / 2;
constexpr int weatherHeaderBytes = 7;
constexpr int weatherFrameBytes = 1 + weatherWidth * weatherHeight * 2;
constexpr int maxWeatherFrames = 4;
constexpr unsigned long weatherFrameMs = 1400;
constexpr uint16_t background = 0x0063;
constexpr uint16_t grid = 0x1247;
constexpr uint16_t sweep = 0x34CC;
constexpr uint16_t amber = 0xFEA8;
constexpr uint16_t pale = 0x9E9A;
constexpr uint16_t bright = 0xAFFF;
constexpr float degreesToRadians = 0.01745329f;

struct Target {
  int east;
  int north;
  int heading;
};

struct Point {
  int x, y;
};

struct Label {
  int x, y, width, height;
};

inline bool overlaps(Label first, Label second) {
  return first.x < second.x + second.width && second.x < first.x + first.width &&
         first.y < second.y + second.height && second.y < first.y + first.height;
}

inline void drawGrid(GFXcanvas16& frame, Point center, int rx, int ry, uint32_t tick,
                     uint16_t fillColor = background, uint16_t gridColor = grid, uint16_t sweepColor = sweep) {
  frame.fillScreen(fillColor);
  frame.drawFastHLine(0, center.y, frame.width(), gridColor);
  frame.drawFastVLine(center.x, 0, frame.height(), gridColor);
  for (int ring = 1; ring <= 2; ++ring) {
    Point previous = {center.x + rx * ring / 2, center.y};
    for (int angle = 15; angle <= 360; angle += 15) {
      const float radians = angle * degreesToRadians;
      Point current = {center.x + static_cast<int>(cosf(radians) * rx * ring / 2),
                       center.y + static_cast<int>(sinf(radians) * ry * ring / 2)};
      frame.drawLine(previous.x, previous.y, current.x, current.y, gridColor);
      previous = current;
    }
  }
  for (int trail = 2; trail >= 0; --trail) {
    const float theta = (static_cast<int>(tick % 60) - trail) * 6 * degreesToRadians;
    const int x = center.x + static_cast<int>(sinf(theta) * rx);
    const int y = center.y - static_cast<int>(cosf(theta) * ry);
    frame.drawLine(center.x, center.y, x, y, trail == 0 ? sweepColor : gridColor);
  }
}

inline void drawHome(GFXcanvas16& frame, Point home, uint16_t fillColor = background) {
  frame.fillRect(home.x - 4, home.y - 4, 9, 9, fillColor);
  frame.drawLine(home.x - 3, home.y, home.x, home.y - 3, amber);
  frame.drawLine(home.x, home.y - 3, home.x + 3, home.y, amber);
  frame.fillRect(home.x - 2, home.y, 5, 4, amber);
  frame.drawFastVLine(home.x, home.y + 1, 3, fillColor);
}

inline void drawPlane(GFXcanvas16& frame, Point point, int heading, uint16_t color) {
  if (heading < 0 || heading >= 360) {
    frame.drawCircle(point.x, point.y, 2, color);
    return;
  }
  const float angle = heading * degreesToRadians;
  const float east = sinf(angle);
  const float north = cosf(angle);
  const auto rotate = [point, east, north](int right, int forward) -> Point {
    return {point.x + static_cast<int>(lroundf(north * right + east * forward)),
            point.y + static_cast<int>(lroundf(east * right - north * forward))};
  };
  const Point nose = rotate(0, 5);
  const Point tail = rotate(0, -4);
  const Point wingRoot = rotate(0, 2);
  const Point wingBase = rotate(0, -2);
  frame.drawLine(nose.x, nose.y, tail.x, tail.y, color);
  for (int side : {-1, 1}) {
    const Point wingTip = rotate(side * 4, -1);
    const Point stabilizer = rotate(side * 2, -4);
    frame.fillTriangle(wingRoot.x, wingRoot.y, wingBase.x, wingBase.y, wingTip.x, wingTip.y, color);
    frame.drawLine(tail.x, tail.y, stabilizer.x, stabilizer.y, color);
  }
  frame.drawPixel(nose.x, nose.y, 0xFFFF);
}

inline Point targetPoint(const Target& target, Point home, int rx, int ry) {
  return {home.x + (target.east * rx) / 1000, home.y - (target.north * ry) / 1000};
}

inline void drawTraffic(GFXcanvas16& frame, const Target& target, const String& callsign, uint32_t tick) {
  constexpr uint16_t flightBackground = 0x0000;
  constexpr uint16_t flightGrid = 0x1104;
  constexpr uint16_t flightSweep = 0x12C6;
  constexpr uint16_t labelLine = 0x3430;
  const Point home = {frame.width() / 2, frame.height() / 2};
  const int rx = home.x - 9;
  const int ry = home.y - 6;
  drawGrid(frame, home, rx, ry, tick, flightBackground, flightGrid, flightSweep);

  const Point actual = targetPoint(target, home, rx, ry);
  Point plane = actual;
  const Label house = {home.x - 5, home.y - 5, 11, 11};
  if (overlaps({plane.x - 5, plane.y - 5, 11, 11}, house)) {
    plane.x += plane.x < home.x ? -12 : 12;
    frame.drawLine(actual.x, actual.y, plane.x, plane.y, flightSweep);
    frame.drawPixel(actual.x, actual.y, bright);
  }
  const Label aircraft = {plane.x - 5, plane.y - 5, 11, 11};

  constexpr int labelHeight = 9;
  const int width = callsign.length() * 6 + 2;
  const int centered = constrain(plane.x - width / 2, 1, frame.width() - width - 1);
  const Label right = {plane.x + 7, plane.y - 4, width, labelHeight};
  const Label left = {plane.x - width - 6, plane.y - 4, width, labelHeight};
  const bool rightOfHome = plane.x >= home.x;
  const Label candidates[] = {
    rightOfHome ? right : left, rightOfHome ? left : right,
    {centered, plane.y - labelHeight - 6, width, labelHeight},
    {centered, plane.y + 6, width, labelHeight},
  };
  Label label = {centered, plane.y < home.y ? frame.height() - labelHeight - 1 : 1, width, labelHeight};
  for (const Label candidate : candidates) {
    if (candidate.x >= 1 && candidate.y >= 1 && candidate.x + width < frame.width() &&
        candidate.y + labelHeight < frame.height() && !overlaps(candidate, house) && !overlaps(candidate, aircraft)) {
      label = candidate;
      break;
    }
  }

  const int anchorX = constrain(plane.x, label.x, label.x + label.width - 1);
  const int anchorY = constrain(plane.y, label.y, label.y + label.height - 1);
  frame.drawLine(plane.x, plane.y, anchorX, anchorY, labelLine);
  drawHome(frame, home, flightBackground);
  drawPlane(frame, plane, target.heading, bright);
  frame.fillRect(label.x, label.y, label.width, label.height, flightBackground);
  frame.setFont(nullptr);
  frame.setTextWrap(false);
  frame.setTextSize(1);
  frame.setCursor(label.x + 1, label.y + 1);
  frame.setTextColor(0xFFFF);
  frame.print(callsign);
}

inline void drawWeather(GFXcanvas16& frame, const uint8_t* pixels, int homeX, int homeY, uint32_t tick) {
  const int columns = frame.width() / 2;
  const int crop = constrain(homeX - columns / 2, 0, weatherWidth - columns);
  const Point home = {(homeX - crop) * 2 + 1, homeY * 2 + 1};
  drawGrid(frame, home, 24, 22, tick);
  for (int y = 0; y < weatherHeight; ++y) {
    for (int x = 0; x < columns; ++x) {
      const int offset = (y * weatherWidth + x + crop) * 2;
      const uint16_t color = (static_cast<uint16_t>(pixels[offset]) << 8) | pixels[offset + 1];
      if (color) {
        frame.fillRect(x * 2, y * 2, 2, 2, color);
      }
    }
  }
  drawHome(frame, home);
}

}  // namespace radar_display
