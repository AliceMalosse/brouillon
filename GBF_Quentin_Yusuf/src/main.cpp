/**
 * Chronomètre sur le M5Stack
 * Le bouton A (le plus à gauche) permet le contrôle :
 *		- Appuie court : Start / Pause
 *		- Appuie long (si en pause) : Remise à zéro
 * Version de base sur laquelle les étudiants vont ajouter des fonctionnalités
 * 
 * Consulter le fichier readme.md
 */

#include <M5Unified.h>
#include <driver/dac.h> 
#include <math.h>
#include <string.h>

#define TRAME_SIZE 40

// Définition des types de signaux
enum TypeSignal {
  SINUS,
  CARRE,
  TRIANGLE,
  DENT_SCIE
};

// --- Variables globales du GBF ---
volatile TypeSignal signalActuel = SINUS;
volatile float frequence = 1000.0f; // 1 à 1500 Hz
volatile float amplitude = 127.0f;  // Valeur DAC 0-255
volatile float offset = 127.0f;     // Valeur DAC 0-255

// File et Timers
SemaphoreHandle_t semDAC;
hw_timer_t *timerEchantillonnage = NULL;
static QueueHandle_t queueReceptionSerie;

// -------------------------------------------------------------------------
// FONCTION D'INTERFACE GRAPHIQUE (IHM)
// Appelée en boucle par la taskGestionIHM
// -------------------------------------------------------------------------
void processUI() {
  // Machine à états avec des variables statiques (Aucune variable globale IHM)
  enum EtatIHM { SEL_SIGNAL, SEL_FREQ, SEL_AMP, SEL_OFFSET };
  static EtatIHM etat = SEL_SIGNAL;
  static uint32_t lastHoldTime = 0;

  M5.update(); // Lecture de l'état matériel des boutons

  // --- Bouton B (Central) : Validation et passage au réglage suivant ---
  if (M5.BtnB.wasReleased()) {
    etat = (EtatIHM)((etat + 1) % 4);
  }

  // --- Détection des actions sur les Boutons A (Gauche) et C (Droite) ---
  bool leftRelease = M5.BtnA.wasReleased();
  bool rightRelease = M5.BtnC.wasReleased();
  
  bool leftShort = M5.BtnA.wasPressed();
  bool rightShort = M5.BtnC.wasPressed();

  bool leftLong = false;
  bool rightLong = false;

  // Gestion de l'appui long (Déclenche un "pas" supplémentaire toutes les 100ms après 500ms de maintien)
  if (M5.BtnA.pressedFor(500) && (millis() - lastHoldTime > 100)) {
    leftLong = true;
    lastHoldTime = millis();
  }
  if (M5.BtnC.pressedFor(500) && (millis() - lastHoldTime > 100)) {
    rightLong = true;
    lastHoldTime = millis();
  }

  // --- Logique d'ajustement des variables du GBF ---
  switch (etat) {
    case SEL_SIGNAL:
      // Passage au signal suivant/précédent sur relâchement du bouton
      if (leftRelease)  signalActuel = (TypeSignal)((signalActuel + 3) % 4);
      if (rightRelease) signalActuel = (TypeSignal)((signalActuel + 1) % 4);
      break;

    case SEL_FREQ:
      if (leftShort || leftLong) {
        frequence -= (leftLong ? 10.0f : 1.0f);
        if (frequence < 1.0f) frequence = 1.0f;
      }
      if (rightShort || rightLong) {
        frequence += (rightLong ? 10.0f : 1.0f);
        if (frequence > 1500.0f) frequence = 1500.0f;
      }
      break;

    case SEL_AMP:
    case SEL_OFFSET:
      // Manipulation en Volts pour l'Amplitude et l'Offset
      float stepVolt = (leftLong || rightLong) ? 0.1f : 0.05f;
      float amp_v = (amplitude / 255.0f) * 3.3f;
      float off_v = (offset / 255.0f) * 3.3f;

      if (etat == SEL_AMP) {
        // Anti-saturation : on ne peut pas demander une amplitude supérieure à l'espace laissé par l'offset
        float max_amp_permise = min(3.3f - off_v, off_v);
        
        if (leftShort || leftLong) {
          amp_v -= stepVolt;
          if (amp_v < 0.0f) amp_v = 0.0f;
        }
        if (rightShort || rightLong) {
          amp_v += stepVolt;
          if (amp_v > max_amp_permise) amp_v = max_amp_permise;
        }
        amplitude = (amp_v / 3.3f) * 255.0f;
      } 
      else if (etat == SEL_OFFSET) {
        // Anti-saturation : l'offset ne peut pas couper l'amplitude actuelle
        float min_off_permis = amp_v;
        float max_off_permis = 3.3f - amp_v;
        
        if (leftShort || leftLong) {
          off_v -= stepVolt;
          if (off_v < min_off_permis) off_v = min_off_permis;
        }
        if (rightShort || rightLong) {
          off_v += stepVolt;
          if (off_v > max_off_permis) off_v = max_off_permis;
        }
        offset = (off_v / 3.3f) * 255.0f;
      }
      break;
  }

  // --- Affichage Dynamique (Rafraîchi pour suivre les actions ou les commandes séries) ---
  M5.Lcd.setTextSize(3);
  const char* nomsSignaux[] = {"SINUS", "CARRE", "TRIANGLE", "DENT SCIE "};
  char buffer[32];

  // Ligne 1 : Signal
  M5.Lcd.setCursor(10, 30);
  M5.Lcd.setTextColor((etat == SEL_SIGNAL) ? TFT_BLACK : TFT_YELLOW, (etat == SEL_SIGNAL) ? TFT_YELLOW : TFT_BLACK);
  snprintf(buffer, sizeof(buffer), " Signal: %-10s ", nomsSignaux[signalActuel]);
  M5.Lcd.print(buffer);

  // Ligne 2 : Fréquence
  M5.Lcd.setCursor(10, 80);
  M5.Lcd.setTextColor((etat == SEL_FREQ) ? TFT_BLACK : TFT_YELLOW, (etat == SEL_FREQ) ? TFT_YELLOW : TFT_BLACK);
  snprintf(buffer, sizeof(buffer), " Freq  : %4.0f Hz    ", frequence);
  M5.Lcd.print(buffer);

  // Ligne 3 : Amplitude
  float amp_display = (amplitude / 255.0f) * 3.3f;
  M5.Lcd.setCursor(10, 130);
  M5.Lcd.setTextColor((etat == SEL_AMP) ? TFT_BLACK : TFT_YELLOW, (etat == SEL_AMP) ? TFT_YELLOW : TFT_BLACK);
  snprintf(buffer, sizeof(buffer), " Ampli : %4.2f V     ", amp_display);
  M5.Lcd.print(buffer);

  // Ligne 4 : Offset
  float off_display = (offset / 255.0f) * 3.3f;
  M5.Lcd.setCursor(10, 180);
  M5.Lcd.setTextColor((etat == SEL_OFFSET) ? TFT_BLACK : TFT_YELLOW, (etat == SEL_OFFSET) ? TFT_YELLOW : TFT_BLACK);
  snprintf(buffer, sizeof(buffer), " Offset: %4.2f V     ", off_display);
  M5.Lcd.print(buffer);
}

// -------------------------------------------------------------------------
// Tâche d'exécution de l'IHM (Cœur 1)
// -------------------------------------------------------------------------
void taskGestionIHM(void *pvParameters) {
  M5.Lcd.fillScreen(TFT_BLACK); // Nettoyage de l'écran au démarrage
  for (;;) {
    processUI();
    vTaskDelay(50 / portTICK_PERIOD_MS); // Rafraîchissement régulier à 20 FPS
  }
}

// -------------------------------------------------------------------------
// Tâche ISR (Timer) et Génération du signal (Cœur 0)
// -------------------------------------------------------------------------
void IRAM_ATTR Timer_ISR() {
  BaseType_t xHigherPriorityTaskWoken = pdFALSE;
  xSemaphoreGiveFromISR(semDAC, &xHigherPriorityTaskWoken);
  if (xHigherPriorityTaskWoken) {
    portYIELD_FROM_ISR();
  }
}

