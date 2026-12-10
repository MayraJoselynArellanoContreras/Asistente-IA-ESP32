/*
  Tami: mascota tamagotchi con ESP32 + OLED SSD1306 (SPI) + micrófono INMP441 + bocina Bluetooth.

  Te oye (detector calibrado) -> manda el audio a tu PC por el enlace del panel -> el PC lo pasa
  a texto, consulta a Ollama y devuelve la respuesta YA HABLADA -> la ESP32 la reproduce en la bocina.
  La pantalla solo muestra ojos con distintas expresiones. La respuesta también sale en el monitor serial.

  El botón "Escuchar 3 s" de la página graba 3 segundos con el micrófono del ESP32 y muestra lo que oyó y la respuesta.

  CHAT WEB: abre la IP del ESP32 en el navegador (la imprime el monitor serial al arrancar), o conéctate a la
  red WiFi "Tami" (clave tami12345) y abre http://192.168.4.1. Escribe una pregunta y verás el chat.

  Voz de respuesta: elige BOCINA_MODO más abajo (0 sin bocina, 1 Bluetooth, 2 amplificador por cable).
  Solo el modo 1 necesita la librería "ESP32-A2DP" (pschatzmann) y, en Arduino IDE,
    Herramientas -> Partition Scheme -> "Huge APP (3MB No OTA/1MB SPIFFS)".
  OJO: el modo 1 solo cabe en un ESP32 con PSRAM (WROVER). Sin PSRAM quedan ~10 KB de RAM libre.

  Monitor serial (115200, "Nueva línea"):
    v                      -> te escucha ahora (si la escucha automática está desactivada)
    n                      -> muestra ruido base y umbral del micrófono
    d                      -> diagnostica la conexión con el servidor (WiFi, DNS, HTTPS)
    l                      -> activa/desactiva la impresión continua de niveles del micrófono
    a                      -> activa/desactiva la escucha automática (sin ella solo habla con "v")
    i                      -> muestra las direcciones de la página web (IP actual)
    m                      -> prueba del micrófono: muestra los datos crudos que llegan por I2S
    cualquier otro texto   -> se lo manda a Tami como pregunta escrita (también la dice en voz alta)
*/
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <driver/i2s.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// ---------- CONFIGURACIÓN ----------
const char* WIFI_SSID = "WIFIE51379";   // Nombre de tu red WiFi
const char* WIFI_PASS = "XL7WV7Q5V9CHA3G1";   // Contraseña de tu red WiFi
// Enlace copiado del panel (botón "Copiar"), sin nada al final.
// El túnel gratis cambia de dirección cada vez que se reinicia: hay que actualizarlo.
// IMPORTANTE: debe terminar en /t/ + tu token (es lo que copia el botón "Copiar enlace Arduino" del panel).
// Si solo pones la dirección de trycloudflare.com, el ESP32 no puede conectarse.
const char* ENLACE = "https://lib-carlos-transmission-measure.trycloudflare.com/t/yZ0s2E16CwCViXDD";
const char* BOCINA = "JB-8812";         // nombre de la bocina Bluetooth (solo modo 1)
// Voz de respuesta:
//   0 = sin bocina: la respuesta solo sale en el monitor serial (úsalo para probar todo lo demás)
//   1 = bocina Bluetooth: REQUIERE un ESP32 con PSRAM (WROVER); sin ella no queda RAM para WiFi + HTTPS
//   2 = amplificador I2S por cable (MAX98357A + bocina): funciona en cualquier ESP32
#ifndef BOCINA_MODO
#define BOCINA_MODO 0
#endif
const bool AP_ACTIVO = true;             // crea la red WiFi propia de Tami (útil si el WiFi de la escuela aísla los equipos)
const char* AP_SSID = "Tami";
const char* AP_PASS = "tami12345";      // mínimo 8 caracteres
#define DURACION_BOTON_MS 3000          // lo que graba el botón "Escuchar" de la página
#define MIC_DERECHO true                // canal inicial (true = derecho, pin L/R a 3.3V); si está mudo, cambia solo al otro
#define USAR_HTTP10 true               // evita respuestas "chunked" (necesario para leer el audio directo)
#define DNS_PUBLICO true               // usa los DNS 1.1.1.1 y 8.8.8.8 en vez de los de la red (evita filtros de DNS que bloquean los túneles)
const bool MIC_ACTIVO = true;           // false para desactivar el micrófono (queda solo el chat web y el serial)
bool ESCUCHA_AUTOMATICA = true;         // true: se activa sola al oír una voz; con "a" en el serial se activa o desactiva
bool DEBUG_NIVELES = true;              // imprime Nivel / Ruido / Umbral; con "l" en el serial se activa o desactiva
#define INTERVALO_DEBUG_MS 3000         // cada cuánto imprime los niveles
#define PIN_BOTON -1                    // botón opcional (el otro lado a GND); -1 = sin botón

// Micrófono (misma lógica de tu detector)
#define TIEMPO_CALIBRACION  3000
#define FACTOR_SENSIBILIDAD 1.8
#define UMBRAL_MINIMO       30000
#define BLOQUES_ACTIVACION  5      // bloques seguidos sobre el umbral para activarse
#define SILENCIO_FIN_MS     1000   // silencio que marca el fin de tu frase
#define ESPERA_VOZ_MS       5000   // (modo manual) cuánto espera a que empieces a hablar
#define GANANCIA_BITS       8      // 8 = sin ganancia; menos = más fuerte (mira el "pico" en el serial)
#define UMBRAL_SUSTO        4000000 // ruido que la sobresalta (tu micrófono marca ~500000-1700000 al hablar)
#define MS_DORMIR           60000UL
#define MARGEN_TLS          60000  // RAM que se deja libre para la conexión segura
#define VOLUMEN_PCT         100    // volumen de la voz (100 = tal cual; sube o baja aquí)

// ---------- PINES ----------
#define OLED_CLK 18
#define OLED_MOSI 23
#define OLED_DC 16
#define OLED_RESET 19
#define OLED_CS 17
#define I2S_SCK 26
#define I2S_WS 25
#define I2S_SD 33
#define I2S_PORT I2S_NUM_0
#define SPK_BCLK 27                     // MAX98357A (modo 2): BCLK -> 27, LRC -> 14, DIN -> 32
#define SPK_LRC 14
#define SPK_DIN 32
#define SPK_PORT I2S_NUM_1

