#pragma once // Evite les inclusions multiples

#include <M5Unified.h>
#include "icons.h"

#define COULEUR_FOND        TFT_BLACK // Couleur du fond
#define COULEUR_TEXTE       TFT_YELLOW // Couleur du texte quand il n'est pas sélectionné (affiché sur COULEUR_FOND)
#define COULEUR_TEXT_SELECT TFT_BLACK  // Couleur du texte quand il est sélectionné (affiché sur COULEUR_SELECTION)
#define COULEUR_SELECTION   TFT_YELLOW // Couleur du fond de l'élément sélectionné
#define COULEUR_ICONS       TFT_WHITE  // Couleur des icones

#define VALEUR_MIN 10
#define INTENSITE_MAX 250
#define PAS_REGLAGE 10

void refreshValue(uint8_t value, uint8_t etat);
void displayScreen(uint8_t delai, uint8_t intensite, uint8_t etat);
void displayIcons();
void processUI(uint8_t &etat, uint8_t &delai, uint8_t &intensite);