void taskGenereSignal(void *pvParameters) {
  dac_output_enable(DAC_CHANNEL_2); 
  for (;;) {
    if (xSemaphoreTake(semDAC, portMAX_DELAY) == pdTRUE) {
      unsigned long t_us = micros();
      float periode_us = 1000000.0f / frequence;
      float phase = fmodf((float)t_us, periode_us) / periode_us;
      float valeur_calc = 0.0f;

      switch (signalActuel) {
        case SINUS:
          valeur_calc = sinf(phase * 2.0f * (float)PI) * amplitude;
          break;
        case CARRE:
          valeur_calc = (phase < 0.5f) ? amplitude : -amplitude;
          break;
        case TRIANGLE:
          if (phase < 0.25f) valeur_calc = phase * 4.0f * amplitude;
          else if (phase < 0.75f) valeur_calc = (0.5f - phase) * 4.0f * amplitude;
          else valeur_calc = (phase - 1.0f) * 4.0f * amplitude;
          break;
        case DENT_SCIE:
          valeur_calc = (phase * 2.0f - 1.0f) * amplitude;
          break;
      }

      int valeur_finale = (int)(valeur_calc + offset);
      if (valeur_finale > 255) valeur_finale = 255;
      if (valeur_finale < 0) valeur_finale = 0;
      dac_output_voltage(DAC_CHANNEL_2, (uint8_t)valeur_finale);
    }
  }
}

// -------------------------------------------------------------------------
// Tâche Série et Traitement Trame (Cœur 1)
// -------------------------------------------------------------------------
void Serial_callback() {
  char c;
  while(Serial.available() > 0) {   
    Serial.read(&c, 1);             
    xQueueSendToBack(queueReceptionSerie, (void *)&c, portMAX_DELAY);    
  }
}

void taskTraiteTrame(void *pvParameters) {
  char buffer[TRAME_SIZE];
  uint8_t i = 0;

  while(1) {
    if(xQueueReceive(queueReceptionSerie, (void *)&buffer[i], portMAX_DELAY)) {
      if(buffer[i] == '\r' || buffer[i] == '\n') {
        buffer[i] = '\0'; 
        if (i > 0) { 
          char commande = buffer[0];
          float valeur = atof(&buffer[1]); 

          switch (commande) {
            case 'F': case 'f':
              if (valeur >= 1.0f && valeur <= 1500.0f) { frequence = valeur; Serial.printf("OK: Freq = %.1f\n", frequence); }
              break;
            case 'A': case 'a':
              if (valeur >= 0.0f && valeur <= 3.3f) {
                float val_dac = (valeur / 3.3f) * 255.0f;
                float max_amp_permise = min(255.0f - offset, offset);
                if (val_dac > max_amp_permise) { amplitude = max_amp_permise; Serial.printf("Sature. Amp plafonnee a %.2f V\n", (amplitude/255.0f)*3.3f); }
                else { amplitude = val_dac; Serial.printf("OK: Amp = %.2f\n", valeur); }
              }
              break;
            case 'O': case 'o':
              if (valeur >= 0.0f && valeur <= 3.3f) {
                float val_dac = (valeur / 3.3f) * 255.0f;
                if (val_dac < amplitude) { offset = amplitude; Serial.printf("Sature. Offset remonte a %.2f V\n", (offset/255.0f)*3.3f); }
                else if (val_dac > 255.0f - amplitude) { offset = 255.0f - amplitude; Serial.printf("Sature. Offset abaisse a %.2f V\n", (offset/255.0f)*3.3f); }
                else { offset = val_dac; Serial.printf("OK: Offset = %.2f\n", valeur); }
              }
              break;
            case 'S': case 's':
              if (valeur >= 0 && valeur <= 3) { signalActuel = (TypeSignal)(int)valeur; Serial.printf("OK: Signal = %d\n", signalActuel); }
              break;
          }
        }
        i = 0; 
      } else {
        if(++i > TRAME_SIZE - 1) i = 0;
      }
    }
  }
}

// -------------------------------------------------------------------------
// SETUP
// -------------------------------------------------------------------------
void setup() {
  M5.begin();
  Serial.begin(115200);

  semDAC = xSemaphoreCreateBinary();
  queueReceptionSerie = xQueueCreate(TRAME_SIZE, sizeof(char));

  xTaskCreatePinnedToCore(taskGenereSignal, "GenereSignal", 8192, NULL, 3, NULL, 0);
  xTaskCreatePinnedToCore(taskTraiteTrame, "TraiteTrame", 8192, NULL, 2, NULL, 1);
  
  // Création de la tâche IHM
  xTaskCreatePinnedToCore(taskGestionIHM, "GestionIHM", 8192, NULL, 1, NULL, 1);

  Serial.onReceive(Serial_callback);

  timerEchantillonnage = timerBegin(0, 80, true);
  timerAttachInterrupt(timerEchantillonnage, &Timer_ISR, true);
  timerAlarmWrite(timerEchantillonnage, 20, true); // Très haute précision
  timerAlarmEnable(timerEchantillonnage);
}

void loop() {
  vTaskDelay(portMAX_DELAY);
}

