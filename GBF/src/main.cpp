/**
 * @file main.cpp
 * @brief GBF (Générateur Basse Fréquence) sur M5Stack Core2 (fichier unique).
 *
 * Signaux : sinus, carré, triangle, dent de scie, de 1 Hz à 1500 Hz,
 * amplitude et offset réglables. Sortie : DAC2 de l'ESP32 (GPIO26).
 * Commande : 3 boutons tactiles (A/B/C) et port série (115200 bauds).
 *
 * Principe de génération : une tâche FreeRTOS calcule les échantillons par blocs
 * et les envoie au DAC intégré via le périphérique I2S (transfert par DMA).
 * Aucune interruption rapide n'est nécessaire : le DMA cadence la sortie.
 *
 * Organisation du fichier :
 *  1. Constantes et types
 *  2. Générateur : tâche de calcul et sortie DAC par DMA
 *  3. Interface graphique : écran LCD (tâche uiTaskDisplay)
 *  4. Application : état partagé, tâches FreeRTOS (boutons, série, contrôle), setup()
 *
 * Plateforme : Arduino-ESP32 2.x (driver I2S historique), bibliothèque M5Unified.
 */

#include <M5Unified.h>
#include <driver/i2s.h>
#include <math.h>

/* ================================================================== */
/* 1. CONSTANTES ET TYPES                                             */
/* ================================================================== */

/* ------------------------------ Constantes ------------------------------ */

constexpr uint32_t SAMPLE_RATE_HZ = 100000;  ///< Fréquence d'échantillonnage du DAC (Hz)
constexpr uint16_t FREQ_MIN_HZ    = 1;       ///< Fréquence minimale (Hz)
constexpr uint16_t FREQ_MAX_HZ    = 1500;    ///< Fréquence maximale (Hz)
constexpr uint16_t VMAX_MV        = 3300;    ///< Tension maximale du DAC (mV)
constexpr uint32_t SERIAL_BAUD    = 115200;  ///< Vitesse du port série
constexpr size_t   LINE_MAX_LEN   = 48;      ///< Taille maximale d'une ligne série

/** @brief Active la mise en forme du bruit de quantification (résolution effective > 8 bits). */
constexpr bool NOISE_SHAPING = true;

/* --------------------------------- Types -------------------------------- */

/** @brief Formes d'onde disponibles. */
enum Waveform : uint8_t { WAVE_SINE, WAVE_SQUARE, WAVE_TRIANGLE, WAVE_SAW, WAVE_COUNT };

/** @brief Paramètres réglables. */
enum Param : uint8_t { PARAM_WAVE, PARAM_FREQ, PARAM_AMP, PARAM_OFFSET, PARAM_COUNT };

/** @brief Description complète du signal généré. */
struct Signal {
  Waveform wave;    ///< Forme d'onde
  uint16_t freqHz;  ///< Fréquence (Hz)
  uint16_t ampMv;   ///< Amplitude crête-à-crête (mV)
  uint16_t offMv;   ///< Offset = valeur moyenne (mV)
};