Adafruit_SSD1306 display(128, 64, OLED_MOSI, OLED_CLK, OLED_DC, OLED_RESET, OLED_CS);
WebServer server(80);

// =====================================================================
//                         OJOS (expresiones)
// =====================================================================
enum { C_NEUTRAL, C_FELIZ, C_PENSANDO, C_ESCUCHANDO, C_HABLANDO, C_TRISTE, C_SORPRENDIDO, C_DORMIDO };

// tipo: 0 abierto, 1 feliz (^), 2 cerrado, 3 triste, 4 sorpresa
struct Ojos { uint8_t rx, ry; int8_t px, py; uint8_t tipo; };
const Ojos CARAS[] = {
  {10, 12, 0,  0, 0},   // neutral
  {10, 12, 0,  0, 1},   // feliz
  {10, 12, 4, -5, 0},   // pensando (mira arriba)
  {12, 14, 0,  0, 0},   // escuchando (ojos grandes)
  {10, 12, 0,  0, 0},   // hablando (rebota)
  { 9, 11, 0,  3, 3},   // triste
  {13, 13, 0,  0, 4},   // sorprendida
  {10, 12, 0,  0, 2},   // dormida
};

int cara = C_NEUTRAL;
unsigned long caraHasta = 0, actividad = 0;   // caraHasta = 0: la cara se queda

void ponerCara(int c, unsigned long ms) {
  cara = c;
  caraHasta = ms ? millis() + ms : 0;
  actividad = millis();
}

void dibujar() {
  unsigned long t = millis();
  Ojos o = CARAS[cara];
  int tipo = o.tipo;
  if (tipo == 0 && (t % 3500) < 160) tipo = 2;                       // parpadeo
  int y = 30 + ((cara == C_HABLANDO) ? ((t / 150) % 2) * 2 : 0);

  display.clearDisplay();
  for (int k = 0; k < 2; k++) {
    int x = k ? 92 : 36;
    int lado = k ? 1 : -1;                                           // lado exterior del ojo
    switch (tipo) {
      case 0:
      case 3:
        display.fillRoundRect(x - o.rx, y - o.ry, o.rx * 2, o.ry * 2, 6, SSD1306_WHITE);
        display.fillCircle(x + o.px, y + o.py, 4, SSD1306_BLACK);
        if (tipo == 3) {                                             // párpado caído
          int xe = x + lado * (o.rx + 1), xi = x - lado * (o.rx + 1), yt = y - o.ry - 1;
          display.fillTriangle(xe, yt, xi, yt, xe, yt + 10, SSD1306_BLACK);
        }
        break;
      case 1:
        for (int d = 0; d < 3; d++) {
          display.drawLine(x - 10, y + 6 + d, x, y - 5 + d, SSD1306_WHITE);
          display.drawLine(x, y - 5 + d, x + 10, y + 6 + d, SSD1306_WHITE);
        }
        break;
      case 2:
        for (int d = 0; d < 3; d++) display.drawFastHLine(x - 10, y + d, 20, SSD1306_WHITE);
        break;
      case 4:
        display.drawCircle(x, y, o.rx, SSD1306_WHITE);
        display.fillCircle(x, y, 3, SSD1306_WHITE);
        break;
    }
  }
  display.display();
}

// =====================================================================
//                         MICRÓFONO (INMP441)
// =====================================================================
#define PRE BLOQUES_ACTIVACION
int32_t buf[256];
int32_t raw[512];               // lectura estéreo (izquierdo, derecho)
int canalMic = MIC_DERECHO ? 1 : 0;   // canal con señal (0 = izquierdo, 1 = derecho); se corrige solo
int32_t pre[PRE][256];          // últimos bloques: así no se pierde el inicio de la frase
int preC[PRE], preI = 0;
float ruidoBase = 0, umbral = UMBRAL_MINIMO;
long nivelAct = 0;
int contAct = 0;
unsigned long ignoraHasta = 0;  // no escuchar mientras habla (evita que se oiga a sí misma)
bool micOk = false;             // el I2S del micrófono se pudo iniciar

bool iniciarI2S() {
  i2s_config_t cfg = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
    .sample_rate = 16000,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT,
    .channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT,     // se leen los dos canales y se elige el que trae señal
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 10,
    .dma_buf_len = 128,
    .use_apll = false,
    .tx_desc_auto_clear = false,
    .fixed_mclk = 0
  };
  i2s_pin_config_t pines = { .bck_io_num = I2S_SCK, .ws_io_num = I2S_WS,
                             .data_out_num = I2S_PIN_NO_CHANGE, .data_in_num = I2S_SD };
  esp_err_t e1 = i2s_driver_install(I2S_PORT, &cfg, 0, NULL);
  if (e1 != ESP_OK) { Serial.printf("ERROR instalando I2S: %d\n", (int)e1); return false; }
  esp_err_t e2 = i2s_set_pin(I2S_PORT, &pines);
  if (e2 != ESP_OK) { Serial.printf("ERROR configurando pines I2S: %d\n", (int)e2); return false; }
  i2s_zero_dma_buffer(I2S_PORT);
  Serial.println("Micrófono OK");
  return true;
}

// Lee un bloque estéreo (izquierdo, derecho) y se queda con el canal que trae señal:
// así no importa si el pin L/R del INMP441 va a GND o a 3.3V.
// Deja en buf las muestras (24 bits, sin componente continua) y en 'nivel' su amplitud media.
int leer(long& nivel) {
  size_t b = 0;
  if (i2s_read(I2S_PORT, raw, sizeof(raw), &b, 50) != ESP_OK || b == 0) return 0;
  int n = b / 8;                                   // cuadros (izquierdo + derecho)
  if (n == 0) return 0;
  long long s[2] = {0, 0}, a[2] = {0, 0};
  for (int i = 0; i < n; i++) {
    raw[2 * i] >>= 8; raw[2 * i + 1] >>= 8;
    s[0] += raw[2 * i]; s[1] += raw[2 * i + 1];
  }
  int32_t m[2] = { (int32_t)(s[0] / n), (int32_t)(s[1] / n) };
  for (int i = 0; i < n; i++) { a[0] += abs(raw[2 * i] - m[0]); a[1] += abs(raw[2 * i + 1] - m[1]); }
  if (a[1] > 2 * a[0] + 1000) canalMic = 1;        // el otro canal está mudo: cambia
  else if (a[0] > 2 * a[1] + 1000) canalMic = 0;
  for (int i = 0; i < n; i++) buf[i] = raw[2 * i + canalMic] - m[canalMic];
  nivel = a[canalMic] / n;
  return n;
}