/* 14 GBF sans interface
#include <M5Unified.h>
#include <driver/dac.h> // Requis pour piloter le CNA (Convertisseur Numérique Analogique)
#include <math.h>
#include <string.h>

#define TRAME_SIZE 40

// Définition des types de signaux attendus
enum TypeSignal {
  SINUS,
  CARRE,
  TRIANGLE,
  DENT_SCIE
};

// --- Variables globales du GBF (Paramètres modifiables par l'IHM/Série) ---
volatile TypeSignal signalActuel = SINUS;
volatile float frequence = 1000.0f; // En Hz (1 à 1500)
volatile float amplitude = 127.0f;  // De 0 à 127 (pour tenir dans le DAC 8 bits 0-255)
volatile float offset = 127.0f;     // De 0 à 255 (Valeur centrale du signal)

// Déclaration du sémaphore, du Timer et de la file
SemaphoreHandle_t semDAC;
hw_timer_t *timerEchantillonnage = NULL;
static QueueHandle_t queueReceptionSerie;

// -------------------------------------------------------------------------
// Routine d'interruption (ISR) du Timer
// -------------------------------------------------------------------------
void IRAM_ATTR Timer_ISR() {
  BaseType_t xHigherPriorityTaskWoken = pdFALSE;
  xSemaphoreGiveFromISR(semDAC, &xHigherPriorityTaskWoken);
  if (xHigherPriorityTaskWoken) {
    portYIELD_FROM_ISR();
  }
}

// -------------------------------------------------------------------------
// Callback du port série (Exécutée dans une tâche d'arrière-plan Arduino)
// -------------------------------------------------------------------------
void Serial_callback() {
  char c;
  while(Serial.available() > 0) {   
    Serial.read(&c, 1);             
    xQueueSendToBack(queueReceptionSerie, (void *)&c, portMAX_DELAY);    
  }
}

// -------------------------------------------------------------------------
// Tâche de traitement de la trame série avec gestion des unités (V, Hz)
// Protocole : F1000 (Hz), A1.5 (Volts), O1.65 (Volts), S0 (Signal 0 à 3)
// -------------------------------------------------------------------------
void taskTraiteTrame(void *pvParameters) {
  char buffer[TRAME_SIZE];
  uint8_t i = 0;

  while(1) {
    if(xQueueReceive(queueReceptionSerie, (void *)&buffer[i], portMAX_DELAY)) {
      
      if(buffer[i] == '\r' || buffer[i] == '\n') {
        buffer[i] = '\0'; 
        
        if (i > 0) { 
          char commande = buffer[0];
          float valeur = atof(&buffer[1]); // En Volts ou en Hz

          switch (commande) {
            case 'F': 
            case 'f':
              if (valeur >= 1.0f && valeur <= 1500.0f) {
                frequence = valeur;
                Serial.printf("OK: Frequence = %.1f Hz\n", frequence);
              } else {
                Serial.println("ERREUR: Frequence hors limites (1 - 1500 Hz)");
              }
              break;

            case 'A': 
            case 'a':
              if (valeur >= 0.0f && valeur <= 3.3f) {
                // Conversion Volts (0 - 3.3V) -> DAC (0 - 255)
                float val_dac = (valeur / 3.3f) * 255.0f;
                
                // Calcul de l'amplitude maximale permise selon l'offset actuel
                float max_amp_haut = 255.0f - offset;
                float max_amp_bas = offset;
                float max_amp_permise = (max_amp_haut < max_amp_bas) ? max_amp_haut : max_amp_bas;

                if (val_dac > max_amp_permise) {
                  amplitude = max_amp_permise;
                  float tension_amp = (amplitude / 255.0f) * 3.3f;
                  Serial.printf("ATTENTION: Saturation evitee. Amplitude plafonnee a %.2f V\n", tension_amp);
                } else {
                  amplitude = val_dac;
                  Serial.printf("OK: Amplitude = %.2f V\n", valeur);
                }
              } else {
                Serial.println("ERREUR: L'amplitude doit etre entre 0.0 et 3.3 V");
              }
              break;

            case 'O': 
            case 'o':
              if (valeur >= 0.0f && valeur <= 3.3f) {
                // Conversion Volts (0 - 3.3V) -> DAC (0 - 255)
                float val_dac = (valeur / 3.3f) * 255.0f;
                
                // Calcul des bornes de l'offset selon l'amplitude actuelle
                float min_offset_permis = amplitude;
                float max_offset_permis = 255.0f - amplitude;

                if (val_dac < min_offset_permis) {
                  offset = min_offset_permis;
                  float tension_offset = (offset / 255.0f) * 3.3f;
                  Serial.printf("ATTENTION: Saturation evitee. Offset remonte a %.2f V\n", tension_offset);
                } else if (val_dac > max_offset_permis) {
                  offset = max_offset_permis;
                  float tension_offset = (offset / 255.0f) * 3.3f;
                  Serial.printf("ATTENTION: Saturation evitee. Offset abaisse a %.2f V\n", tension_offset);
                } else {
                  offset = val_dac;
                  Serial.printf("OK: Offset = %.2f V\n", valeur);
                }
              } else {
                Serial.println("ERREUR: Offset hors limites (0.0 - 3.3 V)");
              }
              break;

            case 'S': 
            case 's':
              if (valeur >= 0 && valeur <= 3) {
                signalActuel = (TypeSignal)(int)valeur;
                Serial.printf("OK: Signal = %d\n", signalActuel);
              } else {
                Serial.println("ERREUR: Type de signal invalide (0 a 3)");
              }
              break;

            default:
              Serial.println("ERREUR: Commande inconnue. Utilisez F (Hz), A (V), O (V), ou S (0-3).");
              break;
          }
        }
        i = 0; 
      } else {
        if(++i > TRAME_SIZE - 1) i = 0;
      }
    }
  }
}

// -------------------------------------------------------------------------
// Tâche de calcul et génération du signal (Exécutée sur le Coeur 0)
// -------------------------------------------------------------------------
void taskGenereSignal(void *pvParameters) {
  dac_output_enable(DAC_CHANNEL_2); 

  for (;;) {
    if (xSemaphoreTake(semDAC, portMAX_DELAY) == pdTRUE) {
      unsigned long t_us = micros();
      float periode_us = 1000000.0f / frequence;
      
      // Utilisation de fmodf (float 32 bits matériel) au lieu de fmod (double 64 bits)
      float phase = fmodf((float)t_us, periode_us) / periode_us;
      float valeur_calc = 0.0f;

      switch (signalActuel) {
        case SINUS:
          // Utilisation de sinf (float 32 bits matériel)
          valeur_calc = sinf(phase * 2.0f * (float)PI) * amplitude;
          break;
        case CARRE:
          valeur_calc = (phase < 0.5f) ? amplitude : -amplitude;
          break;
        case TRIANGLE:
          if (phase < 0.25f) {
            valeur_calc = phase * 4.0f * amplitude;
          } else if (phase < 0.75f) {
            valeur_calc = (0.5f - phase) * 4.0f * amplitude;
          } else {
            valeur_calc = (phase - 1.0f) * 4.0f * amplitude;
          }
          break;
        case DENT_SCIE:
          valeur_calc = (phase * 2.0f - 1.0f) * amplitude;
          break;
      }

      int valeur_finale = (int)(valeur_calc + offset);

      if (valeur_finale > 255) valeur_finale = 255;
      if (valeur_finale < 0) valeur_finale = 0;

      dac_output_voltage(DAC_CHANNEL_2, (uint8_t)valeur_finale);
    }
  }
}

// -------------------------------------------------------------------------
// SETUP
// -------------------------------------------------------------------------
void setup() {
  M5.begin();
  Serial.begin(115200);

  // Initialisation du sémaphore et de la file
  semDAC = xSemaphoreCreateBinary();
  queueReceptionSerie = xQueueCreate(TRAME_SIZE, sizeof(char));

  // Tâche de génération de signal épinglée sur le COEUR 0 (dédié au signal)
  xTaskCreatePinnedToCore(
    taskGenereSignal,
    "GenereSignal",
    8192,
    NULL,
    3, 
    NULL,
    0  // <-- Coeur 0 pour ne jamais bloquer le port série ni l'IHM
  );

  // Tâche de traitement des commandes série épinglée sur le COEUR 1
  xTaskCreatePinnedToCore(
    taskTraiteTrame,
    "TraiteTrame",
    8192,
    NULL,
    2,
    NULL,
    1  // <-- Coeur 1 avec la tâche système du port série
  );

  // Affectation de la fonction de callBack à l'évènement OnReceive
  Serial.onReceive(Serial_callback);

  // Configuration du Timer (50 µs = 20 kHz d'échantillonnage fluide grâce au Coeur 0)
  timerEchantillonnage = timerBegin(0, 80, true);
  timerAttachInterrupt(timerEchantillonnage, &Timer_ISR, true);
  timerAlarmWrite(timerEchantillonnage, 20, true);
  timerAlarmEnable(timerEchantillonnage);
  
  Serial.println("GBF Initialise. Commandes: F<Hz>, A<Volts>, O<Volts>, S<0-3>");
}

// -------------------------------------------------------------------------
// LOOP
// -------------------------------------------------------------------------
void loop() {
  vTaskDelay(portMAX_DELAY);
} */

/* Partie 11.1 finale avec better serial plotter

#include <M5Unified.h>

// Déclaration du sémaphore binaire et du Timer matériel
SemaphoreHandle_t semCAN;
hw_timer_t *timerPeriodique = NULL;

// -------------------------------------------------------------------------
// Routine d'interruption (ISR) du Timer - Exécutée toutes les 2 ms
// -------------------------------------------------------------------------
void IRAM_ATTR Timer0_ISR() {
  BaseType_t xHigherPriorityTaskWoken = pdFALSE;
  
  // Libération du sémaphore binaire depuis l'interruption
  xSemaphoreGiveFromISR(semCAN, &xHigherPriorityTaskWoken);
  
  // Force un changement de contexte si la tâche réveillée est prioritaire
  if (xHigherPriorityTaskWoken) {
    portYIELD_FROM_ISR();
  }
}

// -------------------------------------------------------------------------
// Tâche déclenchée par le sémaphore pour la lecture du CAN
// -------------------------------------------------------------------------
void taskReadCAN(void *pvParameters) {
  const int NB_ECHANTILLONS = 128;
  int valeurs[NB_ECHANTILLONS] = {0};
  int index = 0;
  long somme = 0;

  // Résolution du CAN à 12 bits (0 à 4095)
  analogReadResolution(12);

  for (;;) {
    // La tâche se bloque en attendant que l'ISR libère le sémaphore (toutes les 2 ms)
    if (xSemaphoreTake(semCAN, portMAX_DELAY) == pdTRUE) {
      
      int valeur_adc = analogRead(36);
      
      // Calcul optimisé de la moyenne glissante
      somme = somme - valeurs[index];
      valeurs[index] = valeur_adc;
      somme = somme + valeurs[index];
      
      index = (index + 1) % NB_ECHANTILLONS;
      int moyenne = somme / NB_ECHANTILLONS;
      
      // Envoi des données formatées pour le logiciel Better Serial Plotter
      Serial.printf("%d\t%d\n", valeur_adc, moyenne);
    }
  }
}

// -------------------------------------------------------------------------
// SETUP
// -------------------------------------------------------------------------
void setup() {
  M5.begin();
  Serial.begin(115200);

  // Création du sémaphore binaire
  semCAN = xSemaphoreCreateBinary();

  // Création de la tâche de traitement
  xTaskCreatePinnedToCore(
    taskReadCAN,
    "ReadCAN",
    8192,
    NULL,
    2,
    NULL,
    1
  );

  // Configuration de l'interruption périodique (Timer 0)
  // Diviseur de 8000 = horloge à 10kHz (1 tick = 0.1 ms)
  timerPeriodique = timerBegin(0, 8000, true);
  timerAttachInterrupt(timerPeriodique, &Timer0_ISR, true);
  
  // Déclenchement toutes les 2 ms (20 ticks * 0.1 ms)
  timerAlarmWrite(timerPeriodique, 20, true);
  timerAlarmEnable(timerPeriodique);
}

// -------------------------------------------------------------------------
// LOOP
// -------------------------------------------------------------------------
void loop() {
  vTaskDelete(NULL);
}  */