/** @brief Borne une valeur entre lo et hi. */
static inline int32_t clampi(int32_t v, int32_t lo, int32_t hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

/* --------------------- État partagé (défini en section 4) --------------------- */

/** @brief Copie thread-safe du signal courant. */
Signal appGetSignal();

/** @brief Paramètre actuellement sélectionné dans l'IHM. */
uint8_t appGetSelected();

/* ------------------------------ Générateur ------------------------------ */

/**
 * @brief Initialise la table de sinus, le DAC (I2S) et démarre la tâche génératrice.
 * @note La tâche relit le signal courant (appGetSignal) à chaque bloc d'échantillons.
 */
void genInit();

/**
 * @brief Échantillon normalisé d'une forme d'onde.
 * @param wave  Forme d'onde.
 * @param phase Phase sur 32 bits (0 = début de période).
 * @return Valeur dans [-32767 ; 32767].
 */
int32_t genWaveSample(uint8_t wave, uint32_t phase);

/* ---------------------------- Interface graphique ---------------------------- */

/**
 * @brief Tâche d'affichage : redessine l'écran à chaque notification.
 *
 * Le dessin se fait dans un sprite plein écran (sans scintillement), puis il est
 * envoyé d'un coup à l'écran. Si la mémoire manque, on dessine directement.
 *
 * @param arg Non utilisé.
 */
void uiTaskDisplay(void* arg);

/* ================================================================== */
/* 2. GENERATEUR                                                      */
/* ================================================================== */

static constexpr int SINE_SIZE = 1024;              ///< Taille de la table de sinus (puissance de 2)
static constexpr int32_t FULL_SCALE16 = 255 * 256;  ///< Pleine échelle 16 bits : FULL_SCALE16 / 256 = code DAC 255
static constexpr int BLOCK_FRAMES = 256;            ///< Nombre d'échantillons calculés par bloc DMA
static constexpr i2s_port_t GEN_I2S_PORT = I2S_NUM_0;  ///< Seul port I2S relié au DAC intégré

static int16_t s_sineTable[SINE_SIZE];  ///< Table de sinus 16 bits

int32_t genWaveSample(uint8_t wave, uint32_t phase) {
  switch (wave) {
    case WAVE_SINE: {
      // Table de 1024 points + interpolation linéaire sur 16 bits de la phase restante
      uint32_t idx = phase >> 22;
      int32_t frac = (phase >> 6) & 0xFFFF;
      int32_t a = s_sineTable[idx];
      int32_t b = s_sineTable[(idx + 1) & (SINE_SIZE - 1)];
      return a + (((b - a) * frac) >> 16);
    }
    case WAVE_SQUARE:
      return (phase >> 31) ? -32767 : 32767;
    case WAVE_TRIANGLE: {
      int32_t q = phase >> 16;  // 0..65535
      return (q < 32768) ? (-32767 + 2 * q) : (32767 - 2 * (q - 32768));
    }
    case WAVE_SAW:
      return (int32_t)(phase >> 16) - 32768;
    default:
      return 0;
  }
}

/**
 * @brief Tâche génératrice : calcule un bloc d'échantillons et l'envoie au DMA I2S.
 *
 * i2s_write() bloque tant que les tampons DMA sont pleins : c'est le matériel qui
 * cadence la boucle (un bloc toutes les BLOCK_FRAMES / SAMPLE_RATE_HZ secondes).
 * Le signal est relu à chaque bloc, donc tout changement est pris en compte en
 * quelques millisecondes, sans saut de phase (l'accumulateur de phase est conservé).
 *
 * @param arg Non utilisé.
 */
static void taskGenerator(void* arg) {
  (void)arg;
  static uint16_t buf[BLOCK_FRAMES * 2];  // 2 voies (gauche/droite) par échantillon
  uint32_t phase = 0;
  int32_t err = 0;  // erreur de quantification reportée (mise en forme du bruit)

  for (;;) {
    const Signal s = appGetSignal();
    const uint32_t phaseInc = (uint32_t)(((uint64_t)s.freqHz << 32) / SAMPLE_RATE_HZ);
    const int32_t amp16 = (int32_t)(((uint32_t)s.ampMv * (uint32_t)FULL_SCALE16) / VMAX_MV);
    const int32_t off16 = (int32_t)(((uint32_t)s.offMv * (uint32_t)FULL_SCALE16) / VMAX_MV);

    for (int i = 0; i < BLOCK_FRAMES; i++) {
      phase += phaseInc;
      int32_t w = genWaveSample(s.wave, phase);
      int32_t out = off16 + ((w * amp16) >> 16);  // 16 bits
      out = clampi(out, 0, FULL_SCALE16);

      int32_t dac;
      if (NOISE_SHAPING) {
        // Le reste de la division est reporté sur l'échantillon suivant :
        // moyenné par un filtre RC, on obtient une résolution effective > 8 bits.
        int32_t acc = out + err;
        dac = acc >> 8;
        err = acc & 0xFF;
        if (dac > 255) dac = 255;
      } else {
        dac = (out + 128) >> 8;  // arrondi au plus proche
        if (dac > 255) dac = 255;
      }

      // Le DAC intégré utilise l'octet de poids fort du mot 16 bits.
      // Même valeur sur les deux voies : l'ordre gauche/droite n'a donc pas d'importance.
      uint16_t word = (uint16_t)(dac << 8);
      buf[2 * i]     = word;
      buf[2 * i + 1] = word;
    }

    size_t written = 0;
    i2s_write(GEN_I2S_PORT, buf, sizeof(buf), &written, portMAX_DELAY);
  }
}

void genInit() {
  for (int i = 0; i < SINE_SIZE; i++)
    s_sineTable[i] = (int16_t)lroundf(32767.0f * sinf(2.0f * PI * i / SINE_SIZE));

  i2s_config_t cfg;
  memset(&cfg, 0, sizeof(cfg));
  cfg.mode                 = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX | I2S_MODE_DAC_BUILT_IN);
  cfg.sample_rate          = SAMPLE_RATE_HZ;
  cfg.bits_per_sample      = I2S_BITS_PER_SAMPLE_16BIT;
  cfg.channel_format       = I2S_CHANNEL_FMT_RIGHT_LEFT;
  cfg.communication_format = I2S_COMM_FORMAT_STAND_MSB;
  cfg.intr_alloc_flags     = ESP_INTR_FLAG_LEVEL1;
  cfg.dma_buf_count        = 6;
  cfg.dma_buf_len          = BLOCK_FRAMES;
  cfg.use_apll             = false;
  cfg.tx_desc_auto_clear   = true;

  esp_err_t err = i2s_driver_install(GEN_I2S_PORT, &cfg, 0, nullptr);
  Serial.printf("i2s_driver_install : %s\n", esp_err_to_name(err));

  i2s_set_pin(GEN_I2S_PORT, nullptr);          // route l'I2S vers les DAC intégrés
  i2s_set_dac_mode(I2S_DAC_CHANNEL_LEFT_EN);   // DAC2 uniquement = GPIO26
  i2s_zero_dma_buffer(GEN_I2S_PORT);

  // Priorité haute, coeur 1 (les autres tâches sont sur le coeur 0)
  xTaskCreatePinnedToCore(taskGenerator, "generator", 4096, nullptr, 5, nullptr, 1);
}

