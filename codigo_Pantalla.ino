#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

#define SCREEN_WIDTH  128
#define SCREEN_HEIGHT 64

#define OLED_CLK   18   // D0
#define OLED_MOSI  23   // D1
#define OLED_DC    16
#define OLED_RESET 19
#define OLED_CS    17

// SPI por software: funciona con cualquier pin
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT,
                         OLED_MOSI, OLED_CLK, OLED_DC, OLED_RESET, OLED_CS);

void setup() {
  Serial.begin(115200);

  if (!display.begin(SSD1306_SWITCHCAPVCC)) {
    Serial.println(F("Error: no se detecta la pantalla OLED"));
    for (;;);
  }

  display.clearDisplay();
  display.setTextSize(2);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);
  display.println(F("OLED OK!"));
  display.setTextSize(1);
  display.println(F("ESP32 + SSD1306"));
  display.display();
  delay(2000);

  display.clearDisplay();
  display.drawRect(0, 0, 128, 64, SSD1306_WHITE);
  display.fillCircle(32, 32, 15, SSD1306_WHITE);
  display.drawLine(0, 0, 127, 63, SSD1306_WHITE);
  display.display();
  delay(2000);
}

void loop() {
  static unsigned long n = 0;
  display.clearDisplay();
  display.setTextSize(2);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 20);
  display.print(F("Cont: "));
  display.println(n++);
  display.display();
  delay(500);
}