/* Partie 10.1 finale avec diagramme d'état

#include <M5Unified.h>
#undef min  // https://github.com/m5stack/M5Stack/issues/97
#include <iostream>
#include <string>

#define TRAME_SIZE  40

// définition de la structure pour l'affichage
typedef struct {
    uint8_t ligne;
    uint16_t couleur; // stockage de la couleur au format 16 bits (RGB565)
    char texte[TRAME_SIZE];
} t_message_lcd;

// énumération des états pour la machine à états
enum EtatAnalyse {
    ATTENTE_L,
    LECTURE_LIGNE,
    TEST_COULEUR,
    LECTURE_COULEUR,
    LECTURE_TEXTE
};

// Déclaration des fonctions
void Serial_callback();
void taskTraiteTrame(void *pvParameters);
void taskGestionLCD(void *pvParameters); 
uint8_t hex2dec(char* strHex);
bool analyseTrame(char* trame, t_message_lcd* msg); // Nouvelle fonction

// Déclaration des variables globales
static QueueHandle_t queueReceptionSerie;
static QueueHandle_t queueAffichage; 

// SETUP *****************************************************************
void setup() {
    M5.begin(); 
    Serial.begin(115200);

    pinMode(GPIO_NUM_13, OUTPUT);
    digitalWrite(GPIO_NUM_13, LOW);

    queueReceptionSerie = xQueueCreate(TRAME_SIZE, sizeof(char));
    queueAffichage = xQueueCreate(3, sizeof(t_message_lcd)); 

    xTaskCreatePinnedToCore(taskTraiteTrame, "traiteTrame", 8192, nullptr, 2, nullptr, 1);
    xTaskCreatePinnedToCore(taskGestionLCD, "gestionLCD", 8192, nullptr, 2, nullptr, 1);

    Serial.onReceive(Serial_callback);
}

// LOOP ******************************************************************
void loop() { 
    vTaskDelete(NULL);
}

//**************************************************************************
//Callback du port série

void Serial_callback() {
  char c;
  while(Serial.available() > 0) {   
    Serial.read(&c, 1);             
    xQueueSendToBack(queueReceptionSerie, (void *)&c, portMAX_DELAY);    
  }
}

//**************************************************************************
//Conversion Hexadécimal vers décimal

uint8_t hex2dec(char* strHex) {
    return ((strHex[0] <= '9') ? (strHex[0] - '0') : (strHex[0] - 'A' + 10)) * 16 +
           ((strHex[1] <= '9') ? (strHex[1] - '0') : (strHex[1] - 'A' + 10));
}

//*************************************************************************
//Machine à états pour analyser la trame caractère par caractère

bool analyseTrame(char* trame, t_message_lcd* msg) {
    EtatAnalyse etat = ATTENTE_L;
    char hexColor[7] = {0};
    uint8_t colorIndex = 0;
    uint8_t textIndex = 0;

    // Valeurs par défaut
    msg->couleur = TFT_WHITE;
    msg->texte[0] = '\0';

    for (int i = 0; trame[i] != '\0'; i++) {
        char c = trame[i];
        
        switch (etat) {
            case ATTENTE_L:
                if (c == 'L') etat = LECTURE_LIGNE;
                else return false; // Trame invalide
                break;
                
            case LECTURE_LIGNE:
                if (c >= '1' && c <= '3') {
                    msg->ligne = c - '0';
                    etat = TEST_COULEUR;
                } else return false;
                break;
                
            case TEST_COULEUR:
                if (c == '#') {
                    etat = LECTURE_COULEUR;
                } else {
                    // Si pas de couleur, c'est le début du texte
                    msg->texte[textIndex++] = c;
                    etat = LECTURE_TEXTE;
                }
                break;
                
            case LECTURE_COULEUR:
                hexColor[colorIndex++] = c;
                if (colorIndex == 6) {
                    char strR[3] = {hexColor[0], hexColor[1], '\0'};
                    char strG[3] = {hexColor[2], hexColor[3], '\0'};
                    char strB[3] = {hexColor[4], hexColor[5], '\0'};
                    msg->couleur = M5.Lcd.color565(hex2dec(strR), hex2dec(strG), hex2dec(strB));
                    etat = LECTURE_TEXTE;
                }
                break;
                
            case LECTURE_TEXTE:
                // Protection contre le dépassement de buffer
                if (textIndex < sizeof(msg->texte) - 1) {
                    msg->texte[textIndex++] = c;
                }
                break;
        }
    }
    msg->texte[textIndex] = '\0';
    // la trame est valide si on est arrivé à l'étape du texte ou juste après la ligne si la trame est vide de texte
    return (etat == LECTURE_TEXTE || etat == TEST_COULEUR);
}

//*************************************************************************
//Tâche de traitement de la trame

void taskTraiteTrame(void *pvParameters) {
    char buffer[TRAME_SIZE];
    uint8_t i = 0;

    while(1) {
        if(xQueueReceive(queueReceptionSerie, (void *)&buffer[i], 1)) { 

            if(buffer[i] == '\r' || buffer[i] == '\n') { 
                buffer[i] = '\0';
                
                if(buffer[0] == 'E' && i == 1) {  
                    Serial.println("E");
                } 
                else if (buffer[0] == '\0') { 
                    i = 0;
                } 
                else {
                    t_message_lcd msg;
                    
                    // basculement de la broche 13 pour la mesure à l'oscilloscope
                    digitalWrite(GPIO_NUM_13, HIGH);
                    
                    // appel de la fonction FSM isolée
                    if (analyseTrame(buffer, &msg)) {
                        xQueueSend(queueAffichage, &msg, portMAX_DELAY);
                    } else {
                        Serial.println("ERROR");
                    }
                    
                    digitalWrite(GPIO_NUM_13, LOW);
                }
                i = 0;

            } else {
                if(++i > TRAME_SIZE - 1) i = 0; 
            }
        }
    }
}

//**************************************************************************
// Tâche de gestion de l'écran LCD
void taskGestionLCD(void *pvParameters) {
    t_message_lcd msgRecu;
    
    M5.Lcd.setTextSize(2);
    M5.Lcd.clear();
    
    while(1) {
        if (xQueueReceive(queueAffichage, &msgRecu, portMAX_DELAY) == pdPASS) {
            
            M5.Lcd.setTextColor(msgRecu.couleur, TFT_BLACK); 
            int positionY = (msgRecu.ligne - 1) * 20; 
            M5.Lcd.setCursor(10, positionY);
            M5.Lcd.printf("%-30s", msgRecu.texte); 
            
        }
    }
}
*/

/** Partie 10.1 avec REGEX

*  Ce programme permet de réceptionner une trame reçu sur le port série (115200 bauds).

*  Le format d'une trame est :

*                                         LxUn_Texte_A_Afficherz

*                           ou

 *                                         Ez

*                           Où :

*                                         - L : le caractère 'L'

*                                         - x : un chiffre entre 1 et 3

*                                         - Un_Texte_A_Afficher : texte de longueur variable

*                             peut contenir uniquement les caractères '0' à '9', 'a' à 'z', 'A' à 'Z', espace, '!', '?', '.', ',', ';'

*                                         - z : \r ou \n (marqueur de fin de trame)

*                                         - E : le caractère 'E'

*

*            Un REGEX permet de vérifier la validité de la trame

*            En cas de réception du caractère E seul, le programme fait un ECHO (il le renvoie)

*  Les caractères saut de ligne LF et retour chariot CR sont ignorés (\r et \n)

*

*            ToDo pour les étudiants :

*                           Afficher sur l'écran LCD du M5 le texte reçu dans la trame (Un_Texte_A_Afficher)

*                           sur la ligne x (x : 2ème caractère de la trame)

*/         

 

