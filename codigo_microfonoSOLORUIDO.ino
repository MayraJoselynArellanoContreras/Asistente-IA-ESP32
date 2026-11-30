
#include <Arduino.h>
#include <driver/i2s.h>

#define I2S_SCK 26
#define I2S_WS  25
#define I2S_SD  33
#define I2S_PORT I2S_NUM_0

#define SAMPLE_RATE 16000
#define N_MUESTRAS 256

#define TIEMPO_CALIBRACION 3000
#define FACTOR_SENSIBILIDAD 1.8
#define UMBRAL_MINIMO 30000

#define BLOQUES_ACTIVACION 5
#define BLOQUES_DESACTIVACION 12

int32_t buffer[N_MUESTRAS];

float ruidoBase = 0;
float umbralActivacion = UMBRAL_MINIMO;
float umbralDesactivacion = UMBRAL_MINIMO * 0.65;

bool escuchando = false;

int contadorActivacion = 0;
int contadorDesactivacion = 0;

bool iniciarI2S() {
  i2s_config_t config = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
    .sample_rate = SAMPLE_RATE,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT,
    .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 8,
    .dma_buf_len = 64,
    .use_apll = false,
    .tx_desc_auto_clear = false,
    .fixed_mclk = 0
  };

  i2s_pin_config_t pines = {
    .bck_io_num = I2S_SCK,
    .ws_io_num = I2S_WS,
    .data_out_num = I2S_PIN_NO_CHANGE,
    .data_in_num = I2S_SD
  };

  esp_err_t e1 = i2s_driver_install(
    I2S_PORT, &config, 0, NULL
  );

  if (e1 != ESP_OK) {
    Serial.printf("Error instalando I2S: %d\n", e1);
    return false;
  }

  esp_err_t e2 = i2s_set_pin(I2S_PORT, &pines);

  if (e2 != ESP_OK) {
    Serial.printf("Error configurando pines: %d\n", e2);
    return false;
  }

  return true;
}

bool leerNivel(long &amplitud) {
  size_t bytesLeidos = 0;

  esp_err_t resultado = i2s_read(
    I2S_PORT,
    buffer,
    sizeof(buffer),
    &bytesLeidos,
    portMAX_DELAY
  );

  if (resultado != ESP_OK || bytesLeidos == 0) {
    return false;
  }

  int n = bytesLeidos / sizeof(int32_t);

  long long suma = 0;

  for (int i = 0; i < n; i++) {
    buffer[i] = buffer[i] >> 8;
    suma += buffer[i];
  }

  long promedio = suma / n;
  long long acumulado = 0;

  for (int i = 0; i < n; i++) {
    acumulado += abs((long)(buffer[i] - promedio));
  }

  amplitud = acumulado / n;
  return true;
}

void calibrarMicrofono() {
  Serial.println("\nCalibrando ruido ambiental...");
  Serial.println("Mantente en silencio.");

  unsigned long inicio = millis();
  long long suma = 0;
  int cantidad = 0;

  while (millis() - inicio < TIEMPO_CALIBRACION) {
    long nivel;

    if (leerNivel(nivel)) {
      suma += nivel;
      cantidad++;
    }
  }

  if (cantidad > 0) {
    ruidoBase = (float)suma / cantidad;
  } else {
    ruidoBase = UMBRAL_MINIMO;
  }

 umbralActivacion = max((float)UMBRAL_MINIMO,
                       (float)(ruidoBase * FACTOR_SENSIBILIDAD));

  umbralDesactivacion = umbralActivacion * 0.65;

  Serial.printf("Ruido base: %.0f\n", ruidoBase);
  Serial.printf("Umbral de activacion: %.0f\n", umbralActivacion);
  Serial.println("Calibracion terminada.\n");
}

void setup() {
  Serial.begin(115200);
  delay(1000);

  Serial.println("\n=== DETECTOR DE SONIDO INMP441 ===");

  if (!iniciarI2S()) {
    Serial.println("No se pudo iniciar I2S.");
    while (true) delay(1000);
  }

  calibrarMicrofono();
}

void loop() {
  long nivel;

  if (!leerNivel(nivel)) {
    Serial.println("Error leyendo audio.");
    return;
  }

  if (!escuchando) {
    // Adaptar lentamente el ruido ambiental
    ruidoBase = ruidoBase * 0.995 + nivel * 0.005;

    umbralActivacion = max((float)UMBRAL_MINIMO,
                       (float)(ruidoBase * FACTOR_SENSIBILIDAD));

    umbralDesactivacion = umbralActivacion * 0.65;

    if (nivel > umbralActivacion) {
      contadorActivacion++;
    } else {
      contadorActivacion = 0;
    }

    if (contadorActivacion >= BLOQUES_ACTIVACION) {
      escuchando = true;
      contadorActivacion = 0;
      contadorDesactivacion = 0;

      Serial.println("\n>>> SONIDO DETECTADO: ESCUCHANDO <<<");
    }

  } else {
    if (nivel < umbralDesactivacion) {
      contadorDesactivacion++;
    } else {
      contadorDesactivacion = 0;
    }

    if (contadorDesactivacion >= BLOQUES_DESACTIVACION) {
      escuchando = false;
      contadorDesactivacion = 0;

      Serial.println("\n>>> SILENCIO: ESPERANDO <<<");
    }
  }

  Serial.printf(
    "Nivel: %7ld | Ruido: %7.0f | Umbral: %7.0f | %s\n",
    nivel,
    ruidoBase,
    umbralActivacion,
    escuchando ? "ESCUCHANDO" : "ESPERANDO"
  );
}