/* ================================================================== */
/* 3. INTERFACE GRAPHIQUE                                             */
/* ================================================================== */

/** @brief Cible de dessin commune à l'écran (M5.Lcd) et au sprite (API M5GFX/LovyanGFX). */
using Gfx = lgfx::LGFXBase;

/* ------------------------- Palette (RGB565) ------------------------- */

/** @brief Convertit un triplet RGB 8 bits en couleur RGB565. */
static constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static constexpr uint16_t COL_BG     = rgb(10, 9, 8);       ///< Fond quasi noir (neutre chaud)
static constexpr uint16_t COL_CARD   = rgb(20, 18, 16);     ///< Fond des cartes
static constexpr uint16_t COL_BORDER = rgb(40, 36, 32);     ///< Bordures très discrètes
static constexpr uint16_t COL_TRACK  = rgb(58, 52, 46);     ///< Rail des sliders / bouton neutre
static constexpr uint16_t COL_TEXT   = rgb(236, 230, 222);  ///< Texte principal
static constexpr uint16_t COL_MUTED  = rgb(128, 118, 106);  ///< Texte secondaire
static constexpr uint16_t COL_ACCENT = rgb(240, 120, 30);   ///< Unique couleur d'accent (orange)
static constexpr uint16_t COL_DEEP   = rgb(30, 14, 4);      ///< Bas du dégradé du graphe