void actualizarUmbral() { umbral = max((float)UMBRAL_MINIMO, ruidoBase * (float)FACTOR_SENSIBILIDAD); }

void calibrar() {
  Serial.println("Calibrando ruido ambiental: mantente en silencio 3 s...");
  // Prueba rápida: si "Muestras" sale 0 el I2S no está recibiendo datos.
  for (int i = 0; i < 5; i++) {
    long nivelPrueba = 0;
    int muestras = leer(nivelPrueba);
    Serial.printf("Prueba %d | Muestras: %d | Nivel: %ld\n", i + 1, muestras, nivelPrueba);
  }
  unsigned long t0 = millis();
  long long suma = 0;
  int k = 0;
  long nv;
  while (millis() - t0 < TIEMPO_CALIBRACION) if (leer(nv)) { suma += nv; k++; }
  ruidoBase = k ? (float)suma / k : UMBRAL_MINIMO;
  actualizarUmbral();
  Serial.printf("Bloques leídos en calibración: %d\n", k);
  Serial.printf("Ruido base: %.0f | Umbral: %.0f\n", ruidoBase, umbral);
  if (k == 0) Serial.println("¡¡ El micrófono no entregó datos !! Revisa cableado / pines / core 2.0.x");
  else if (ruidoBase < 1) Serial.println("¡OJO! Ningún canal del micrófono trae audio (nivel 0): es cableado. Revisa SD->GPIO33, SCK->GPIO26, WS->GPIO25, VDD->3.3V y GND, y que los cables estén firmes.");
  Serial.printf("[Mic] canal en uso: %s\n", canalMic ? "derecho" : "izquierdo");
}

void guardarPre(int c) { memcpy(pre[preI], buf, c * 4); preC[preI] = c; preI = (preI + 1) % PRE; }

// Modo manual: espera a que empieces a hablar
bool esperarVoz(unsigned long ms) {
  unsigned long t0 = millis();
  int cont = 0;
  long nv;
  while (millis() - t0 < ms) {
    int c = leer(nv);
    if (!c) continue;
    guardarPre(c);
    cont = nv > umbral ? cont + 1 : 0;
    if (cont >= BLOQUES_ACTIVACION) return true;
  }
  return false;
}

// --- grabación en memoria: audio de 8 bits (µ-law) para que quepa en la RAM ---
uint8_t* aud;
unsigned long duracionFija = 0;   // >0: graba exactamente ese tiempo (botón de la página), sin esperar a que haya silencio
size_t nM, maxM;
uint32_t rateGrab;
int decim, cp;
long ap, pico;

// 16 bits -> µ-law de 8 bits (G.711): la mitad de memoria y calidad de sobra para voz
uint8_t ulaw(int v) {
  int signo = 0;
  if (v < 0) { v = -v; signo = 0x80; }
  if (v > 32635) v = 32635;
  v += 0x84;
  int e = 7;
  for (int mask = 0x4000; (v & mask) == 0 && e > 0; mask >>= 1) e--;
  return (uint8_t)~(signo | (e << 4) | ((v >> (e + 3)) & 0x0F));
}

void guardar(const int32_t* b, int c) {
  for (int i = 0; i < c && nM < maxM; i++) {
    long v = constrain(b[i] >> GANANCIA_BITS, -32768, 32767);
    if (labs(v) > pico) pico = labs(v);
    if (decim == 1) aud[nM++] = ulaw(v);
    else { ap += v; if (++cp == 2) { aud[nM++] = ulaw(ap / 2); ap = 0; cp = 0; } }   // 16 kHz -> 8 kHz
  }
}

// Graba hasta que hagas silencio y devuelve el audio (liberar con free) o NULL.
// Con PSRAM: 16 kHz, hasta 8 s. Sin PSRAM: 8 kHz y lo que alcance la RAM (máx. 6 s).
uint8_t* grabar(size_t& bytes, String& err) {
  bool ps = psramFound();
  rateGrab = ps ? 16000 : 8000;
  decim = ps ? 1 : 2;                         // el micrófono va a 16 kHz; sin PSRAM se baja a 8 kHz
  maxM = (size_t)rateGrab * (ps ? 8 : 6);
  if (!ps) {
    size_t libre = ESP.getMaxAllocHeap();
    if (libre < MARGEN_TLS + 10000) { err = "Poca memoria libre (" + String(libre) + " bytes)."; return NULL; }
    maxM = min((size_t)(libre - MARGEN_TLS), maxM);
  }
  aud = (uint8_t*)(ps ? ps_malloc(maxM) : malloc(maxM));
  if (!aud) { err = "No hay memoria para grabar."; return NULL; }
  nM = 0; cp = 0; ap = 0; pico = 0;
  Serial.printf("[Mic] %u Hz, hasta %.1f s (%s)\n", (unsigned)rateGrab, (float)maxM / rateGrab, ps ? "PSRAM" : "RAM interna");

  if (!duracionFija) for (int k = 0; k < PRE; k++) { int j = (preI + k) % PRE; guardar(pre[j], preC[j]); }
  float umbralDes = umbral * 0.65;
  unsigned long t0 = millis(), ultVoz = t0, ultDib = 0;
  long nv;
  while (nM < maxM && millis() - t0 < (duracionFija ? duracionFija : 15000)) {
    unsigned long t = millis();
    if (!duracionFija && t - ultVoz > SILENCIO_FIN_MS) break;        // terminaste de hablar
    if (t - ultDib > 150) { dibujar(); ultDib = t; }
    int c = leer(nv);
    if (!c) continue;
    if (nv > umbralDes) ultVoz = t;
    guardar(buf, c);
  }
  if (nM < rateGrab / 2) { free(aud); err = "Audio muy corto. Intenta de nuevo."; return NULL; }
  bytes = nM;
  return aud;
}

