#include <M5Unified.h>
#include <driver/dac.h>

/**
 * @brief Constantes matérielles et logicielles du système

 */
const uint32_t BAUDRATE_SERIE = 115200;
const uint16_t DIVISEUR_HORLOGE_TIMER = 80;    // 80 MHz / 80 = 1 tick par microseconde
const uint32_t PERIODE_ECHANTILLONNAGE_US = 25;// 40 kHz imposé par le cahier des charges du TP
const uint32_t TAILLE_PILE_TACHE = 4096;

const uint16_t FREQUENCE_MIN = 1;      
const uint16_t FREQUENCE_MAX = 1500;   
const uint8_t DUTY_MIN = 5;            
const uint8_t DUTY_MAX = 95;           

const float TENSION_MAX_DAC = 3.30f;   // Limite physique du DAC du M5Stack
const float PAS_TENSION_V = 0.10f;     
const float PERIODE_TIMER_S = 25.0f / 1000000.0f; 
const float VALEUR_MAX_DAC_8BITS = 255.0f;
const float PI_MULT_2 = 2.0f * PI;

/**
 * @brief Enumérations des états et formes d'onde
 */
enum FormeSignal { SINUS, CARRE, TRIANGLE, DENT_SCIE };
enum MenuState { MENU_FORME, MENU_FREQUENCE, MENU_AMPLITUDE, MENU_OFFSET, MENU_DUTY };

/**
 * @brief Structure des paramètres du signal transmis 
 */
struct ParametresSignal {
    FormeSignal forme;
    uint16_t frequence;
    float amplitude; 
    float offset;    
    uint8_t duty;    
};

/** 
 * @brief Variables globales 
 * Utilisées pour l'Interruption Timer (ISR) et la synchronisation des tâches.
 */
QueueHandle_t queue_parametres;  /**< @brief Mailbox pour transmettre les paramètres à la taskGBF */
QueueHandle_t queue_serie;       /**< @brief File pour stocker les caractères reçus du port série */
SemaphoreHandle_t semaphore_gbf; /**< @brief Sémaphore binaire libéré par le Timer matériel */
hw_timer_t *timer_gbf = NULL;    /**< @brief Pointeur vers le Timer matériel de l'ESP32 */

//  Déclaration des fonctions
void taskIHM(void *pvParameters);
void taskSerie(void *pvParameters);
void taskGBF(void *pvParameters);
void serial_callback(); 
void IRAM_ATTR on_timer_gbf();

/**
 * @brief Routine d'interruption (ISR) du Timer matériel.
 * Déclenchée à 40 kHz. Ne fait que libérer le sémaphore pour respecter l'architecture FreeRTOS.
 * Le calcul est déporté dans la tâche taskGBF.
 */
void IRAM_ATTR on_timer_gbf() {
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    xSemaphoreGiveFromISR(semaphore_gbf, &xHigherPriorityTaskWoken);
    if (xHigherPriorityTaskWoken) {
        portYIELD_FROM_ISR();
    }
}

/**
 * @brief Callback appelé automatiquement lors d'une réception sur le port série.
 */
void serial_callback() {
    char caractere;
    while(Serial.available() > 0) {
        caractere = Serial.read();
        xQueueSendFromISR(queue_serie, &caractere, NULL); 
    }
}

/**
 * @brief Configuration matérielle et déploiement des tâches FreeRTOS.
 */
