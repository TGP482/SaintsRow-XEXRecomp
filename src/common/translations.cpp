// French, German, Italian and Spanish for the text the recomp adds, in the menus' capitals; FCIP's and SCDA's wording
// where they had the same setting, the game's own control names for its actions
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "common/translations.h"

#include <windows.h>

#include <cctype>
#include <cstdint>
#include <unordered_map>

#include "app/app.h"

namespace sr {

namespace {

// French, German, Italian, Spanish
struct Entry {
    std::string_view english;
    std::string_view text[4];
};

constexpr Entry kEntries[] = {
    // pages and sections
    {"RECOMP SETTINGS",
     {"PARAMÈTRES RECOMP", "RECOMP-EINSTELLUNGEN", "IMPOSTAZIONI RECOMP", "CONFIGURACIÓN DE RECOMP"}},
    {"MOUSE AND KEYBOARD", {"SOURIS ET CLAVIER", "MAUS UND TASTATUR", "MOUSE E TASTIERA", "RATÓN Y TECLADO"}},
    {"CONTROLLER", {"MANETTE", "CONTROLLER", "CONTROLLER", "MANDO"}},
    {"DEBUG", {"DÉBOGAGE", "DEBUG", "DEBUG", "DEPURACIÓN"}},
    {"DISPLAY", {"AFFICHAGE", "ANZEIGE", "VIDEO", "PANTALLA"}},
    {"GRAPHICS", {"GRAPHISMES", "GRAFIK", "GRAFICA", "GRÁFICOS"}},
    {"GENERAL", {"GÉNÉRAL", "ALLGEMEIN", "GENERALE", "GENERAL"}},
    {"INPUT DEVICES", {"PÉRIPHÉRIQUES", "EINGABEGERÄTE", "DISPOSITIVI DI INPUT", "DISPOSITIVOS DE ENTRADA"}},
    {"TEXTURES", {"TEXTURES", "TEXTUREN", "TEXTURE", "TEXTURAS"}},
    {"MOUSE", {"SOURIS", "MAUS", "MOUSE", "RATÓN"}},
    {"KEYBOARD", {"CLAVIER", "TASTATUR", "TASTIERA", "TECLADO"}},
    {"GYRO", {"GYROSCOPE", "GYROSKOP", "GIROSCOPIO", "GIROSCOPIO"}},
    {"CHEATS", {"CODES", "CHEATS", "TRUCCHI", "TRUCOS"}},
    {"SETTINGS", {"PARAMÈTRES", "EINSTELLUNGEN", "IMPOSTAZIONI", "CONFIGURACIÓN"}},
    {"ON FOOT", {"À PIED", "ZU FUSS", "A PIEDI", "A PIE"}},
    {"VEHICLE", {"VÉHICULE", "FAHRZEUG", "VEICOLO", "VEHÍCULO"}},
    {"CUSTOM SCHEME ON FOOT",
     {"COMBINAISON PERSONNALISÉE À PIED", "EIGENES SCHEMA ZU FUSS",
      "SCHEMA PERSONALIZZATO A PIEDI", "ESQUEMA PERSONALIZADO A PIE"}},
    {"CUSTOM SCHEME VEHICLE",
     {"COMBINAISON PERSONNALISÉE EN VÉHICULE", "EIGENES SCHEMA IM FAHRZEUG",
      "SCHEMA PERSONALIZZATO SU VEICOLO", "ESQUEMA PERSONALIZADO EN VEHÍCULO"}},
    {"MISSIONS", {"MISSIONS", "MISSIONEN", "MISSIONI", "MISIONES"}},
    {"CUTSCENES", {"CINÉMATIQUES", "ZWISCHENSEQUENZEN", "FILMATI", "CINEMÁTICAS"}},

    // RECOMP SETTINGS rows
    {"MONITOR", {"ÉCRAN", "MONITOR", "MONITOR", "MONITOR"}},
    {"DISPLAY MODE", {"MODE D'AFFICHAGE", "ANZEIGEMODUS", "MODALITÀ SCHERMO", "MODO DE PANTALLA"}},
    {"RESOLUTION", {"RÉSOLUTION", "AUFLÖSUNG", "RISOLUZIONE", "RESOLUCIÓN"}},
    {"RENDER RESOLUTION",
     {"RÉSOLUTION DE RENDU", "RENDER-AUFLÖSUNG", "RISOLUZIONE DI RENDERING", "RESOLUCIÓN DE RENDERIZADO"}},
    {"FIELD OF VIEW", {"CHAMP DE VISION", "SICHTFELD", "CAMPO VISIVO", "CAMPO DE VISIÓN"}},
    {"VERTICAL SYNC", {"SYNCHRO VERTICALE", "V-SYNC", "SINCRONIA VERTICALE", "SINCRONIZACIÓN VERTICAL"}},
    {"HDR OUTPUT", {"SORTIE HDR", "HDR-AUSGABE", "USCITA HDR", "SALIDA HDR"}},
    {"MAX FRAME RATE",
     {"IMAGES PAR SECONDE MAX.", "MAX. BILDRATE", "FRAME RATE MASSIMO", "FOTOGRAMAS POR SEGUNDO MÁX."}},
    {"FPS COUNTER", {"COMPTEUR D'IPS", "FPS-ANZEIGE", "CONTATORE FPS", "CONTADOR DE FPS"}},
    {"COLOUR BLIND MODE", {"MODE DALTONIEN", "FARBENBLINDMODUS", "MODALITÀ DALTONICI", "MODO DALTÓNICO"}},
    {"RENDERER", {"MOTEUR DE RENDU", "RENDERER", "RENDERER", "RENDERIZADOR"}},
    {"AMBIENT OCCLUSION", {"OCCLUSION AMBIANTE", "AMBIENT OCCLUSION", "OCCLUSIONE AMBIENTALE", "OCLUSIÓN AMBIENTAL"}},
    {"VOLUMETRIC CLOUDS",
     {"NUAGES VOLUMÉTRIQUES", "VOLUMETRISCHE WOLKEN", "NUVOLE VOLUMETRICHE", "NUBES VOLUMÉTRICAS"}},
    {"ANTI ALIASING", {"ANTICRÉNELAGE", "KANTENGLÄTTUNG", "ANTI-ALIASING", "ANTIALIASING"}},
    {"FRAME GENERATION",
     {"GÉNÉRATION D'IMAGES", "BILDGENERIERUNG", "GENERAZIONE DEI FOTOGRAMMI", "GENERACIÓN DE FOTOGRAMAS"}},
    {"ANISOTROPIC FILTERING",
     {"FILTRAGE ANISOTROPE", "ANISOTROPE FILTERUNG", "FILTRO ANISOTROPICO", "FILTRADO ANISOTRÓPICO"}},
    {"SHADOW RESOLUTION",
     {"RÉSOLUTION DES OMBRES", "SCHATTENAUFLÖSUNG", "RISOLUZIONE DELLE OMBRE", "RESOLUCIÓN DE SOMBRAS"}},
    {"SHADOW FILTERING", {"FILTRAGE DES OMBRES", "SCHATTENFILTERUNG", "FILTRO DELLE OMBRE", "FILTRADO DE SOMBRAS"}},
    {"DRAW DISTANCE", {"DISTANCE D'AFFICHAGE", "SICHTWEITE", "DISTANZA VISIVA", "DISTANCIA DE DIBUJADO"}},
    {"ITEM GLOW", {"SURBRILLANCE DES OBJETS", "OBJEKTLEUCHTEN", "BAGLIORE DEGLI OGGETTI", "BRILLO DE OBJETOS"}},
    {"SKIP INTROS", {"PASSER LES INTROS", "INTROS ÜBERSPRINGEN", "SALTA INTRODUZIONE", "SALTAR INTRODUCCIÓN"}},
    {"TUTORIALS", {"TUTORIELS", "TUTORIALS", "TUTORIAL", "TUTORIALES"}},
    {"ACHIEVEMENT NOTIFICATION",
     {"NOTIFICATION DE SUCCÈS", "ERFOLGSBENACHRICHTIGUNG", "NOTIFICA OBIETTIVI", "NOTIFICACIÓN DE LOGROS"}},
    {"ACHIEVEMENT UNLOCKED", {"SUCCÈS DÉBLOQUÉ", "ERFOLG FREIGESCHALTET", "OBIETTIVO SBLOCCATO", "LOGRO DESBLOQUEADO"}},
    {"MINIMAP SIZE",
     {"TAILLE DE LA MINI-CARTE", "GRÖSSE DER MINIKARTE", "DIMENSIONE DELLA MINIMAPPA", "TAMAÑO DEL MINIMAPA"}},
    {"PAUSE ON FOCUS LOSS",
     {"PAUSE EN ARRIÈRE-PLAN", "PAUSE IM HINTERGRUND", "PAUSA IN BACKGROUND", "PAUSA EN SEGUNDO PLANO"}},
    {"LANGUAGE", {"LANGUE", "SPRACHE", "LINGUA", "IDIOMA"}},
    {"AUDIO OUTPUT", {"SORTIE AUDIO", "AUDIOAUSGABE", "USCITA AUDIO", "SALIDA DE AUDIO"}},
    {"SYSTEM LINK JOIN IP",
     {"IP DE CONNEXION EN RÉSEAU LOCAL", "SYSTEM-LINK-BEITRITTS-IP",
      "IP PER UNIRSI IN SYSTEM LINK", "IP PARA UNIRSE POR SYSTEM LINK"}},
    {"PLAYER", {"JOUEUR", "SPIELER", "GIOCATORE", "JUGADOR"}},
    {"TEXTURE REPLACEMENT",
     {"REMPLACEMENT DES TEXTURES", "TEXTURERSETZUNG", "SOSTITUZIONE DELLE TEXTURE", "REEMPLAZO DE TEXTURAS"}},
    {"TEXTURE DUMPING",
     {"EXTRACTION DES TEXTURES", "TEXTUREXTRAKTION", "ESTRAZIONE DELLE TEXTURE", "EXTRACCIÓN DE TEXTURAS"}},
    {"DUMP FORMAT", {"FORMAT D'EXTRACTION", "EXTRAKTIONSFORMAT", "FORMATO DI ESTRAZIONE", "FORMATO DE EXTRACCIÓN"}},

    // values
    {"FULLSCREEN", {"PLEIN ÉCRAN", "VOLLBILD", "SCHERMO INTERO", "PANTALLA COMPLETA"}},
    {"BORDERLESS", {"FENÊTRÉ SANS BORDURE", "RANDLOSES FENSTER", "FINESTRA SENZA BORDI", "VENTANA SIN BORDES"}},
    {"WINDOWED", {"FENÊTRÉ", "FENSTER", "FINESTRA", "VENTANA"}},
    {"ON", {"OUI", "EIN", "SÌ", "SÍ"}},
    {"OFF", {"NON", "AUS", "NO", "NO"}},
    {"GAME DEFAULT", {"PAR DÉFAUT DU JEU", "SPIELSTANDARD", "PREDEFINITO DEL GIOCO", "PREDETERMINADO DEL JUEGO"}},
    {"DEFAULT", {"PAR DÉFAUT", "STANDARD", "PREDEFINITO", "POR DEFECTO"}},
    {"RESTART", {"REDÉMARRAGE", "NEUSTART", "RIAVVIO", "REINICIO"}},
    {"NOT SUPPORTED", {"NON PRIS EN CHARGE", "NICHT UNTERSTÜTZT", "NON SUPPORTATO", "NO COMPATIBLE"}},
    {"MISSING FILES", {"FICHIERS MANQUANTS", "DATEIEN FEHLEN", "FILE MANCANTI", "FALTAN ARCHIVOS"}},
    {"PRIMARY", {"PRINCIPAL", "PRIMÄR", "PRINCIPALE", "PRINCIPAL"}},
    {"UNPLUGGED", {"DÉBRANCHÉ", "ENTFERNT", "SCOLLEGATO", "DESCONECTADO"}},
    {"NOT CONNECTED", {"NON CONNECTÉ", "NICHT VERBUNDEN", "NON COLLEGATO", "NO CONECTADO"}},
    {"REFRESH RATE",
     {"FRÉQUENCE DE RAFRAÎCHISSEMENT", "BILDWIEDERHOLFREQUENZ",
      "FREQUENZA DI AGGIORNAMENTO", "FRECUENCIA DE ACTUALIZACIÓN"}},
    {"UNLIMITED", {"ILLIMITÉ", "UNBEGRENZT", "ILLIMITATO", "ILIMITADO"}},
    {"AUTOMATIC", {"AUTOMATIQUE", "AUTOMATISCH", "AUTOMATICO", "AUTOMÁTICO"}},
    {"ENGLISH", {"ANGLAIS", "ENGLISCH", "INGLESE", "INGLÉS"}},
    {"FRENCH", {"FRANÇAIS", "FRANZÖSISCH", "FRANCESE", "FRANCÉS"}},
    {"GERMAN", {"ALLEMAND", "DEUTSCH", "TEDESCO", "ALEMÁN"}},
    {"ITALIAN", {"ITALIEN", "ITALIENISCH", "ITALIANO", "ITALIANO"}},
    {"SPANISH", {"ESPAGNOL", "SPANISCH", "SPAGNOLO", "ESPAÑOL"}},
    {"2.0 STEREO", {"2.0 STÉRÉO", "2.0 STEREO", "2.0 STEREO", "2.0 ESTÉREO"}},
    {"5.1 SURROUND", {"5.1 SURROUND", "5.1 SURROUND", "5.1 SURROUND", "5.1 ENVOLVENTE"}},
    {"PROTANOPIA", {"PROTANOPIE", "PROTANOPIE", "PROTANOPIA", "PROTANOPÍA"}},
    {"DEUTERANOPIA", {"DEUTÉRANOPIE", "DEUTERANOPIE", "DEUTERANOPIA", "DEUTERANOPÍA"}},
    {"TRITANOPIA", {"TRITANOPIE", "TRITANOPIE", "TRITANOPIA", "TRITANOPÍA"}},
    {"SHARP", {"NETTES", "SCHARF", "NITIDE", "NÍTIDAS"}},
    {"SOFT", {"DOUCES", "WEICH", "MORBIDE", "SUAVES"}},
    {"LARGE", {"GRANDE", "GROSS", "GRANDE", "GRANDE"}},
    {"MEDIUM", {"MOYENNE", "MITTEL", "MEDIA", "MEDIANO"}},
    {"SMALL", {"PETITE", "KLEIN", "PICCOLA", "PEQUEÑO"}},
    {"ULTRA PERFORMANCE", {"ULTRA PERFORMANCES", "ULTRA-LEISTUNG", "ULTRA PRESTAZIONI", "ULTRARRENDIMIENTO"}},
    {"PERFORMANCE", {"PERFORMANCES", "LEISTUNG", "PRESTAZIONI", "RENDIMIENTO"}},
    {"BALANCED", {"ÉQUILIBRÉ", "AUSGEWOGEN", "BILANCIATO", "EQUILIBRADO"}},
    {"QUALITY", {"QUALITÉ", "QUALITÄT", "QUALITÀ", "CALIDAD"}},
    {"NATIVE AA", {"AA NATIF", "NATIVES AA", "AA NATIVO", "AA NATIVO"}},
    {"YAW", {"LACET", "GIEREN", "IMBARDATA", "GUIÑADA"}},
    {"ROLL", {"ROULIS", "ROLLEN", "ROLLIO", "ALABEO"}},
    {"WORLD", {"MONDE", "WELT", "MONDO", "MUNDO"}},
    {"NONE", {"AUCUN", "KEINE", "NESSUNO", "NINGUNO"}},
    {"TOUCHPAD", {"PAVÉ TACTILE", "TOUCHPAD", "TOUCHPAD", "PANEL TÁCTIL"}},
    {"MISC", {"DIVERS", "SONSTIGE", "VARIE", "VARIOS"}},
    {"RIGHT PADDLE", {"PALETTE DROITE", "PADDLE RECHTS", "PALETTA DESTRA", "PALANCA DERECHA"}},
    {"LEFT PADDLE", {"PALETTE GAUCHE", "PADDLE LINKS", "PALETTA SINISTRA", "PALANCA IZQUIERDA"}},
    {"OFF WHILE HELD",
     {"DÉSACTIVÉ SI MAINTENU", "AUS BEIM HALTEN", "DISATTIVATO SE TENUTO PREMUTO", "DESACTIVADO AL MANTENER"}},
    {"ON WHILE HELD", {"ACTIVÉ SI MAINTENU", "EIN BEIM HALTEN", "ATTIVATO SE TENUTO PREMUTO", "ACTIVADO AL MANTENER"}},
    {"TOGGLE", {"BASCULER", "UMSCHALTEN", "ALTERNA", "ALTERNAR"}},
    {"START", {"DÉMARRER", "STARTEN", "AVVIA", "INICIAR"}},
    {"KEEP STILL", {"NE BOUGEZ PAS", "NICHT BEWEGEN", "NON MUOVERE", "NO LO MUEVAS"}},
    {"PRESS A KEY", {"APPUYEZ SUR UNE TOUCHE", "TASTE DRÜCKEN", "PREMI UN TASTO", "PULSA UNA TECLA"}},
    {"PRESS A BUTTON", {"APPUYEZ SUR UN BOUTON", "TASTE DRÜCKEN", "PREMI UN PULSANTE", "PULSA UN BOTÓN"}},
    {"UNBOUND", {"NON ASSIGNÉ", "NICHT BELEGT", "NON ASSEGNATO", "SIN ASIGNAR"}},

    // MOUSE AND KEYBOARD and CONTROLLER rows
    {"HORIZONTAL SENSITIVITY",
     {"SENSIBILITÉ HORIZONTALE", "HORIZONTALE EMPFINDLICHKEIT", "SENSIBILITÀ ORIZZONTALE", "SENSIBILIDAD HORIZONTAL"}},
    {"VERTICAL SENSITIVITY",
     {"SENSIBILITÉ VERTICALE", "VERTIKALE EMPFINDLICHKEIT", "SENSIBILITÀ VERTICALE", "SENSIBILIDAD VERTICAL"}},
    {"AIM HORIZONTAL SENSITIVITY",
     {"SENSIBILITÉ HORIZONTALE EN VISÉE", "HORIZONTALE ZIELEMPFINDLICHKEIT",
      "SENSIBILITÀ ORIZZONTALE IN MIRA", "SENSIBILIDAD HORIZONTAL AL APUNTAR"}},
    {"AIM VERTICAL SENSITIVITY",
     {"SENSIBILITÉ VERTICALE EN VISÉE", "VERTIKALE ZIELEMPFINDLICHKEIT",
      "SENSIBILITÀ VERTICALE IN MIRA", "SENSIBILIDAD VERTICAL AL APUNTAR"}},
    {"INVERT X-AXIS", {"INVERSER L'AXE X", "X-ACHSE UMKEHREN", "INVERTI ASSE X", "INVERTIR EJE X"}},
    {"INVERT Y-AXIS", {"INVERSER L'AXE Y", "Y-ACHSE UMKEHREN", "INVERTI ASSE Y", "INVERTIR EJE Y"}},
    {"AIM ASSIST", {"AIDE À LA VISÉE", "ZIELHILFE", "MIRA ASSISTITA", "ASISTENCIA DE APUNTADO"}},
    {"VIBRATION STRENGTH",
     {"INTENSITÉ DES VIBRATIONS", "VIBRATIONSSTÄRKE", "INTENSITÀ VIBRAZIONE", "INTENSIDAD DE LA VIBRACIÓN"}},
    {"GYRO AIMING", {"VISÉE GYROSCOPIQUE", "GYRO-ZIELEN", "MIRA GIROSCOPICA", "APUNTADO CON GIROSCOPIO"}},
    {"GYRO SENSITIVITY",
     {"SENSIBILITÉ DU GYROSCOPE", "GYRO-EMPFINDLICHKEIT", "SENSIBILITÀ DEL GIROSCOPIO", "SENSIBILIDAD DEL GIROSCOPIO"}},
    {"GYRO AXIS", {"AXE DU GYROSCOPE", "GYRO-ACHSE", "ASSE DEL GIROSCOPIO", "EJE DEL GIROSCOPIO"}},
    {"GYRO BUTTON", {"BOUTON DU GYROSCOPE", "GYRO-TASTE", "PULSANTE DEL GIROSCOPIO", "BOTÓN DEL GIROSCOPIO"}},
    {"GYRO BUTTON MODE",
     {"MODE DU BOUTON DU GYROSCOPE", "GYRO-TASTENMODUS",
      "MODALITÀ PULSANTE DEL GIROSCOPIO", "MODO DEL BOTÓN DEL GIROSCOPIO"}},
    {"RECENTER BUTTON",
     {"BOUTON DE RECENTRAGE", "ZENTRIEREN-TASTE", "PULSANTE DI RICENTRATURA", "BOTÓN DE RECENTRADO"}},
    {"CALIBRATE GYRO",
     {"CALIBRER LE GYROSCOPE", "GYRO KALIBRIEREN", "CALIBRA IL GIROSCOPIO", "CALIBRAR EL GIROSCOPIO"}},

    // actions, the game's own names where it has them
    {"MOVE FORWARD", {"AVANCER", "VORWÄRTS", "AVANTI", "AVANZAR"}},
    {"MOVE BACK", {"RECULER", "RÜCKWÄRTS", "INDIETRO", "RETROCEDER"}},
    {"MOVE LEFT", {"ALLER À GAUCHE", "NACH LINKS", "VAI A SINISTRA", "IR A LA IZQUIERDA"}},
    {"MOVE RIGHT", {"ALLER À DROITE", "NACH RECHTS", "VAI A DESTRA", "IR A LA DERECHA"}},
    {"WALK", {"MARCHER", "GEHEN", "CAMMINA", "CAMINAR"}},
    {"SPRINT", {"SPRINTER", "RENNEN", "SCATTA", "CORRER"}},
    {"JUMP", {"SAUTER", "SPRINGEN", "SALTA", "SALTAR"}},
    {"CROUCH", {"S'ACCROUPIR", "DUCKEN", "ACCOVACCIATI", "AGACHARSE"}},
    {"FIRE / RIGHT PUNCH",
     {"TIRER / COUP DE POING DROIT", "FEUERN / RECHTER SCHLAG", "FUOCO / PUGNO DESTRO", "DISPARAR / PUÑETAZO DERECHO"}},
    {"LEFT PUNCH / LIGHT TOSS",
     {"COUP DE POING GAUCHE / LANCER LÉGER", "LINKER SCHLAG / LEICHTER WURF",
      "PUGNO SINISTRO / LANCIO LEGGERO", "PUÑETAZO IZQUIERDO / LANZAMIENTO SUAVE"}},
    {"KICK", {"COUP DE PIED", "TRETEN", "CALCIO", "PATADA"}},
    {"RELOAD / PICK UP WEAPON",
     {"RECHARGER / SAISIR ARME", "NACHLADEN / WAFFE NEHMEN", "RICARICA / PRENDI UN'ARMA", "RECARGAR / RECOGER ARMA"}},
    {"ENTER VEHICLE / ACTION",
     {"MONTER EN VÉHICULE / ACTION", "EINSTEIGEN / AKTION", "ENTRA NEL VEICOLO / AZIONE", "SUBIR A VEHÍCULO / ACCIÓN"}},
    {"RECRUIT / DISMISS HOMIES",
     {"RECRUTER / VIRER DISCIPLES", "MITSTREITER ANWERBEN / ENTLASSEN",
      "RECLUTA / CONGEDA SEGUACI", "RECLUTAR / DESPEDIR SEGUIDORES"}},
    {"WEAPON SELECT", {"SÉLECTIONNER ARME", "WAFFE AUSWÄHLEN", "SCEGLI UN'ARMA", "SELECCIONAR ARMA"}},
    {"NEXT WEAPON", {"ARME SUIVANTE", "NÄCHSTE WAFFE", "ARMA SUCCESSIVA", "ARMA SIGUIENTE"}},
    {"PREVIOUS WEAPON", {"ARME PRÉCÉDENTE", "VORHERIGE WAFFE", "ARMA PRECEDENTE", "ARMA ANTERIOR"}},
    {"WEAPON SLOT", {"EMPLACEMENT D'ARME", "WAFFENPLATZ", "SLOT ARMA", "RANURA DE ARMA"}},
    {"PAUSE", {"PAUSE", "PAUSE", "PAUSA", "PAUSA"}},
    {"MAP", {"CARTE", "KARTE", "MAPPA", "MAPA"}},
    {"ITEM / ACTION UP",
     {"OBJET / ACTION HAUT", "GEGENSTAND / AKTION OBEN", "OGGETTO / AZIONE SU", "OBJETO / ACCIÓN ARRIBA"}},
    {"ITEM / ACTION DOWN",
     {"OBJET / ACTION BAS", "GEGENSTAND / AKTION UNTEN", "OGGETTO / AZIONE GIÙ", "OBJETO / ACCIÓN ABAJO"}},
    {"ITEM / ACTION LEFT",
     {"OBJET / ACTION GAUCHE", "GEGENSTAND / AKTION LINKS", "OGGETTO / AZIONE SINISTRA", "OBJETO / ACCIÓN IZQUIERDA"}},
    {"ITEM / ACTION RIGHT",
     {"OBJET / ACTION DROITE", "GEGENSTAND / AKTION RECHTS", "OGGETTO / AZIONE DESTRA", "OBJETO / ACCIÓN DERECHA"}},
    {"TOGGLE HUD",
     {"AFFICHER / MASQUER L'INTERFACE", "HUD EIN / AUS", "MOSTRA / NASCONDI HUD", "MOSTRAR / OCULTAR HUD"}},
    {"DEBUG CONSOLE", {"CONSOLE DE DÉBOGAGE", "DEBUG-KONSOLE", "CONSOLE DI DEBUG", "CONSOLA DE DEPURACIÓN"}},
    {"ACCELERATE", {"ACCÉLÉRER", "BESCHLEUNIGEN", "ACCELERA", "ACELERAR"}},
    {"BRAKE / REVERSE",
     {"FREINER / RECULER", "BREMSEN / RÜCKWÄRTS FAHREN", "FRENO / RETROMARCIA", "FRENAR / MARCHA ATRÁS"}},
    {"STEER LEFT", {"TOURNER À GAUCHE", "NACH LINKS LENKEN", "STERZA A SINISTRA", "GIRAR A LA IZQUIERDA"}},
    {"STEER RIGHT", {"TOURNER À DROITE", "NACH RECHTS LENKEN", "STERZA A DESTRA", "GIRAR A LA DERECHA"}},
    {"HANDBRAKE", {"FREIN À MAIN", "HANDBREMSE", "FRENO A MANO", "FRENO DE MANO"}},
    {"EXIT VEHICLE", {"SORTIR DU VÉHICULE", "AUSSTEIGEN", "ESCI DAL VEICOLO", "BAJAR DEL VEHÍCULO"}},
    {"HORN / HYDRAULICS",
     {"KLAXON / HYDRAULIQUE", "HUPE / HYDRAULIK", "CLACSON / SOSPENSIONI IDRAULICHE", "CLAXON / SISTEMA HIDRÁULICO"}},
    {"NITROUS / HYDRAULIC JUMP",
     {"NITRO / SAUT HYDRAULIQUE", "NITRO / HYDRAULIKSPRUNG", "TURBO / SALTO IDRAULICO", "NITRO / SALTO HIDRÁULICO"}},
    {"LOOK LEFT", {"REGARDER À GAUCHE", "NACH LINKS SEHEN", "GUARDA A SINISTRA", "MIRAR A LA IZQUIERDA"}},
    {"LOOK RIGHT", {"REGARDER À DROITE", "NACH RECHTS SEHEN", "GUARDA A DESTRA", "MIRAR A LA DERECHA"}},
    {"LOOK BEHIND", {"REGARDER DERRIÈRE", "NACH HINTEN SEHEN", "GUARDA DIETRO", "MIRAR ATRÁS"}},
    {"NEXT STATION", {"STATION SUIVANTE", "NÄCHSTER SENDER", "STAZIONE SUCCESSIVA", "EMISORA SIGUIENTE"}},
    {"PREVIOUS STATION", {"STATION PRÉCÉDENTE", "VORHERIGER SENDER", "STAZIONE PRECEDENTE", "EMISORA ANTERIOR"}},
    {"NEXT SONG", {"PISTE SUIVANTE", "NÄCHSTER SONG", "TRACCIA SEGUENTE", "PISTA SIGUIENTE"}},
    {"PREVIOUS SONG", {"PISTE PRÉCÉDENTE", "VORIGER SONG", "TRACCIA PRECEDENTE", "PISTA ANTERIOR"}},
    {"CANCEL ACTIVITY", {"QUITTER L'ACTIVITÉ", "AKTIVITÄT BEENDEN", "ABBANDONA L'ATTIVITÀ", "SALIR DE ACTIVIDAD"}},
    {"D-PAD UP", {"CROIX HAUT", "STEUERKREUZ OBEN", "CROCE DIREZIONALE SU", "CRUCETA ARRIBA"}},
    {"D-PAD DOWN", {"CROIX BAS", "STEUERKREUZ UNTEN", "CROCE DIREZIONALE GIÙ", "CRUCETA ABAJO"}},
    {"D-PAD LEFT", {"CROIX GAUCHE", "STEUERKREUZ LINKS", "CROCE DIREZIONALE SINISTRA", "CRUCETA IZQUIERDA"}},
    {"D-PAD RIGHT", {"CROIX DROITE", "STEUERKREUZ RECHTS", "CROCE DIREZIONALE DESTRA", "CRUCETA DERECHA"}},
    {"NOCLIP KEY", {"TOUCHE NOCLIP", "NOCLIP-TASTE", "TASTO NOCLIP", "TECLA NOCLIP"}},

    // DEBUG rows
    {"INVINCIBILITY", {"INVINCIBILITÉ", "UNVERWUNDBARKEIT", "INVINCIBILITÀ", "INVENCIBILIDAD"}},
    {"INFINITE AMMO", {"MUNITIONS INFINIES", "UNENDLICHE MUNITION", "MUNIZIONI INFINITE", "MUNICIÓN INFINITA"}},
    {"MAX POLICE NOTORIETY",
     {"NOTORIÉTÉ POLICE MAXIMALE", "MAXIMALE POLIZEI-BEKANNTHEIT",
      "NOTORIETÀ POLIZIA MASSIMA", "NOTORIEDAD POLICIAL MÁXIMA"}},
    {"MAX RESPECT", {"RESPECT MAXIMAL", "MAXIMALER RESPEKT", "RISPETTO MASSIMO", "RESPETO MÁXIMO"}},
    {"INFINITE SPRINT", {"SPRINT INFINI", "UNENDLICHES RENNEN", "SCATTO INFINITO", "CARRERA INFINITA"}},
    {"TIME OF DAY", {"HEURE DE LA JOURNÉE", "TAGESZEIT", "ORA DEL GIORNO", "HORA DEL DÍA"}},
    {"LOADOUT", {"ÉQUIPEMENT", "AUSRÜSTUNG", "EQUIPAGGIAMENTO", "EQUIPAMIENTO"}},

    // the footer and the game's options pages
    {"Back", {"Retour", "Zurück", "Indietro", "Atrás"}},
    {"Defaults", {"Par défaut", "Standard", "Predefiniti", "Por defecto"}},
    {"Apply", {"Appliquer", "Übernehmen", "Applica", "Aplicar"}},
    {"Up and Down select, Left and Right change, Escape closes",
     {"Haut et Bas pour choisir, Gauche et Droite pour modifier, Échap pour fermer",
      "Auf und Ab wählen, Links und Rechts ändern, Esc schließt",
      "Su e Giù per scegliere, Sinistra e Destra per cambiare, Esc per chiudere",
      "Arriba y Abajo para elegir, Izquierda y Derecha para cambiar, Esc para cerrar"}},
    {"Press a key or mouse button to bind, Escape cancels",
     {"Appuyez sur une touche ou un bouton de souris, Échap pour annuler",
      "Taste oder Maustaste zum Belegen drücken, Esc bricht ab",
      "Premi un tasto o un pulsante del mouse da assegnare, Esc annulla",
      "Pulsa una tecla o un botón del ratón para asignarlo, Esc cancela"}},
    {"Press a controller button to bind, Escape or Back cancels",
     {"Appuyez sur un bouton de manette, Échap ou Retour pour annuler",
      "Controllertaste zum Belegen drücken, Esc oder Zurück bricht ab",
      "Premi un pulsante del controller da assegnare, Esc o Indietro annulla",
      "Pulsa un botón del mando para asignarlo, Esc o Atrás cancela"}},
    {"Right click or Delete clears the key",
     {"Clic droit ou Suppr pour effacer la touche", "Rechtsklick oder Entf löscht die Taste",
      "Clic destro o Canc per cancellare il tasto", "Clic derecho o Supr para borrar la tecla"}},
    {"Enter or a click plays it in game, a mission only outside a mission",
     {"Entrée ou un clic le lance en jeu, une mission seulement hors mission",
      "Eingabe oder Klick startet es im Spiel, eine Mission nur außerhalb einer Mission",
      "Invio o un clic lo avvia in gioco, una missione solo fuori da una missione",
      "Intro o un clic lo inicia en la partida, una misión solo fuera de una misión"}},
    {"Press a Key", {"Appuyez sur une touche", "Taste drücken", "Premi un tasto", "Pulsa una tecla"}},
    {"Press a Button", {"Appuyez sur un bouton", "Taste drücken", "Premi un pulsante", "Pulsa un botón"}},
    {"Reset to Default",
     {"Réinitialiser", "Standard wiederherstellen", "Ripristina opzioni predefinite", "Restablecer predeterminados"}},
};

// the entry's column for the language the game booted with, -1 for English
int Column() {
    switch (app::BootLanguage()) {
        case app::kFrench: return 0;
        case app::kGerman: return 1;
        case app::kItalian: return 2;
        case app::kSpanish: return 3;
        default: return -1;
    }
}

const std::unordered_map<std::string_view, const Entry*>& Entries() {
    static const auto entries = [] {
        std::unordered_map<std::string_view, const Entry*> map;
        for (const Entry& e : kEntries) map.emplace(e.english, &e);
        return map;
    }();
    return entries;
}

bool WordChar(char c) { return std::isalnum(uint8_t(c)) != 0; }

// the longest phrase with an entry from i, which must start a word; nullptr when none
const Entry* Phrase(std::string_view text, size_t i, size_t& end) {
    if (i && WordChar(text[i - 1])) return nullptr;
    for (end = text.size(); end > i; end--) {
        if (end < text.size() && WordChar(text[end])) continue;
        auto it = Entries().find(text.substr(i, end - i));
        if (it != Entries().end()) return it->second;
    }
    return nullptr;
}

}  // namespace

std::string Translate(std::string_view english) {
    static const int column = Column();
    if (column < 0) return std::string(english);
    std::string out;
    for (size_t i = 0; i < english.size();) {
        size_t end = i;
        const Entry* found = Phrase(english, i, end);
        if (!found) {
            out += english[i++];
            continue;
        }
        out += found->text[column];
        i = end;
    }
    return out;
}

std::u16string Utf16(std::string_view utf8) {
    int units = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), nullptr, 0);
    std::u16string out(size_t(units), u'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), reinterpret_cast<wchar_t*>(out.data()), units);
    return out;
}

}  // namespace sr
