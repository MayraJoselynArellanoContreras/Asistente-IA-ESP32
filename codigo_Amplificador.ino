
#include <Arduino.h>
#include <ESP_I2S.h>

// Pines del ESP32
#define I2S_BCLK 27
#define I2S_LRC  14
#define I2S_DIN  22

// Configuracion del audio
const int frecuencia = 440;
const int amplitud = 500;
const int sampleRate = 8000;

const unsigned int medioCiclo =
  sampleRate / frecuencia / 2;

I2SClass i2s;

int16_t muestra = amplitud;
unsigned int contador = 0;

void setup() {
  Serial.begin(115200);
  delay(1000);

  Serial.println("Iniciando prueba de audio...");

  // Configurar pines I2S
  i2s.setPins(I2S_BCLK, I2S_LRC, I2S_DIN);

  // Inicializar transmisor I2S
  if (!i2s.begin(
        I2S_MODE_STD,
        sampleRate,
        I2S_DATA_BIT_WIDTH_16BIT,
        I2S_SLOT_MODE_STEREO)) {

    Serial.println("ERROR: No se pudo iniciar I2S");

    while (true) {
      delay(1000);
    }
  }

  Serial.println("I2S iniciado correctamente");
  Serial.println("Reproduciendo tono de 440 Hz...");
}

void loop() {

  if (contador % medioCiclo == 0) {
    muestra = -muestra;
  }

  int16_t izquierdo = muestra;
  int16_t derecho = muestra;

  i2s.write(&izquierdo, sizeof(izquierdo));
  i2s.write(&derecho, sizeof(derecho));

  contador++;
}
