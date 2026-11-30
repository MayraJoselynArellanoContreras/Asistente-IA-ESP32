#include "BluetoothA2DPSource.h"
#include <math.h>

BluetoothA2DPSource a2dp_source;

const float FRECUENCIA = 440.0;
const float MUESTREO = 44100.0;

const int VOLUMEN = 1000;

float fase = 0.0;
const float incremento = 2.0 * PI * FRECUENCIA / MUESTREO;

int32_t generarAudio(uint8_t *datos, int32_t bytes) {

  int16_t *muestras = (int16_t *)datos;
  int cuadros = bytes / 4;

  for (int i = 0; i < cuadros; i++) {

    int16_t sonido = (int16_t)(sin(fase) * VOLUMEN);

    muestras[i * 2] = sonido;
    muestras[i * 2 + 1] = sonido;

    fase += incremento;

    if (fase >= 2.0 * PI) {
      fase -= 2.0 * PI;
    }
  }

  return cuadros * 4;
}

void setup() {

  Serial.begin(115200);

  Serial.println("Iniciando Bluetooth...");
  Serial.println("Buscando bocina JB-8812...");

  a2dp_source.set_data_callback(generarAudio);

  a2dp_source.start("JB-8812");
}

void loop() {
  delay(1000);
}