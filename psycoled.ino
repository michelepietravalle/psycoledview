#include <Arduino.h>
#include <WiFi.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <FastLED.h>

// --- CONFIGURAZIONE HARDWARE ---
#define NUM_LEDS 288
#define DATA_PIN 23
#define CLOCK_PIN 18

CRGB leds[NUM_LEDS];

// --- VARIABILI GLOBALI E MUTEX ---
// Le usiamo per scambiare dati tra il Web Server (Core 0) e il POV (Core 1)
SemaphoreHandle_t dataMutex;

String currentText = "CIAO";
CRGB currentColor = CRGB::Cyan;
int delayPOV_us = 1500;  // Velocità (larghezza immagine)

// Server Web sulla porta 80
AsyncWebServer server(80);

// --- FONT 5x7 (Lettere A-Z maiuscole e Spazio) ---
// Ogni lettera è larga 5 colonne e alta 7 righe. 
// 1 byte per colonna. Bit 0 in alto, Bit 6 in basso.
const uint8_t font5x7[27][5] = {
  {0x7E, 0x11, 0x11, 0x11, 0x7E}, // A (0)
  {0x7F, 0x49, 0x49, 0x49, 0x36}, // B (1)
  {0x3E, 0x41, 0x41, 0x41, 0x22}, // C (2)
  {0x7F, 0x41, 0x41, 0x22, 0x1C}, // D (3)
  {0x7F, 0x49, 0x49, 0x49, 0x41}, // E (4)
  {0x7F, 0x09, 0x09, 0x09, 0x01}, // F (5)
  {0x3E, 0x41, 0x49, 0x49, 0x7A}, // G (6)
  {0x7F, 0x08, 0x08, 0x08, 0x7F}, // H (7)
  {0x00, 0x41, 0x7F, 0x41, 0x00}, // I (8)
  {0x20, 0x40, 0x41, 0x3F, 0x01}, // J (9)
  {0x7F, 0x08, 0x14, 0x22, 0x41}, // K (10)
  {0x7F, 0x40, 0x40, 0x40, 0x40}, // L (11)
  {0x7F, 0x02, 0x0C, 0x02, 0x7F}, // M (12)
  {0x7F, 0x04, 0x08, 0x10, 0x7F}, // N (13)
  {0x3E, 0x41, 0x41, 0x41, 0x3E}, // O (14)
  {0x7F, 0x09, 0x09, 0x09, 0x06}, // P (15)
  {0x3E, 0x41, 0x51, 0x21, 0x5E}, // Q (16)
  {0x7F, 0x09, 0x19, 0x29, 0x46}, // R (17)
  {0x46, 0x49, 0x49, 0x49, 0x31}, // S (18)
  {0x01, 0x01, 0x7F, 0x01, 0x01}, // T (19)
  {0x3F, 0x40, 0x40, 0x40, 0x3F}, // U (20)
  {0x1F, 0x20, 0x40, 0x20, 0x1F}, // V (21)
  {0x3F, 0x40, 0x38, 0x40, 0x3F}, // W (22)
  {0x63, 0x14, 0x08, 0x14, 0x63}, // X (23)
  {0x07, 0x08, 0x70, 0x08, 0x07}, // Y (24)
  {0x61, 0x51, 0x49, 0x45, 0x43}, // Z (25)
  {0x00, 0x00, 0x00, 0x00, 0x00}  // SPAZIO (26)
};