static const char* const WAVE_SHORT[WAVE_COUNT]  = {"Sinus", "Carre", "Triang.", "Scie"};
static const char* const WAVE_LABELS[WAVE_COUNT] = {"Sinus", "Carre", "Triangle", "Dent de scie"};

/* ------------------------------ Outils ------------------------------ */

/**
 * @brief Interpole linéairement deux couleurs RGB565.
 * @param a Couleur de départ.
 * @param b Couleur d'arrivée.
 * @param t Position 0..255 (0 = a, 255 = b).
 */
static uint16_t lerpColor(uint16_t a, uint16_t b, int t) {
  t = clampi(t, 0, 255);
  int ar = (a >> 11) & 31, ag = (a >> 5) & 63, ab = a & 31;
  int br = (b >> 11) & 31, bg = (b >> 5) & 63, bb = b & 31;
  int r = ar + ((br - ar) * t) / 255;
  int g = ag + ((bg - ag) * t) / 255;
  int bl = ab + ((bb - ab) * t) / 255;
  return (uint16_t)((r << 11) | (g << 5) | bl);
}

/** @brief Alignement horizontal d'un texte. */
enum TextAlign : uint8_t { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT };

/**
 * @brief Dessine un texte aligné, centré verticalement sur y.
 * @param g      Cible de dessin.
 * @param s      Texte.
 * @param x      Abscisse de référence (gauche, centre ou droite selon align).
 * @param y      Ordonnée du centre vertical du texte.
 * @param align  Alignement horizontal.
 * @param fontId 2 (petite police) ou 4 (grande police).
 * @param color  Couleur RGB565.
 */
static void drawText(Gfx* g, const char* s, int x, int y, TextAlign align, int fontId, uint16_t color) {
  g->setFont(fontId == 4 ? &fonts::Font4 : &fonts::Font2);
  g->setTextColor(color);
  int w = g->textWidth(s);
  int h = g->fontHeight();
  int px = (align == ALIGN_LEFT) ? x : (align == ALIGN_CENTER ? x - w / 2 : x - w);
  g->drawString(s, px, y - h / 2);
}

/* ---------------------------- Composants ---------------------------- */

/**
 * @brief Barre de choix de la forme d'onde (style menu en pilules).
 * @param g     Cible de dessin.
 * @param s     Signal courant.
 * @param focus true si la forme d'onde est le paramètre sélectionné.
 */
static void drawWaveBar(Gfx* g, const Signal& s, bool focus) {
  const int x = 8, y = 4, w = 304, h = 26, seg = w / WAVE_COUNT;
  g->fillRoundRect(x, y, w, h, 13, COL_CARD);
  g->drawRoundRect(x, y, w, h, 13, focus ? COL_ACCENT : COL_BORDER);
  for (int i = 0; i < WAVE_COUNT; i++) {
    int sx = x + i * seg;
    uint16_t tc = COL_MUTED;
    if (i == s.wave) {
      g->fillRoundRect(sx + 3, y + 3, seg - 6, h - 6, 10, COL_ACCENT);
      tc = COL_BG;
    }
    drawText(g, WAVE_SHORT[i], sx + seg / 2, y + h / 2, ALIGN_CENTER, 2, tc);
  }
}

/**
 * @brief Dessine un réglage sous forme de slider (carte + rail + curseur).
 * @param g     Cible de dessin.
 * @param y     Ordonnée de la carte.
 * @param label Nom du paramètre.
 * @param value Valeur formatée.
 * @param ratio Position du curseur (0.0 à 1.0).
 * @param sel   true si le paramètre est sélectionné.
 */