//#include <M5Core2.h>
/*#include <M5Unified.h>
#undef min  // https://github.com/m5stack/M5Stack/issues/97
#include <iostream>
#include <regex>
#include <string>

#define TRAME_SIZE  40

// Définition de la structure pour l'affichage
typedef struct {
    uint8_t ligne;
    uint16_t couleur; // Stockage de la couleur au format 16 bits (RGB565)
    char texte[TRAME_SIZE];
} t_message_lcd;

// Déclaration des fonctions
void Serial_callback();
void taskTraiteTrame(void *pvParameters);
void taskGestionLCD(void *pvParameters); // Déclaration de la nouvelle tâche
uint8_t hex2dec(char* strHex);

// Déclration des variables globales
static QueueHandle_t queueReceptionSerie;
static QueueHandle_t queueAffichage; // Déclaration de la nouvelle queue

// SETUP *****************************************************************
void setup() {

    M5.begin(); // Initialise le port série du M5Stack à 115200 bauds
    Serial.begin(115200);

    pinMode(GPIO_NUM_13, OUTPUT);

    // Initialisation d'une file de 40 char
    queueReceptionSerie = xQueueCreate(TRAME_SIZE, sizeof(char));
    queueAffichage = xQueueCreate(3, sizeof(t_message_lcd)); // file de 3 emplacements

    xTaskCreatePinnedToCore(taskTraiteTrame,    // Function
                          "traiteTrame",        // Name
                          8192,        // Stack size
                          nullptr,     // Parameters
                          2,           // Priority
                          nullptr,     // Task handle
                          1);          // Core
    
    // nouvelle tâche de gestion de l'écran sur le coeur 1
    xTaskCreatePinnedToCore(taskGestionLCD,    
                          "gestionLCD",        
                          8192,        
                          nullptr,     
                          2,           
                          nullptr,     
                          1);

    // Affectation de la fonction de callBack à l'évènement OnReceive
    // du port série
    Serial.onReceive(Serial_callback);

}

// LOOP ******************************************************************
void loop() { 

    // Tout se fait dans les tâches et/ou callback

}

//**************************************************************************
//Lit les caractères reçus sur le port série et les ajoute dans
// la file "queueReceptionSerie"

void Serial_callback() {
  char c;
  while(Serial.available() > 0) {   // Si au moins 1 caractère reçu

    Serial.read(&c, 1);             // Le lire
    xQueueSendToBack(queueReceptionSerie, (void *)&c, portMAX_DELAY);    // L'envoyer dans la file

  }
}

//*************************************************************************
//Convertit une valeur Hexadécimale au format chaine de caractère (char *)
// en une valeur décimale

uint8_t hex2dec(char* strHex) {
    return ((strHex[0] <= '9') ? (strHex[0] - '0') : (strHex[0] - 'A' + 10)) * 16 +
           ((strHex[1] <= '9') ? (strHex[1] - '0') : (strHex[1] - 'A' + 10));
}*/

/**************************************************************************
* Tâche de traitement de la trame :
*      Trames vides (contenant juste \n et/ou \r) ignorées
 *      Trames contenant juste "E" => echo
*     Trames match "L[1-3][ !?.,;0-9a-zA-Z]{1,}" =>
 *          ToDo : Afficher sur la ligne 1, 2 ou 3 du LCD la partie [ !?.,;0-9a-zA-Z]{1,}
*                 en transmettant le message à une autre tâche par une file (queue)
*/

/*void taskTraiteTrame(void *pvParameters) {

    char buffer[TRAME_SIZE];
    uint8_t i = 0;

    // Expressions régulières pour analyser les trames avec ou sans couleur
    // Format couleur : L1#FF0000Texte -> Groupes : (Ligne) (Rouge) (Vert) (Bleu) (Texte)
    std::regex regex_couleur("^L([1-3])#([0-9A-Fa-f]{2})([0-9A-Fa-f]{2})([0-9A-Fa-f]{2})(.*)$");
    // Format simple : L1Texte -> Groupes : (Ligne) (Texte)
    std::regex regex_simple("^L([1-3])(.*)$");

    digitalWrite(GPIO_NUM_13, LOW);

    while(1) {

        if(xQueueReceive(queueReceptionSerie, (void *)&buffer[i], 1)) { // On stock les caractères reçu dans "buffer"

            if(buffer[i] == '\r' || buffer[i] == '\n') { // \r ou \n marquent la fin de la trame
                buffer[i] = '\0';
                if(buffer[0] == 'E' && i == 1) {  // Echo, la trame contient juste E

                    Serial.println("E");

                } else if (buffer[0] == '\0') { // Ignore les trames vides qui contiennent juste \r ou \n

                    i = 0;

                } else {
                  std::string str_buffer(buffer);
                  std::smatch matches;
                  t_message_lcd msg;
                  bool trame_valide = false;
                  
                  digitalWrite(GPIO_NUM_13, HIGH);
                  // test si la trame contient une couleur personnalisée
                  if (std::regex_match(str_buffer, matches, regex_couleur)) {
                      msg.ligne = matches[1].str()[0] - '0';
                      
                      char strR[3] = { matches[2].str()[0], matches[2].str()[1], '\0' };
                      char strG[3] = { matches[3].str()[0], matches[3].str()[1], '\0' };
                      char strB[3] = { matches[4].str()[0], matches[4].str()[1], '\0' };
                      
                      msg.couleur = M5.Lcd.color565(hex2dec(strR), hex2dec(strG), hex2dec(strB));
                      
                      strncpy(msg.texte, matches[5].str().c_str(), sizeof(msg.texte) - 1);
                      msg.texte[sizeof(msg.texte) - 1] = '\0';
                      
                      // Envoi ajouté ici
                      xQueueSend(queueAffichage, &msg, portMAX_DELAY);
                  }
                  // 2. Test si trame simple
                  else if (std::regex_match(str_buffer, matches, regex_simple)) {
                    Serial.printf("Ajout ligne %u : %s\n", buffer[1] - '0', &buffer[2]);
                    
                    msg.ligne = buffer[1] - '0'; 
                    msg.couleur = TFT_WHITE; // Initialisation explicite de la couleur par défaut
                    
                    strncpy(msg.texte, &buffer[2], sizeof(msg.texte) - 1);
                    msg.texte[sizeof(msg.texte) - 1] = '\0'; 
                    
                    xQueueSend(queueAffichage, &msg, portMAX_DELAY); 
                  } else {
                    Serial.println("ERROR");
                  }
                  digitalWrite(GPIO_NUM_13, LOW);
                }
                i = 0;

            } else {

                if(++i > TRAME_SIZE - 1) i=0; // Attention à ne pas dépasser 39 !

            }
        }
    }
}

//**************************************************************************
//Tâche de gestion de l'écran LCD
void taskGestionLCD(void *pvParameters) {
    t_message_lcd msgRecu;
    
    M5.Lcd.setTextSize(2);
    M5.Lcd.clear();
    
    while(1) {
        if (xQueueReceive(queueAffichage, &msgRecu, portMAX_DELAY) == pdPASS) {
            
            // mise à jour de la couleur avec les données de la structure
            M5.Lcd.setTextColor(msgRecu.couleur, TFT_BLACK); 
           
            int positionY = (msgRecu.ligne - 1) * 20; 
            M5.Lcd.setCursor(10, positionY);
            M5.Lcd.printf("%-30s", msgRecu.texte); 
        }
    }
}
*/


/*9.3 à 9.6*/