// =====================================================================
//                         BOCINA (Bluetooth A2DP)
// =====================================================================
#if BOCINA_MODO == 1
#include "BluetoothA2DPSource.h"
BluetoothA2DPSource a2dp_source;
// El PC manda la voz a 22050 Hz, mono, 16 bits. La ESP32 la guarda en un buffer circular
// y la callback de Bluetooth la saca a 44100 Hz estéreo (cada muestra se repite 2 veces).
#define RING 16384              // potencia de 2
uint8_t ring[RING];
volatile uint32_t rIni = 0, rFin = 0;
volatile bool sonando = false;

int32_t datosAudio(uint8_t* data, int32_t bytes) {
  int16_t* o = (int16_t*)data;
  int cuadros = bytes / 4;
  static int16_t cur = 0;
  static bool segundo = false;
  for (int i = 0; i < cuadros; i++) {
    if (!segundo) {
      cur = 0;                                                       // sin datos = silencio
      uint32_t ini = rIni;
      if (sonando && (rFin - ini) >= 2) {
        int16_t m = (int16_t)((ring[(ini + 1) & (RING - 1)] << 8) | ring[ini & (RING - 1)]);
        rIni = ini + 2;
        cur = constrain((long)m * VOLUMEN_PCT / 100, -32768, 32767);
      }
    }
    segundo = !segundo;
    o[i * 2] = o[i * 2 + 1] = cur;
  }
  return cuadros * 4;
}

// Lee el audio que viene en la respuesta HTTP y lo va reproduciendo mientras llega
void reproducir(WiFiClient* s, int32_t resto) {
  if (!a2dp_source.is_connected()) { Serial.println("[Bocina] no conectada: solo texto."); ponerCara(C_HABLANDO, 3000); return; }
  rIni = rFin = 0;
  ponerCara(C_HABLANDO, 0);
  uint8_t tmp[512];
  unsigned long ult = millis(), dib = 0;
  while (resto != 0 && millis() - ult < 8000) {
    int disp = s->available();
    int n = min(min(disp, RING - (int)(rFin - rIni)), 512);
    if (resto > 0) n = min(n, (int)resto);
    if (n > 0) {
      n = s->readBytes(tmp, n);
      for (int i = 0; i < n; i++) ring[(rFin + i) & (RING - 1)] = tmp[i];
      __sync_synchronize();
      rFin += n;
      if (resto > 0) resto -= n;
      ult = millis();
      if (!sonando && (rFin - rIni) >= 6144) sonando = true;        // precarga para evitar cortes
    } else if (!s->connected() && disp == 0) break;
    else delay(2);
    if (millis() - dib > 100) { dib = millis(); dibujar(); }
  }
  sonando = true;                                                    // audio corto: suena lo que haya
  unsigned long fin = millis() + 4000;
  while ((rFin - rIni) > 1 && millis() < fin) { delay(20); dibujar(); }
  delay(400);                                                        // cola del Bluetooth
  sonando = false;
  ponerCara(C_FELIZ, 2500);
}
#elif BOCINA_MODO == 2
// Amplificador I2S por cable (MAX98357A): la voz llega a 22050 Hz, mono, 16 bits, y se reproduce directo.
void iniciarBocina() {
  i2s_config_t cfg = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX),
    .sample_rate = 22050,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
    .channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT,
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 8,
    .dma_buf_len = 256,
    .use_apll = false,
    .tx_desc_auto_clear = true,               // si falta audio suena silencio, no se repite
    .fixed_mclk = 0
  };
  i2s_pin_config_t pines = { .bck_io_num = SPK_BCLK, .ws_io_num = SPK_LRC,
                             .data_out_num = SPK_DIN, .data_in_num = I2S_PIN_NO_CHANGE };
  bool ok = i2s_driver_install(SPK_PORT, &cfg, 0, NULL) == ESP_OK && i2s_set_pin(SPK_PORT, &pines) == ESP_OK;
  Serial.println(ok ? "Bocina I2S OK" : "ERROR al iniciar la bocina I2S");
}

// Lee el audio de la respuesta HTTP y lo reproduce mientras llega
void reproducir(WiFiClient* s, int32_t resto) {
  ponerCara(C_HABLANDO, 0);
  int16_t mono[128], est[256];
  unsigned long ult = millis(), dib = 0;
  while (resto != 0 && millis() - ult < 8000) {
    int quiero = min(s->available(), (int)sizeof(mono));
    if (resto > 0) quiero = min(quiero, (int)resto);
    quiero &= ~1;                                                    // muestras de 2 bytes
    if (quiero >= 2) {
      int n = s->readBytes((uint8_t*)mono, quiero) / 2;
      for (int i = 0; i < n; i++)
        est[i * 2] = est[i * 2 + 1] = constrain((long)mono[i] * VOLUMEN_PCT / 100, -32768, 32767);
      size_t w;
      i2s_write(SPK_PORT, est, n * 4, &w, portMAX_DELAY);            // espera lugar: sigue el ritmo del audio
      if (resto > 0) resto -= n * 2;
      ult = millis();
    } else if (resto > 0 && resto < 2) break;
    else if (!s->connected() && s->available() == 0) break;
    else delay(2);
    if (millis() - dib > 100) { dib = millis(); dibujar(); }
  }
  delay(200);                                                        // deja terminar lo que queda en el búfer
  i2s_zero_dma_buffer(SPK_PORT);
  ponerCara(C_FELIZ, 2500);
}
#else
void reproducir(WiFiClient*, int32_t) { ponerCara(C_HABLANDO, 3000); }   // sin bocina: la respuesta sale en el serial y la página
#endif

// =====================================================================
//                         RED (servidor del panel)
// =====================================================================
bool conectar() {
  if (WiFi.status() == WL_CONNECTED) return true;
  static bool iniciado = false;
  if (!iniciado) { WiFi.begin(WIFI_SSID, WIFI_PASS); iniciado = true; }
  else WiFi.reconnect();
  for (int i = 0; i < 80 && WiFi.status() != WL_CONNECTED; i++) delay(250);   // hasta 20 s
  bool ok = WiFi.status() == WL_CONNECTED;
  if (ok && DNS_PUBLICO)   // misma IP que dio el router, pero con DNS públicos
    WiFi.config(WiFi.localIP(), WiFi.gatewayIP(), WiFi.subnetMask(), IPAddress(1, 1, 1, 1), IPAddress(8, 8, 8, 8));
  return ok;
}