void setup() {
    M5.begin();
    Serial.begin(BAUDRATE_SERIE);
    Serial.onReceive(serial_callback); 

    // Mode Mailbox pour les paramètres (taille = 1)
    queue_parametres = xQueueCreate(1, sizeof(ParametresSignal));
    queue_serie = xQueueCreate(20, sizeof(char));
    semaphore_gbf = xSemaphoreCreateBinary();

    ParametresSignal parametres_defaut = {SINUS, 1000, 1.00f, 1.65f, 50}; 
    xQueueOverwrite(queue_parametres, &parametres_defaut);

    timer_gbf = timerBegin(0, DIVISEUR_HORLOGE_TIMER, true); 
    timerAttachInterrupt(timer_gbf, &on_timer_gbf, true);
    timerAlarmWrite(timer_gbf, PERIODE_ECHANTILLONNAGE_US, true); 
    timerAlarmEnable(timer_gbf);

    // Création des 3 tâches 
    xTaskCreatePinnedToCore(taskGBF, "TaskGBF", TAILLE_PILE_TACHE, NULL, 3, NULL, 0); 
    xTaskCreatePinnedToCore(taskIHM, "TaskIHM", TAILLE_PILE_TACHE, NULL, 2, NULL, 1); 
    xTaskCreatePinnedToCore(taskSerie, "TaskSerie", TAILLE_PILE_TACHE, NULL, 2, NULL, 1); 
}

/**
 * @brief Boucle principale désactivée.
 */
void loop() { 
    vTaskDelete(NULL); 
}

/**
 * @brief Tâche de traitement des commandes reçues via USB/Série.
 * @param pvParameters Paramètres de la tâche 
 */
void taskSerie(void *pvParameters) {
    char caractere_recu;
    String commande = "";
    ParametresSignal param_temp;

    for(;;) {
        if(xQueueReceive(queue_serie, &caractere_recu, portMAX_DELAY)) {
            if (caractere_recu != '\n' && caractere_recu != '\r') commande += caractere_recu;
            else if (commande.length() > 0) { 
                char type_cmd = commande.charAt(0);
                float val_f = commande.substring(1).toFloat();
                int val_i = commande.substring(1).toInt();
                bool commande_valide = false; // "valide" renommé pour être plus clair

                xQueuePeek(queue_parametres, &param_temp, portMAX_DELAY);
                
                // Vérification et sécurité anti-saturation pour chaque paramètre
                switch(type_cmd) {
                    case 'F': 
                        if (val_i >= FREQUENCE_MIN && val_i <= FREQUENCE_MAX) { param_temp.frequence = val_i; commande_valide = true; } 
                        break;
                    case 'S': 
                        if (val_i >= 0 && val_i <= 3) { param_temp.forme = (FormeSignal)val_i; commande_valide = true; } 
                        break;
                    case 'A': 
                        if (val_f >= 0.0f && (param_temp.offset + val_f <= TENSION_MAX_DAC) && (param_temp.offset - val_f >= 0.0f)) { 
                            param_temp.amplitude = val_f; commande_valide = true; 
                        } 
                        break;
                    case 'O': 
                        if ((val_f + param_temp.amplitude <= TENSION_MAX_DAC) && (val_f - param_temp.amplitude >= 0.0f)) { 
                            param_temp.offset = val_f; commande_valide = true; 
                        } 
                        break;
                    case 'D': 
                        if (val_i >= DUTY_MIN && val_i <= DUTY_MAX) { param_temp.duty = val_i; commande_valide = true; } 
                        break;
                }
                
                if (!commande_valide) Serial.println("Error: Valeur invalide ou entrainant une saturation !");
                else { 
                    Serial.println("OK"); 
                    xQueueOverwrite(queue_parametres, &param_temp); 
                }
                commande = "";
            }
        }
    }
}

/**
 * @brief Tâche gérant l'écran LCD et l'IHM tactile.
 * @param pvParameters Paramètres de la tâche 
 */