/*
Commnetaires parties 9.3 analyse gestion des tâches :

La loop est effectuée sur le coeur 1 et de priorité 1.
La tâche HelloToSerial est effectuée sur le coeur 0 et de priorité 4.
La tâche Voltmetre est effectuée sur le coeur 1 et de priorité 4.

On remarque que la fonction setup et la fonction loop sont liées à la même tâche, effectuée sur le coeur 1 avec une priorité 1.

*/
/*#include <M5Unified.h>

void taskHelloToSerial( void * pvParameters );
void taskVoltmetre( void * pvParameters );
void taskNoLoop( void*pvParameters );
void taskSquaredSignal( void * pvParameters );
void serialPrintInfoTask();
void dumb_delay(uint32_t count);

typedef struct {
  uint8_t gpio;
  uint8_t rapport_cyclique;
  uint8_t frequence;
} T_SQUARED_SIGNAL;

// SETUP ******************************************************************
void setup() {
  // put your setup code here, to run once:
  M5.begin();
  Serial.begin(115200); // Initialise le port série du M5Stack à 115200 bauds
  
  Serial.println("SETUP");

  T_SQUARED_SIGNAL signal1 = {13, 25, 10};
  T_SQUARED_SIGNAL signal2 = {14, 50, 10};
  
  xTaskCreatePinnedToCore( 
    taskHelloToSerial,            //Task function.
    "HelloToSerial",              //name of task.
    8192,                         // Stack size of task
    NULL,                         // parameter of the task
    4,                            // priority of the task
    NULL,                         // Task handle
    1);

  xTaskCreatePinnedToCore( 
    taskVoltmetre, 
    "Voltmetre",   
    8192,          
    NULL,          
    4,             
    NULL,          
    1);         

  xTaskCreatePinnedToCore( 
    taskNoLoop, 
    "NoLoop",   
    8192,          
    NULL,          
    2,             
    NULL,          
    1);         

  xTaskCreatePinnedToCore( 
      taskSquaredSignal, 
      "SquaredSignal",   
      8192,              
      &signal1,            
      4,                 
      NULL,              
      1);                
  
  xTaskCreatePinnedToCore( 
      taskSquaredSignal, 
      "SquaredSignal",   
      8192,              
      &signal2,            
      4,                 
      NULL,              
      1);                
    
  // affichage gestion des taches
  serialPrintInfoTask();

  Serial.println("**** END SETUP ****");
  }
// LOOP *******************************************************************
void loop() {
  // Envoie "Hello" toutes les 2 secondes sur le port série
  Serial.println("LOOP");

  // affichage gestion des taches
  serialPrintInfoTask();

  delay(2000);
}
//************************************************************************** *

// Fonction qui envoie "Hello" toutes les secondes sur le port série
void taskHelloToSerial( void * pvParameters ) {
  
  Serial.println("**** Démarrage de la tâche \"taskHelloToSerial\" ****");
  
  for( ;; ) // <- boucle infinie
    { 
    //Ajouter le code de votre tâche ici
    Serial.println("Hello");

    // affichage gestion des taches
    serialPrintInfoTask();

    delay(1000);
    }

 }


void taskVoltmetre( void * pvParameters ) {
  
    //set the resolution to 12 bits (0-4095)
  analogReadResolution(12);

  Serial.println("**** Démarrage de la tâche \"taskVoltmetre\" ****");
  // configuration de l'affichage LCD
  M5.Lcd.setTextSize(4); // taille de police
  M5.Lcd.setTextColor(TFT_YELLOW, TFT_BLACK); // texte jaune sur fond noir
  
  for( ;; ) // <- boucle infinie
  { 
    // lecture de l'entrée analogique sur la GPIO 36
    int valeur_adc = analogRead(36);
    
    // conversion en tension avec 12 bits pour l'ESP32
    float tension = (float)valeur_adc * 3.3 / 4095.0;
    
    // affichage sur l'écran LCD
    M5.Lcd.setCursor(60, 100);
    M5.Lcd.printf("%.2f V", tension); // afficher 2 chiffres après la virgule
    
    // affichage gestion des taches
    serialPrintInfoTask();
    // attente de 100ms entre chaque mesure
    delay(100);
  }

}

void serialPrintInfoTask() {
  Serial.printf("%f : Task %s, core : %d, priority : %u, tick rate : %u Hz, configUSE_PREEMPTION = %d\r\n",
    float(xTaskGetTickCount()) /float(xPortGetTickRateHz()),
    pcTaskGetName(nullptr), 
    xPortGetCoreID(), 
    uxTaskPriorityGet(nullptr), 
    xPortGetTickRateHz(), 
    configUSE_PREEMPTION );
   }
  
void taskNoLoop( void*pvParameters ) {
  // Cette tâche ne comporte pas de boucle infinie
  serialPrintInfoTask();
  vTaskDelete(NULL); // permet d'arreter une tâche proprement auprès de FreeRTOS.
}

// Fonction qui génère un signal carré de 10Hz à 25% d'état haut sur la GPIO 13
void taskSquaredSignal( void * pvParameters ) {

  Serial.println("**** Démarrage de la tâche \"taskSquaredSignal\" ****");
  
  T_SQUARED_SIGNAL copiesignal = *(T_SQUARED_SIGNAL*)pvParameters;

  uint8_t periode = 1000 / copiesignal.frequence;
  uint8_t th = periode * copiesignal.rapport_cyclique / 100;
  uint8_t tl = periode - th;

  pinMode(copiesignal.gpio, OUTPUT); // configuration de la broche 13 en sortie
  
  for( ;; ) // <- boucle infinie
  { 
    digitalWrite(copiesignal.gpio, HIGH);
    delay(th);
    
    digitalWrite(copiesignal.gpio, LOW);
    delay(tl);
    
    serialPrintInfoTask();
  }
}
*/

/*
* Delay en ms (approximatif) utilisant une boucle (consomme 100% du coeur)
*/
/*void dumb_delay(uint32_t count)
{
  volatile uint32_t cpt, i;
  for (i = 0; i < count; i++) {
    for (cpt = 0; cpt < 13400; cpt++) {
    }
  }
}*/

/* Fonction qui génère un signal carré de 10Hz à 25% d'état haut sur la GPIO 13 */
/*void taskSquaredSignal( void * pvParameters ) {
  Serial.println("**** Démarrage de la tâche \"taskSquaredSignal\" ****");
  
  pinMode(GPIO_NUM_13, OUTPUT);
  
  for( ;; ) 
  { 
    digitalWrite(GPIO_NUM_13, HIGH);
    dumb_delay(25); // remplacement de delay() par dumb_delay()
    
    digitalWrite(GPIO_NUM_13, LOW);
    dumb_delay(75);
  }
}
*/

/* 5 Mise en oeuvre des LED RGB
5.2 Test

Fonctionnement du programme de chenillard RGB

On fait d'abord une initalisation en allumant toutes les led en blanc puis une pause
Ensuite le programme boucle sur les 10 led en les alumant les une après les autres et en les éteingant dans une première boucle for.
Il fait un tour de chenillard sur une couleur puis sort de la boucle et change de fait glisser les couleur sur la suivante.
Il recommence ensuite la boucle for des 10 led.


#include <M5Unified.h>
#include "FastLED.h"
// Constantes et variables pour les LEDs (10 LEDs RGB)
#define LEDS_PIN 25 // LEDs RGB Sur la GPIO 25
#define LEDS_NUM 10 // Nombre de LEDs RGB
#define VITESSE 50 // Vitesse de défilement
#define INTENSITE 150 // Intensité des LEDs
// SETUP
void setup() { 
  M5.begin(); //Init M5Core2 
  } // ! SETUP
// LOOP 
void loop() { 
  CRGB ledsBuff[LEDS_NUM]; // Tableau contenant la couleur des "LEDS_NUM" LEDs
  uint8_t intensite, vitesse;
  uint8_t r, v, b; // Les 3 couleurs Rouge, Vert, Bleu
  r = 1; // Un seule couleur sera active à la fois 
  v = 0; // @see : lignes à la fin du while(1)
  b = 0; 
  FastLED.addLeds<SK6812, LEDS_PIN>(ledsBuff, LEDS_NUM);
  
  // Extinction de toutes les LEDs 
  for (uint8_t i=0; i<LEDS_NUM; i++) ledsBuff[i].setRGB(0, 0, 0);
  FastLED.show();
  // Test LED au démmarage :
  // Allume les 10 LED en blanc (dégradé d'intensité progressif)
  for (uint8_t i=0; i<LEDS_NUM; i++) { ledsBuff[i].setRGB(5*i, 5*i, 5*i);
    FastLED.show();
    delay(200);
  } 
  delay(5000); 
  intensite = INTENSITE; 
  vitesse = VITESSE; 
  while(1) {
    // Allume les LED une par une successivement en Rouge, puis Vert, puis Bleu
    for (uint8_t i = 0 ; i < LEDS_NUM ; i++) {
      uint8_t prec = (i > 0) ? ( i - 1 ) : ( LEDS_NUM - 1 ); // Détermine l'indice de la LED précédement allume
      // Eteint la LED précédente (prec) et allume la LED courrante (i)
      ledsBuff[prec].setRGB(0, 0, 0); // /!\ l'ordre des couleurs est Vert, Rouge, Bleu ! et non pas Rouge, Vert, Bleu
      ledsBuff[i].setRGB(intensite * v, intensite * r, intensite * b);
      FastLED.show();
      delay(vitesse);
    } // ! For
    uint8_t temp = b; // Change la couleur active : Rouge => Vert => Bleu => Rouge => ...
    b = v;
    v = r;
    r = temp;
  } // ! While
} // ! LOOP
*/

