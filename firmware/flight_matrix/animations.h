#pragma once

#include <Adafruit_GFX.h>

namespace animation {

enum class WeatherScene { Clear, PartlyCloudy, Cloudy, Fog, Rain, Snow, Storm };

constexpr uint16_t rgb(uint8_t red, uint8_t green, uint8_t blue) {
  return ((red & 0xF8) << 8) | ((green & 0xFC) << 3) | (blue >> 3);
}

inline WeatherScene weatherScene(int code, String condition) {
  if (code == 0 || code == 1) return WeatherScene::Clear;
  if (code == 2) return WeatherScene::PartlyCloudy;
  if (code == 3) return WeatherScene::Cloudy;
  if (code == 45 || code == 48) return WeatherScene::Fog;
  if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) return WeatherScene::Rain;
  if ((code >= 71 && code <= 77) || code == 85 || code == 86) return WeatherScene::Snow;
  if (code >= 95 && code <= 99) return WeatherScene::Storm;

  // Older servers supply the description without the WMO code.
  condition.toLowerCase();
  if (condition.indexOf("storm") >= 0) return WeatherScene::Storm;
  if (condition.indexOf("snow") >= 0) return WeatherScene::Snow;
  if (condition.indexOf("rain") >= 0 || condition.indexOf("drizzle") >= 0) return WeatherScene::Rain;
  if (condition.indexOf("fog") >= 0) return WeatherScene::Fog;
  if (condition.indexOf("partly") >= 0) return WeatherScene::PartlyCloudy;
  if (condition.indexOf("clear") >= 0) return WeatherScene::Clear;
  return WeatherScene::Cloudy;
}

inline void drawPlane(GFXcanvas16& frame, uint32_t tick) {
  frame.fillScreen(0);
  const int nose = static_cast<int>(tick % (frame.width() + 18)) - 3;
  constexpr int y = 4;
  constexpr uint16_t trail[] = {rgb(84, 174, 222), rgb(42, 103, 147), rgb(23, 50, 78)};
  for (int point = 0; point < 12; ++point) {
    frame.drawPixel(nose - 9 - point, y, trail[point / 4]);
  }
  constexpr uint16_t fuselage = rgb(225, 247, 255);
  frame.drawFastHLine(nose - 7, y, 8, fuselage);
  frame.drawLine(nose - 2, y, nose - 5, y - 3, fuselage);
  frame.drawLine(nose - 2, y, nose - 5, y + 3, fuselage);
  frame.drawPixel(nose - 7, y - 1, rgb(133, 200, 231));
  frame.drawPixel(nose - 7, y + 1, rgb(133, 200, 231));
  if (tick % 8 < 4) {
    frame.drawPixel(nose - 5, y - 3, rgb(246, 77, 82));
    frame.drawPixel(nose - 5, y + 3, rgb(83, 231, 147));
  }
}

inline void drawSkyLight(GFXcanvas16& frame, int x, int y, bool daylight, uint32_t tick) {
  if (!daylight) {
    frame.fillCircle(x, y, 5, rgb(204, 222, 255));
    frame.fillCircle(x + 3, y - 2, 5, 0);
    frame.drawPixel(4, 3, tick % 12 < 6 ? rgb(192, 224, 255) : rgb(59, 84, 135));
    frame.drawPixel(16, 5, tick % 16 < 8 ? rgb(59, 84, 135) : rgb(192, 224, 255));
    frame.drawPixel(15, 15, rgb(85, 111, 168));
    return;
  }

  frame.fillCircle(x, y, 4, rgb(255, 187, 53));
  frame.fillCircle(x - 1, y - 1, 2, rgb(255, 232, 130));
  constexpr int rayX[] = {0, 5, 7, 5, 0, -5, -7, -5};
  constexpr int rayY[] = {-7, -5, 0, 5, 7, 5, 0, -5};
  for (int i = 0; i < 8; ++i) {
    const uint16_t ray = (i + tick / 3) % 8 < 3 ? rgb(255, 197, 67) : rgb(152, 83, 28);
    frame.drawLine(x + rayX[i] * 3 / 4, y + rayY[i] * 3 / 4, x + rayX[i], y + rayY[i], ray);
  }
}

inline void drawCloud(GFXcanvas16& frame, int x, int y, uint16_t top, uint16_t base) {
  frame.fillRoundRect(x - 7, y + 3, 15, 7, 3, base);
  frame.fillCircle(x - 4, y + 4, 3, top);
  frame.fillCircle(x, y + 2, 4, top);
  frame.fillCircle(x + 5, y + 5, 3, top);
  frame.fillRoundRect(x - 6, y + 4, 13, 4, 2, top);
}

inline void drawPrecipitation(GFXcanvas16& frame, WeatherScene scene, uint32_t tick) {
  const bool storm = scene == WeatherScene::Storm;
  drawCloud(frame, 10, 2, storm ? rgb(121, 126, 193) : rgb(154, 196, 224), rgb(57, 85, 122));

  if (storm && tick % 40 < 5) {
    frame.drawLine(12, 8, 8, 14, rgb(255, 216, 85));
    frame.drawFastHLine(8, 14, 5, rgb(255, 241, 154));
    frame.drawLine(12, 14, 9, 19, rgb(255, 216, 85));
    return;
  }

  for (int i = 0; i < 3; ++i) {
    const int x = 4 + i * 5;
    if (scene == WeatherScene::Snow) {
      const int y = 12 + (tick / 2 + i * 3) % 8;
      const int drift = static_cast<int>((tick / 5 + i) % 3) - 1;
      frame.drawPixel(x + drift, y, rgb(235, 248, 255));
      frame.drawPixel(x + drift + 1, y, rgb(101, 167, 216));
      frame.drawPixel(x + drift, y - 1, rgb(101, 167, 216));
    } else {
      const int y = 12 + (tick * 2 + i * 3) % 8;
      frame.drawLine(x, y, x - 1, y + 2, rgb(111, 211, 255));
    }
  }
}

inline void drawWeather(GFXcanvas16& frame, WeatherScene scene, bool daylight, uint32_t tick) {
  frame.fillScreen(0);
  const int drift = static_cast<int>((tick / 7) % 6);
  const int slide = drift < 3 ? drift : 5 - drift;
  switch (scene) {
    case WeatherScene::Clear:
      drawSkyLight(frame, 10, 10, daylight, tick);
      break;
    case WeatherScene::PartlyCloudy:
      drawSkyLight(frame, 7, 7, daylight, tick);
      drawCloud(frame, 10 + slide, 9, rgb(178, 219, 241), rgb(78, 121, 156));
      break;
    case WeatherScene::Cloudy:
      drawCloud(frame, 8 + slide, 4, rgb(104, 150, 186), rgb(48, 76, 107));
      drawCloud(frame, 12 - slide, 9, rgb(178, 216, 240), rgb(80, 119, 154));
      break;
    case WeatherScene::Fog:
      for (int i = 0; i < 4; ++i) {
        const int x = 2 + (slide + i) % 4;
        frame.drawFastHLine(x, 5 + i * 3, 12, i % 2 == 0 ? rgb(151, 197, 220) : rgb(74, 117, 143));
      }
      break;
    case WeatherScene::Rain:
    case WeatherScene::Snow:
    case WeatherScene::Storm:
      drawPrecipitation(frame, scene, tick);
      break;
  }
}

}  // namespace animation