void taskIHM(void *pvParameters) {
    const uint32_t COULEUR_FOND = TFT_WHITE;
    const uint32_t COULEUR_TEXTE = TFT_BLACK;
    const uint32_t COULEUR_EN_TETE = TFT_NAVY;
    const uint32_t COULEUR_OUT = TFT_DARKGREEN;
    const uint32_t COULEUR_SELECTION = TFT_BLUE;
    const uint32_t COULEUR_COURBE = TFT_RED;

    MenuState etat_courant = MENU_FORME;
    ParametresSignal param_locaux; 
    bool force_affichage = true;
    
    // Initialisation de l'affichage 
    M5.Lcd.fillScreen(COULEUR_FOND);
    M5.Lcd.setTextSize(2);
    
    M5.Lcd.fillRect(0, 0, 320, 22, COULEUR_EN_TETE);
    M5.Lcd.setTextColor(TFT_WHITE, COULEUR_EN_TETE);
    M5.Lcd.drawString("GBF  M5 Core2", 5, 3);
    
    M5.Lcd.fillRect(210, 0, 110, 22, COULEUR_OUT);
    M5.Lcd.setTextColor(TFT_WHITE, COULEUR_OUT);
    M5.Lcd.drawString("OUT ON", 225, 3);
    
    M5.Lcd.fillRect(10, 218, 85, 22, COULEUR_EN_TETE); 
    M5.Lcd.fillRect(118, 218, 85, 22, COULEUR_EN_TETE); 
    M5.Lcd.fillRect(225, 218, 85, 22, COULEUR_EN_TETE); 
    M5.Lcd.setTextColor(TFT_WHITE, COULEUR_EN_TETE);
    M5.Lcd.drawString("PARAM", 22, 221);
    M5.Lcd.drawString("  -  ", 130, 221);
    M5.Lcd.drawString("  +  ", 238, 221);
    
    M5.Lcd.drawRect(10, 26, 300, 56, COULEUR_TEXTE);

    for(;;) {
        M5.update(); 
        xQueuePeek(queue_parametres, &param_locaux, portMAX_DELAY);
        bool touche_appuyee = false;

        // Gestion de la machine d'état du menu (Bouton A)
        if (M5.BtnA.wasReleased()) { 
            etat_courant = (MenuState)((etat_courant + 1) % 5); 
            touche_appuyee = true; 
        }

        // Gestion de la modification des valeurs (Boutons B et C)
        switch(etat_courant) {
            case MENU_FORME:
                if (M5.BtnC.wasReleased()) { param_locaux.forme = (FormeSignal)((param_locaux.forme + 1) % 4); touche_appuyee = true; }
                else if (M5.BtnB.wasReleased()) { param_locaux.forme = (FormeSignal)((param_locaux.forme + 3) % 4); touche_appuyee = true; }
                break;
                
            case MENU_FREQUENCE:
                if (M5.BtnC.wasReleased() && param_locaux.frequence <= (FREQUENCE_MAX - 10)) { param_locaux.frequence += 10; touche_appuyee = true; }
                else if (M5.BtnB.wasReleased() && param_locaux.frequence >= (FREQUENCE_MIN + 10)) { param_locaux.frequence -= 10; touche_appuyee = true; }
                break;
                
            case MENU_AMPLITUDE:
                if (M5.BtnC.wasReleased() && (param_locaux.offset + param_locaux.amplitude + PAS_TENSION_V <= TENSION_MAX_DAC + 0.01f) && (param_locaux.offset - (param_locaux.amplitude + PAS_TENSION_V) >= -0.01f)) { 
                    param_locaux.amplitude += PAS_TENSION_V; touche_appuyee = true; 
                }
                else if (M5.BtnB.wasReleased() && param_locaux.amplitude >= PAS_TENSION_V) { 
                    param_locaux.amplitude -= PAS_TENSION_V; touche_appuyee = true; 
                }
                break;
                
            case MENU_OFFSET:
                if (M5.BtnC.wasReleased() && (param_locaux.offset + PAS_TENSION_V + param_locaux.amplitude <= TENSION_MAX_DAC + 0.01f)) { 
                    param_locaux.offset += PAS_TENSION_V; touche_appuyee = true; 
                }
                else if (M5.BtnB.wasReleased() && (param_locaux.offset - PAS_TENSION_V - param_locaux.amplitude >= -0.01f)) { 
                    param_locaux.offset -= PAS_TENSION_V; touche_appuyee = true; 
                }
                break;
                
            case MENU_DUTY:
                if (M5.BtnC.wasReleased() && param_locaux.duty <= DUTY_MAX - 5) { param_locaux.duty += 5; touche_appuyee = true; }
                else if (M5.BtnB.wasReleased() && param_locaux.duty >= DUTY_MIN + 5) { param_locaux.duty -= 5; touche_appuyee = true; }
                break;
        }

        // Si modification, on arrondit pour éviter les erreurs d'affichage liées aux floats
        if (touche_appuyee) {
            param_locaux.amplitude = round(param_locaux.amplitude * 10.0f) / 10.0f;
            param_locaux.offset = round(param_locaux.offset * 10.0f) / 10.0f;
            xQueueOverwrite(queue_parametres, &param_locaux);
        }

        // Rafraichissement de l'ecran 
        if (touche_appuyee || force_affichage) {
            
            // 1. Dessin de la courbe stylisée
            M5.Lcd.fillRect(11, 27, 298, 54, COULEUR_FOND); 
            if (param_locaux.forme == SINUS) {
                for(int i = 0; i < 298; i++) {
                    int pos_y = 54 - 23 * sinf(i * 0.05f);
                    M5.Lcd.drawPixel(11 + i, pos_y, COULEUR_COURBE); 
                    M5.Lcd.drawPixel(11 + i, pos_y + 1, COULEUR_COURBE);
                }
            } else if (param_locaux.forme == CARRE) {
                M5.Lcd.drawLine(11, 32, 160, 32, COULEUR_COURBE); M5.Lcd.drawLine(160, 32, 160, 76, COULEUR_COURBE); M5.Lcd.drawLine(160, 76, 309, 76, COULEUR_COURBE);
            } else if (param_locaux.forme == TRIANGLE) {
                M5.Lcd.drawLine(11, 76, 160, 32, COULEUR_COURBE); M5.Lcd.drawLine(160, 32, 309, 76, COULEUR_COURBE);
            } else { 
                M5.Lcd.drawLine(11, 76, 160, 32, COULEUR_COURBE); M5.Lcd.drawLine(160, 32, 160, 76, COULEUR_COURBE); M5.Lcd.drawLine(160, 76, 309, 32, COULEUR_COURBE);
            }

            // 2. Affichage des lignes du menu
            M5.Lcd.setTextSize(2);
            int pos_y_menu = 88; 
            String nom_forme = (param_locaux.forme == SINUS) ? "Sinus    " : (param_locaux.forme == CARRE) ? "Carre    " : (param_locaux.forme == TRIANGLE) ? "Triangle " : "Dent Scie";

            for (int i = 0; i < 5; i++) {
                bool est_selectionne = (etat_courant == i);
                uint32_t couleur_fond_ligne = est_selectionne ? COULEUR_SELECTION : COULEUR_FOND;
                uint32_t couleur_texte_ligne = est_selectionne ? TFT_WHITE : COULEUR_TEXTE;
                
                M5.Lcd.fillRect(0, pos_y_menu + (i * 21), 320, 21, couleur_fond_ligne);
                M5.Lcd.setTextColor(couleur_texte_ligne, couleur_fond_ligne);
                M5.Lcd.setCursor(5, pos_y_menu + (i * 21) + 3);
                
                char curseur = est_selectionne ? '>' : ' ';
                switch(i) {
                    case MENU_FORME:     M5.Lcd.printf("%cForme  : %s", curseur, nom_forme.c_str()); break;
                    case MENU_FREQUENCE: M5.Lcd.printf("%cFreq   : %d Hz", curseur, param_locaux.frequence); break;
                    case MENU_AMPLITUDE: M5.Lcd.printf("%cAmp    : %.2f V", curseur, param_locaux.amplitude); break;
                    case MENU_OFFSET:    M5.Lcd.printf("%cOffset : %.2f V", curseur, param_locaux.offset); break;
                    case MENU_DUTY:      M5.Lcd.printf("%cDuty   : %d %%", curseur, param_locaux.duty); break;
                }
            }

            // 3. Affichage technique (Vmin, Vmax)
            float v_max = param_locaux.offset + param_locaux.amplitude;
            float v_min = param_locaux.offset - param_locaux.amplitude;
            
            M5.Lcd.setTextSize(1); 
            M5.Lcd.fillRect(0, 196, 320, 10, COULEUR_FOND); 
            M5.Lcd.setTextColor(COULEUR_OUT, COULEUR_FOND);
            M5.Lcd.setCursor(8, 197);
            M5.Lcd.printf("Vmin: %.2fV   Vmax: %.2fV   Vpp: %.2fV", v_min, v_max, (v_max - v_min));
            
            force_affichage = false;
        }
        
        vTaskDelay(pdMS_TO_TICKS(20)); // Évite de surcharger le processeur
    }
}