/*5.3 Modification du code

#include <M5Unified.h>
#include "FastLED.h"
#include "affichage.h"

#define LEDS_PIN 25
#define LEDS_NUM 10
#define VITESSE 50
#define INTENSITE 150

void setup() { 
  M5.begin();
  // On configure la broche 13 en sortie pour l'oscilloscope
  pinMode(GPIO_NUM_13, OUTPUT); 
}

void loop() { 
  CRGB ledsBuff[LEDS_NUM]; 
  
  // Variables Locales (Pas de globales !)
  uint8_t intensite = INTENSITE;
  uint8_t vitesse = VITESSE;
  uint8_t etat = 0; // 0 = Aucun, 1 = Délai, 2 = Intensité
  
  uint8_t r = 1, v = 0, b = 0; 
  uint8_t currentLed = 0; // Remplace le 'i' de ton ancienne boucle for
  
  bool gpioState = false;
  unsigned long lastLedUpdate = 0; // Pour remplacer le delay()

  FastLED.addLeds<SK6812, LEDS_PIN>(ledsBuff, LEDS_NUM);
  
  // Extinction au démarrage
  for (uint8_t i=0; i<LEDS_NUM; i++) ledsBuff[i].setRGB(0, 0, 0);
  FastLED.show();

  // Affichage initial du menu
  displayScreen(vitesse, intensite, etat);
  displayIcons();

  while(1) {
    // --- 1. SIGNAL POUR L'OSCILLOSCOPE ---
    gpioState = !gpioState;
    digitalWrite(GPIO_NUM_13, gpioState);
    
    // --- 2. LECTURE DES BOUTONS ---
    M5.update(); 
    
    // --- 3. GESTION DE L'INTERFACE ---
    processUI(etat, vitesse, intensite);

    // --- 4. GESTION DE L'ANIMATION LED (NON-BLOQUANTE) ---
    // Si la différence de temps écoulé est supérieure à la "vitesse" demandée...
    if (millis() - lastLedUpdate >= vitesse) {
      lastLedUpdate = millis(); // On reset le chronomètre

      uint8_t prec = (currentLed > 0) ? ( currentLed - 1 ) : ( LEDS_NUM - 1 );
      
      ledsBuff[prec].setRGB(0, 0, 0); 
      ledsBuff[currentLed].setRGB(intensite * v, intensite * r, intensite * b);
      FastLED.show();
      
      currentLed++; // On passe à la LED suivante
      
      // Fin du ruban : on repart à 0 et on change de couleur
      if (currentLed >= LEDS_NUM) {
         currentLed = 0;
         uint8_t temp = b; 
         b = v;
         v = r;
         r = temp;
      }
    } // Fin gestion LED
    
  } // ! While
} // ! LOOP

*/


/* 4 Mise en oeuvre des GPIO
//Test avec LEDC
  
// PWM signifie Pulse Width Modulation (Modulation de Largeur d'Impulsion ou MLI)
// On peut piloter des servomoteurs, des moteurs avec un signal PWM.
// La charge CPU est de 0% car la loop est vide.
#include <M5Unified.h>

const int pinPWM = GPIO_NUM_13;
const int canalLEDC = 0; // On utilise le canal 0 de l'ESP32

// parametre signal exemple 1 (5 Hz, 25% DC, 12 bits)
//const int frequence = 5; 
//const int resolution = 12; 
//const int valeurPWM = 1024; // 25% de 4096 (2^12)

// parametre signal 2 (objectif : 200 kHz, 20% DC, 8 bits)
const int frequence = 200000; 
const int resolution = 8; 
const int valeurPWM = 51; // 20% de 256 (2^8)

void setup() {
  M5.begin();
  // Configuration du timer matériel
  ledcSetup(canalLEDC, frequence, resolution);
  // Assignation de la broche GPIO 13 au canal configuré
  ledcAttachPin(pinPWM, canalLEDC);
  // Lancement du signal avec le rapport cyclique de 25 %
  ledcWrite(canalLEDC, valeurPWM);
}
void loop() {
  M5.update();
}
*/
/* 

//Test avec digitalWrite et delay qui bloque la CPU
#include <M5Unified.h>

//SETUP
void setup(){

  M5.begin();
  pinMode(GPIO_NUM_13, OUTPUT);
  uint32_t ledcSetup(uint8_t channel, uint32_t freq, uint8_t resolution_bits);

}

//LOOP
void loop(){

digitalWrite(GPIO_NUM_13, HIGH);
delay(50);
digitalWrite(GPIO_NUM_13, LOW);
delay(150);

}*/

 
/*
// 3. Utilisation des boutons 
//   3.3 modification chronomètre changement couleur de fond
#include <M5Unified.h>
#include "Chronometre.h"

#define BAUD_RATE 115200

#define INTENSITE_VIBREUR 255
#define DELAY_SHORT_VIBRATION  80
#define DELAY_LONG_VIBRATION  240

#define CHRONO_FONT_SIZE  5
#define TAILLE_COULEUR 5

uint16_t Tab_couleur[TAILLE_COULEUR]{
  TFT_YELLOW,
  TFT_RED,
  TFT_BLUE,
  TFT_GREEN,
  TFT_WHITE,
};

void CouleurInit(uint8_t valeur_cpt_couleur, uint16_t couleurFond);

const char AppTitle[] = "Chronometre";

// Les 3 états du chronomètre
typedef enum {STOP, START, PAUSE} EtatChrono_t;

// SETUP ******************************************************************

void setup(void)
{
  #ifdef DEBUG
    auto cfg = M5.config();  // Assign a structure for initializing M5Stack
    cfg.serial_baudrate = BAUD_RATE;
    M5.begin(cfg);    // Init M5Core 2 avec serial port pour debug
    M5.Log.setLogLevel(m5::log_target_t::log_target_serial, ESP_LOG_INFO);  
  #else
    M5.begin();        // Init M5Core 2
  #endif

  #ifdef DEBUG  
    M5_LOGI("*** Fin setup ***");
  #endif
}

void loop() {
  M5Canvas canvasChrono(&M5.Display);      
  EtatChrono_t etatCourant = STOP;  
  unsigned long startTime;
  unsigned long valChrono = 0;    
  unsigned long lastDisplay = 0;
  uint8_t cpt_tab_couleur = 0;
  bool flagg_dixieme_seconde = false;

  uint16_t couleurFond = TFT_BLACK;

  M5.Lcd.setTextSize(CHRONO_FONT_SIZE);     
  canvasChrono.createSprite(M5.Lcd.width(), M5.Lcd.fontHeight());
  canvasChrono.setTextColor(Tab_couleur[cpt_tab_couleur]);  
  canvasChrono.setTextSize(CHRONO_FONT_SIZE);    
   
  // On force un nettoyage de l'écran avec le fond initial
  M5.Lcd.clear(couleurFond);
  // On ajoute le fond en paramètre
  CouleurInit(cpt_tab_couleur, couleurFond);

  while(1) {
    if(millis() > lastDisplay + 100) {  
      lastDisplay = millis();
      displayChrono(&canvasChrono, milisToTime(valChrono, flagg_dixieme_seconde).c_str(), couleurFond);
    }
    
    M5.update();  // Pour lecture des boutons

    // APPUI LONG BOUTON B (Quel que soit l'état)
    if(M5.BtnB.wasHold()){
      // Bascule du fond
      if (couleurFond == TFT_BLACK) {
          couleurFond = TFT_WHITE;
      } else {
          couleurFond = TFT_BLACK;
      }
      
      // On efface physiquement l'écran avec la nouvelle couleur
      M5.Lcd.clear(couleurFond);
      
      // Gestion de l'exception "texte blanc sur fond blanc"
      uint16_t couleurTexte = Tab_couleur[cpt_tab_couleur];
      if (couleurFond == TFT_WHITE && couleurTexte == TFT_WHITE) {
          couleurTexte = TFT_BLACK;
      }
      canvasChrono.setTextColor(couleurTexte);
      
      // Rafraîchissement forcé des textes et du chrono
      CouleurInit(cpt_tab_couleur, couleurFond);
      displayChrono(&canvasChrono, milisToTime(valChrono, flagg_dixieme_seconde).c_str(), couleurFond);
    }

    // Code exécuté selon l'état courant
    switch(etatCourant) {
      case STOP : 
        if(M5.BtnA.wasClicked()) { 
          startTime = millis();
          shortVibration(INTENSITE_VIBREUR, DELAY_SHORT_VIBRATION);
          etatCourant = START;
        }
        
        // APPUI COURT BOUTON B (Seulement en STOP)
        if(M5.BtnB.wasClicked()){
          cpt_tab_couleur = (cpt_tab_couleur + 1) % 5;
          
          // Vérification de la règle "texte blanc sur fond blanc"
          uint16_t couleurTexte = Tab_couleur[cpt_tab_couleur];
          if (couleurFond == TFT_WHITE && couleurTexte == TFT_WHITE) {
              couleurTexte = TFT_BLACK;
          }
          
          canvasChrono.setTextColor(couleurTexte);
          CouleurInit(cpt_tab_couleur, couleurFond);
          displayChrono(&canvasChrono, milisToTime(valChrono, flagg_dixieme_seconde).c_str(), couleurFond);
        }
        
        if(M5.BtnC.wasClicked()){
          displayChrono(&canvasChrono, milisToTime(valChrono, flagg_dixieme_seconde).c_str(), couleurFond);
          flagg_dixieme_seconde =! flagg_dixieme_seconde;
        }
        break;

      case START :
        valChrono = millis() - startTime;

        if(M5.BtnA.wasClicked()) { 
          etatCourant = PAUSE;
          shortVibration(INTENSITE_VIBREUR, DELAY_SHORT_VIBRATION);
          startTime = millis() - startTime;
        }
        break;

      case PAUSE : 
        if(M5.BtnA.wasClicked()) { 
          startTime = millis() - startTime;
          shortVibration(INTENSITE_VIBREUR, DELAY_SHORT_VIBRATION);
          etatCourant = START;
        }
        if(M5.BtnA.wasHold()) { 
          etatCourant = STOP;
          valChrono = 0;  // Remise à zéro du chrono
          shortVibration(INTENSITE_VIBREUR, DELAY_LONG_VIBRATION);
          displayChrono(&canvasChrono, milisToTime(valChrono, flagg_dixieme_seconde).c_str(), couleurFond);
        }              
        break;

    } // !switch
  } // !while
} // !loop

void CouleurInit(uint8_t valeur_cpt_couleur, uint16_t couleurFond) {
    uint16_t couleurTexte = Tab_couleur[valeur_cpt_couleur];
    // Règle d'exception : si fond blanc et texte blanc, le texte devient noir
    if (couleurFond == TFT_WHITE && couleurTexte == TFT_WHITE) {
        couleurTexte = TFT_BLACK;
    }

    // Affichage "Chronometre" en haut de l'écran
    M5.Lcd.setTextSize(2);
    M5.Lcd.setTextColor(couleurTexte, couleurFond); 
    M5.Lcd.setCursor((M5.Lcd.width() - M5.Lcd.textWidth(AppTitle)) / 2, 0); 
    M5.Lcd.print(AppTitle);

    // Affichage de la légende du bouton A (BtnA)
    M5.Lcd.setTextSize(1);
    M5.Lcd.setCursor(5, M5.Lcd.height() - M5.Lcd.fontHeight()); 
    M5.Lcd.setTextColor(couleurTexte, couleurFond);
    M5.Lcd.print("Start-Stop/Reset");
}
*/