static void drawSlider(Gfx* g, int y, const char* label, const char* value, float ratio, bool sel) {
  const int x = 8, w = 304, h = 30;
  g->fillRoundRect(x, y, w, h, 8, COL_CARD);
  g->drawRoundRect(x, y, w, h, 8, sel ? COL_ACCENT : COL_BORDER);

  drawText(g, label, x + 12, y + 9, ALIGN_LEFT, 2, sel ? COL_TEXT : COL_MUTED);
  drawText(g, value, x + w - 12, y + 9, ALIGN_RIGHT, 2, COL_TEXT);

  const int tx = x + 12, tw = w - 24, ty = y + 21;
  ratio = ratio < 0 ? 0 : (ratio > 1 ? 1 : ratio);
  int fw = (int)(ratio * tw);
  g->fillRoundRect(tx, ty, tw, 4, 2, COL_TRACK);
  if (fw > 3) g->fillRoundRect(tx, ty, fw, 4, 2, COL_ACCENT);
  g->fillCircle(tx + fw, ty + 2, sel ? 6 : 5, sel ? COL_TEXT : COL_MUTED);
}

/**
 * @brief Carte d'aperçu : courbe du signal (2 périodes) avec remplissage en dégradé.
 * @param g Cible de dessin.
 * @param s Signal courant.
 * @param y Ordonnée de la carte.
 * @param h Hauteur de la carte.
 */
static void drawPreview(Gfx* g, const Signal& s, int y, int h) {
  const int x = 8, w = 304;
  g->fillRoundRect(x, y, w, h, 8, COL_CARD);
  g->drawRoundRect(x, y, w, h, 8, COL_BORDER);

  drawText(g, WAVE_LABELS[s.wave], x + 12, y + 11, ALIGN_LEFT, 2, COL_TEXT);
  char buf[24];
  snprintf(buf, sizeof buf, "%u Hz", s.freqHz);
  drawText(g, buf, x + w - 12, y + 11, ALIGN_RIGHT, 2, COL_MUTED);

  const int cx = x + 12, cw = w - 24;
  const int top = y + 24, ch = h - 30, bottom = top + ch;
  int prev = -1;
  for (int i = 0; i < cw; i++) {
    uint32_t phase = (uint32_t)((((uint64_t)i * 2) << 32) / cw);  // 2 périodes
    int32_t wv = genWaveSample(s.wave, phase);                    // -32767..32767
    int32_t mv = clampi((int32_t)s.offMv + ((int32_t)s.ampMv / 2) * wv / 32767, 0, VMAX_MV);
    int py = bottom - (int)((int64_t)mv * ch / VMAX_MV);
    int px = cx + i;
    for (int yy = py; yy < bottom; yy += 4) {
      int len = (bottom - yy) < 4 ? (bottom - yy) : 4;
      g->drawFastVLine(px, yy, len, lerpColor(COL_ACCENT, COL_DEEP, (yy - top) * 255 / ch));
    }
    int a = (prev < 0) ? py : (prev < py ? prev : py);
    int b = (prev < 0) ? py : (prev < py ? py : prev);
    g->drawFastVLine(px, a, b - a + 1, COL_TEXT);
    prev = py;
  }
}

/**
 * @brief Légende des 3 boutons sous forme de pilules (alignées sur A/B/C).
 * @param g Cible de dessin.
 */
static void drawButtons(Gfx* g) {
  const int y = 210, h = 26, w = 90;
  // A : paramètre suivant (neutre)
  g->fillRoundRect(54 - w / 2, y, w, h, 13, COL_TRACK);
  drawText(g, "PARAM", 54, y + h / 2, ALIGN_CENTER, 2, COL_TEXT);
  // B : diminuer (contour discret)
  g->fillRoundRect(160 - w / 2, y, w, h, 13, COL_CARD);
  g->drawRoundRect(160 - w / 2, y, w, h, 13, COL_BORDER);
  drawText(g, "-", 160, y + h / 2, ALIGN_CENTER, 4, COL_TEXT);
  // C : augmenter (accent)
  g->fillRoundRect(266 - w / 2, y, w, h, 13, COL_ACCENT);
  drawText(g, "+", 266, y + h / 2, ALIGN_CENTER, 4, COL_BG);
}