String estadoWifi() {
  switch (WiFi.status()) {
    case WL_NO_SSID_AVAIL:  return "no encuentra la red \"" + String(WIFI_SSID) + "\" (nombre mal escrito o red de 5 GHz: el ESP32 solo usa 2.4 GHz)";
    case WL_CONNECT_FAILED: return "la red rechazó la conexión (clave incorrecta)";
    default:                return "sin conectar (clave incorrecta, red de 5 GHz, o red con inicio de sesión web)";
  }
}

// Dice en qué paso falla la conexión con el servidor: WiFi, DNS, TCP o TLS
String diagnosticar() {
  if (WiFi.status() != WL_CONNECTED) return "WiFi: " + estadoWifi();
  String url = ENLACE;
  int i = url.indexOf("://");
  String host = url.substring(i < 0 ? 0 : i + 3);
  int j = host.indexOf('/');
  if (j >= 0) host = host.substring(0, j);
  bool https = url.startsWith("https");
  IPAddress ip;
  if (!WiFi.hostByName(host.c_str(), ip))
    return "DNS: no se pudo resolver " + host + " (revisa el ENLACE; la red puede bloquear el DNS o los túneles)";
  if ((uint32_t)ip == 0)
    return "DNS: la red respondió 0.0.0.0 para " + host + " (un filtro de DNS del router o de la red bloquea los túneles) [DNS usado: " + WiFi.dnsIP().toString() + "]";
  WiFiClient tcp;
  if (!tcp.connect(ip, https ? 443 : 80, 6000))
    return "TCP: no se pudo abrir " + ip.toString() + " (la red bloquea la salida a internet o ese puerto)";
  tcp.stop();
  if (https) {
    WiFiClientSecure tls;
    tls.setInsecure();
    if (!tls.connect(host.c_str(), 443)) {
      char e[100] = "";
      tls.lastError(e, sizeof(e));
      return "TLS: falló la conexión segura (" + String(e) + ")";
    }
    tls.stop();
  }
  return "Red, DNS y HTTPS bien hacia " + host + ": el fallo está en la petición HTTP";
}