/* // 6.2 Utilisation du moniteur série
#include <M5Unified.h>

void setup() {
  m5::M5Unified::config_t cfg = M5.config();
  cfg.serial_baudrate = 115200;
  
  M5.begin(cfg);  //init M5 core2

  M5.Lcd.setTextSize(2);
  M5.Lcd.setTextColor(TFT_YELLOW);
  M5.Lcd.setCursor(80,0);

  M5.Lcd.println("Hello World !");

  Serial.println("Hello World !");
}

void loop() {
  Serial.printf("%06lu : Loop !\n", millis());
  delay(2000);
}
*/

/* 3.1 Utilisation d’un exemple de la bibliothèque

Analyse du fonctionnement
Lors d'un appui court sur le BtnA, une barre de couleur verte apparait et passe au rouge sur chaque nouvel appui court.
Lors d'un appui long sur le BtnA, la barre change de couleur deux fois et un dernière fois lors du relachement du bouton.

#include <M5Unified.h>

void setup(void)
{
  M5.begin();

  /// For models with EPD : refresh control
  M5.Display.setEpdMode(epd_mode_t::epd_fastest); // fastest but very-low quality.

  if (M5.Display.width() < M5.Display.height())
  { /// Landscape mode.
    M5.Display.setRotation(M5.Display.getRotation() ^ 1);
  }
  Serial.begin(115200);
  M5.Log.setLogLevel(m5::log_target_t::log_target_serial, ESP_LOG_INFO);
}

void loop(void)
{
  M5.delay(1);

  M5.update();
//------------------- Button test

/// List of available buttons:
  M5Stack BASIC/GRAY/GO/FIRE:  BtnA,BtnB,BtnC
  M5Stack Core2:               BtnA,BtnB,BtnC,BtnPWR
  M5Stick C/CPlus:             BtnA,BtnB,     BtnPWR
  M5Stick CoreInk:             BtnA,BtnB,BtnC,BtnPWR,BtnEXT
  M5Paper:                     BtnA,BtnB,BtnC
  M5Station:                   BtnA,BtnB,BtnC,BtnPWR
  M5Tough:                                    BtnPWR
  M5Atom M5AtomU:              BtnA
  M5Stamp Pico/C3/C3U:         BtnA


  static constexpr const int colors[] = { TFT_WHITE, TFT_CYAN, TFT_RED, TFT_YELLOW, TFT_BLUE, TFT_GREEN };
  static constexpr const char* const names[] = { "none", "wasHold", "wasClicked", "wasPressed", "wasReleased", "wasDeciedCount" };

  int w = M5.Display.width() / 5;
  int h = M5.Display.height();
  M5.Display.startWrite();

  /// BtnPWR: "wasClicked"/"wasHold"  can be use.
  /// BtnPWR of CoreInk: "isPressed"/"wasPressed"/"isReleased"/"wasReleased"/"wasClicked"/"wasHold"/"isHolding"  can be use.
  int state = M5.BtnPWR.wasHold() ? 1
            : M5.BtnPWR.wasClicked() ? 2
            : M5.BtnPWR.wasPressed() ? 3
            : M5.BtnPWR.wasReleased() ? 4
            : M5.BtnPWR.wasDecideClickCount() ? 5
            : 0;

  if (state)
  {
    M5_LOGI("BtnPWR:%s  count:%d", names[state], M5.BtnPWR.getClickCount());
    M5.Display.fillRect(w*0, 0, w-1, h, colors[state]);
  }

  /// BtnA,BtnB,BtnC,BtnEXT: "isPressed"/"wasPressed"/"isReleased"/"wasReleased"/"wasClicked"/"wasHold"/"isHolding"  can be use.
  state = M5.BtnA.wasHold() ? 1
        : M5.BtnA.wasClicked() ? 2
        : M5.BtnA.wasPressed() ? 3
        : M5.BtnA.wasReleased() ? 4
        : M5.BtnA.wasDecideClickCount() ? 5
        : 0;
  if (state)
  {
    M5_LOGI("BtnA:%s  count:%d", names[state], M5.BtnA.getClickCount());
    M5.Display.fillRect(w*1, 0, w-1, h, colors[state]);
  }

  state = M5.BtnB.wasHold() ? 1
        : M5.BtnB.wasClicked() ? 2
        : M5.BtnB.wasPressed() ? 3
        : M5.BtnB.wasReleased() ? 4
        : M5.BtnB.wasDecideClickCount() ? 5
        : 0;
  if (state)
  {
    M5_LOGI("BtnB:%s  count:%d", names[state], M5.BtnB.getClickCount());
    M5.Display.fillRect(w*2, 0, w-1, h, colors[state]);
  }

  state = M5.BtnC.wasHold() ? 1
        : M5.BtnC.wasClicked() ? 2
        : M5.BtnC.wasPressed() ? 3
        : M5.BtnC.wasReleased() ? 4
        : M5.BtnC.wasDecideClickCount() ? 5
        : 0;
  if (state)
  {
    M5_LOGI("BtnC:%s  count:%d", names[state], M5.BtnC.getClickCount());
    M5.Display.fillRect(w*3, 0, w-1, h, colors[state]);
  }

  state = M5.BtnEXT.wasHold() ? 1
        : M5.BtnEXT.wasClicked() ? 2
        : M5.BtnEXT.wasPressed() ? 3
        : M5.BtnEXT.wasReleased() ? 4
        : M5.BtnEXT.wasDecideClickCount() ? 5
        : 0;
  if (state)
  {
    M5_LOGI("BtnEXT:%s  count:%d", names[state], M5.BtnEXT.getClickCount());
    M5.Display.fillRect(w*4, 0, w-1, h, colors[state]);
  }
  M5.Display.endWrite();
}
*/