/**
 * @brief Dessine l'écran complet.
 * @param g   Cible de dessin (sprite plein écran ou écran direct).
 * @param s   Signal courant.
 * @param sel Paramètre sélectionné.
 */
static void drawScreen(Gfx* g, const Signal& s, uint8_t sel) {
  g->fillScreen(COL_BG);
  drawWaveBar(g, s, sel == PARAM_WAVE);

  char buf[24];
  if (s.freqHz >= 1000) snprintf(buf, sizeof buf, "%.2f kHz", s.freqHz / 1000.0f);
  else                  snprintf(buf, sizeof buf, "%u Hz", s.freqHz);
  float fr = logf((float)s.freqHz) / logf((float)FREQ_MAX_HZ);  // échelle logarithmique
  drawSlider(g, 36, "Frequence", buf, fr, sel == PARAM_FREQ);

  snprintf(buf, sizeof buf, "%.2f Vpp", s.ampMv / 1000.0f);
  drawSlider(g, 68, "Amplitude", buf, (float)s.ampMv / VMAX_MV, sel == PARAM_AMP);

  snprintf(buf, sizeof buf, "%.2f V", s.offMv / 1000.0f);
  drawSlider(g, 100, "Offset", buf, (float)s.offMv / VMAX_MV, sel == PARAM_OFFSET);

  drawPreview(g, s, 134, 70);
  drawButtons(g);
}

void uiTaskDisplay(void* arg) {
  (void)arg;
  LGFX_Sprite spr(&M5.Lcd);
  spr.setColorDepth(16);
  bool useSprite = (spr.createSprite(320, 240) != nullptr);
  Gfx* g = useSprite ? (Gfx*)&spr : (Gfx*)&M5.Lcd;

  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    drawScreen(g, appGetSignal(), appGetSelected());
    if (useSprite) spr.pushSprite(0, 0);
  }
}

/* ================================================================== */
/* 4. APPLICATION                                                     */
/* ================================================================== */

/* ------------------------------------------------------------------ */
/* État partagé                                                        */
/* ------------------------------------------------------------------ */

/** @brief Commande envoyée à taskControl. */
struct Command {
  Param   param;     ///< Paramètre visé
  bool    relative;  ///< true : value est un incrément (boutons), false : valeur absolue
  int32_t value;     ///< Incrément (+1/-1) ou valeur absolue (Hz, mV, Waveform)
};

static Signal           s_signal = {WAVE_SINE, 100, 2000, 1650};  ///< Signal courant
static portMUX_TYPE     s_mux = portMUX_INITIALIZER_UNLOCKED;     ///< Protège s_signal
static volatile uint8_t s_selected = PARAM_WAVE;                  ///< Paramètre sélectionné
static QueueHandle_t    s_queue = nullptr;                        ///< File de commandes
static TaskHandle_t     s_displayTask = nullptr;                  ///< Tâche d'affichage

Signal appGetSignal() {
  Signal s;
  portENTER_CRITICAL(&s_mux);
  s = s_signal;
  portEXIT_CRITICAL(&s_mux);
  return s;
}

uint8_t appGetSelected() { return s_selected; }

/** @brief Remplace le signal courant (thread-safe). */
static void setSignal(const Signal& s) {
  portENTER_CRITICAL(&s_mux);
  s_signal = s;
  portEXIT_CRITICAL(&s_mux);
}

/** @brief Envoie une commande à taskControl (non bloquant). @return false si la file est pleine. */
static bool sendCommand(Param p, bool relative, int32_t value) {
  Command c = {p, relative, value};
  return xQueueSend(s_queue, &c, 0) == pdTRUE;
}

/** @brief Demande un rafraîchissement de l'écran. */
static void requestRedraw() {
  if (s_displayTask) xTaskNotifyGive(s_displayTask);
}