/**
 * @brief Tâche générant le signal mathématique sur le DAC.
 * La boucle est bloquée sur la prise du sémaphore libéré par le Timer matériel.
 * @param pvParameters Paramètres de la tâche 
 */
void taskGBF(void *pvParameters) {
    ParametresSignal parametres;
    xQueuePeek(queue_parametres, &parametres, portMAX_DELAY); 
    
    // Variables locales pré-calculées pour accélérer le traitement 
    float increment_phase = parametres.frequence * PERIODE_TIMER_S;
    float amplitude_dac = (parametres.amplitude / TENSION_MAX_DAC) * VALEUR_MAX_DAC_8BITS;
    float offset_dac = (parametres.offset / TENSION_MAX_DAC) * VALEUR_MAX_DAC_8BITS;
    float seuil_duty = parametres.duty / 100.0f; 
    
    float accumulateur_phase = 0.0f;
    int compteur_optimisation = 0;

    dac_output_enable(DAC_CHANNEL_2); 

    for(;;) {
        // Attente du déclenchement du Timer (40 kHz)
        if (xSemaphoreTake(semaphore_gbf, portMAX_DELAY) == pdTRUE) {
            
            // Pour ne pas ralentir le calcul du signal, on ne lit la file que toutes les 100 itérations
            compteur_optimisation++;
            if (compteur_optimisation >= 100) {
                if (xQueuePeek(queue_parametres, &parametres, 0) == pdTRUE) {
                    increment_phase = parametres.frequence * PERIODE_TIMER_S;
                    amplitude_dac = (parametres.amplitude / TENSION_MAX_DAC) * VALEUR_MAX_DAC_8BITS;
                    offset_dac = (parametres.offset / TENSION_MAX_DAC) * VALEUR_MAX_DAC_8BITS;
                    seuil_duty = parametres.duty / 100.0f;
                }
                compteur_optimisation = 0;
            }

            accumulateur_phase += increment_phase;
            if (accumulateur_phase >= 1.0f) accumulateur_phase -= 1.0f;

            float valeur_signal = 0.0f;

            // Calcul du point courant selon la forme choisie
            switch (parametres.forme) {
                case SINUS:
                    valeur_signal = offset_dac + amplitude_dac * sinf(accumulateur_phase * PI_MULT_2);
                    break;
                case CARRE:
                    valeur_signal = offset_dac + ((accumulateur_phase < seuil_duty) ? amplitude_dac : -amplitude_dac);
                    break;
                case TRIANGLE:
                    if (accumulateur_phase < 0.5f) {
                        valeur_signal = offset_dac - amplitude_dac + (4.0f * amplitude_dac * accumulateur_phase);
                    } else {
                        valeur_signal = offset_dac + 3.0f * amplitude_dac - (4.0f * amplitude_dac * accumulateur_phase);
                    }
                    break;
                case DENT_SCIE:
                    valeur_signal = offset_dac - amplitude_dac + (2.0f * amplitude_dac * accumulateur_phase);
                    break;
            }

            // Écrêtage pour éviter de faire saturer le DAC matériel (8 bits = 0 à 255 max)
            int valeur_dac = (int)valeur_signal;
            if (valeur_dac > 255) valeur_dac = 255;
            else if (valeur_dac < 0) valeur_dac = 0;

            dac_output_voltage(DAC_CHANNEL_2, (uint8_t)valeur_dac);
        }
    }
}