String urlenc(const String& s) {
  String o;
  char b[4];
  for (unsigned i = 0; i < s.length(); i++) {
    char c = s[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.') o += c;
    else { snprintf(b, 4, "%%%02X", (uint8_t)c); o += b; }
  }
  return o;
}

String jsonEsc(const String& s) {
  String o;
  for (unsigned i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"') o += "\\\"";
    else if (c == '\\') o += "\\\\";
    else if ((uint8_t)c < 0x20) o += ' ';
    else o += c;
  }
  return o;
}

// Historial del chat (lo muestra la página web): últimas N_CHAT conversaciones
#define N_CHAT 6
String chatQ[N_CHAT], chatR[N_CHAT];
int nChat = 0;
void agregarChat(const String& q, const String& r) {
  if (nChat == N_CHAT) {
    for (int i = 1; i < N_CHAT; i++) { chatQ[i - 1] = chatQ[i]; chatR[i - 1] = chatR[i]; }
    nChat--;
  }
  chatQ[nChat] = q; chatR[nChat] = r; nChat++;
}

String ultimaResp, ultimoErr, qActual, ultimoOido;
bool ultimoOk = false;

// GET (datos = NULL) o POST de audio µ-law a ENLACE + ruta. Libera el audio en cuanto se envía.
// La respuesta es: "lo que oí\nrespuesta\n" + audio PCM (si se pidió tts=1).
void consultar(const String& ruta, uint8_t* datos, size_t n) {
  ultimoOk = false; ultimaResp = ""; ultimoErr = ""; ultimoOido = "";
  ponerCara(C_PENSANDO, 0);
  dibujar();
  String url = String(ENLACE) + ruta;
  unsigned long t0 = millis();
  Serial.printf("[Red] RAM libre %u, bloque mayor %u\n", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
  WiFiClientSecure seguro;
  WiFiClient plano;
  HTTPClient http;
  bool wifiOk = conectar();
  int codigo = -1;
  if (wifiOk) {
    if (url.startsWith("https")) { seguro.setInsecure(); http.begin(seguro, url); }
    else http.begin(plano, url);
    if (BOCINA_MODO && USAR_HTTP10) http.useHTTP10(true);   // con audio: sin "chunked" para leerlo directo
    http.setTimeout(60000);
    if (datos) { http.addHeader("Content-Type", "audio/basic"); codigo = http.POST(datos, n); }
    else codigo = http.GET();
  }
  if (datos) free(datos);
  if (codigo != 200) {
    String cuerpo;
    if (!wifiOk) cuerpo = diagnosticar();
    else if (codigo > 0) {
      cuerpo = http.getString();
      if (cuerpo.startsWith("<")) cuerpo = "el túnel no responde (cambió la dirección o está apagado)";
      if (cuerpo.length() > 120) cuerpo = cuerpo.substring(0, 120);
    } else {
      String motivo = HTTPClient::errorToString(codigo);
      http.end();                                   // libera memoria antes de probar paso a paso
      cuerpo = motivo + " | " + diagnosticar();
    }
    ultimoErr = codigo > 0 ? "HTTP " + String(codigo) + ": " + cuerpo : cuerpo;
    Serial.println("[Error] " + ultimoErr);
    http.end();
    ponerCara(C_TRISTE, 4000);
    return;
  }
  String oido, resp;
  int32_t resto = 0;
  WiFiClient* s = NULL;
  if (BOCINA_MODO == 0) {                           // solo texto: getString() entiende cualquier formato
    String cuerpo = http.getString();
    int i = cuerpo.indexOf('\n');
    if (i < 0) resp = cuerpo;                       // formato simple
    else {
      oido = cuerpo.substring(0, i);
      int j = cuerpo.indexOf('\n', i + 1);
      resp = j < 0 ? cuerpo.substring(i + 1) : cuerpo.substring(i + 1, j);
    }
  } else {                                          // con audio: se lee directo del flujo
    s = http.getStreamPtr();
    resto = http.getSize();
    oido = s->readStringUntil('\n');
    resp = s->readStringUntil('\n');
    if (resto > 0) { resto -= oido.length() + resp.length() + 2; if (resto < 0) resto = 0; }
    if (resp.length() == 0 && oido.length() > 0) { resp = oido; oido = ""; }
  }
  Serial.printf("[Servidor] respondió en %lu ms\n", millis() - t0);
  resp.trim();
  if (oido.length()) Serial.println("[Tú] " + oido);
  Serial.println("[Tami] " + resp);
  ultimoOk = true;
  ultimaResp = resp;
  ultimoOido = oido;
  agregarChat(oido.length() ? oido : qActual, resp);
  if (resto == 0) ponerCara(C_HABLANDO, constrain(resp.length() * 60UL, 2500UL, 9000UL));   // sin audio
  else reproducir(s, resto);
  http.end();
}

void hablar(bool manual) {
  if (!MIC_ACTIVO || !micOk) { Serial.println("Micrófono no disponible (desactivado o sin iniciar)."); return; }
  ponerCara(C_ESCUCHANDO, 0);
  if (manual) {
    Serial.println("\n[Mic] Habla ahora...");
    dibujar();
    if (!esperarVoz(ESPERA_VOZ_MS)) { Serial.println("[Mic] No te escuché."); ponerCara(C_TRISTE, 2500); return; }
  } else Serial.println("\n[Mic] Te escucho...");
  size_t bytes = 0;
  String err;
  uint8_t* wav = grabar(bytes, err);
  if (!wav) { ultimoErr = err; Serial.println("[Mic] " + err); ponerCara(C_TRISTE, 2500); }
  else {
    Serial.printf("[Mic] %.1f s grabados (%u KB), pico %ld de 32767 (ideal 8000-25000)\n",
                  (float)bytes / rateGrab, (unsigned)(bytes / 1024), pico);
    qActual = "";
    consultar(String("/audio?tts=") + (BOCINA_MODO ? "1" : "0") + "&rate=" + String(rateGrab), wav, bytes);
  }
  contAct = 0;
  ignoraHasta = millis() + 1500;
}

void preguntar(const String& q) {
  Serial.println("\n[Pregunta] " + q);
  qActual = q;
  consultar("?msg=" + urlenc(q) + "&tts=" + (BOCINA_MODO ? "1" : "0"), NULL, 0);
  contAct = 0;
  ignoraHasta = millis() + 1500;
}

// =====================================================================
//                         PÁGINA WEB (chat manual)
// =====================================================================
const char PAGINA[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html lang="es"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Tami</title>
<style>
:root{--bg:#0f1117;--card:#1a1e2c;--line:#2a2f40;--tx:#e8e9ed;--dim:#9094a6;--ac:#6c5ce7}
@media (prefers-color-scheme:light){:root{--bg:#f4f5f8;--card:#fff;--line:#d9dce6;--tx:#1b1e2b;--dim:#5d6277;--ac:#5b4bd6}}
*{box-sizing:border-box}
body{margin:0 auto;height:100dvh;display:flex;flex-direction:column;gap:10px;max-width:720px;padding:12px;background:var(--bg);color:var(--tx);font:16px/1.45 system-ui,sans-serif}
h1{margin:0;font-size:1.2rem;color:var(--ac)}
#chat{flex:1;min-height:0;overflow-y:auto;background:var(--card);border:1px solid var(--line);border-radius:12px;padding:12px;display:flex;flex-direction:column;gap:8px}
.m{max-width:85%;padding:8px 12px;border-radius:12px;white-space:pre-wrap;overflow-wrap:anywhere}
.u{align-self:flex-end;background:var(--ac);color:#fff}
.b{align-self:flex-start;background:var(--bg);border:1px solid var(--line)}
.w{color:var(--dim);font-style:italic}
.e{align-self:center;color:#ff8a8a;border:1px solid #5a2c2c}
.r{display:flex;gap:8px}
input,button{font:inherit;color:var(--tx);background:var(--card);border:1px solid var(--line);border-radius:8px;padding:10px 12px}
input{flex:1;min-width:0}
button{background:var(--ac);border-color:var(--ac);color:#fff;font-weight:600}
button{white-space:nowrap}
#m{background:var(--card);color:var(--tx);border-color:var(--line)}
button:disabled{opacity:.5}
</style></head><body>
<h1>Tami</h1>
<div id="chat"></div>
<div class="r"><input id="q" maxlength="200" placeholder="Escribe tu pregunta…" autocomplete="off"><button id="m" title="Graba 3 segundos con el micrófono del ESP32">Escuchar 3 s</button><button id="s">Enviar</button></div>
<script>
const $=id=>document.getElementById(id);
let busy=false;
function add(c,t){const d=document.createElement('div');d.className='m '+c;d.textContent=t;$('chat').append(d);$('chat').scrollTop=1e9;return d}
async function cargar(){try{const h=await(await fetch('/chat')).json();h.forEach(x=>{add('u',x.q||'(voz)');add('b',x.r)})}catch(e){}}
async function enviar(){
  const q=$('q').value.trim();if(!q||busy)return;
  busy=true;$('s').disabled=true;$('q').value='';
  add('u',q);const w=add('b w','Pensando…');
  try{
    const r=await fetch('/preguntar?q='+encodeURIComponent(q));
    const d=await r.json();
    if(!d.ok)throw new Error(d.e||'sin respuesta');
    w.textContent=d.r;w.className='m b';
  }catch(e){w.textContent='Error: '+e.message;w.className='m e'}
  busy=false;$('s').disabled=false;$('q').focus();
}
async function escuchar(){
  if(busy)return;
  busy=true;$('s').disabled=true;$('m').disabled=true;
  const w=add('b w','Escuchando 3 s… habla cerca del micrófono del ESP32');
  const t=setTimeout(()=>{w.textContent='Procesando…'},3300);
  try{
    const d=await(await fetch('/escuchar')).json();
    if(!d.ok)throw new Error(d.e||'sin respuesta');
    w.remove();add('u',d.oido||'(voz)');add('b',d.r);
  }catch(e){w.textContent='Error: '+e.message;w.className='m e'}
  clearTimeout(t);busy=false;$('s').disabled=false;$('m').disabled=false;
}
$('m').onclick=escuchar;
$('s').onclick=enviar;
$('q').onkeydown=e=>{if(e.key==='Enter')enviar()};
cargar();
</script></body></html>)rawliteral";

void rutaRaiz() { server.send_P(200, "text/html; charset=utf-8", PAGINA); }

void rutaChat() {
  String j = "[";
  for (int i = 0; i < nChat; i++) {
    if (i) j += ",";
    j += "{\"q\":\"" + jsonEsc(chatQ[i]) + "\",\"r\":\"" + jsonEsc(chatR[i]) + "\"}";
  }
  j += "]";
  server.send(200, "application/json", j);
}

void rutaPreguntar() {
  String q = server.arg("q");
  q.trim();
  if (q.length() == 0) { server.send(400, "application/json", "{\"ok\":false,\"e\":\"falta la pregunta\"}"); return; }
  if (q.length() > 200) q = q.substring(0, 200);
  preguntar(q);                                   // tarda unos segundos: la página espera
  server.send(200, "application/json", String("{\"ok\":") + (ultimoOk ? "true" : "false") +
              ",\"r\":\"" + jsonEsc(ultimaResp) + "\",\"e\":\"" + jsonEsc(ultimoErr) + "\"}");
}

// Prueba del micrófono: muestra los datos crudos para saber si el INMP441 está enviando algo
void diagMic() {
  if (!MIC_ACTIVO || !micOk) { Serial.println("[Mic] el micrófono no está iniciado."); return; }
  size_t b = 0;
  if (i2s_read(I2S_PORT, raw, sizeof(raw), &b, 200) != ESP_OK || b == 0) { Serial.println("[Mic] el I2S no entrega datos."); return; }
  int n = b / 8;
  Serial.printf("[Mic] %d cuadros. Primeras palabras crudas (izquierdo | derecho):\n", n);
  for (int i = 0; i < 6 && i < n; i++) Serial.printf("  %08X | %08X\n", (unsigned)raw[2 * i], (unsigned)raw[2 * i + 1]);
  int cl = 0, cr = 0;                                 // cuántas veces cambia el valor entre muestras
  for (int i = 1; i < n; i++) { if (raw[2 * i] != raw[2 * i - 2]) cl++; if (raw[2 * i + 1] != raw[2 * i - 1]) cr++; }
  Serial.printf("[Mic] cambios entre muestras: izquierdo %d, derecho %d (de %d)\n", cl, cr, n - 1);
  if (cl == 0 && cr == 0) Serial.println("[Mic] TODO CONSTANTE: el micrófono no está enviando datos. Revisa VDD (3.3V), GND y el cable SD (GPIO33); si están bien, SCK (26) y WS (25).");
  else Serial.println("[Mic] Llegan datos que cambian. Sopla cerca del micrófono y repite 'm': los valores deben variar mucho más.");
}

void rutaEscuchar() {
  if (!MIC_ACTIVO || !micOk) { server.send(200, "application/json", "{\"ok\":false,\"e\":\"el micrófono no está disponible\"}"); return; }
  ultimoOk = false; ultimaResp = ""; ultimoErr = ""; ultimoOido = "";
  duracionFija = DURACION_BOTON_MS;               // graba exactamente 3 s, sin esperar silencio
  hablar(false);
  duracionFija = 0;
  server.send(200, "application/json", String("{\"ok\":") + (ultimoOk ? "true" : "false") + ",\"oido\":\"" + jsonEsc(ultimoOido) +
              "\",\"r\":\"" + jsonEsc(ultimaResp) + "\",\"e\":\"" + jsonEsc(ultimoErr) + "\"}");
}

// =====================================================================
void setup() {
  Serial.begin(115200);
  Serial.setTimeout(200);
  delay(1000);
  Serial.println("\n=== TAMI ===");
  if (!display.begin(SSD1306_SWITCHCAPVCC)) { Serial.println("No detecto la pantalla OLED"); for (;;); }
  if (PIN_BOTON >= 0) pinMode(PIN_BOTON, INPUT_PULLUP);
  ponerCara(C_PENSANDO, 0);
  dibujar();

  // avisos de configuración
  if (strlen(WIFI_SSID) == 0) Serial.println("¡OJO! WIFI_SSID está vacío.");
  if (!strstr(ENLACE, "/t/") || strstr(ENLACE, "PEGA_AQUI") || strstr(ENLACE, "algo.trycloudflare"))
    Serial.println("¡OJO! ENLACE incompleto: debe ser el que da el panel con \"Copiar enlace Arduino\" (https://....trycloudflare.com/t/TOKEN).");
  if (strstr(ENLACE, "/chat/")) Serial.println("¡OJO! ENLACE es el del chat; usa \"Copiar enlace Arduino\" (debe contener /t/).");

  // El micrófono se inicia y calibra PRIMERO, antes de WiFi y Bluetooth
  if (MIC_ACTIVO) {
    micOk = iniciarI2S();
    if (micOk) calibrar();
    else Serial.println("No se pudo iniciar I2S: Tami seguirá sin micrófono (chat web y monitor serial).");
  } else Serial.println("Micrófono desactivado (MIC_ACTIVO false).");

  WiFi.mode(AP_ACTIVO ? WIFI_AP_STA : WIFI_STA);
  if (AP_ACTIVO) WiFi.softAP(AP_SSID, AP_PASS);
  Serial.print("Conectando a WiFi " + String(WIFI_SSID) + "...");
  if (conectar()) Serial.println(" OK, IP " + WiFi.localIP().toString() + ", señal " + String(WiFi.RSSI()) + " dBm, DNS " + WiFi.dnsIP().toString());
  else Serial.println(" FALLÓ: " + estadoWifi());

#if BOCINA_MODO == 1
  a2dp_source.set_data_callback(datosAudio);
  a2dp_source.start(BOCINA);
  Serial.print("Buscando bocina " + String(BOCINA) + "...");
  for (int i = 0; i < 60 && !a2dp_source.is_connected(); i++) { delay(250); dibujar(); }
  Serial.println(a2dp_source.is_connected() ? " conectada" : " NO conectada (enciéndela y reinicia; seguirá con texto)");
#elif BOCINA_MODO == 2
  iniciarBocina();
#else
  Serial.println("Sin bocina (BOCINA_MODO 0): la respuesta solo saldrá en el monitor serial y en la página.");
#endif

  // WiFi/Bluetooth pueden dejar mudo el I2S: se reinstala ahora que ya están activos y se recalibra
  if (micOk) {
    i2s_driver_uninstall(I2S_PORT);
    micOk = iniciarI2S();
    if (micOk) {
      long nvp = 0;
      int mp = 0;
      for (int i = 0; i < 5; i++) mp = leer(nvp);
      Serial.printf("[Mic] tras WiFi/Bluetooth | Muestras: %d | Nivel: %ld %s\n", mp, nvp, nvp == 0 ? "(¡sigue en 0!)" : "(ok)");
      calibrar();   // se recalibra con el I2S ya estable (la primera vez salía inflada)
    }
  }

  server.on("/", rutaRaiz);
  server.on("/chat", rutaChat);
  server.on("/preguntar", rutaPreguntar);
  server.on("/escuchar", rutaEscuchar);
  server.begin();
  Serial.println("Chat web en la red WiFi:  http://" + WiFi.localIP().toString() + "   (escribe http://, no https://)");
  if (AP_ACTIVO) Serial.println("Chat web en la red de Tami (" + String(AP_SSID) + "):  http://" + WiFi.softAPIP().toString());

  Serial.printf("RAM libre: %u | bloque mayor: %u | PSRAM: %s\n",
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap(), psramFound() ? "sí" : "no");
  Serial.println("Escribe una pregunta aquí o en la página web. ('v' = hablar, 'a' = escucha automática, 'l' = niveles continuos, 'n' = niveles, 'd' = diagnóstico de red, 'i' = direcciones web, 'm' = prueba del micrófono)");
  ponerCara(C_FELIZ, 3000);
}

void loop() {
  server.handleClient();
  unsigned long t = millis();
  long nv = 0;
  if (MIC_ACTIVO && micOk) {
    int c = leer(nv);
    static unsigned long ultFalla = 0;
    if (!c && t - ultFalla > 2000) { ultFalla = t; Serial.println("[Mic] sin datos del I2S"); }

    // Si el nivel se queda en 0 varios segundos, reinicia el I2S
    static int ceros = 0, reinicios = 0;
    static unsigned long ultReinicio = 0;
    if (c) ceros = (nv == 0) ? ceros + 1 : 0;
    if (c && nv != 0) reinicios = 0;
    if (ceros > 300 && t - ultReinicio > 10000) {
      ultReinicio = t;
      ceros = 0;
      if (reinicios < 2) {
        reinicios++;
        Serial.println("[Mic] nivel 0 constante: reiniciando I2S...");
        i2s_driver_uninstall(I2S_PORT);
        micOk = iniciarI2S();
      } else if (reinicios == 2) {
        reinicios++;
        Serial.println("[Mic] sigue en 0 tras reiniciar: no es software, revisa el cableado (SD->33, SCK->26, WS->25, VDD->3.3V, GND).");
      }
    }
    if (c) {
      nivelAct = (nivelAct * 6 + nv * 4) / 10;
      guardarPre(c);
      if (t > ignoraHasta) {
        ruidoBase = ruidoBase * 0.995 + nv * 0.005;                  // se adapta al ruido ambiente
        actualizarUmbral();
        contAct = nv > umbral ? contAct + 1 : 0;
        if (ESCUCHA_AUTOMATICA && contAct >= BLOQUES_ACTIVACION) hablar(false);
      }
    }
    static unsigned long ultPrint = 0;                               // niveles periódicos (depuración)
    if (DEBUG_NIVELES && t - ultPrint > INTERVALO_DEBUG_MS) {
      ultPrint = t;
      Serial.printf("Nivel: %7ld | Ruido: %7.0f | Umbral: %7.0f | cont: %d\n", nv, ruidoBase, umbral, contAct);
    }
  } else delay(2);

  // ánimo: vuelve a neutral, se asusta con ruidos fuertes y se duerme si nadie la usa
  if (caraHasta && t > caraHasta) ponerCara(C_NEUTRAL, 0);
  if (nivelAct > UMBRAL_SUSTO && (cara == C_NEUTRAL || cara == C_DORMIDO)) ponerCara(C_SORPRENDIDO, 1500);
  if (cara == C_NEUTRAL && t - actividad > MS_DORMIR) cara = C_DORMIDO;

  static unsigned long ultBoton = 0, ultDib = 0;
  if (PIN_BOTON >= 0 && digitalRead(PIN_BOTON) == LOW && t - ultBoton > 1500) {
    hablar(true);
    ultBoton = millis();
  }

  if (Serial.available()) {
    String l = Serial.readStringUntil('\n');
    l.trim();
    if (l.equalsIgnoreCase("v")) hablar(true);
    else if (l.equalsIgnoreCase("n")) Serial.printf("Nivel: %ld | Ruido base: %.0f | Umbral: %.0f\n", nivelAct, ruidoBase, umbral);
    else if (l.equalsIgnoreCase("l")) { DEBUG_NIVELES = !DEBUG_NIVELES; Serial.println(DEBUG_NIVELES ? "Niveles continuos ON" : "Niveles continuos OFF"); }
    else if (l.equalsIgnoreCase("a")) { ESCUCHA_AUTOMATICA = !ESCUCHA_AUTOMATICA; contAct = 0; Serial.println(ESCUCHA_AUTOMATICA ? "Escucha automática ON" : "Escucha automática OFF (usa 'v' para hablar)"); }
    else if (l.equalsIgnoreCase("i")) {
      if (WiFi.status() == WL_CONNECTED) Serial.println("Chat web en tu WiFi (" + WiFi.SSID() + "):  http://" + WiFi.localIP().toString() + "   (escribe http://, no https://; el equipo debe estar en esa misma red)");
      else Serial.println("WiFi sin conectar: " + estadoWifi());
      if (AP_ACTIVO) Serial.println("Chat web en la red \"" + String(AP_SSID) + "\" (clave " + String(AP_PASS) + "):  http://" + WiFi.softAPIP().toString());
    }
    else if (l.equalsIgnoreCase("m")) diagMic();
    else if (l.equalsIgnoreCase("d")) Serial.println("[Diagnóstico] " + diagnosticar());
    else if (l.length() > 0) preguntar(l);
  }

  if (t - ultDib > 100) { ultDib = t; dibujar(); }
}