/* ------------------------------------------------------------------ */
/* Tâche : boutons                                                     */
/* ------------------------------------------------------------------ */

/**
 * @brief Lit les boutons : A = paramètre suivant, B = diminuer, C = augmenter.
 *        Un appui long sur B ou C répète l'action.
 * @param arg Non utilisé.
 */
static void taskButtons(void* arg) {
  (void)arg;
  uint32_t lastRepeatB = 0;
  uint32_t lastRepeatC = 0;
  for (;;) {
    M5.update();

    if (M5.BtnA.wasPressed()) {
      s_selected = (s_selected + 1) % PARAM_COUNT;
      requestRedraw();
    }
    if (M5.BtnB.wasPressed() || (M5.BtnB.pressedFor(500) && millis() - lastRepeatB > 100)) {
      lastRepeatB = millis();
      sendCommand((Param)s_selected, true, -1);
    }
    if (M5.BtnC.wasPressed() || (M5.BtnC.pressedFor(500) && millis() - lastRepeatC > 100)) {
      lastRepeatC = millis();
      sendCommand((Param)s_selected, true, +1);
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

/* ------------------------------------------------------------------ */
/* Tâche : port série                                                  */
/* ------------------------------------------------------------------ */

static const char* const WAVE_NAMES[WAVE_COUNT] = {"SIN", "SQR", "TRI", "SAW"};

/**
 * @brief Analyse une ligne de commande et répond sur le port série.
 *
 * Protocole (lignes ASCII terminées par '\n', insensible à la casse) :
 *  - WAVE=SIN|SQR|TRI|SAW
 *  - FREQ=<1..1500>
 *  - AMP=<0..3.3>  (V crête-à-crête)
 *  - OFF=<0..3.3>  (V)
 *  - GET           -> STATE WAVE=.. FREQ=.. AMP=.. OFF=..
 * Réponses : "OK" ou "ERR <cause>".
 *
 * @param line Ligne reçue (sans fin de ligne), modifiée sur place.
 */
static void handleLine(char* line) {
  for (char* c = line; *c; ++c) *c = toupper((unsigned char)*c);

  if (strcmp(line, "GET") == 0) {
    Signal s = appGetSignal();
    Serial.printf("STATE WAVE=%s FREQ=%u AMP=%.2f OFF=%.2f\n", WAVE_NAMES[s.wave],
                  s.freqHz, s.ampMv / 1000.0f, s.offMv / 1000.0f);
    return;
  }

  char* eq = strchr(line, '=');
  if (!eq) { Serial.println("ERR SYNTAX"); return; }
  *eq = 0;
  const char* key = line;
  const char* val = eq + 1;
  bool ok = false;

  if (strcmp(key, "WAVE") == 0) {
    int idx = -1;
    for (int i = 0; i < WAVE_COUNT; i++)
      if (strcmp(val, WAVE_NAMES[i]) == 0) idx = i;
    if (idx < 0) { Serial.println("ERR VALUE"); return; }
    ok = sendCommand(PARAM_WAVE, false, idx);
  } else if (strcmp(key, "FREQ") == 0) {
    long f = atol(val);
    if (f < FREQ_MIN_HZ || f > FREQ_MAX_HZ) { Serial.println("ERR RANGE"); return; }
    ok = sendCommand(PARAM_FREQ, false, f);
  } else if (strcmp(key, "AMP") == 0 || strcmp(key, "OFF") == 0) {
    float v = atof(val);
    if (v < 0.0f || v > 3.3f) { Serial.println("ERR RANGE"); return; }
    ok = sendCommand(key[0] == 'A' ? PARAM_AMP : PARAM_OFFSET, false, (int32_t)(v * 1000.0f + 0.5f));
  } else {
    Serial.println("ERR UNKNOWN");
    return;
  }
  Serial.println(ok ? "OK" : "ERR BUSY");
}

/**
 * @brief Accumule les caractères reçus et traite chaque ligne complète.
 * @param arg Non utilisé.
 */
static void taskSerial(void* arg) {
  (void)arg;
  char buf[LINE_MAX_LEN];
  size_t n = 0;
  for (;;) {
    while (Serial.available()) {
      char c = Serial.read();
      if (c == '\r') continue;
      if (c == '\n') {
        buf[n] = 0;
        if (n > 0) handleLine(buf);
        n = 0;
      } else if (n < LINE_MAX_LEN - 1) {
        buf[n++] = c;
      } else {
        n = 0;
        Serial.println("ERR TOOLONG");
      }
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

/* ------------------------------------------------------------------ */
/* Tâche : contrôle                                                    */
/* ------------------------------------------------------------------ */

/** @brief Pas de réglage de la fréquence selon sa valeur. */
static uint16_t freqStep(uint16_t f) { return (f < 100) ? 1 : (f < 1000 ? 10 : 50); }

/**
 * @brief Applique les commandes reçues au signal et à l'écran.
 *
 * La tâche génératrice relit le signal à chaque bloc : il suffit donc de le mettre à jour.
 *
 * @param arg Non utilisé.
 */
static void taskControl(void* arg) {
  (void)arg;
  Command c;
  for (;;) {
    if (xQueueReceive(s_queue, &c, portMAX_DELAY) != pdTRUE) continue;

    Signal s = appGetSignal();
    switch (c.param) {
      case PARAM_WAVE:
        s.wave = c.relative ? (Waveform)((s.wave + WAVE_COUNT + c.value) % WAVE_COUNT)
                            : (Waveform)clampi(c.value, 0, WAVE_COUNT - 1);
        break;
      case PARAM_FREQ:
        s.freqHz = clampi(c.relative ? s.freqHz + c.value * freqStep(s.freqHz) : c.value,
                          FREQ_MIN_HZ, FREQ_MAX_HZ);
        break;
      case PARAM_AMP:
        s.ampMv = clampi(c.relative ? s.ampMv + c.value * 100 : c.value, 0, VMAX_MV);
        break;
      case PARAM_OFFSET:
        s.offMv = clampi(c.relative ? s.offMv + c.value * 100 : c.value, 0, VMAX_MV);
        break;
      default:
        break;
    }
    setSignal(s);
    requestRedraw();
  }
}

/* ------------------------------------------------------------------ */
/* setup / loop                                                        */
/* ------------------------------------------------------------------ */

/** @brief Initialisation matérielle, création des tâches FreeRTOS, démarrage du générateur. */
void setup() {
  // Haut-parleur et micro internes désactivés : ils occupent les périphériques I2S
  auto cfg = M5.config();
  cfg.internal_spk = false;
  cfg.internal_mic = false;
  M5.begin(cfg);

  Serial.begin(SERIAL_BAUD);
  M5.Lcd.fillScreen(0x0000);

  s_queue = xQueueCreate(16, sizeof(Command));

  xTaskCreatePinnedToCore(uiTaskDisplay, "display", 8192, nullptr, 1, &s_displayTask, 0);
  xTaskCreatePinnedToCore(taskControl,   "control", 3072, nullptr, 3, nullptr, 0);
  xTaskCreatePinnedToCore(taskSerial,    "serial",  3072, nullptr, 2, nullptr, 0);
  xTaskCreatePinnedToCore(taskButtons,   "buttons", 4096, nullptr, 2, nullptr, 0);

  genInit();  // DAC (I2S) + tâche génératrice sur le coeur 1
  Serial.printf("GBF pret : DAC2 (GPIO26), %lu Hz d'echantillonnage\n", (unsigned long)SAMPLE_RATE_HZ);

  requestRedraw();
}

/** @brief Inutilisée : tout est géré par les tâches FreeRTOS. */
void loop() {
  vTaskDelay(pdMS_TO_TICKS(1000));
}