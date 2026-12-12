#pragma once
// LovyanGFX-Setup für ESP32-3248S035C (ST7796 SPI + GT911 I2C)
#define LGFX_USE_V1
#include <LovyanGFX.hpp>
#include "config.h"

class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ST7796 _panel;
  lgfx::Bus_SPI      _bus;
  lgfx::Light_PWM    _light;
  lgfx::Touch_GT911  _touch;

public:
  LGFX() {
    { auto c = _bus.config();
      c.spi_host   = SPI2_HOST;      // HSPI
      c.spi_mode   = 0;
      c.freq_write = 40000000;
      c.freq_read  = 16000000;
      c.spi_3wire  = false;
      c.use_lock   = true;
      c.dma_channel = SPI_DMA_CH_AUTO;
      c.pin_sclk = 14; c.pin_mosi = 13; c.pin_miso = 12; c.pin_dc = 2;
      _bus.config(c);
      _panel.setBus(&_bus); }

    { auto c = _panel.config();
      c.pin_cs = 15; c.pin_rst = -1; c.pin_busy = -1;
      c.panel_width = 320; c.panel_height = 480;
      c.offset_x = 0; c.offset_y = 0; c.offset_rotation = 0;
      c.readable = true;
      c.invert = DISPLAY_INVERT;
      c.rgb_order = DISPLAY_BGR;
      c.dlen_16bit = false;
      c.bus_shared = false;
      _panel.config(c); }

    { auto c = _light.config();
      c.pin_bl = 27; c.invert = false; c.freq = 12000; c.pwm_channel = 7;
      _light.config(c);
      _panel.setLight(&_light); }

    { auto c = _touch.config();
      c.x_min = 0; c.x_max = 319; c.y_min = 0; c.y_max = 479;
      c.pin_int = -1;           // INT ist auf vielen Boards falsch geroutet -> Polling
      c.pin_rst = 25;
      c.bus_shared = false;
      c.offset_rotation = 0;
      c.i2c_port = 1;
      c.i2c_addr = TOUCH_I2C_ADDR;
      c.pin_sda = 33; c.pin_scl = 32;
      c.freq = 400000;
      _touch.config(c);
      _panel.setTouch(&_touch); }

    setPanel(&_panel);
  }
};