// --- PAGINA HTML (Interfaccia Web) ---
const char index_html[] PROGMEM = R"rawliteral(
<!DOCTYPE HTML><html>
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>POV Display Control</title>
  <style>
    body { font-family: Arial, sans-serif; background: #222; color: #fff; text-align: center; margin: 0; padding: 20px; }
    .card { background: #333; padding: 20px; border-radius: 10px; max-width: 400px; margin: auto; box-shadow: 0 4px 8px rgba(0,0,0,0.5); }
    input[type=text], input[type=number], input[type=color] { width: 90%; padding: 10px; margin: 10px 0; border-radius: 5px; border: none; font-size: 16px; }
    input[type=submit] { background: #00ADB5; color: white; border: none; padding: 15px 30px; font-size: 18px; border-radius: 5px; cursor: pointer; font-weight: bold; width: 100%;}
    input[type=submit]:hover { background: #007E85; }
    h2 { color: #00ADB5; }
  </style>
</head>
<body>
  <div class="card">
    <h2>Controllo Display POV</h2>
    <form action="/update" method="GET">
      <label>Testo da visualizzare (A-Z):</label>
      <input type="text" name="text" maxlength="20" placeholder="Scrivi qui..." required>
      
      <label>Colore (HEX):</label>
      <input type="color" name="color" value="#00FFFF">
      
      <label>Velocità / Larghezza (Microsecondi):</label><br>
      <small>Minore = Testo più stretto. Maggiore = Più largo.</small>
      <input type="number" name="delay" value="1500" min="100" max="10000">
      
      <input type="submit" value="INVIA AL DISPLAY">
    </form>
  </div>
</body>
</html>)rawliteral";

// --- TASK CORE 1: Gestione LED ---
void povDisplayTask(void * pvParameters) {
  // Configurazione Iniziale FastLED
  FastLED.addLeds<APA102, DATA_PIN, CLOCK_PIN, BGR, DATA_RATE_MHZ(12)>(leds, NUM_LEDS);
  FastLED.setBrightness(64); // Massima attenzione all'assorbimento
  FastLED.clear();
  FastLED.show();

  // Variabili locali per il thread
  String localText = "";
  CRGB localColor = CRGB::Black;
  int localDelay = 1500;

  // Fattore di scala: il font è alto 7 pixel. Sui 288 led, moltiplichiamo
  // ogni pixel del font per un blocco di 15 LED fisici, ottenendo un'altezza 
  // totale della scritta di 105 LED (centrati nella striscia).
  const int scale = 15; 
  const int offset = (NUM_LEDS - (7 * scale)) / 2;

  while(true) {
    // 1. Legge in sicurezza le variabili modificate dal Web Server
    xSemaphoreTake(dataMutex, portMAX_DELAY);
    localText = currentText;
    localColor = currentColor;
    localDelay = delayPOV_us;
    xSemaphoreGive(dataMutex);

    localText.toUpperCase(); // Assicura che sia tutto maiuscolo

    // 2. Disegna la scritta
    for (int i = 0; i < localText.length(); i++) {
      char c = localText[i];
      int fontIndex = 26; // Default a SPAZIO
      
      if (c >= 'A' && c <= 'Z') {
        fontIndex = c - 'A';
      } else if (c == ' ') {
        fontIndex = 26;
      }

      // Cicla le 5 colonne della singola lettera
      for (int col = 0; col < 5; col++) {
        FastLED.clear();
        uint8_t colData = font5x7[fontIndex][col];

        // Se la colonna ha pixel accesi, elaborali
        if (colData > 0) {
          for (int row = 0; row < 7; row++) {
            // Verifica se il bit 'row' è a 1
            if (bitRead(colData, row)) {
              // Accendi il blocco di led corrispondente (scaling verticale)
              for(int s = 0; s < scale; s++) {
                int ledIndex = offset + (row * scale) + s;
                if(ledIndex >= 0 && ledIndex < NUM_LEDS) {
                  leds[ledIndex] = localColor;
                }
              }
            }
          }
        }
        FastLED.show();
        delayMicroseconds(localDelay); // Attesa per "spalmare" la colonna nell'aria
      }

      // Spazio tra una lettera e l'altra (2 colonne vuote)
      FastLED.clear();
      FastLED.show();
      delayMicroseconds(localDelay * 2);
    }

    // 3. Spazio lungo tra la fine della parola e la ripetizione
    FastLED.clear();
    FastLED.show();
    vTaskDelay(20 / portTICK_PERIOD_MS); // Pausa di 20ms usando la funzione FreeRTOS
  }
}

void setup() {
  Serial.begin(115200);

  // Creazione Mutex per la sincronizzazione dei Core
  dataMutex = xSemaphoreCreateMutex();

  // --- CONFIGURAZIONE WI-FI ---
  Serial.println("Avvio Wi-Fi Access Point...");
  WiFi.mode(WIFI_AP);
  WiFi.softAP("POV_Display", "12345678"); // Nome Rete e Password
  
  Serial.print("Indirizzo IP: ");
  Serial.println(WiFi.softAPIP());

  // --- CONFIGURAZIONE WEB SERVER ---
  server.on("/", HTTP_GET, [](AsyncWebServerRequest *request){
    request->send_P(200, "text/html", index_html);
  });

  server.on("/update", HTTP_GET, [](AsyncWebServerRequest *request){
    String newText = "CIAO";
    CRGB newColor = CRGB::White;
    int newDelay = 1500;

    if(request->hasParam("text")) newText = request->getParam("text")->value();
    if(request->hasParam("color")) {
      String hexColor = request->getParam("color")->value();
      hexColor.replace("#", "");
      long int num = strtol(hexColor.c_str(), 0, 16);
      newColor = CRGB(num);
    }
    if(request->hasParam("delay")) newDelay = request->getParam("delay")->value().toInt();

    // Aggiorniamo le variabili in modo sicuro usando il Mutex
    xSemaphoreTake(dataMutex, portMAX_DELAY);
    currentText = newText;
    currentColor = newColor;
    delayPOV_us = newDelay;
    xSemaphoreGive(dataMutex);

    // Rimanda alla pagina principale
    request->redirect("/");
  });

  server.begin();
  Serial.println("Server Web Avviato!");

  // --- AVVIO DEL TASK POV SU CORE 1 ---
  xTaskCreatePinnedToCore(
    povDisplayTask,   // Funzione del task
    "POV_Task",       // Nome del task
    8192,             // Stack size (byte)
    NULL,             // Parametri passati al task
    1,                // Priorità (1 è la standard)
    NULL,             // Handle del task
    1                 // Core a cui assegnare (0 o 1). Arduino gira nativamente su 1.
  );
}

void loop() {
  // Il loop standard di Arduino è vuoto! 
  // Tutto il lavoro pesante è diviso tra il POV_Task e l'AsyncWebServer (sottofondo).
  vTaskDelete(NULL); // Elimina questo task di default per risparmiare risorse
}
