# TP INFO5

## 9 Création des tâches

### 9.3 Obtenir des informations sur les tâches

La loop est effectuée sur le coeur 1 et de priorité 1.
On remarque que la fonction setup et la fonction loop sont liées à la même tâche. 
Elle est donc effectuée sur le coeur 1 avec une priorité 1 comme précisé pour la loop.

La capture suivante du moniteur série nous le montre :
![capture moniteur série](images/9.3_moniteur_serie.png)

La ligne qui suit le END SETUP correspond au message écrit dans la fonction setup.
Elle est bien décrites comme la tâche loopTask.

La tâche HelloToSerial est effectuée sur le coeur 0 et de priorité 4.
La tâche Voltmetre est effectuée sur le coeur 1 et de priorité 4.

### 9.4 Stopper une tâche

En ajoutant la tâche NoLoop, on constate que la tâche Loop et donc Setup sont bloquées à partir du moment où la tâche NoLoop est créée dans le Setup.
Ce constat découle de notre observation du moniteur série : le message de démarrage du Setup s'affiche puis l'ESP32 redémarre lors de la création de taskNoLoop.

![capture moniteur série 1](images/9.4_moniteur_serie_1.png)

Lorsque l'on ajoute la ligne : vTaskDelete(NULL); on arrête proprement la tâche NoLoop ce qui débloque l'ESP32 car il ne cherche plus à donner la main à une tâche qui n'existe plus.

![capture moniteur série 2](images/9.4_moniteur_serie_2.png)

### 9.5 Associer une tâche à un coeur

#### Utilisation Delay

Voici le relevé oscilloscope du signal carré généré avec la tâche SquaredSignal avec des delays :
![relevé oscilloscope 1, 10 Hz (100ms), rapport cyclique 25%](images/9.5_signal_carre_10Hz_25pourcent.png)

Lorsque la tâche vTaskDelay est appelée, la tâche SquaredSignal est bloquée ce qui laisse la possibilité à FreeRTOS d'attribuer le coeur 1 à une autre tâche.

#### Utilisation Dumb Delay

L'utilisation de la fonction dumb_delay monopolise le CPU ciblé avec une attente active empêchant la libération du CPU pour effectuer une autre tâche.

Voici une capture du moniteur série bloqué par la fonction dumb_delay :
![capture moniteur série bloqué avec utilisation de la fonction dumb_delay](images/9.5_moniteur_serie_signal_carre_dumb_delay.png)

Voici le relevé oscilloscope du signal carré généré avec la tâche SquaredSignal avec la fonction dumb_delay :
![relevé oscilloscope 1, 10 Hz (100ms), rapport cyclique 25%dumb_delay](images/9.5_signal_carre_10Hz_25pourcent_dumb_delay.png)

### 9.6 Passage de paramètre à une tâche

Voici le relevé oscilloscope des signaux carrés générés avec deux tâches SquaredSignal :
![relevé oscilloscope 1, 10 Hz (100ms), rapport cyclique 25%dumb_delay, signal 1 et 2](images/9.6_deux_signaux.png)

## 10 Les files (queues)

Voici une capture de realterm lors de l'envoie des messages : E, O, L1 Bonjour, L2 Yolo.

![capture realterm test programme de base](images/10_test_code_non_modifie_realterm.png)

Les retours sont E, Error pour O et l'ajout à une ligne lors de la commande L1 Bonjour.
Les caractères spéciaux après E sont des /n du au println.

### 10.1

Voici une capture de realterm lors de l'envoie des messages : L1 Bonjour, L2 Test ecran LCD, L3 Validation, L1 Court, L4 Test Limie, E.

![capture realterm test programme de affichage sur le LCD](images/10.1_capture_realterm_test_1.png)

Le LCD affiche uniquement les message des lignes 1 à 3. Un test avec la commande L4 Test limite est passe en erreur.
De même avec un message aléatoire. Enfin un test avec le caractère E donne uniquement un éco sur le moniteur série mais pas sur l'écran ce qui est cohérent.

Ci-dessous l'image d'un signal REGEX capturé à l'oscilloscope.
![capture oscilloscope message décrypté par regex](images/10.1_capture_oscillo_regex.png)

On constate que le temps d'excecution est d'environ 80µs. REGEX est alors efficace mais lent d'excecution.

Le but dans la suite de la partie 10.1 est alors de passer par un switch case plutôt que l'arbre de décision de regex pour excuté plus rapidement.

Ci dessous le diagramme d'état de décision afin de décrypté le message reçu sans regex.




```mermaid
stateDiagram-v2
    direction LR

    state "Attente L" as S1
    state "Attente Ligne" as S2
    state "Attente #" as S3
    state "Lecture Couleur" as S4
    state "Erreur" as ERR

    [*] --> S1
    
    S1 --> S2 : L
    S2 --> S3 : 1 ou 2 ou 3
    S3 --> S4 : #
    S4 --> S4 : 6x Hexa
    S4 --> [*] : Texte final

    S1 --> ERR : Sinon
    S2 --> ERR : Sinon
    S3 --> ERR : Sinon
    S4 --> ERR : Sinon
```

Avec la fonction analyseTrame l'execution est plus rapide comme sur le relevé d'oscilloscope ci-dessous

![capture oscilloscope message décrypté par regex](images/10.1_capture_oscillo_diagramme_etat.png)

On constate que pour la période la plus longue, le temps d'exécution est de 24µs au lieu de 80µs avec REGEX.
Ici REGEX est donc moins efficient car l'analyse est assez courte (peu de caractères).

## 11 Sémaphore

### 11.1 Sémaphore binaire

Lorsque l'on fait varier la tension aux bornes du potentiomètre les valeurs brutes sont varies en conséquence en suivant la tension actuelle. Les valeurs lissée varient avec un pas de 1 ce qui lisse le signal contre les changements brutaux. 

![capture better serial des variations de valeur du potentiomètre (data 0 : valeurs brutes, data 1 : valeurs lissées)](images/11_capture_better_serial_plotter.png)