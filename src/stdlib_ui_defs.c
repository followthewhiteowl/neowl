// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
/* stdlib_ui_defs.c - Donnees de registre des natives UI (110).
 *
 * Partie Qt-FREE du module UI (cf. stdlib_ui_defs.h). Contient l'array DEFS
 * (110 natives) + ses tables OwlParam/OwlSignature/OwlMethodBinding + les enums
 * et constantes UI, SANS aucune implementation C : chaque entree DEFS a
 * .impl=NULL a la declaration.
 *
 * - Cote GUI (owl.exe, owl_runtime_gui) : stdlib_ui_impls_wire() (stdlib_ui.c)
 *   remplit les .impl AVANT stdlib_ui_defs_register() -> register_module voit
 *   des impls non-NULL -> chemin normal -> registre byte-identique a l'historique.
 * - Cote console (owl-cli, owl-build) : les .impl restent NULL. Le compilateur
 *   consulte uniquement les signatures/enums/arite (jamais .impl), donc la
 *   resolution des natives UI est identique au GUI. Le portail de compile
 *   d'owl-build et `owl-cli --check` sont des passes compile-only : .impl=NULL
 *   n'est jamais dereference.
 *
 * Les enums (E_touche, E_fsel, E_FenTaille, E_rechercheTable, E_ThemeSnapshot)
 * et leurs constantes migrent ici depuis stdlib_ui_init (ou elles etaient gatees
 * OWL_HAS_GUI) et sont enregistrees inconditionnellement par
 * stdlib_ui_defs_register() : le portail console valide l'appartenance d'enum
 * des parametres a l'identique du GUI. Les enums partages avec le catalogue core
 * (E_ActionSouris, E_CadrageH, ...) restent definis dans ui_catalog.c et ne sont
 * ici que references (extern via owl_stdlib.h).
 *
 * Le corps (donnees de registre) est extrait tel quel de stdlib_ui.c : seules
 * les implementations Qt (fn_*) sont restees la-bas. Des commentaires decrivant
 * ces fn ont pu suivre les donnees lors du split. */

#include "stdlib_ui_defs.h"
#include "owl_stdlib.h"       /* extern E_ActionSouris/E_CadrageH/... (ui_catalog) */
#include "owl_registry.h"
#include "owl_ui.h"           /* OWL_TK_MOUSE_LEFT/RIGHT (codes sentinelles souris) */
#include "sentinels.h"        /* OWL_FSEL_OUVRE/CREE/EXISTE/MULTI */
#include "vm.h"               /* vm_push/vm_pop (rooting des consts chaîne ) */

#include <string.h>

static const OwlParam p_msg[]    = {{"message", "cha\xc3\xae" "ne", "Valeur a afficher (une ligne par argument)"}, {0}};
static const OwlParam p_choice[] = {{"defautOuMessage", "chaîne|entier", "Bouton par defaut OU premier message"}, {0}};
static const OwlParam p_fen[]    = {{"fenetre", "tout", "Nom de la fenetre (FEN_X) ou chaine"}, {0}};
static const OwlParam p_close[]  = {{"argsOpt", "tout", "Fenetre optionnelle puis valeurs renvoyees"}, {0}};
static const OwlParam p_fin[]    = {{"argsOpt", "tout", "Messages puis booleen codeFermeture optionnel"}, {0}};

/* Enums definis dans ui_catalog.c, consommes via allowedBase. */
extern const OwlEnum E_toastDuree;
extern const OwlEnum E_CadrageH;
extern const OwlEnum E_CadrageV;
extern const OwlEnum E_EtatFenetre;  /*  — FenEtat */
/*  — enum genere (valeurs remplies a l'init) : non-const. */
extern OwlEnum E_EvtWidget;

static const OwlParam p_toast[] = {
    {"message",     "cha\xc3\xae" "ne", "Message a afficher (multiligne supporte)."},
    {"duree",       "entier", "Duree d'affichage (toastCourt | toastLong).",
     .allowedBase=&E_toastDuree},
    {"cadrageV",    "entier", "Alignement vertical (cvHaut | cvCentre | cvMilieu | cvBas).",
     .allowedBase=&E_CadrageV},
    {"cadrageH",    "entier", "Alignement horizontal (chGauche | chCentre | chDroite).",
     .allowedBase=&E_CadrageH},
    {"couleurFond", "entier", "Couleur de fond (RVB ou constante predefinie). -1 = par defaut."},
    {0}
};

static const OwlSignature sig_msg[]    = {{-1, p_msg,    "",       ""}, {0}};
static const OwlSignature sig_choice[] = {{-1, p_choice, "entier", "Oui (1), Non (0), Annuler (2)"}, {0}};

/*  — famille Saisie<Type>. <Validé> est un out-param booléen à
 * l'index FIXE 2 (OWL_NAT_OUT_PARAMS, firstOutParamArg=lastOutParamArg=2) :
 * d'où l'ordre figé « Validé juste après Défaut, avant Masque/Format ». */
static const OwlParam p_saisie_chaine[] = {
    {"question",        "cha\xc3\xae" "ne", "Texte affiché dans le dialogue."},
    {"valeurParDefaut", "cha\xc3\xae" "ne", "Valeur proposée, et retournée si annulé."},
    {"valide",          "bool\xc3\xa9" "en", "Sortie : Faux si l'utilisateur annule (optionnel)."},
    {"masque",          "cha\xc3\xae" "ne", "Masque de saisie (littéral façon \"99-99-99-99\" ou constante de casse maskMajus/...) (optionnel)."},
    {0}
};
static const OwlParam p_saisie_entier[] = {
    {"question",        "cha\xc3\xae" "ne", "Texte affiché dans le dialogue."},
    {"valeurParDefaut", "entier",            "Valeur proposée, et retournée si annulé."},
    {"valide",          "bool\xc3\xa9" "en", "Sortie : Faux si l'utilisateur annule (optionnel)."},
    {0}
};
static const OwlParam p_saisie_numerique[] = {
    {"question",        "cha\xc3\xae" "ne", "Texte affiché dans le dialogue."},
    {"valeurParDefaut", "num\xc3\xa9" "rique", "Valeur proposée, et retournée si annulé."},
    {"valide",          "bool\xc3\xa9" "en", "Sortie : Faux si l'utilisateur annule (optionnel)."},
    {0}
};
static const OwlParam p_saisie_date[] = {
    {"question",        "cha\xc3\xae" "ne", "Texte affiché dans le dialogue."},
    {"valeurParDefaut", "date",              "Valeur proposée, et retournée si annulé."},
    {"valide",          "bool\xc3\xa9" "en", "Sortie : Faux si l'utilisateur annule (optionnel)."},
    {"format",          "cha\xc3\xae" "ne", "Format de date local (ex. \"JJ/MM/AAAA\") ; sinon celui du projet, puis JJ/MM/AAAA (optionnel)."},
    {0}
};
static const OwlParam p_saisie_booleen[] = {
    {"question",        "cha\xc3\xae" "ne", "Texte affiché dans le dialogue."},
    {"valeurParDefaut", "bool\xc3\xa9" "en", "État proposé, et retourné si annulé."},
    {"valide",          "bool\xc3\xa9" "en", "Sortie : Faux si l'utilisateur annule (optionnel)."},
    {0}
};
static const OwlParam p_saisie_injecte[] = {
    {"valeur", "tout",               "Réponse simulée mise en file."},
    {"valide", "bool\xc3\xa9" "en", "Indicateur de validation simulé (Vrai par défaut ; Faux = annulation)."},
    {0}
};

static const OwlSignature sig_saisie_chaine[] = {
    {1, p_saisie_chaine, "cha\xc3\xae" "ne", "Valeur saisie."},
    {2, p_saisie_chaine, "cha\xc3\xae" "ne", "Valeur saisie."},
    {3, p_saisie_chaine, "cha\xc3\xae" "ne", "Valeur saisie."},
    {4, p_saisie_chaine, "cha\xc3\xae" "ne", "Valeur saisie."},
    {0}
};
static const OwlSignature sig_saisie_entier[] = {
    {1, p_saisie_entier, "entier", "Valeur saisie."},
    {2, p_saisie_entier, "entier", "Valeur saisie."},
    {3, p_saisie_entier, "entier", "Valeur saisie."},
    {0}
};
static const OwlSignature sig_saisie_numerique[] = {
    {1, p_saisie_numerique, "num\xc3\xa9" "rique", "Valeur saisie."},
    {2, p_saisie_numerique, "num\xc3\xa9" "rique", "Valeur saisie."},
    {3, p_saisie_numerique, "num\xc3\xa9" "rique", "Valeur saisie."},
    {0}
};
static const OwlSignature sig_saisie_date[] = {
    {1, p_saisie_date, "date", "Valeur saisie."},
    {2, p_saisie_date, "date", "Valeur saisie."},
    {3, p_saisie_date, "date", "Valeur saisie."},
    {4, p_saisie_date, "date", "Valeur saisie."},
    {0}
};
static const OwlSignature sig_saisie_booleen[] = {
    {1, p_saisie_booleen, "bool\xc3\xa9" "en", "État saisi."},
    {2, p_saisie_booleen, "bool\xc3\xa9" "en", "État saisi."},
    {3, p_saisie_booleen, "bool\xc3\xa9" "en", "État saisi."},
    {0}
};
static const OwlSignature sig_saisie_injecte[] = {
    {1, p_saisie_injecte, "rien", "Réponse mise en file."},
    {2, p_saisie_injecte, "rien", "Réponse mise en file."},
    {0}
};

/* fsel* — mode d'ouverture de fSelecteur. Combinable bitwise (canon :
 * defaut = fselOuvre + fselExiste). Sous-ensemble assume : pas de fselChange
 * (message pump Windows) ni fCheminUNICODE (OWL UTF-8 partout). */
static const char* const E_fsel_values[] = {
    "fselOuvre", "fselCr\xc3\xa9" "e", "fselExiste", "fselMulti", NULL
};
static const OwlEnum E_fsel = {
    .name="fsel", .nameAscii="fsel", .nameEN="fsel", .category="Fichiers",
    .descFR="Mode d'ouverture du selecteur de fichiers (combinable).",
    .descEN="File selector open mode (combinable).",
    .values=E_fsel_values, .combinable=true, .force_small_int=true
};

#define C_FSEL(nm, val, dfr, den, en) {nm, "Fichiers", INTEGER_VAL(val), dfr, den, en}
static const OwlConstDef FSEL_CONSTS[] = {
    C_FSEL("fselOuvre",  OWL_FSEL_OUVRE,
           "Ouvre le selecteur pour choisir un fichier existant (defaut).",
           "Opens the selector to pick an existing file (default).", "fselOpen"),
    C_FSEL("fselCr\xc3\xa9" "e", OWL_FSEL_CREE,
           "Ouvre le selecteur en enregistrement (choix d'un fichier a creer).",
           "Opens the selector in save mode (choose a file to create).", "fselCreate"),
    C_FSEL("fselExiste", OWL_FSEL_EXISTE,
           "Impose que le fichier choisi existe deja (combinable avec fselOuvre).",
           "Requires the chosen file to already exist (combinable with fselOpen).", "fselExists"),
    C_FSEL("fselMulti",  OWL_FSEL_MULTI,
           "Autorise la selection de plusieurs fichiers (chemins separes par CRLF).",
           "Allows selecting several files (paths separated by CRLF).", "fselMulti"),
};

static const OwlParam p_fsel[] = {
    {"repInitial",     "cha\xc3\xae" "ne", "Repertoire d'ouverture, ou chemin complet du fichier par defaut (syntaxe 2)."},
    {"fichierDefaut",  "cha\xc3\xae" "ne", "Nom du fichier preselectionne, ou titre (syntaxe 2)."},
    {"titre",          "cha\xc3\xae" "ne", "Titre de la boite de dialogue."},
    {"typesFichiers",  "cha\xc3\xae" "ne", "Filtre des types de fichiers (description + TAB + motifs)."},
    {"extDefaut",      "cha\xc3\xae" "ne", "Extension ajoutee par defaut si l'utilisateur n'en saisit pas."},
    {"mode",           "entier", "Mode d'ouverture (fselOuvre | fselCree | fselExiste | fselMulti).",
     .allowedBase=&E_fsel},
    {0}
};
static const OwlSignature sig_fsel[] = {
    {4, p_fsel, "cha\xc3\xae" "ne", "Chemin selectionne (syntaxe 2 : chemin complet defaut, titre, filtre, ext)"},
    {5, p_fsel, "cha\xc3\xae" "ne", "Chemin selectionne, \"\" si annule"},
    {6, p_fsel, "cha\xc3\xae" "ne", "+ Mode ; en fselMulti, chemins joints par CRLF"},
    {0}
};

static const OwlParam p_frepsel[] = {
    {"repDefaut",   "cha\xc3\xae" "ne", "Repertoire ouvert au demarrage du selecteur."},
    {"titre",       "cha\xc3\xae" "ne", "Titre de la boite de dialogue."},
    {"commentaires","cha\xc3\xae" "ne", "Commentaire affiche en haut du selecteur (optionnel)."},
    {"racine",      "cha\xc3\xae" "ne", "Repertoire racine de l'arborescence proposee (optionnel)."},
    {0}
};
static const OwlSignature sig_frepsel[] = {
    {2, p_frepsel, "cha\xc3\xae" "ne", "Chemin du repertoire selectionne, \"\" si annule"},
    {3, p_frepsel, "cha\xc3\xae" "ne", "+ Commentaire"},
    {4, p_frepsel, "cha\xc3\xae" "ne", "+ Repertoire racine"},
    {0}
};

/*  : TestModeHeadless — arite variable 0 (getter) ou 1 (setter). */
static const OwlParam p_test_headless[] = {
    {"actif", "boolean", "Optionnel. Si fourni : active (Vrai) ou desactive (Faux) le mode headless. Si omis : retourne l'etat courant."},
    {0}
};
/*  : formes discretes {0,1}. Getter (0 arg) / setter (1 arg).
 * L'init de declaration typee (`b est un booleen = TestModeHeadless()`)
 * resout desormais le retour d'une native multi-formes. */
static const OwlSignature sig_test_headless[] = {
    {0, p_test_headless, "booleen", "Etat courant du mode headless"},
    {1, p_test_headless, "rien",    "Active ou desactive le mode headless"},
    {0}
};

/*  +  : TestSimuleSouris a 2 surcharges.
 *  - (champ, action) : actions sans coords (ClicGauche/Droit, DoubleClic*).
 *  - (champ, action, x, y) : actions a coordonnees (BoutonGauche/Droit,
 *    SurvolSouris, MoletteHaut/Bas). Pour la molette, le mouvement (+1/-1) est
 *    derive de l'enum, pas un argument utilisateur.
 * action est contraint a l'enum ActionSouris (allowedBase). */
static const OwlParam p_test_simule_souris[] = {
    {"champ",  "tout", "Champ cible (Bouton, Saisie, Image, etc.) dont declencher le callback."},
    {"action", "entier", "Valeur de l'enum ActionSouris.",
     .allowedBase=&E_ActionSouris},
    {0}
};
static const OwlParam p_test_simule_souris_xy[] = {
    {"champ",  "tout", "Champ cible (typiquement Champ Image) dont declencher le callback a coordonnees."},
    {"action", "entier", "Valeur de l'enum ActionSouris a coords (BoutonGauche, BoutonDroit, SurvolSouris, MoletteHaut, MoletteBas).",
     .allowedBase=&E_ActionSouris},
    {"x", "entier", "Coordonnee X (pixels relatifs au champ) transmise au callback."},
    {"y", "entier", "Coordonnee Y (pixels relatifs au champ) transmise au callback."},
    {0}
};
static const OwlSignature sig_test_simule_souris[] = {
    {2, p_test_simule_souris,    "rien", ""},
    {4, p_test_simule_souris_xy, "rien", ""},
    {0}
};

/*  — DeclencheEvenement / TriggerEvent. Arite variadique (-1) :
 * (cible, evt) + parametres optionnels selon la signature de l'event. Le
 * parametre evt est contraint a l'enum evt* (allowedBase -> filtrage LSP).
 * L'arite/type des params est validee au compile-time (compiler.c) contre la
 * signature portee par la constante evt*. */
static const OwlParam p_declenche_evenement[] = {
    {"cible", "tout", "Champ cible (objet SAI_x/BTN_x) ou nom du champ en chaine."},
    {"evt",   "entier", "Evenement a declencher (constante evt*).",
     .allowedBase=&E_EvtWidget},
    {0}
};
static const OwlSignature sig_declenche_evenement[] = {
    {-1, p_declenche_evenement, "rien", ""},
    {0}
};

/*  — IntercepteEvenement / InterceptEvent : attache une procedure a
 * un evenement nomme (proc, champ, evtX). L'evenement est contraint a l'enum
 * evt*. IntercepteEvenementFin detache (champ [, evtX]). */
static const OwlParam p_intercepte_evenement[] = {
    {"procedure", "tout", "Procedure a executer quand l'evenement survient (nom nu)."},
    {"champ",     "tout", "Champ cible (objet SAI_x/BTN_x) ou nom du champ en chaine."},
    {"evt",       "entier", "Evenement a intercepter (constante evt*).",
     .allowedBase=&E_EvtWidget},
    {0}
};
static const OwlSignature sig_intercepte_evenement[] = {
    {3, p_intercepte_evenement, "rien", ""},
    {0}
};
static const OwlParam p_intercepte_evenement_fin[] = {
    {"champ", "tout",   "Champ dont on detache l'interception (objet ou nom en chaine)."},
    {"evt",   "entier", "Evenement precis a detacher (constante evt*). Omis : tous "
                        "les evenements interceptes du champ.",
     .allowedBase=&E_EvtWidget},
    {0}
};
static const OwlSignature sig_intercepte_evenement_fin[] = {
    {1, p_intercepte_evenement_fin, "rien", ""},
    {2, p_intercepte_evenement_fin, "rien", ""},
    {0}
};

/*  : TestSimuleSaisie(champ, texte) — ecrit `texte` dans
 * `champ..Texte` puis declenche le callback Modification du champ. */
static const OwlParam p_test_simule_saisie[] = {
    {"champ", "tout",   "Champ Saisie cible."},
    {"texte", "chaine", "Texte a saisir."},
    {0}
};
static const OwlSignature sig_test_simule_saisie[] = {
    {2, p_test_simule_saisie, "rien", ""},
    {0}
};

/*  : TestSimuleMenu(fenetre, cheminOption) — declenche le
 * surSelection() de l'OptionMenu nommee dans le menu principal de la fenetre. */
static const OwlParam p_test_simule_menu[] = {
    {"fenetre",      "tout",   "Fenetre dont le menu principal porte l'option a declencher."},
    {"cheminOption", "chaine", "Nom de l'OptionMenu a declencher (ex. \"OPT_Nouveau\"), resolue recursivement dans l'arbre du menu."},
    {0}
};
/*  — forme a 3 arguments : le 3e fixe la colonne contexte d'un menu de
 * loupe (proxy TABLE.COL), qui devient MoiMeme dans le surSelection declenche. */
static const OwlParam p_test_simule_menu_col[] = {
    {"fenetre",      "tout",   "Fenetre dont le menu porte l'option a declencher."},
    {"cheminOption", "chaine", "Nom de l'OptionMenu a declencher (ex. \"OPT_Filtrer\")."},
    {"colonne",      "tout",   "Colonne de Table (forme TABLE.COL_X) qui devient MoiMeme dans le surSelection : contexte d'un menu de loupe."},
    {0}
};
static const OwlSignature sig_test_simule_menu[] = {
    {2, p_test_simule_menu,     "rien", ""},
    {3, p_test_simule_menu_col, "rien", ""},
    {0}
};

/*  : ChampsDe(parent) — noms des champs directs d'une fenetre ou d'un
 * champ conteneur, dans l'ordre de creation. Retour : tableau de chaines. */
static const OwlParam p_champs_de[] = {
    {"parent", "tout", "Fenetre ou champ conteneur (ZoneRepetee, Onglet, ...) dont on liste les champs directs."},
    {0}
};
static const OwlSignature sig_champs_de[] = {
    {1, p_champs_de, "tableau", "tableau des noms des champs directs, dans l'ordre de creation"},
    {0}
};

/*  : DonneFocus([champ]) — arite variable 0 (champ courant) ou 1
 * (champ cible : reference de champ ou nom en chaine). */
static const OwlParam p_donne_focus[] = {
    {"champ", "tout", "Optionnel. Champ a focaliser (reference SAI_X, forme qualifiee FEN_X.SAI_Y, ou nom en chaine). Omis : focus au champ en cours."},
    {0}
};
static const OwlSignature sig_donne_focus[] = {
    {0, p_donne_focus, "rien", "Focus au champ en cours"},
    {1, p_donne_focus, "rien", "Focus au champ cible"},
    {0}
};
/*  : FenEtat([<Fenetre>] [, <Etat>]) — identifie ou modifie l'etat
 * d'une fenetre (sert aussi de test d'existence : Inexistant). */
static const OwlParam p_fenetre_etat_get[] = {
    {"fenetre", "tout", "Optionnel. Fenetre a interroger (reference FEN_X ou nom en chaine). Omise ou chaine vide : fenetre en cours."},
    {0}
};
static const OwlParam p_fenetre_etat_set[] = {
    {"fenetre", "tout",   "Fenetre a modifier (reference FEN_X ou nom en chaine ; chaine vide = fenetre en cours)."},
    {"etat",    "entier", "Nouvel etat de la fenetre.", .allowedBase=&E_EtatFenetre},
    {0}
};
static const OwlSignature sig_fenetre_etat[] = {
    {0, p_fenetre_etat_get, "entier", "Etat de la fenetre en cours"},
    {1, p_fenetre_etat_get, "entier", "Etat de la fenetre indiquee (Inexistant si fermee)"},
    {2, p_fenetre_etat_set, "entier", "Etat apres modification"},
    {0}
};
/*  : DonneFocusEtRetourUtilisateur([<Element>]) — variante large de
 * DonneFocus (champ, fenetre ou colonne). */
static const OwlParam p_donne_focus_retour[] = {
    {"element", "tout", "Optionnel. Champ (reference SAI_X, forme qualifiee FEN_X.SAI_Y, nom en chaine) ou fenetre (reference FEN_X) a focaliser. Omis : focus au champ en cours."},
    {0}
};
static const OwlSignature sig_donne_focus_retour[] = {
    {0, p_donne_focus_retour, "rien", "Focus au champ en cours"},
    {1, p_donne_focus_retour, "rien", "Focus a l'element cible"},
    {0}
};
/*  — __DebugFeuilleStyle(champ) : feuille QSS courante (test-only). */
static const OwlParam p_debug_feuille_style[] = {
    {"champ", "tout", "Champ dont on lit la feuille de style Qt."},
    {0}
};
static const OwlSignature sig_debug_feuille_style[] = {
    {1, p_debug_feuille_style, "chaine", "Feuille de style QSS du champ"},
    {0}
};
/*  — __DebugFeuilleStyleMenu() : feuille QSS de la barre de menu de la
 * fenetre courante (test-only). */
static const OwlSignature sig_debug_feuille_style_menu[] = {
    {0, NULL, "chaine", "Feuille de style QSS de la barre de menu"},
    {0}
};
/*  — __DebugFeuilleStyleMenuContextuel(nom) : feuille QSS du panneau
 * d'un menu contextuel declare dans la fenetre courante (test-only). */
static const OwlParam p_debug_feuille_style_menu_ctx[] = {
    {"menu", "chaine", "Nom du bloc MenuContextuel de la fenêtre courante."},
    {0}
};
static const OwlSignature sig_debug_feuille_style_menu_ctx[] = {
    {1, p_debug_feuille_style_menu_ctx, "chaine",
     "Feuille de style QSS du panneau du menu contextuel"},
    {0}
};
/*  — __DebugPoliceBarreMenu() / __DebugPoliceSousMenu(sousMenu) :
 * police EFFECTIVE (setFont) d'un widget de menu, descripteur
 * "famille|taille|gras|italique". */
static const OwlSignature sig_debug_police_barre_menu[] = {
    {0, NULL, "chaine", "Descripteur famille|taille|gras|italique de la barre de menu"},
    {0}
};
static const OwlParam p_debug_police_sousmenu[] = {
    {"sousMenu", "chaine", "Libellé du SousMenu dont on lit la police (mnémonique '&' ignoré)."},
    {0}
};
static const OwlSignature sig_debug_police_sousmenu[] = {
    {1, p_debug_police_sousmenu, "chaine", "Descripteur famille|taille|gras|italique du déroulant"},
    {0}
};
/*  — __DebugPoliceChamp(champ) : police EFFECTIVE d'un champ,
 * descripteur "famille|taille|gras|italique". */
static const OwlParam p_debug_police_champ[] = {
    {"champ", "tout", "Champ dont on lit la police effective (descripteur)."},
    {0}
};
static const OwlSignature sig_debug_police_champ[] = {
    {1, p_debug_police_champ, "chaine", "Descripteur famille|taille|gras|italique de la police du champ"},
    {0}
};
/*  — __DebugDernierMessage() : dernier message compose par une boite
 * de message (Info/Erreur/Avertissement/OuiNon/Confirmer). */
static const OwlSignature sig_debug_dernier_message[] = {
    {0, NULL, "chaine", "Dernier message compose par une boite de message"},
    {0}
};
/*  — __DebugEncreBarreMenu() : hauteur d'encre peinte (px) de la barre. */
static const OwlSignature sig_debug_encre_barre_menu[] = {
    {0, NULL, "entier", "Hauteur d'encre (glyphes peints) du texte de la barre de menu, en pixels"},
    {0}
};
/*  — __CaptureFenetre(fen, chemin) : capture offscreen vers PNG. */
static const OwlParam p_capture_fenetre[] = {
    {"fenêtre", "tout",   "Fenêtre ouverte à capturer (FEN_X) ou nom (chaîne)."},
    {"chemin",  "chaine", "Chemin du fichier PNG à écrire."},
    {0}
};
static const OwlSignature sig_capture_fenetre[] = {
    {2, p_capture_fenetre, "booleen", "Vrai si le PNG est écrit (fenêtre non vide)"},
    {0}
};
/*  — __CaptureSousMenu(fen, nomSousMenu, chemin) : capture d'un panneau
 * de sous-menu deroule vers PNG, alpha preserve. */
static const OwlParam p_capture_sousmenu[] = {
    {"fenêtre",     "tout",   "Fenêtre ouverte dont le menu porte le sous-menu (FEN_X) ou nom (chaîne)."},
    {"nomSousMenu", "chaine", "Libellé du SousMenu à capturer (mnémonique '&' ignoré)."},
    {"chemin",      "chaine", "Chemin du fichier PNG à écrire."},
    {0}
};
static const OwlSignature sig_capture_sousmenu[] = {
    {3, p_capture_sousmenu, "booleen", "Vrai si le PNG est écrit (sous-menu trouvé)"},
    {0}
};
/*  — __DebugMenuIcone(fen, sousMenu, libelleOption) : icône résolue ? */
static const OwlParam p_debug_menu_icone[] = {
    {"fenêtre",       "tout",   "Fenêtre dont le menu porte l'option (FEN_X) ou nom (chaîne)."},
    {"sousMenu",      "chaine", "Libellé du SousMenu contenant l'option (mnémonique '&' ignoré)."},
    {"libelléOption", "chaine", "Libellé de l'OptionMenu ciblée (mnémonique '&' ignoré)."},
    {0}
};
static const OwlSignature sig_debug_menu_icone[] = {
    {3, p_debug_menu_icone, "booleen", "Vrai si l'option porte une icône effectivement résolue"},
    {0}
};
/*  — __DebugTableCelluleEditable(champ, ligne, colonne) : editabilite
 * REELLE d'une cellule de Table (item Qt::ItemIsEditable ET vue pas en
 * NoEditTriggers). */
static const OwlParam p_debug_table_cellule_editable[] = {
    {"champ",   "tout",   "Champ Table dont on lit l'éditabilité d'une cellule."},
    {"ligne",   "entier", "Numéro de ligne 1-based."},
    {"colonne", "entier", "Numéro de colonne 1-based."},
    {0}
};
static const OwlSignature sig_debug_table_cellule_editable[] = {
    {3, p_debug_table_cellule_editable, "booleen",
     "Vrai si un double-clic ouvrirait un éditeur sur cette cellule"},
    {0}
};
/*  — __DebugTableCelluleCochable(champ, ligne, colonne) : l'utilisateur
 * peut-il basculer la case à cocher de la cellule (flag Qt::ItemIsUserCheckable
 * RÉEL). */
static const OwlParam p_debug_table_cellule_cochable[] = {
    {"champ",   "tout",   "Champ Table dont on lit la cochabilité d'une cellule."},
    {"ligne",   "entier", "Numéro de ligne 1-based."},
    {"colonne", "entier", "Numéro de colonne 1-based."},
    {0}
};
static const OwlSignature sig_debug_table_cellule_cochable[] = {
    {3, p_debug_table_cellule_cochable, "booleen",
     "Vrai si l'utilisateur peut basculer la case à cocher de cette cellule"},
    {0}
};
/*  — __DebugTableCelluleEtatCoche(champ, ligne, colonne) : état
 * d'affichage de la case à cocher (-1 absente, 0 décochée, 1 cochée). */
static const OwlParam p_debug_table_cellule_etat_coche[] = {
    {"champ",   "tout",   "Champ Table dont on lit l'état de la case d'une cellule."},
    {"ligne",   "entier", "Numéro de ligne 1-based."},
    {"colonne", "entier", "Numéro de colonne 1-based."},
    {0}
};
static const OwlSignature sig_debug_table_cellule_etat_coche[] = {
    {3, p_debug_table_cellule_etat_coche, "entier",
     "État de la case : -1 absente, 0 décochée visible, 1 cochée visible"},
    {0}
};
/*  — __DebugTableCelluleCadrage(champ, ligne, colonne, vertical) :
 * alignement RÉEL du contenu de la cellule (sentinel OWL), axe choisi par
 * `vertical`. */
static const OwlParam p_debug_table_cellule_cadrage[] = {
    {"champ",    "tout",    "Champ Table dont on lit l'alignement du contenu d'une cellule."},
    {"ligne",    "entier",  "Numéro de ligne 1-based."},
    {"colonne",  "entier",  "Numéro de colonne 1-based."},
    {"vertical", "booleen", "Vrai pour l'axe vertical (cadrageV), Faux pour l'horizontal (cadrageH)."},
    {0}
};
static const OwlSignature sig_debug_table_cellule_cadrage[] = {
    {4, p_debug_table_cellule_cadrage, "entier",
     "Alignement du contenu de la cellule : sentinel cadrageH ou cadrageV selon l'axe"},
    {0}
};
/*  — __DebugTableCelluleCaseCadrage(champ, ligne, colonne, quoi) :
 * position horizontale RÉELLE de l'indicateur de case d'une cellule booléenne. */
static const OwlParam p_debug_table_cellule_case_cadrage[] = {
    {"champ",   "tout",   "Champ Table dont on lit la position de la case d'une cellule."},
    {"ligne",   "entier", "Numéro de ligne 1-based."},
    {"colonne", "entier", "Numéro de colonne 1-based."},
    {"quoi",    "entier", "0 verdict (chGauche/chCentre/chDroite), 1 centre X relatif, 2 largeur cellule, 3 largeur case."},
    {0}
};
static const OwlSignature sig_debug_table_cellule_case_cadrage[] = {
    {4, p_debug_table_cellule_case_cadrage, "entier",
     "Position de l'indicateur de case : verdict sentinel ou mesure px selon `quoi`"},
    {0}
};
/*  — __DebugTableCelluleMasque(champ, ligne, colonne) : masque effectif
 * (forme canon) de l'éditeur transitoire d'une cellule de Table. */
static const OwlParam p_debug_table_cellule_masque[] = {
    {"champ",   "tout",   "Champ Table dont on lit le masque de l'éditeur d'une cellule."},
    {"ligne",   "entier", "Numéro de ligne 1-based."},
    {"colonne", "entier", "Numéro de colonne 1-based."},
    {0}
};
static const OwlSignature sig_debug_table_cellule_masque[] = {
    {3, p_debug_table_cellule_masque, "chaîne",
     "Masque de saisie posé sur l'éditeur de cette cellule, vide si aucun"},
    {0}
};
/*  — __DebugTableCelluleValideSaisie(champ, ligne, colonne, texte) :
 * Vrai ssi le validateur de l'éditeur transitoire juge `texte` acceptable. */
static const OwlParam p_debug_table_cellule_valide_saisie[] = {
    {"champ",   "tout",   "Champ Table dont on interroge le validateur de l'éditeur d'une cellule."},
    {"ligne",   "entier", "Numéro de ligne 1-based."},
    {"colonne", "entier", "Numéro de colonne 1-based."},
    {"texte",   "chaîne", "Texte candidat soumis au validateur de la cellule."},
    {0}
};
static const OwlSignature sig_debug_table_cellule_valide_saisie[] = {
    {4, p_debug_table_cellule_valide_saisie, "booleen",
     "Vrai si le validateur de cette cellule accepte le texte (Vrai si aucun validateur)"},
    {0}
};
/*  — __DebugTableCelluleTexteAffiche(champ, ligne, colonne) : texte
 * RENDU d'une cellule de Table (DisplayRole formate par le delegate), hors edition. */
static const OwlParam p_debug_table_cellule_texte_affiche[] = {
    {"champ",   "tout",   "Champ Table dont on lit le texte affiché d'une cellule."},
    {"ligne",   "entier", "Numéro de ligne 1-based."},
    {"colonne", "entier", "Numéro de colonne 1-based."},
    {0}
};
static const OwlSignature sig_debug_table_cellule_texte_affiche[] = {
    {3, p_debug_table_cellule_texte_affiche, "chaîne",
     "Texte tel que rendu par la cellule hors édition (format appliqué), vide si introuvable"},
    {0}
};
/*  — sondes test-only du déroulant permanent d'une cellule combo. */
static const OwlParam p_debug_table_cellule_combo_options[] = {
    {"champ",   "tout",   "Champ Table dont on lit les options du déroulant d'une cellule."},
    {"ligne",   "entier", "Numéro de ligne 1-based."},
    {"colonne", "entier", "Numéro de colonne 1-based."},
    {0}
};
static const OwlSignature sig_debug_table_cellule_combo_options[] = {
    {3, p_debug_table_cellule_combo_options, "chaîne",
     "Options du déroulant de cette cellule, jointes par saut de ligne, vide si aucun déroulant"},
    {0}
};
static const OwlParam p_debug_table_cellule_combo_selection[] = {
    {"champ",   "tout",   "Champ Table dont on lit la sélection du déroulant d'une cellule."},
    {"ligne",   "entier", "Numéro de ligne 1-based."},
    {"colonne", "entier", "Numéro de colonne 1-based."},
    {0}
};
static const OwlSignature sig_debug_table_cellule_combo_selection[] = {
    {3, p_debug_table_cellule_combo_selection, "chaîne",
     "Texte sélectionné du déroulant de cette cellule, vide si aucun déroulant ou aucune sélection"},
    {0}
};
/*  — sondes test-only du filtre checklist « valeurs distinctes ». */
static const OwlParam p_debug_table_filtre_in[] = {
    {"colonne",   "tout",   "Colonne de Table (forme TABLE.COL) où poser le filtre IN."},
    {"valeursRC", "chaîne", "Valeurs à retenir, jointes par RC (ensemble coché)."},
    {0}
};
static const OwlSignature sig_debug_table_filtre_in[] = {
    {2, p_debug_table_filtre_in, "rien", ""},
    {0}
};
static const OwlParam p_debug_table_colonne_visible[] = {
    {"colonne", "tout", "Colonne de Table (forme TABLE.COL) dont on lit les lignes visibles."},
    {0}
};
static const OwlSignature sig_debug_table_colonne_visible[] = {
    {1, p_debug_table_colonne_visible, "chaîne",
     "Valeurs de la colonne pour les lignes non masquées, jointes par RC"},
    {0}
};
static const OwlParam p_debug_table_valeurs_distinctes[] = {
    {"colonne", "tout", "Colonne de Table (forme TABLE.COL) dont on énumère les valeurs distinctes."},
    {0}
};
static const OwlSignature sig_debug_table_valeurs_distinctes[] = {
    {1, p_debug_table_valeurs_distinctes, "chaîne",
     "Valeurs distinctes (ordre de 1ère apparition, RC) ou vide au-delà du seuil"},
    {0}
};
static const OwlParam p_debug_table_filtre_type[] = {
    {"colonne", "tout", "Colonne de Table (forme TABLE.COL) dont on lit le type de filtre actif."},
    {0}
};
static const OwlSignature sig_debug_table_filtre_type[] = {
    {1, p_debug_table_filtre_type, "entier",
     "Type (constante filtre*) du filtre actif sur la colonne, 0 si aucun"},
    {0}
};
/*  — __DebugOmbreFlou(champ) : rayon de flou de l'ombre courante. */
static const OwlParam p_debug_ombre_flou[] = {
    {"champ", "tout", "Champ dont on lit le rayon de flou de l'ombre portée."},
    {0}
};
static const OwlSignature sig_debug_ombre_flou[] = {
    {1, p_debug_ombre_flou, "entier", "Rayon de flou de l'ombre courante (-1 si aucune)"},
    {0}
};
/*  — crochets de test du Champ Canevas (API interne). */
static const OwlParam p_debug_rend_canevas[] = {
    {"canevas",  "tout",   "Champ Canevas dont on pompe le rendu."},
    {"nbFrames", "entier", "Nombre de frames synchrones à déclencher."},
    {0}
};
static const OwlSignature sig_debug_rend_canevas[] = {
    {2, p_debug_rend_canevas, "entier", "Nombre de frames effectivement rendues"},
    {0}
};
static const OwlParam p_debug_canevas[] = {
    {"canevas", "tout", "Champ Canevas sonde."},
    {0}
};
static const OwlSignature sig_debug_canevas_ratio[] = {
    {1, p_debug_canevas, "r\xc3\xa9""el", "Ratio device/logique du backing"},
    {0}
};
static const OwlSignature sig_debug_canevas_largeur_backing[] = {
    {1, p_debug_canevas, "entier", "Largeur du backing en pixels device"},
    {0}
};
static const OwlSignature sig_debug_canevas_hauteur_backing[] = {
    {1, p_debug_canevas, "entier", "Hauteur du backing en pixels device"},
    {0}
};
static const OwlSignature sig_debug_police_handle_canevas[] = {
    {1, p_debug_canevas, "entier", "Identifiant de la police en cache (0 si aucune)"},
    {0}
};
/*  — __SimuleInteraction(champ, code) : pousse un evenement souris. */
static const OwlParam p_simule_interaction[] = {
    {"champ", "tout",   "Champ cible dont exercer l'event filter d'ombre."},
    {"code",  "entier", "0=survol, 1=quitte, 2=appui, 3=relache."},
    {0}
};
static const OwlSignature sig_simule_interaction[] = {
    {2, p_simule_interaction, "rien", ""},
    {0}
};
/*  — __DebugPositionImageBouton(champ) : entier E_PositionImageBouton
 * effectivement applique au bouton par le QProxyStyle (test-only). */
static const OwlParam p_debug_position_image_bouton[] = {
    {"champ", "tout", "Champ Bouton dont on lit la position d'image appliquee."},
    {0}
};
static const OwlSignature sig_debug_position_image_bouton[] = {
    {1, p_debug_position_image_bouton, "entier", "Position d'image appliquee (posBtnImage*)"},
    {0}
};
/*  — __DebugBoutonIconeSurvol(champ) : booleen indiquant qu'une icone
 * de survol est armee (event filter + icone stockee) sur le bouton (test-only). */
static const OwlParam p_debug_bouton_icone_survol[] = {
    {"champ", "tout", "Champ Bouton dont on verifie l'armement de l'icone de survol."},
    {0}
};
static const OwlSignature sig_debug_bouton_icone_survol[] = {
    {1, p_debug_bouton_icone_survol, "booleen", "Vrai si une icone de survol est armee"},
    {0}
};
/*  — __DebugBoutonCalendrier(champ) : booleen, Vrai si le bouton
 * calendrier est materialise (propriete activee ET type Date) (test-only). */
static const OwlParam p_debug_bouton_calendrier[] = {
    {"champ", "tout", "Champ de saisie dont on verifie la presence du bouton calendrier."},
    {0}
};
static const OwlSignature sig_debug_bouton_calendrier[] = {
    {1, p_debug_bouton_calendrier, "booleen", "Vrai si le bouton calendrier est arme"},
    {0}
};
/*  — __DebugBoutonCalendrierChoisir(champ, annee, mois, jour) : booleen,
 * simule la selection d'une date dans l'assistant (test-only). */
static const OwlParam p_debug_bouton_calendrier_choisir[] = {
    {"champ", "tout", "Champ de saisie dont l'assistant de date est declenche."},
    {"annee", "entier", "Annee de la date selectionnee."},
    {"mois", "entier", "Mois de la date selectionnee (1-12)."},
    {"jour", "entier", "Jour de la date selectionnee (1-31)."},
    {0}
};
static const OwlSignature sig_debug_bouton_calendrier_choisir[] = {
    {4, p_debug_bouton_calendrier_choisir, "booleen", "Vrai si le bouton est arme et la date appliquee"},
    {0}
};
/*  — __DebugCalendrierEtat(champ) : etat REEL du QCalendarWidget d'un
 * Champ Calendrier monte, descripteur
 * "sel=AAAAMMJJ|mois=AAAAMM|min=AAAAMMJJ|max=AAAAMMJJ|premierjour=N" (test-only). */
static const OwlParam p_debug_calendrier_etat[] = {
    {"champ", "tout", "Champ Calendrier dont on lit l'etat effectif du widget."},
    {0}
};
static const OwlSignature sig_debug_calendrier_etat[] = {
    {1, p_debug_calendrier_etat, "chaine", "Descripteur sel|mois|min|max|premierjour lu sur le widget"},
    {0}
};
/*  — __DebugAgendaEtat(champ) : plage visible REELLE du widget Agenda
 * monte, descripteur "debut=AAAAMMJJ|jours=N" (ou "mois" en vue mois) (test-only). */
static const OwlParam p_debug_agenda_etat[] = {
    {"champ", "tout", "Champ Agenda dont on lit la plage visible effective du widget."},
    {0}
};
static const OwlSignature sig_debug_agenda_etat[] = {
    {1, p_debug_agenda_etat, "chaine", "Descripteur debut=AAAAMMJJ|jours=N lu sur le widget"},
    {0}
};
/*  — __DebugAgendaStyle(champ) : style effectif du widget Agenda monte,
 * descripteur "header_h|time_col_w|card_radius" (test-only). */
static const OwlParam p_debug_agenda_style[] = {
    {"champ", "tout", "Champ Agenda dont on lit le style effectif du widget."},
    {0}
};
static const OwlSignature sig_debug_agenda_style[] = {
    {1, p_debug_agenda_style, "chaine", "Descripteur header_h|time_col_w|card_radius lu sur le widget"},
    {0}
};
/*  — __DebugAgendaMoisChrome(champ) : dimensions reelles de l'en-tete
 * compact de la vue mois, descripteur "entete_h|semcol_w" (test-only). */
static const OwlParam p_debug_agenda_mois_chrome[] = {
    {"champ", "tout", "Champ Agenda dont on lit l'en-tete compact de la vue mois du widget."},
    {0}
};
static const OwlSignature sig_debug_agenda_mois_chrome[] = {
    {1, p_debug_agenda_mois_chrome, "chaine", "Descripteur entete_h|semcol_w lu sur le widget"},
    {0}
};
/*  — __DebugAgendaMoisPixelJour(champ, date) : couleur de fond reellement
 * peinte pour un jour de la vue mois Agenda, echantillonnee sur un grab offscreen
 * (test-only). */
static const OwlParam p_debug_agenda_mois_pixel_jour[] = {
    {"champ", "tout", "Champ Agenda dont on echantillonne un jour de la vue mois du widget."},
    {"date",  "date", "Jour precis dont on echantillonne le pixel de fond peint."},
    {0}
};
static const OwlSignature sig_debug_agenda_mois_pixel_jour[] = {
    {2, p_debug_agenda_mois_pixel_jour, "entier", "Entier couleur du fond peint (-1 si hors page affichee)"},
    {0}
};
/*  — __DebugAgendaMoisSimuleThemeSombre(champ) : force un theme systeme
 * sombre sur le calendrier enfant de la vue mois (test-only). */
static const OwlParam p_debug_agenda_mois_simule_sombre[] = {
    {"champ", "tout", "Champ Agenda dont on force le theme sombre sur la vue mois du widget."},
    {0}
};
static const OwlSignature sig_debug_agenda_mois_simule_sombre[] = {
    {1, p_debug_agenda_mois_simule_sombre, "rien", "Aucun retour (effet de bord : base de palette sombre)"},
    {0}
};
/*  — __DebugAgendaResultatDeplacement(champ, pressPm, releasePm) :
 * resultat d'un DragMove simule (press->release en pour-mille de la hauteur de
 * la carte) sur le premier rendez-vous, descripteur "debutKey|finKey" (test-only). */
static const OwlParam p_debug_agenda_resultat_deplacement[] = {
    {"champ",     "tout",   "Champ Agenda dont on simule le deplacement du premier rendez-vous."},
    {"pressPm",   "entier", "Position verticale du point de saisie, en pour-mille de la hauteur de la carte."},
    {"releasePm", "entier", "Position verticale du point de relachement, en pour-mille de la hauteur de la carte."},
    {0}
};
static const OwlSignature sig_debug_agenda_resultat_deplacement[] = {
    {3, p_debug_agenda_resultat_deplacement, "chaine", "Descripteur debutKey|finKey de la position candidate"},
    {0}
};
/*  — __DebugAgendaCurseur(champ, posPm) : forme d'interaction resolue au
 * survol du premier rendez-vous, "resize"/"move"/"defaut" (test-only). */
static const OwlParam p_debug_agenda_curseur[] = {
    {"champ", "tout",   "Champ Agenda dont on resout la zone de survol du premier rendez-vous."},
    {"posPm", "entier", "Position verticale du point de survol, en pour-mille de la hauteur de la carte."},
    {0}
};
static const OwlSignature sig_debug_agenda_curseur[] = {
    {2, p_debug_agenda_curseur, "chaine", "Forme d'interaction resolue : resize, move ou defaut"},
    {0}
};
/*  — __DebugAgendaAimante(champ, nRawMin) : applique les deux fonctions
 * d'aimantation effectives du widget Agenda a une valeur brute en minutes,
 * descripteur "dep=N|dur=M" (test-only). */
static const OwlParam p_debug_agenda_aimante[] = {
    {"champ",   "tout",   "Champ Agenda dont on lit l'aimantation effective du widget."},
    {"nRawMin", "entier", "Valeur brute en minutes a aimanter (debut comme duree)."},
    {0}
};
static const OwlSignature sig_debug_agenda_aimante[] = {
    {2, p_debug_agenda_aimante, "chaine", "Descripteur dep=N|dur=M aimante par le widget"},
    {0}
};
/*  — __DebugAgendaClicNavigation(champ, sens) : simule un clic sur la
 * fleche de navigation peinte (sens<0 precedente, sens>0 suivante), descripteur
 * debut=AAAAMMJJ|jours=N de la plage resultante (test-only). */
static const OwlParam p_debug_agenda_clic_navigation[] = {
    {"champ", "tout",   "Champ Agenda dont on clique une fleche de navigation."},
    {"sens",  "entier", "Sens de navigation : valeur negative = periode precedente, positive = suivante."},
    {0}
};
static const OwlSignature sig_debug_agenda_clic_navigation[] = {
    {2, p_debug_agenda_clic_navigation, "chaine", "Descripteur debut=AAAAMMJJ|jours=N de la plage apres le clic"},
    {0}
};
/*  — crochets de test : emettent les signaux reels du widget pour
 * mesurer l'emission des events surSelectionJour / surAffichageMois. */
static const OwlParam p_debug_calendrier_simule_clic[] = {
    {"champ", "tout", "Champ Calendrier cible (reference ou nom)."},
    {"date",  "date", "Date du jour a cliquer (signal clicked synthetise)."},
    {0}
};
static const OwlSignature sig_debug_calendrier_simule_clic[] = {
    {2, p_debug_calendrier_simule_clic, "rien", NULL},
    {0}
};
static const OwlParam p_debug_calendrier_simule_mois[] = {
    {"champ",  "tout",   "Champ Calendrier cible (reference ou nom)."},
    {"annee",  "entier", "Annee du mois affiche (signal currentPageChanged)."},
    {"mois",   "entier", "Mois affiche (1-12)."},
    {0}
};
static const OwlSignature sig_debug_calendrier_simule_mois[] = {
    {3, p_debug_calendrier_simule_mois, "rien", NULL},
    {0}
};
/*  — mesures du rendu reel (locale, taille widget, min fenetre). */
static const OwlParam p_debug_calendrier_champ[] = {
    {"champ", "tout", "Champ Calendrier cible (reference ou nom)."},
    {0}
};
static const OwlSignature sig_debug_calendrier_locale[] = {
    {1, p_debug_calendrier_champ, "chaine", "Nom de la locale du widget (ex. fr_FR)"},
    {0}
};
static const OwlSignature sig_debug_calendrier_taille[] = {
    {1, p_debug_calendrier_champ, "chaine", "Taille du widget, descripteur largeur|hauteur"},
    {0}
};
static const OwlSignature sig_debug_fenetre_min_taille[] = {
    {0, NULL, "chaine", "Taille minimale de la fenetre courante, descripteur largeur|hauteur"},
    {0}
};
/*  — couleur de fond REELLEMENT PEINTE pour un jour precis, echantillonnee
 * sur un grab offscreen du widget (mesure le rendu, pas le store). */
static const OwlParam p_debug_calendrier_pixel_jour[] = {
    {"champ", "tout", "Champ Calendrier cible (reference ou nom)."},
    {"date",  "date", "Jour precis dont on echantillonne le pixel de fond peint."},
    {0}
};
static const OwlSignature sig_debug_calendrier_pixel_jour[] = {
    {2, p_debug_calendrier_pixel_jour, "entier", "Entier couleur du fond peint (-1 si hors page affichee)"},
    {0}
};
/*  — clavier : ToucheEnfoncee(code) / EnvoieTouche(code). */
/*  — enum source du param `touche` (defini plus bas avec les
 * constantes clavier). acceptsLiterals=true : le LSP suggere les touches
 * mais n'impose rien (Asc("X") et variables restent eligibles). */
static const OwlEnum E_touche;
static const OwlParam p_touche_enfoncee[] = {
    {"touche", "entier",
     "Code de la touche a tester (constante tk*/te* ou code ASCII via Asc(\"X\")).",
     .allowedBase=&E_touche, .acceptsLiterals=true},
    {0}
};
static const OwlSignature sig_touche_enfoncee[] = {
    {1, p_touche_enfoncee, "booleen",
     "Vrai si la touche est physiquement enfoncee a l'instant de l'appel."},
    {0}
};
static const OwlParam p_envoie_touche[] = {
    {"touche", "entier",
     "Code de la touche a injecter (constante tk*/te* ou code ASCII via Asc(\"X\")).",
     .allowedBase=&E_touche, .acceptsLiterals=true},
    {0}
};
static const OwlSignature sig_envoie_touche[] = {
    {1, p_envoie_touche, "rien", ""},
    {0}
};

/*  — PoliceCharge(chemin) : charge un fichier de police, renvoie sa
 * famille (ou chaine vide + erreur en cas d'echec). */
static const OwlParam p_police_charge[] = {
    {"chemin", "chaine", "Chemin du fichier de police (.ttf/.otf/.woff2) à charger."},
    {0}
};
static const OwlSignature sig_police_charge[] = {
    {1, p_police_charge, "chaine",
     "Nom de famille de la police chargée, ou chaîne vide en cas d'échec"},
    {0}
};
static const OwlSignature sig_ouvre[]  = {{-1, p_fen,    "tout","ValeurRenvoyee de la fenetre"}, {0}};
static const OwlSignature sig_close[]  = {{-1, p_close,  "",       ""}, {0}};
static const OwlSignature sig_demande_maj_ihm[] = {
    {0, NULL, "rien", "Execute l'evenement DemandeMiseAJour de la fenetre courante"},
    {0}};
static const OwlSignature sig_fin[]    = {{-1, p_fin,    "",       ""}, {0}};
/*  : formes discretes {1,2,3,4,5}. Les 3 params optionnels portant
 * un enum (E_toastDuree/E_CadrageV/E_CadrageH) restent autocompletes : le
 * snippet LSP choisit desormais la forme la plus RICHE (cf. lsp_handlers.c
 * build_native_snippet_skip), pas la plus courte. */
static const OwlParam p_sablier[] = {
    {"activation", "bool\xc3\xa9" "en", "Vrai active le sablier, Faux restitue le curseur pr\xc3\xa9" "c\xc3\xa9" "dent"},
    {0}
};
static const OwlSignature sig_sablier[] = {
    {0, NULL,      "rien", "active le sablier"},
    {1, p_sablier, "rien", "active (Vrai) ou restitue (Faux) le curseur"},
    {0}};

static const OwlSignature sig_toast[]  = {
    {1, p_toast, "", "message seul"},
    {2, p_toast, "", "message + duree"},
    {3, p_toast, "", "message + duree + cadrage vertical"},
    {4, p_toast, "", "message + duree + cadrage vertical + horizontal"},
    {5, p_toast, "", "message + duree + cadrages + couleur de fond"},
    {0}};

/* Champ Table — signatures canon. */
static const OwlParam p_table_add[]  = {
    {"table", "Champ Table", "Le Champ Table cible (référence ou nom)"},
    {"valeurs", "tout", "Une valeur par colonne (variadic)"},
    {0}
};
static const OwlParam p_table_insert[] = {
    {"table", "Champ Table", "Le Champ Table cible (référence ou nom)"},
    {"indice", "entier", "Optionnel : indice 1-based d'insertion (0 = debut, "
                         "-1 = avant la ligne en cours, > nb lignes = fin)"},
    {"valeurs", "tout", "Optionnel : une valeur par colonne (variadic)"},
    {0}
};
static const OwlParam p_table_rm[]   = {
    {"table", "Champ Table", "Le Champ Table cible (référence ou nom)"},
    {"ligne",   "entier",  "Numero de ligne 1-based"},
    {0}
};
static const OwlParam p_table_simple[] = {
    {"table", "Champ Table", "Le Champ Table cible (référence ou nom)"},
    {0}
};
/* Enums UI catalog exposés (cf src/ui_catalog.c) : référencés ici via
 * allowedBase pour que l'autocomplete LSP propose les bonnes valeurs
 * sur le param `info` / `type` / `option`. */
extern const OwlEnum E_ToInfo;
extern const OwlEnum E_TsInfo;
extern const OwlEnum E_TiXY;
extern const OwlEnum E_TaInfo;
extern const OwlEnum E_tdOperation;
extern const OwlEnum E_tdCibleRelative;
extern const OwlEnum E_FiltreType;

/*  — recherche* : type de recherche pour TableCherche. EN derives de
 * la convention OWL search* (canon muet sur les formes EN, invariant 3). */
static const char* const E_rechercheTable_values[] = {
    "rechercheIdentique", "rechercheCommencePar", "rechercheContient",
    "rechercheD\xc3\xa9" "faut", NULL
};
static const OwlEnum E_rechercheTable = {
    .name="rechercheTable", .nameAscii="rechercheTable", .nameEN="tableSearchMode",
    .category="UI",
    .descFR="Type de recherche pour TableCherche : identique, commence par, "
            "contient ou defaut (identique).",
    .descEN="Search mode for TableSearch: identical, starts with, contains or "
            "default (identical).",
    .values=E_rechercheTable_values, .combinable=false, .force_small_int=true
};

#define C_RCHT(nm, val, dfr, den, en) {nm, "UI", INTEGER_VAL(val), dfr, den, en}
static const OwlConstDef RECHERCHE_TABLE_CONSTS[] = {
    C_RCHT("rechercheIdentique", OWL_RCHT_IDENTIQUE,
        "TableCherche : la cellule doit etre egale a la valeur cherchee (defaut).",
        "TableSearch: the cell must equal the searched value (default).",
        "searchIdentical"),
    C_RCHT("rechercheCommencePar", OWL_RCHT_COMMENCE_PAR,
        "TableCherche : la cellule doit commencer par la valeur cherchee.",
        "TableSearch: the cell must start with the searched value.",
        "searchStartsWith"),
    C_RCHT("rechercheContient", OWL_RCHT_CONTIENT,
        "TableCherche : la cellule doit contenir la valeur cherchee.",
        "TableSearch: the cell must contain the searched value.",
        "searchContains"),
    C_RCHT("rechercheD\xc3\xa9" "faut", OWL_RCHT_DEFAUT,
        "TableCherche : recherche par defaut (equivalente a rechercheIdentique).",
        "TableSearch: default search (equivalent to searchIdentical).",
        "searchDefault"),
};

static const OwlParam p_table_cherche[] = {
    {"colonne", "tout", "Colonne de Table cible (forme TABLE.COL_X)"},
    {"valeur",  "tout", "Valeur cherchee"},
    {"type",    "entier", "Optionnel : rechercheIdentique (defaut)/CommencePar/Contient/Defaut",
     .allowedBase=&E_rechercheTable},
    {"ligne",   "entier", "Optionnel : ligne de depart 1-based"},
    {0}
};

static const OwlParam p_table_cherche_partout[] = {
    {"table",  "Champ Table", "Le Champ Table cible (référence ou nom)"},
    {"valeur", "tout", "Valeur cherchee dans toutes les colonnes"},
    {"type",   "entier", "Optionnel : rechercheContient (defaut)/Identique/CommencePar/Defaut",
     .allowedBase=&E_rechercheTable},
    {"ligne",  "entier", "Optionnel : ligne de depart 1-based"},
    {0}
};

static const OwlParam p_table_occ[] = {
    {"table", "Champ Table", "Le Champ Table cible (référence ou nom)"},
    {"info",    "entier",  "Optionnel : toTotal/toAffichee/toColonne/toVisible",
     .allowedBase=&E_ToInfo},
    {0}
};
static const OwlParam p_table_mod[] = {
    {"table", "Champ Table", "Le Champ Table cible (référence ou nom)"},
    {"ligne",   "entier",  "Numero de ligne 1-based"},
    {"valeurs", "tout", "Une valeur par colonne (variadic)"},
    {0}
};
static const OwlParam p_table_sel[] = {
    {"table", "Champ Table", "Le Champ Table cible (référence ou nom)"},
    {"ligne",   "entier",  "Numero de ligne 1-based"},
    {0}
};
static const OwlParam p_table_select_full[] = {
    {"table", "Champ Table", "Le Champ Table cible (référence ou nom)"},
    {"rang",    "entier",  "Optionnel : rang de selection (defaut 1)"},
    {"info",    "entier",  "Optionnel : tsLigne (defaut)/tsColonne/tsLigneCellule/tsColonneCellule",
     .allowedBase=&E_TsInfo},
    {0}
};
static const OwlParam p_table_sort[] = {
    {"table", "Champ Table", "Le Champ Table cible (référence ou nom)"},
    {"colonnes","chaîne", "Liste de '+/-NomColonne' (variadic). '-' = decroissant."},
    {0}
};
static const OwlParam p_table_filter[] = {
    {"colonne", "tout", "La colonne a filtrer (forme TABLE.COL)"},
    {"type",       "entier",  "Constante filtre*", .allowedBase=&E_FiltreType},
    {"valeur",     "tout", "Valeur du filtre (vide = retire le filtre)"},
    {0}
};
static const OwlParam p_table_disable_filter[] = {
    {"cible", "tout", "Le Champ Table (retire tous les filtres) ou une colonne (TABLE.COL)"},
    {0}
};
static const OwlParam p_table_saisie_loupe[] = {
    {"colonne", "tout", "La colonne a passer en saisie loupe (forme TABLE.COL)"},
    {"type",    "entier", "Optionnel : operateur filtre* (applique un filtre) ou "
                          "recherche* / rechercheDefaut (mode recherche, defaut)"},
    {"valeur",  "tout", "Optionnel : valeur initiale de la zone de saisie"},
    {0}
};
static const OwlParam p_table_filtered_col[] = {
    {"table", "Champ Table", "Le Champ Table cible (référence ou nom)"},
    {0}
};
static const OwlParam p_table_pos[] = {
    {"table", "Champ Table", "Le Champ Table cible (référence ou nom)"},
    {"indice",  "entier",  "Optionnel : ligne a afficher en premier"},
    {"option",  "entier",  "Optionnel : taPremier (defaut) ou taVisible",
     .allowedBase=&E_TaInfo},
    {0}
};
static const OwlParam p_table_xy[] = {
    {"table", "Champ Table", "Le Champ Table cible (référence ou nom)"},
    {"type",    "entier",  "tiNumLigne / tiNumColonne / tiNomColonne",
     .allowedBase=&E_TiXY},
    {"X",       "entier",  "Coord X pixel (relatif au champ)"},
    {"Y",       "entier",  "Coord Y pixel (relatif au champ)"},
    {0}
};
static const OwlSignature sig_table_add[]    = {
    {-1, p_table_add, "entier", "Indice 1-based de la ligne ajoutee, -1 sur erreur"},
    {0}
};
static const OwlSignature sig_table_insert[] = {{-1, p_table_insert, "", ""}, {0}};
static const OwlSignature sig_table_rm[]     = {{2,  p_table_rm,     "", ""}, {0}};
static const OwlSignature sig_table_simple[] = {{1,  p_table_simple, "", ""}, {0}};
static const OwlSignature sig_table_occ[]    = {
    {1, p_table_occ, "entier", "Nombre total de lignes"},
    {2, p_table_occ, "entier", "Nombre selon info"},
    {0}
};
static const OwlSignature sig_table_cherche[] = {
    {2, p_table_cherche, "entier", "Indice 1-based trouve ou -1"},
    {3, p_table_cherche, "entier", "+ Type de recherche"},
    {4, p_table_cherche, "entier", "+ Ligne de depart"},
    {0}
};
static const OwlSignature sig_table_cherche_partout[] = {
    {2, p_table_cherche_partout, "entier", "Indice 1-based trouve ou -1"},
    {3, p_table_cherche_partout, "entier", "+ Type de recherche"},
    {4, p_table_cherche_partout, "entier", "+ Ligne de depart"},
    {0}
};
static const OwlParam p_table_swap[] = {
    {"table", "Champ Table", "Le Champ Table cible (référence ou nom)"},
    {"indiceSource",      "entier", "Numero de ligne a echanger (1-based)"},
    {"indiceDestination", "entier", "Numero de ligne avec laquelle echanger (1-based)"},
    {0}
};
static const OwlParam p_table_deplace[] = {
    {"table",  "Champ Table", "Le Champ Table cible (référence ou nom)"},
    {"source", "entier", "Numero de ligne a deplacer (1-based, ou ligneSelectionnee)"},
    /* acceptsLiterals=true : destination accepte un indice entier libre
     * OU une cible relative tdXxx — le LSP propose les 2. */
    {"destination", "entier", "Indice 1-based destination ou cible relative (tdSuivant, tdPremier, ...)",
     &E_tdCibleRelative, NULL, .acceptsLiterals=true},
    {"operation",   "entier", "Optionnel : tdDeplace (defaut), tdEchange, tdAfficheDestination (combinables)",
     NULL, &E_tdOperation},
    {0}
};
static const OwlSignature sig_table_mod[]    = {{-1, p_table_mod,    "", ""}, {0}};
static const OwlSignature sig_table_swap[]   = {{3,  p_table_swap,   "", ""}, {0}};
static const OwlSignature sig_table_deplace[] = {
    {3, p_table_deplace, "entier", "Nouvel indice de la ligne deplacee"},
    {4, p_table_deplace, "entier", "+ Operation"},
    {0}
};
static const OwlSignature sig_table_sel[]    = {{2,  p_table_sel,    "", ""}, {0}};
static const OwlSignature sig_table_selN[]   = {
    {1, p_table_select_full, "entier", "Indice selectionne ou -1"},
    {2, p_table_select_full, "entier", "+ Rang"},
    {3, p_table_select_full, "entier", "+ Information a renvoyer"},
    {0}
};
static const OwlSignature sig_table_selOcc[] = {{1,  p_table_simple, "entier", "Nombre de lignes selectionnees"}, {0}};
static const OwlSignature sig_table_sort[]   = {{-1, p_table_sort,   "", ""}, {0}};
static const OwlSignature sig_table_filter[] = {{3,  p_table_filter, "", ""}, {0}};
static const OwlSignature sig_table_disable_filter[] = {{1, p_table_disable_filter, "", ""}, {0}};
static const OwlSignature sig_table_saisie_loupe[] = {
    {1, p_table_saisie_loupe, "", ""},
    {2, p_table_saisie_loupe, "", ""},
    {3, p_table_saisie_loupe, "", ""},
    {0}
};
static const OwlSignature sig_table_filtered_col[] = {
    {1, p_table_filtered_col, "cha\xc3\xae" "ne",
     "Colonnes filtrees (\"<col>;<type>;<valeur>\" par RC), \"\" si aucune"},
    {0}
};
static const OwlSignature sig_table_pos[]    = {
    {1, p_table_pos, "entier", "1ere ligne visible (getter)"},
    {2, p_table_pos, "entier", "Positionne a l'indice"},
    {3, p_table_pos, "entier", "+ Option"},
    {0}
};
static const OwlSignature sig_table_xy[]     = {{4,  p_table_xy,     "entier|chaîne", "Numero ligne/colonne ou nom"}, {0}};

/*  — export Excel / copie presse-papier. */
static const OwlParam p_table_vers_excel[] = {
    {"table",  "Champ Table", "Le Champ Table source (référence ou nom)"},
    {"chemin", "chaîne",      "Chemin du fichier .xlsx à créer"},
    {0}
};
static const OwlSignature sig_table_vers_excel[] = {
    {2, p_table_vers_excel, "booléen", "Vrai si le classeur a été écrit"}, {0}
};
static const OwlParam p_table_vers_pp[] = {
    {"table", "Champ Table", "Le Champ Table source (référence ou nom)"},
    {0}
};
static const OwlSignature sig_table_vers_pp[] = {
    {1, p_table_vers_pp, "booléen", "Vrai si le texte a été copié"}, {0}
};
static const OwlMethodBinding MB_Table_VersExcel[] = {
    {"ChampTable", "VersExcel", 2}, {"ChampTable", "ToExcel", 2},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Table_VersPressePapier[] = {
    {"ChampTable", "VersPressePapier", 1}, {"ChampTable", "ToClipboard", 1},
    {NULL, NULL, 0}
};

/* ====================================================================
 *  Champ Liste — V1 mono-colonne texte
 * ==================================================================== */

/* Accepte un Champ Liste OU un Champ Combo (la majorite des fonctions
 * ListeXXX operent sur les deux indifferemment via owl_ui_listcombo_*). */

/*  — items store headless pour Liste/Combo.
 *  — generalisation aux kinds SELECTEUR / INTERRUPTEUR / ZONE_REPETEE
 *            (meme bug : 0 retourne en mode headless apres N ajouts).
 *
 * Quand le widget Qt n'existe pas (mode headless ou pre-Ouvre), les natives
 * <Widget>Ajoute/Supprime/Occurrence/... doivent rester observables : un user
 * (ou un test) qui empile 3 items et lit Occurrence attend 3. Sans store,
 * owl_ui_<widget>_count retourne 0 (no-op no-widget) — c'est le bug d'origine.
 *
 * Le store est un ObjArray de Value, partage par tous les widgets concernes :
 *   - LISTE/COMBO/SELECTEUR/INTERRUPTEUR : chaque cellule = ObjString libelle.
 *   - ZONE_REPETEE : chaque cellule = NIL_VAL (placeholder ; la rep est
 *     materialisee Qt-side et on ne sait pas representer un sub-tree de
 *     widgets en headless ; seul le count importe pour Occurrence/Vide V1).
 *
 * Stockage : headless_store deja existant (ObjUiControl::headless_store ou
 * ObjUiControlInstance::headless_store) sous OWL_UI_LIST_ITEMS_KEY (defini
 * dans ui_decl.h pour partage avec vm.c). Le headless_store est trace par
 * le GC (cf. gc.c case OBJ_UI_CONTROL / OBJ_UI_CONTROL_INSTANCE), donc
 * l'ObjArray est rooted automatiquement.
 *
 * V1 : on stocke uniquement le texte affiche (Liste/Combo/Sel/Int). Les
 * valeurs memorisees / images / icones sont hors-scope du fallback (cf.
 * ticket  §"Hors-scope").
 *
 * Les entry points 'count' (lecture pure du store) sont definis dans
 * ui_decl.c — toujours compile, meme dans owl-cli sans GUI — pour eviter
 * de tirer stdlib_ui.c (GUI-only) comme dependance hard de vm.c. Leur nom
 * (owl_ui_headless_widget_items_count_*) est generique kind-agnostic. */

/* Materialise (si absent) le store d'items pour un ObjUiControlInstance.
 * Toujours retourne un ObjArray non-NULL. Kind-agnostic : la clef du store
 * est la meme pour tous les widgets a items. */

/* Variante ObjUiControl (raccourci global non-instancie). */

/* Lecture seule : retourne le store si materialise, NULL sinon. Pas de
 * side-effect. Utilise par les getters Occurrence/Vide (vm.c). */


/*  — store de lignes headless Table. Implementations des
 * helpers forward-declares avant les natives Table. Calque ZR :
 * une rep ObjInstance "nue" (structName=NULL) par ligne, champ indexe par
 * NOM de colonne, Value typee. */

/* Resout l'uici Table depuis l'arg receveur. NULL si pas une Table ou si la
 * reference n'est pas resolvable (l'erreur de type a deja ete posee par
 * table_arg_or_error cote caller). */

/* Construit une rep ObjInstance pour une ligne : pour chaque colonne declaree
 * (dans l'ordre), pose le champ <COL_Nom> = values[i] (Value d'origine typee),
 * ou chaine vide typee si la valeur manque (coherent ZR/). */





/* Reecrit la ligne Qt `row` (1-based) a partir de la rep du store, une chaine
 * par colonne declaree. Sert la reflexion widget d'un reordonnancement (swap)
 * ou le modele Qt n'a pas d'operation atomique dediee. */

/* Résout un nom de colonne (déjà accents strippés, casse-insensible) en index
 * 1-based dans la déclaration de la Table ; 0 si inconnu. Le nom déclaré est
 * normalisé de la même façon. */

/*  /  — pousse au widget une couleur de mise en forme deja
 * stockee cote store. Le store reste la source de verite (la relecture ne passe
 * jamais par Qt) : pur effet de bord d'affichage, silencieux des que la Table
 * n'a pas de widget monte.
 *
 * Trois receveurs possibles, distingues ici :
 *  - rep de ligne (store d'items) -> niveau ligne/cellule, indice retrouve par
 *    IDENTITE DE POINTEUR (une rep ne connait pas son rang, et un rang memorise
 *    deviendrait faux au premier TableSupprimeLigne / TableInsereLigne) ;
 *  - holder de colonne ($colfmt, ) -> niveau colonne, peint toute la
 *    colonne (lignes presentes + futures via persistance cote view). */

/*  — miroir GUI du set runtime `COL_X..MasqueSaisie` : pousse le masque
 * canon au widget (property col_mask_<col0> + delegate masquant). Le store OWL-side
 * reste la source de vérité du get ; ceci n'est que l'application à l'édition. */

/* owl_ui_headless_widget_items_count_uic / _uici : entry points exposes a vm.c,
 * definis dans ui_decl.c (toujours compile, contrairement a stdlib_ui.c).
 * Les helpers locaux ci-dessus (widget_items_store_peek_*) servent au code
 * GUI (fn_<widget>_* de ce fichier) ; ui_decl.c re-deroule la meme lecture
 * (acces direct au headless_store) cote CLI-friendly. */

/* Resout un argument widget-a-items en target dispatchable : soit widget Qt
 * (mode UI reelle), soit ObjArray items store (mode headless). Exactement
 * un des deux out est non-NULL en cas de succes.
 *
 * Kind-agnostic : k1 obligatoire, k2 optionnel (-1 si pas applicable). Liste
 * acceptee = {k1, k2}. Le humanKind sert au message d'erreur via le helper
 * resolve_widget_kinded.
 *
 * - create=true : materialise le store si necessaire (cas Ajoute/Insere).
 * - create=false : ne materialise pas (cas Occurrence/Cherche pure lecture).
 *   En lecture sans store materialise, items_out = NULL → caller retourne 0.
 *
 * Retourne true si la resolution kind+receiver est OK, false sinon (l'erreur
 * a deja ete emise par resolve_widget_kinded).
 *
 *  : generalise resolve_list_target (Liste/Combo only) en helper
 * partage Liste/Combo/Selecteur/Interrupteur/ZoneRepetee. */

/* Wrapper Liste/Combo (callers historiques ). */

/* Helper : convertit un Value en chaine UTF-8 transitoire. Retourne le
 * pointeur du ObjString cree (a garder en vie pendant l'appel Qt). */










/* Resout un indice canon : si == ligneSelectionnee (sentinel), retourne
 * la ligne courante, sinon retourne idx tel quel. */



/* ListeSelectOccurrence(liste [, rang]) :
 *   - 1 arg  : nombre d'elements selectionnes
 *   - 2 args : indice 1-based de la rang-eme ligne selectionnee (0 si invalide) */

/* ListeDeplaceLigne(liste, source, destination [, operation]) :
 * Source et destination supportent les indices entier 1-based, la constante
 * ligneSelectionnee, et (pour destination) les cibles relatives tdSuivant/etc. */


/* ListeSelect(liste [, indice]) :
 *   - 1 arg  : retourne l'indice 1-based de l'element selectionne (0 si rien).
 *   - 2 args : positionne la selection sur l'indice. */

static const OwlParam p_liste_simple[] = {
    {"liste", "tout", "Le Champ Liste cible (référence ou nom)"}, {0}
};
static const OwlParam p_liste_add[] = {
    {"liste",            "tout", "Le Champ Liste cible (référence ou nom)"},
    {"element",          "tout", "Optionnel : element a ajouter (converti en chaine)"},
    {"valeurMemorisee",  "tout", "Optionnel : valeur cachee associee (clef interne). Defaut : index 1-based."},
    {"cheminImage",      "chaine", "Optionnel : chemin de l'image (Liste Image)"},
    {0}
};
static const OwlParam p_liste_insere[] = {
    {"liste",            "tout", "Le Champ Liste cible (référence ou nom)"},
    {"indice",           "entier", "Indice 1-based de l'insertion"},
    {"element",          "tout", "Optionnel : element a inserer"},
    {"valeurMemorisee",  "tout", "Optionnel : valeur cachee. Defaut : index 1-based."},
    {"cheminImage",      "chaine", "Optionnel : chemin de l'image (Liste Image)"},
    {0}
};
static const OwlParam p_liste_rm[] = {
    {"liste",  "tout", "Le Champ Liste cible (référence ou nom)"},
    {"indice", "entier",  "Indice 1-based a supprimer"},
    {0}
};
static const OwlParam p_liste_modifie[] = {
    {"liste",            "tout", "Le Champ Liste cible (référence ou nom)"},
    {"indice",           "entier", "Indice 1-based a modifier"},
    {"element",          "tout", "Nouvelle valeur affichee"},
    {"valeurMemorisee",  "tout", "Optionnel : nouvelle valeur cachee"},
    {"cheminImage",      "chaine", "Optionnel : nouveau chemin d'image (Liste Image)"},
    {0}
};
static const OwlParam p_liste_cherche[] = {
    {"liste",  "tout", "Le Champ Liste cible (référence ou nom)"},
    {"valeur", "tout", "Valeur recherchee (match exact)"},
    {0}
};
static const OwlParam p_liste_trie[] = {
    {"liste", "tout", "Le Champ Liste cible (référence ou nom)"},
    {"ordre", "entier|chaîne", "Optionnel : entier (>=0=asc, <0=desc) ou chaine '+'/'-'"},
    {0}
};
static const OwlParam p_liste_select[] = {
    {"liste",  "tout", "Le Champ Liste cible (référence ou nom)"},
    {"indice", "entier",  "Optionnel : positionne la selection a cet indice"},
    {0}
};

static const OwlSignature sig_liste_simple[]  = {{1,  p_liste_simple,  "", ""}, {0}};
static const OwlSignature sig_liste_add[]     = {
    {1, p_liste_add, "", "Ligne vide"},
    {2, p_liste_add, "", "+ Element"},
    {3, p_liste_add, "", "+ Valeur memorisee"},
    {4, p_liste_add, "", "+ Chemin image"},
    {0}
};
static const OwlSignature sig_liste_insere[]  = {
    {2, p_liste_insere, "", "Indice + ligne vide"},
    {3, p_liste_insere, "", "+ Element"},
    {4, p_liste_insere, "", "+ Valeur memorisee"},
    {5, p_liste_insere, "", "+ Chemin image"},
    {0}
};
static const OwlSignature sig_liste_rm[]      = {{2,  p_liste_rm,      "", ""}, {0}};
static const OwlSignature sig_liste_modifie[] = {
    {3, p_liste_modifie, "", "Indice + element"},
    {4, p_liste_modifie, "", "+ Valeur memorisee"},
    {5, p_liste_modifie, "", "+ Chemin image"},
    {0}
};
static const OwlSignature sig_liste_cherche[] = {{2,  p_liste_cherche, "entier", "Indice 1-based ou -1"}, {0}};
static const OwlSignature sig_liste_occ[]     = {{1,  p_liste_simple,  "entier", "Nombre d'elements"}, {0}};
static const OwlSignature sig_liste_trie[]    = {
    {1, p_liste_trie, "", "Tri ascendant"},
    {2, p_liste_trie, "", "+ Ordre"},
    {0}
};
static const OwlSignature sig_liste_select[]  = {
    {1, p_liste_select, "entier", "Indice 1-based courant"},
    {2, p_liste_select, "entier", "Positionne la selection"},
    {0}
};

static const OwlParam p_liste_sel_idx[] = {
    {"liste",  "tout", "Le Champ Liste cible (référence ou nom)"},
    {"indice", "entier",  "Indice 1-based (ou ligneSelectionnee)"},
    {0}
};
static const OwlParam p_liste_sel_occ[] = {
    {"liste",  "tout", "Le Champ Liste cible (référence ou nom)"},
    {"rang",   "entier",  "Optionnel : rang 1-based dans les selections"},
    {0}
};
static const OwlParam p_liste_deplace[] = {
    {"liste",       "tout", "Le Champ Liste cible (référence ou nom)"},
    {"source",      "entier",  "Indice 1-based source (ou ligneSelectionnee)"},
    /* acceptsLiterals=true : destination accepte un indice entier libre
     * OU une cible relative tdXxx — le LSP propose les 2. */
    {"destination", "entier",  "Indice 1-based destination ou cible relative (tdSuivant, tdPremier, ...)",
     &E_tdCibleRelative, NULL, .acceptsLiterals=true},
    {"operation",   "entier",  "Optionnel : tdDeplace (defaut), tdEchange, tdAfficheDestination (combinables)",
     NULL, &E_tdOperation},
    {0}
};
static const OwlParam p_liste_info_xy[] = {
    {"liste", "tout", "Le Champ Liste cible (référence ou nom)"},
    {"type",  "entier",  "Type d'info (tiNumLigne)", .allowedBase=&E_TiXY},
    {"X",     "entier",  "Coord X pixel relatif au champ"},
    {"Y",     "entier",  "Coord Y pixel relatif au champ"},
    {0}
};

static const OwlSignature sig_liste_sel_idx[] = {{2,  p_liste_sel_idx, "", ""}, {0}};
static const OwlSignature sig_liste_sel_occ[] = {
    {1, p_liste_sel_occ, "entier", "Nombre de lignes selectionnees"},
    {2, p_liste_sel_occ, "entier", "Indice 1-based de la rang-eme selection"},
    {0}
};
static const OwlSignature sig_liste_deplace[] = {
    {3, p_liste_deplace, "entier", "Source + destination"},
    {4, p_liste_deplace, "entier", "+ Operation"},
    {0}
};
static const OwlSignature sig_liste_info_xy[] = {{4,  p_liste_info_xy, "entier", "Indice de ligne au point ou -1"}, {0}};

/* ====================================================================
 *  Champ Arbre — natives Arbre* (MVP Ajoute / SupprimeTout / Occurrence)
 * ==================================================================== */
static const OwlParam p_arbre_simple[] = {
    {"arbre", "tout", "Le Champ Arbre cible (référence ou nom)"}, {0}
};
static const OwlParam p_arbre_ajoute[] = {
    {"arbre",  "tout",   "Le Champ Arbre cible (référence ou nom)"},
    {"chemin", "chaîne", "Chemin du noeud, segments separes par une tabulation"},
    {"imageEnroulée", "tout", "Image du noeud a l'etat enroule : chaine icones.<nom> ou chemin de fichier, instance Icône, aDéfaut (image par defaut) ou Null (aucune icone)"},
    {"imageDéroulée", "tout", "Image du noeud a l'etat deroule : memes formes que imageEnroulée ; absente, reprend imageEnroulée"},
    {"identifiant", "chaîne", "Identifiant associe au noeud ajoute (vide par defaut). Relisible via ArbreRécupèreIdentifiant, adressable via ArbreID"},
    {"modeAjout", "entier", "Mode d'ajout : aAccepteDoublon autorise un homonyme (meme libelle au meme niveau)"},
    {0}
};
static const OwlSignature sig_arbre_ajoute[] = {
    {2, p_arbre_ajoute, "booleen", "Vrai si ajout reussi"},
    {3, p_arbre_ajoute, "booleen", "Vrai si ajout reussi"},
    {4, p_arbre_ajoute, "booleen", "Vrai si ajout reussi"},
    {5, p_arbre_ajoute, "booleen", "Vrai si ajout reussi"},
    {6, p_arbre_ajoute, "booleen", "Vrai si ajout reussi (homonyme cree avec aAccepteDoublon)"},
    {0}
};
static const OwlParam p_arbre_modifie[] = {
    {"arbre",   "tout",   "Le Champ Arbre cible (référence ou nom)"},
    {"chemin",  "chaîne", "Chemin du noeud a renommer, segments separes par une tabulation"},
    {"libelle", "chaîne", "Nouveau libelle du noeud"},
    {0}
};
static const OwlSignature sig_arbre_modifie[] = {{3, p_arbre_modifie, "booleen", "Vrai si le noeud existait et a ete renomme"}, {0}};

/* a* — mode d'iteration de ArbreRecupereFils (enum-contraint, cf sentinels.h).
 * EN derive de la convention OWL (canon muet sur les formes EN, invariant 3). */
static const char* const E_arbreIteration_values[] = {
    "aPremier", "aSuivant", NULL
};
static const OwlEnum E_arbreIteration = {
    .name="arbreIteration", .nameAscii="arbreIteration", .nameEN="treeIteration",
    .category="UI",
    .descFR="Mode de parcours de ArbreRecupereFils : premier fils (reinitialise "
            "le curseur) ou fils suivant.",
    .descEN="Iteration mode for TreeGiveChild: first child (resets the cursor) "
            "or next child.",
    .values=E_arbreIteration_values, .combinable=false
};
#define C_ARBRE_ITER(nm, en, val, dfr, den) {nm, "UI", INTEGER_VAL(val), dfr, den, en}
static const OwlConstDef ARBRE_ITER_CONSTS[] = {
    C_ARBRE_ITER("aPremier", "tvFirst", OWL_ARBRE_PREMIER,
        "ArbreRecupereFils : reinitialise le curseur et renvoie le 1er fils direct du noeud.",
        "TreeGiveChild: resets the cursor and returns the first direct child of the node."),
    C_ARBRE_ITER("aSuivant", "tvNext", OWL_ARBRE_SUIVANT,
        "ArbreRecupereFils : renvoie le fils direct suivant, chaine vide une fois les fils epuises.",
        "TreeGiveChild: returns the next direct child, empty string once the children are exhausted."),
};

/* a* — etat pli/depli d'un noeud (retour de ArbreEtat). Valeur de retour pure :
 * aucun param ne la consomme en entree, donc pas d'OwlEnum (qui ne sert qu'au
 * filtre LSP / validation d'argument), seulement les constantes — cf.
 * KEY_CONSTS / FSEL_CONSTS, memes constantes de retour sans enum.
 * Formes EN canon (prefixe tv, TreeView) issues de la doc TreeStatus. */
#define C_ARBRE_ETAT(nm, en, val, dfr, den) {nm, "UI", INTEGER_VAL(val), dfr, den, en}
static const OwlConstDef ARBRE_ETAT_CONSTS[] = {
    C_ARBRE_ETAT("aEnroul\xc3\xa9", "tvCollapse", OWL_ARBRE_ENROULE,
        "ArbreEtat : le noeud est enroule (plie) ; etat par defaut d'un noeud.",
        "TreeStatus: the node is collapsed (folded); a node's default state."),
    C_ARBRE_ETAT("aD\xc3\xa9roul\xc3\xa9", "tvExpand", OWL_ARBRE_DEROULE,
        "ArbreEtat : le noeud est deroule (deplie).",
        "TreeStatus: the node is expanded (unfolded)."),
    C_ARBRE_ETAT("aErreur", "tvError", OWL_ARBRE_ERREUR,
        "ArbreEtat : le noeud designe n'existe pas.",
        "TreeStatus: the addressed node does not exist."),
};

/* a* — image par defaut d'un noeud, argument image de ArbreAjoute
 * (imageEnroulée / imageDéroulée). Sentinelle pure (aucun enum : seul un
 * argument la consomme, pas de filtre LSP dedie). Forme EN canon tvDefault
 * sourcee de la doc TreeAdd en ligne (3018012). */
#define C_ARBRE_IMG(nm, en, val, dfr, den) {nm, "UI", INTEGER_VAL(val), dfr, den, en}
static const OwlConstDef ARBRE_IMAGE_CONSTS[] = {
    C_ARBRE_IMG("aD\xc3\xa9" "faut", "tvDefault", OWL_ARBRE_IMAGE_DEFAUT,
        "ArbreAjoute : image par defaut du noeud (icone dossier pour un noeud a fils, aucune icone pour une feuille).",
        "TreeAdd: the node's default image (folder icon for a node with children, no icon for a leaf)."),
};

/* a* — mode d'ajout d'un noeud, 6e argument de ArbreAjoute. Sentinelle pure
 * (aucun enum : seul un argument la consomme). Forme EN canon tvAcceptDuplicate
 * sourcee de la doc TreeAdd en ligne (3018012). */
#define C_ARBRE_ADD(nm, en, val, dfr, den) {nm, "UI", INTEGER_VAL(val), dfr, den, en}
static const OwlConstDef ARBRE_ADD_CONSTS[] = {
    C_ARBRE_ADD("aAccepteDoublon", "tvAcceptDuplicate", OWL_ARBRE_ACCEPTE_DOUBLON,
        "ArbreAjoute : autorise un homonyme (meme libelle au meme niveau). Le second ajout cree un noeud distinct au lieu d'etre ignore ; ArbreID permet ensuite de les distinguer.",
        "TreeAdd: allows a homonym (same label at the same level). The second add creates a distinct node instead of being ignored; TreeID then tells them apart."),
};
static const OwlParam p_arbre_insere[] = {
    {"arbre",       "tout",   "Le Champ Arbre cible (référence ou nom)"},
    {"cheminFrere", "chaîne", "Chemin du noeud frere existant, segments separes par une tabulation"},
    {"nomFeuille",  "chaîne", "Libelle de la nouvelle feuille a inserer apres le frere"},
    {0}
};
static const OwlSignature sig_arbre_insere[] = {{3, p_arbre_insere, "booleen", "Vrai si insere, Faux si le chemin frere n'existe pas"}, {0}};
static const OwlParam p_arbre_recupere_fils[] = {
    {"arbre",  "tout",   "Le Champ Arbre cible (référence ou nom)"},
    {"chemin", "chaîne", "Chemin du noeud parent, segments separes par une tabulation ; vide pour la racine"},
    {"mode",   "entier", "aPremier (1er fils, reinitialise le curseur) ou aSuivant (fils suivant)",
     .allowedBase=&E_arbreIteration},
    {0}
};
static const OwlSignature sig_arbre_recupere_fils[] = {{3, p_arbre_recupere_fils, "chaine", "Libelle du fils direct, chaine vide une fois epuise ou si le noeud n'a aucun fils"}, {0}};
static const OwlSignature sig_arbre_simple[] = {{1, p_arbre_simple, "booleen", "Vrai si reussi"}, {0}};
static const OwlSignature sig_arbre_occ[]    = {{1, p_arbre_simple, "entier", "Nombre total de noeuds"}, {0}};
/* Natives d'adressage (Supprime / SelectPlus / SelectMoins) : (arbre, chemin).
 * Tableau dedie pour ne pas exposer les parametres image/identifiant de
 * p_arbre_ajoute ; le chemin peut etre qualifie par ArbreID. */
static const OwlParam p_arbre_chemin[] = {
    {"arbre",  "tout",   "Le Champ Arbre cible (référence ou nom)"},
    {"chemin", "chaîne", "Chemin du noeud (segments separes par une tabulation), eventuellement qualifie par ArbreID"},
    {0}
};
static const OwlSignature sig_arbre_select_path[] = {{2, p_arbre_chemin, "booleen", "Vrai si l'operation a reussi"}, {0}};
static const OwlParam p_arbre_cherche[] = {
    {"arbre",   "tout",   "Le Champ Arbre cible (référence ou nom)"},
    {"element", "chaîne", "Libelle exact (sensible a la casse) du noeud ou de la feuille a rechercher"},
    {0}
};
static const OwlSignature sig_arbre_cherche[] = {{2, p_arbre_cherche, "chaine", "Chemin complet TAB-separe du 1er element trouve, chaine vide si aucun"}, {0}};
static const OwlSignature sig_arbre_trie[] = {{1, p_arbre_simple, "booleen", "Vrai (y compris sur un arbre vide ou a un seul noeud)"}, {0}};
static const OwlSignature sig_arbre_select_occ[]  = {{1, p_arbre_simple, "entier", "Nombre d'elements selectionnes (0 si aucun)"}, {0}};
static const OwlParam p_arbre_select_rang[] = {
    {"arbre",    "tout",    "Le Champ Arbre cible (référence ou nom)"},
    {"doublons", "booléen", "Reserve a la desambiguisation par identifiant (seul Faux est traite)"},
    {"rang",     "entier",  "Rang 1-based de l'element selectionne, dans l'ordre d'ajout a la selection"},
    {0}
};
static const OwlSignature sig_arbre_select[] = {
    {1, p_arbre_simple,      "chaine", "Chemin TAB-separe du 1er element selectionne, chaine vide si aucun"},
    {3, p_arbre_select_rang, "chaine", "Chemin TAB-separe du rang-ieme element selectionne, chaine vide si le rang est hors bornes"},
    {0}};
static const OwlParam p_arbre_noeud[] = {
    {"arbre", "tout",   "Le Champ Arbre cible (référence ou nom)"},
    {"noeud", "chaîne", "Chemin du noeud, segments separes par une tabulation"},
    {0}
};
static const OwlSignature sig_arbre_etat_set[] = {{2, p_arbre_noeud, "booleen", "Vrai si le noeud existe, Faux sinon (etat inchange)"}, {0}};
static const OwlSignature sig_arbre_etat_get[] = {{2, p_arbre_noeud, "entier", "aEnroulé, aDéroulé, ou aErreur si le noeud n'existe pas"}, {0}};
static const OwlParam p_arbre_id[] = {
    {"identifiant", "chaîne", "Identifiant d'un noeud a adresser"},
    {0}
};
static const OwlSignature sig_arbre_id[] = {{1, p_arbre_id, "chaine", "Fragment de chemin a concatener a un segment pour designer le noeud portant cet identifiant"}, {0}};
static const OwlParam p_arbre_recupere_id[] = {
    {"arbre",  "tout",   "Le Champ Arbre cible (référence ou nom)"},
    {"chemin", "chaîne", "Chemin du noeud (segments separes par une tabulation), eventuellement qualifie par ArbreID"},
    {0}
};
static const OwlSignature sig_arbre_recupere_id[] = {{2, p_arbre_recupere_id, "chaine", "Identifiant du noeud, chaine vide s'il n'en a aucun ou si le chemin est introuvable"}, {0}};

/* ====================================================================
 *  Champ Combo — natives Combo-specifiques (ComboFerme / ComboOuvre)
 * ==================================================================== */




static const OwlParam p_combo_simple[] = {
    {"combo", "tout", "Le Champ Combo cible (référence ou nom)"},
    {0}
};
static const OwlSignature sig_combo_simple[] = {{1, p_combo_simple, "", ""}, {0}};

static const OwlMethodBinding MB_Combo_Ouvre[] = {
    {"ChampCombo", "Ouvre", 1}, {"ChampCombo", "Open", 1}, {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Combo_Ferme[] = {
    {"ChampCombo", "Ferme", 1}, {"ChampCombo", "Close", 1}, {NULL, NULL, 0}
};

/* Method bindings : LISTE_X..Ajoute(...) / .Add(...) etc.
 * arity = receveur + n params. Le receveur est args[0] cote fn_liste_*. */
/* MB pour ListeXXX : double-binding ChampListe + ChampCombo, le dispatch
 * runtime via owl_ui_listcombo_* fait le bon backend selon le receiver. */
static const OwlMethodBinding MB_Liste_Ajoute[] = {
    {"ChampListe", "Ajoute", -1}, {"ChampListe", "Add", -1},
    {"ChampCombo", "Ajoute", -1}, {"ChampCombo", "Add", -1},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Liste_Insere[] = {
    {"ChampListe", "Ins\xc3\xa8re", -1}, {"ChampListe", "Insere", -1},
    {"ChampListe", "Insert", -1},
    {"ChampCombo", "Ins\xc3\xa8re", -1}, {"ChampCombo", "Insere", -1},
    {"ChampCombo", "Insert", -1},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Liste_Supprime[] = {
    {"ChampListe", "Supprime", 2}, {"ChampListe", "Delete", 2},
    {"ChampCombo", "Supprime", 2}, {"ChampCombo", "Delete", 2},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Liste_SupprimeTout[] = {
    {"ChampListe", "SupprimeTout", 1}, {"ChampListe", "DeleteAll", 1},
    {"ChampCombo", "SupprimeTout", 1}, {"ChampCombo", "DeleteAll", 1},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Liste_Modifie[] = {
    {"ChampListe", "Modifie", -1}, {"ChampListe", "Modify", -1},
    {"ChampCombo", "Modifie", -1}, {"ChampCombo", "Modify", -1},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Liste_Affiche[] = {
    {"ChampListe", "Affiche", 1}, {"ChampListe", "Display", 1},
    {"ChampCombo", "Affiche", 1}, {"ChampCombo", "Display", 1},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Liste_Cherche[] = {
    {"ChampListe", "Cherche", 2}, {"ChampListe", "Seek", 2},
    {"ChampCombo", "Cherche", 2}, {"ChampCombo", "Seek", 2},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Liste_Occurrence[] = {
    {"ChampListe", "Occurrence", 1}, {"ChampListe", "Count", 1},
    {"ChampCombo", "Occurrence", 1}, {"ChampCombo", "Count", 1},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Liste_Trie[] = {
    {"ChampListe", "Trie", -1}, {"ChampListe", "Sort", -1},
    {"ChampCombo", "Trie", -1}, {"ChampCombo", "Sort", -1},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Liste_Select[] = {
    {"ChampListe", "Select", -1}, {"ChampListe", "Selected", -1},
    {"ChampCombo", "Select", -1}, {"ChampCombo", "Selected", -1},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Liste_SelectPlus[] = {
    {"ChampListe", "SelectPlus", 2}, {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Liste_SelectMoins[] = {
    {"ChampListe", "SelectMoins", 2}, {"ChampListe", "SelectMinus", 2},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Liste_SelectOccurrence[] = {
    {"ChampListe", "SelectOccurrence", -1}, {"ChampListe", "SelectCount", -1},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Liste_DeplaceLigne[] = {
    {"ChampListe", "D\xc3\xa9placeLigne", -1}, {"ChampListe", "DeplaceLigne", -1},
    {"ChampListe", "MoveLine", -1}, {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Liste_InfoXY[] = {
    {"ChampListe", "InfoXY", 4}, {NULL, NULL, 0}
};

/* ====================================================================
 *  Champ Selecteur — natives Selecteur*
 * ==================================================================== */

/*  cleanup : selecteur_arg_or_error retire (code mort post-refactor).
 * Les natives fn_selecteur_* utilisent directement resolve_widget_items_target. */





static const OwlParam p_sel_simple[] = {
    {"selecteur", "tout", "Le Champ Selecteur cible"}, {0}
};
static const OwlParam p_sel_add[] = {
    {"selecteur",  "tout",   "Le Champ Selecteur cible"},
    {"libelle",    "chaine", "Libelle de l'option a ajouter"},
    {"sousLibelle","chaine", "Optionnel : sous-libelle"},
    {"image",      "chaine", "Optionnel : chemin de l'icone (modes Vista)"},
    {0}
};
static const OwlParam p_sel_insere[] = {
    {"selecteur",  "tout",   "Le Champ Selecteur cible"},
    {"indice",     "entier", "Indice 1-based d'insertion"},
    {"libelle",    "chaine", "Libelle de l'option a ajouter"},
    {"sousLibelle","chaine", "Optionnel : sous-libelle"},
    {"image",      "chaine", "Optionnel : chemin de l'icone (modes Vista)"},
    {0}
};
static const OwlParam p_sel_rm[] = {
    {"selecteur", "tout",   "Le Champ Selecteur cible"},
    {"indice",    "entier", "Indice 1-based a supprimer"},
    {0}
};

static const OwlSignature sig_sel_add[]    = {
    {2, p_sel_add, "entier", "Libelle, indice 1-based ajoute"},
    {3, p_sel_add, "entier", "+ Sous-libelle"},
    {4, p_sel_add, "entier", "+ Image"},
    {0}
};
static const OwlSignature sig_sel_insere[] = {
    {3, p_sel_insere, "entier", "Indice + libelle, indice 1-based insere"},
    {4, p_sel_insere, "entier", "+ Sous-libelle"},
    {5, p_sel_insere, "entier", "+ Image"},
    {0}
};
static const OwlSignature sig_sel_rm[]     = {{2,  p_sel_rm,     "", ""}, {0}};
static const OwlSignature sig_sel_occ[]    = {{1,  p_sel_simple, "entier", "Nombre d'options"}, {0}};

static const OwlMethodBinding MB_Sel_Ajoute[] = {
    {"ChampSelecteur", "Ajoute", -1}, {"ChampSelecteur", "Add", -1},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Sel_Insere[] = {
    {"ChampSelecteur", "Ins\xc3\xa8re", -1}, {"ChampSelecteur", "Insere", -1},
    {"ChampSelecteur", "Insert", -1}, {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Sel_Supprime[] = {
    {"ChampSelecteur", "Supprime", 2}, {"ChampSelecteur", "Delete", 2},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Sel_Occurrence[] = {
    {"ChampSelecteur", "Occurrence", 1}, {"ChampSelecteur", "Count", 1},
    {NULL, NULL, 0}
};

/* ====================================================================
 *  Champ Interrupteur — natives Interrupteur*
 * ==================================================================== */

/*  cleanup : interrupteur_arg_or_error retire (code mort post-refactor).
 * Les natives fn_interrupteur_* utilisent directement resolve_widget_items_target. */





static const OwlParam p_int_simple[] = {
    {"interrupteur", "tout", "Le Champ Interrupteur cible"}, {0}
};
static const OwlParam p_int_add[] = {
    {"interrupteur",  "tout",   "Le Champ Interrupteur cible"},
    {"libelle",       "chaine", "Libelle de l'option"},
    {"sousLibelle",   "chaine", "Optionnel : sous-libelle"},
    {"image",         "chaine", "Optionnel : chemin de l'icone"},
    {0}
};
static const OwlParam p_int_insere[] = {
    {"interrupteur",  "tout",   "Le Champ Interrupteur cible"},
    {"indice",        "entier", "Indice 1-based"},
    {"libelle",       "chaine", "Libelle"},
    {"sousLibelle",   "chaine", "Optionnel"},
    {"image",         "chaine", "Optionnel"},
    {0}
};
static const OwlParam p_int_rm[] = {
    {"interrupteur",  "tout",   "Le Champ Interrupteur cible"},
    {"indice",        "entier", "Indice 1-based"},
    {0}
};

static const OwlSignature sig_int_add[]    = {
    {2, p_int_add, "entier", "Libelle, indice 1-based ajoute"},
    {3, p_int_add, "entier", "+ Sous-libelle"},
    {4, p_int_add, "entier", "+ Image"},
    {0}
};
static const OwlSignature sig_int_insere[] = {
    {3, p_int_insere, "entier", "Indice + libelle, indice 1-based insere"},
    {4, p_int_insere, "entier", "+ Sous-libelle"},
    {5, p_int_insere, "entier", "+ Image"},
    {0}
};
static const OwlSignature sig_int_rm[]     = {{2,  p_int_rm,     "", ""}, {0}};
static const OwlSignature sig_int_occ[]    = {{1,  p_int_simple, "entier", "Nombre d'options"}, {0}};

static const OwlMethodBinding MB_Int_Ajoute[] = {
    {"ChampInterrupteur", "Ajoute", -1}, {"ChampInterrupteur", "Add", -1},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Int_Insere[] = {
    {"ChampInterrupteur", "Ins\xc3\xa8re", -1}, {"ChampInterrupteur", "Insere", -1},
    {"ChampInterrupteur", "Insert", -1}, {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Int_Supprime[] = {
    {"ChampInterrupteur", "Supprime", 2}, {"ChampInterrupteur", "Delete", 2},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Int_Occurrence[] = {
    {"ChampInterrupteur", "Occurrence", 1}, {"ChampInterrupteur", "Count", 1},
    {NULL, NULL, 0}
};


/* Appele par open_window apres la creation du widget ZR. Scanne decl pour
 * trouver les sous-decls dont parent_name == zr_name et les memorise. */

/* Verifie si un nom est celui d'une ZR dans decl (utilise au filtre
 * d'open_window pour skip les enfants qui appartiennent au template). */

/* ZR arg helper. */

/* Construit une nouvelle repetition : cree un Conteneur, instancie chaque
 * sous-decl du template via build_control comme enfant, ajoute la rep au
 * ZR widget. Retourne l'indice 1-based. */
/* Construit le QWidget rep + ses sub-widgets sans encore l'inserer dans
 * la ZR. Le caller decide (append vs insert at idx). Retourne le widget
 * ou NULL si echec. */

/* Track une rep dans rt->reps[] a l'indice idx_1based (1-based, decalage
 * a droite si insertion mid-list). idx_1based = 0 ou > count+1 → append. */


/* Trigger surAffichageLigne(indice) sur la rep nouvellement creee. La
 * procedure utilisateur recoit l'indice 1-based. */

/*  — modele de rep headless ZR.
 *
 * En GUI une rep est un sous-arbre de QWidgets clones du template ; en
 * headless on ne monte aucun widget. Pour rendre `ZR[i].champ` (get ET set)
 * fonctionnel hors fenetre Qt (FinInitialisation, owl test), chaque rep
 * headless est un ObjInstance "nu" (structName=NULL) dont les champs sont
 * indexes par NOM de sous-controle (LIB_Num, SAI_Valeur, ...). Pre-seede
 * a "" pour que la lecture d'une cellule jamais ecrite rende une chaine
 * vide typee (coherent ), pas Nul. Stocke dans le meme ObjArray que
 * le compteur headless (OWL_UI_LIST_ITEMS_KEY) : ObjInstance par ligne au
 * lieu du NIL_VAL placeholder. Le count (donc Occurrence) reste inchange.
 *
 * Les noms de template viennent du decl fenetre owner : sous-controles dont
 * parent_name == nom de la ZR. */

/*  — hook OP_STRUCT_SET : coerce la valeur ecrite dans une cellule
 * de rep ZR selon le contrat de valeur de son sous-controle. Seules les reps
 * taggees `$zrsrc` (donc ZR headless, jamais une rep Table ni un struct user)
 * sont concernees. Le sous-controle nomme `field` est retrouve dans le decl
 * fenetre via la back-ref uici ; une Saisie coerce sa cellule en chaine
 * (parite stricte SAI..Valeur ). Tout autre kind (Libelle, etc.) :
 * valeur inchangee (le Libelle est deja chaine par seed). */

/*  — propriete par defaut d'un kind de control (lookup CONTROL_KINDS).
 * Saisie -> "Valeur", Libelle/Bouton -> "Libelle". NULL si pas de prop par
 * defaut scalaire. */

/*  — hook OP_STRUCT_GET (et SET) : materialise PARESSEUSEMENT la
 * cellule `field` d'une rep ZR headless en ObjUiControl (widget==NULL), dont
 * le headless_store devient le store de props par cellule. Garde stricte :
 * rep taggee `$zrsrc` ET uici source de kind ZoneRepetee ET `field` matchant
 * un sous-controle de la ZR. Idempotent (renvoie l'ObjUiControl existant si
 * deja materialise). Sinon : seed la prop par defaut avec le scalaire courant
 * (preserve la valeur  sous ..Valeur), remplace le champ dans la rep.
 * Retourne NIL_VAL si pas une cellule ZR -> le caller retombe sur table_get. */


/*  (ZR) +  (Table) — hook d'indexation widget[i] sur instance
 * ( / ). Resout le proxy de rep de ligne :
 *   - ZR en GUI (uici->widget) : ObjUiControl(CONTAINER) sur le QWidget rep,
 *     comme l'ancienne branche ZR de selecteur_get_subitem (parite stricte).
 *   - ZR headless : l'ObjInstance rep du store d'items.
 *   - Table : toujours l'ObjInstance rep du store d'items (le store est peuple
 *     par TableAjouteLigne/ModifieLigne dans les deux modes ; le widget Qt
 *     reste source de verite pour l'affichage, mais la lecture cellule par
 *     programme passe par la rep headless, champ indexe par nom de colonne).
 * Retourne NIL_VAL si kind non gere, idx hors-bornes, ou rep absente. */

/* Insere une repetition vide a l'indice idx_1based. Pour V1 simple : on
 * construit normalement (append en fin) puis on permute si idx != count.
 * Plus efficace serait insertRep direct cote Qt, mais on perdrait la
 * symetrie de zr_build_one_rep. */





static const OwlParam p_zr_simple[] = {
    {"zr", "tout", "Le Champ ZoneRepetee cible"}, {0}
};
static const OwlParam p_zr_insere[] = {
    {"zr",     "tout",   "Le Champ ZoneRepetee cible"},
    {"indice", "entier", "Indice 1-based"},
    {0}
};
static const OwlParam p_zr_rm[] = {
    {"zr",     "tout",   "Le Champ ZoneRepetee cible"},
    {"indice", "entier", "Indice 1-based de la repetition a supprimer"},
    {0}
};
static const OwlParam p_zr_select[] = {
    {"zr",   "tout",   "Le Champ ZoneRepetee cible"},
    {"rang", "entier", "Optionnel : rang 1-based dans les repetitions selectionnees"},
    {0}
};
static const OwlParam p_zr_sel_idx[] = {
    {"zr",     "tout",   "Le Champ ZoneRepetee cible"},
    {"indice", "entier", "Indice 1-based de la repetition"},
    {0}
};
static const OwlSignature sig_zr_simple[] = {{1, p_zr_simple, "entier", "Indice ou 0"}, {0}};
static const OwlSignature sig_zr_void[]   = {{1, p_zr_simple, "", ""}, {0}};
static const OwlSignature sig_zr_insere[] = {{2, p_zr_insere, "entier", "Indice 1-based ajoute"}, {0}};
static const OwlSignature sig_zr_rm[]     = {{2, p_zr_rm,     "booleen", "Vrai si succes"}, {0}};
static const OwlSignature sig_zr_select[] = {
    {1, p_zr_select, "entier", "Indice 1-based de la repetition selectionnee (0 si aucune)"},
    {2, p_zr_select, "entier", "Indice de la rang-eme repetition selectionnee (0 si aucune)"},
    {0}
};
static const OwlSignature sig_zr_sel_idx[]  = {{2, p_zr_sel_idx, "", ""}, {0}};
static const OwlSignature sig_zr_sel_occ[]  = {{1, p_zr_simple, "entier", "Nombre de repetitions selectionnees"}, {0}};

static const OwlMethodBinding MB_Zr_AjouteLigne[] = {
    {"ChampZoneRepetee", "AjouteLigne", 1}, {"ChampZoneRepetee", "AddLine", 1},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Zr_Insere[] = {
    {"ChampZoneRepetee", "Ins\xc3\xa8re", 2}, {"ChampZoneRepetee", "Insere", 2},
    {"ChampZoneRepetee", "Insert", 2}, {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Zr_Supprime[] = {
    {"ChampZoneRepetee", "Supprime", 2}, {"ChampZoneRepetee", "Delete", 2},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Zr_SupprimeTout[] = {
    {"ChampZoneRepetee", "SupprimeTout", 1}, {"ChampZoneRepetee", "DeleteAll", 1},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Zr_Occurrence[] = {
    {"ChampZoneRepetee", "Occurrence", 1}, {"ChampZoneRepetee", "Count", 1},
    {NULL, NULL, 0}
};
static const OwlMethodBinding MB_Zr_Affiche[] = {
    {"ChampZoneRepetee", "Affiche", 1}, {"ChampZoneRepetee", "Display", 1},
    {NULL, NULL, 0}
};

/* ====================================================================
 *  Lot 2 — Capture image fenetre / champ / ecran.
 *
 * Migration depuis stdlib_image.c (Lot 1 produisait du placeholder
 * uniforme). Le grab Qt reel necessite le backend GUI lie dans
 * owl_runtime_gui, accessible uniquement depuis stdlib_ui.c.
 *
 * Mode display normal :
 *   - Fenetre / champ : QWidget::grab() rend off-screen (pas besoin de
 *     show()), Format_RGBA8888 = byte layout identique a OwlImage.
 *   - Ecran : QScreen::grabWindow(0) capture le desktop entier.
 *
 * Mode test headless (vm.headless_mode = true) :
 *   - Fenetre / champ : si l'ObjWindowInstance n'a pas de widget Qt
 *     (cas standard sous owl test ou apres Ouvre headless), on
 *     materialise le widget ad-hoc via build_window, on grab, puis on
 *     detruit immediatement le widget pour eviter toute reference
 *     dangling cote instance / controls.
 *   - Ecran : refus explicite avec ErreurDetectee + message clair
 *     (pas de display physique a capturer en headless).
 *
 * Le 2e param ThèmeSnapshot reste accepte mais no-op au Lot 2
 * (activation effective Lot 3 / ).
 * ==================================================================== */


/* Fallback dimensions si grab Qt echoue (image vide). Utile aussi pour
 * le placeholder en cas d'OOM. Lit Largeur / Hauteur dans le decl. */


/* Resolution Value -> ObjWindowInstance* via vm.window_stack. Accepte
 * ObjWindowRef, ObjString (nom), ou ObjWindowInstance. NULL si pas
 * trouve. Repris du Lot 1. */

/* Resolution Value -> ObjUiControlInstance*. Repris du Lot 1. */

/*  — ChampsDe(parent) / ControlsOf(parent) : tableau des noms des
 * champs DIRECTS d'un parent (fenetre ou champ conteneur), dans l'ordre de
 * creation (= ordre de declaration = ordre de win->controls[]).
 *
 * Modele : tous les champs d'une fenetre vivent a plat dans win->controls[].
 * Un champ direct de la fenetre a decl->parent_name == NULL ; un champ interne
 * a un conteneur porte decl->parent_name = nom du conteneur. On ne descend donc
 * jamais dans les enfants d'un conteneur quand on liste une fenetre.
 *
 * Deux formes selon l'argument :
 *   - fenetre    : champs a parent_name == NULL.
 *   - conteneur  : champs dont parent_name == nom du conteneur.
 * Parent sans champ direct -> tableau vide (aucune erreur). Argument non
 * resoluble -> tableau vide. Marche en headless (aucun widget requis). */

/*  — recherche recursive d'une OptionMenu par nom dans l'arbre d'un
 * menu (top-level + sous-menus imbriques). Casse-insensible (invariant 1).
 * Retourne le noeud OPTION correspondant, ou NULL. */

/* TestSimuleMenu(fenetre, cheminOption) — declenche par code le surSelection()
 * de l'OptionMenu nommee dans le MenuPrincipal affecte a la fenetre, en
 * headless, via le MEME chemin de dispatch que QAction::triggered
 * (call_event_block_with_sender). L'option est resolue recursivement dans
 * l'arbre du menu (top-level + sous-menus imbriques).
 *
 * surSelection est cablee comme event de FENETRE (is_window=true : arity 1,
 * MaFenetre seule — une option de menu n'est pas un champ, ). On
 * pousse donc 1 seul slot synthetique ; MoiMeme reste resolu via le
 * sender_name (nom de l'option) pousse sur event_sender_stack.
 *
 * Defensif : soft-error (ErreurDetectee) si l'option est introuvable ou si la
 * fenetre n'a pas de menu principal affecte — jamais de no-op silencieux. */

/* Headless build ad-hoc : materialise la fenetre Qt + ses controls
 * meme en mode headless. build_window rattache automatiquement le
 * widget a top_inst->widget si NULL — on neutralise cette adoption
 * apres coup pour preserver l'invariant "headless => widget == NULL"
 * cote instances. Le caller utilise le pointeur retourne pour grab(),
 * puis appelle owl_ui_window_destroy() pour liberer. */

/* Capture commune : produit un OwlImage* RGBA depuis un buffer Qt, ou
 * retombe sur un placeholder uniforme si grab a echoue (taille du decl).
 * Le buffer brut Qt est libere ici. */


/*  — __CaptureFenetre(fen, chemin) : capture offscreen d'une fenetre
 * ouverte vers un PNG. Native interne (test/polissage visuel). Reutilise la
 * resolution fenetre + build headless ad-hoc de dCopieImageFenetre : en mode
 * test le widget Qt n'est pas monte (headless), on le materialise le temps du
 * grab puis on le detruit. Pousse Vrai si le PNG est ecrit (non vide). */

/*  — retrouve + grabbe un QMenu par nom vers un PNG (alpha preserve).
 * Definie en C++ dans ui_qt.cpp ; declaree ici en linkage C. */

/*  — indique si une OptionMenu porte une icone effective. Definie en
 * C++ dans ui_qt.cpp ; declaree ici en linkage C. */

/*  — editabilite reelle d'une cellule de Table. Definie en C++ dans
 * ui_qt.cpp ; declaree ici en linkage C. */

/*  — __DebugTableCelluleMasque(champ, ligne, colonne) : masque EFFECTIF
 * (forme canon) de l'editeur transitoire de la cellule (ligne/colonne 1-based).
 * Miroir de __DebugTableCelluleEditable : lit l'etat Qt REEL (le masque pose par
 * createEditor du delegate colonne), non observable en headless. "" si champ
 * introuvable/non monte, non-Table, indices hors bornes, ou colonne sans masque. */

/*  — __DebugTableCelluleValideSaisie(champ, ligne, colonne, texte) :
 * Vrai ssi le validateur EFFECTIF de l'editeur transitoire de la cellule
 * (ligne/colonne 1-based) juge `texte` Acceptable. Miroir de
 * __DebugTableCelluleMasque : lit l'etat Qt REEL (le validateur pose par
 * createEditor pour une colonne typee), non observable en headless. Cellule sans
 * validateur (colonne non contrainte) -> Vrai. Vrai aussi si champ introuvable/
 * non monte, non-Table, ou indices hors bornes. */

/*  — __DebugTableCelluleTexteAffiche(champ, ligne, colonne) : texte
 * EFFECTIVEMENT rendu par la cellule (ligne/colonne 1-based) HORS edition, tel
 * que le delegate colonne le formate (DisplayRole + format defaut/projet pour
 * une colonne Numerique/Monetaire). Miroir de __DebugTableCelluleMasque cote
 * affichage : lit l'etat Qt REEL, non observable en headless. "" si champ
 * introuvable/non monte, non-Table, ou indices hors bornes. */

/*  — valeurs de colonne pour les lignes non masquees (rowHidden reel
 * du QTableView). Definie en C++ dans ui_qt.cpp. */

/*  — __DebugTableColonneVisible(TAB.COL) : valeurs de la colonne pour
 * les lignes NON masquees (rowHidden Qt reel), RC-jointes, ordre du modele.
 * Test-only (OWL_NAT_INTERNAL). Chaine vide si champ introuvable / non monte. */

/*  — __DebugTableValeursDistinctes(TAB.COL) : valeurs distinctes du
 * store (ordre de 1ere apparition, RC). Backend pur (pas de widget requis).
 * Test-only (OWL_NAT_INTERNAL). Chaine vide si colonne vide OU au-dela du seuil
 * de cardinalite. */

/*  — __DebugTableFiltreType(TAB.COL) : type (constante filtre*) du
 * filtre actif sur la colonne, via le VRAI pont owl_ui_table_user_get_filter_type
 * (resolution widget->uici->$tblfilters, identique au prereplissage inline).
 * Test-only (OWL_NAT_INTERNAL). 0 si aucun filtre ou champ non monte. */

/*  — __DebugOmbreFlou(champ) : rayon de flou de l'ombre portée
 * courante du widget (QGraphicsDropShadowEffect), -1 si aucune. Test-only
 * (OWL_NAT_INTERNAL) : verifie le swap d'ombre au survol/appui sans capture
 * pixel. Renvoie -1 si le champ est introuvable ou non monte. */

/*  — __SimuleInteraction(champ, code) : pousse un evenement souris sur
 * le widget pour exercer l'event filter d'ombre. code : 0=survol (Enter),
 * 1=quitte (Leave), 2=appui (MouseButtonPress), 3=relache (MouseButtonRelease).
 * Test-only (OWL_NAT_INTERNAL). No-op si le champ est introuvable ou non monte. */



/* Enum + consts ThèmeSnapshot — migration depuis stdlib_image.c (Lot 2).
 * Valeurs no-op au Lot 2 (activation effective Lot 3 / ). */
static const char* const COPIE_THEME_VALUES[] = {
    "themeD\xc3\xa9" "faut", "themeClair", "themeSombre", NULL
};
static const OwlEnum E_ThemeSnapshot = {
    .name="th\xc3\xa8meSnapshot", .nameAscii="themeSnapshot", .nameEN="snapshotTheme",
    .category="Image",
    .descFR="Thème de rendu appliqué lors d'une capture d'image.",
    .descEN="Render theme applied during an image capture.",
    .values=COPIE_THEME_VALUES,
    .combinable=false
};
static const OwlEnum* const COPIE_ENUMS[] = { &E_ThemeSnapshot };

/* ====================================================================
 *   — Constantes clavier tk* / te*
 *
 * Modele de valeurs (ratifie coordinator) : les touches SPECIALES (fleches,
 * Echap, F1...) prennent un code en base haute facon Qt::Key (0x01000000+),
 * hors collision avec les codes ASCII 0-127. C'est volontairement les memes
 * valeurs que l'enum Qt::Key correspondant, ce qui rend le mapping
 * QKeyEvent::key() -> tk* trivial (cf. owl_ui_qt_key_to_owl dans ui_qt.cpp).
 * Les touches TEXTUELLES (lettres, chiffres) n'ont PAS de constante : on
 * utilise Asc("X") (pattern canon). tkEspace fait exception : l'espace est
 * une touche textuelle dont le code = son code ASCII 32 (= Asc(" ")), pour
 * rester coherent avec ce qu'un appui espace dispatche reellement.
 *
 * Les tk* ne sont PAS des enums-contraints (pas de OwlEnum, pas de sentinel) :
 * de simples constantes entieres positives. Formes EN = entrees distinctes
 * pointant la meme valeur (tkUp == tkHaut). Bilingue par construction.
 * ==================================================================== */
#define OWL_TK_ESCAPE     0x01000000
#define OWL_TK_TAB        0x01000001
#define OWL_TK_BACKSPACE  0x01000003
#define OWL_TK_ENTER      0x01000004  /* Qt::Key_Return (touche Entree principale) */
#define OWL_TK_DELETE     0x01000007
#define OWL_TK_HOME       0x01000010
#define OWL_TK_END        0x01000011
#define OWL_TK_LEFT       0x01000012
#define OWL_TK_UP         0x01000013
#define OWL_TK_RIGHT      0x01000014
#define OWL_TK_DOWN       0x01000015
#define OWL_TK_PAGEUP     0x01000016
#define OWL_TK_PAGEDOWN   0x01000017
#define OWL_TK_SHIFT      0x01000020
#define OWL_TK_CONTROL    0x01000021
#define OWL_TK_ALT        0x01000023
#define OWL_TK_SPACE      0x20        /* touche textuelle : code ASCII */
#define OWL_TK_F1         0x01000030
#define OWL_TK_F2         0x01000031
#define OWL_TK_F3         0x01000032
#define OWL_TK_F4         0x01000033
#define OWL_TK_F5         0x01000034
#define OWL_TK_F6         0x01000035
#define OWL_TK_F7         0x01000036
#define OWL_TK_F8         0x01000037
#define OWL_TK_F9         0x01000038
#define OWL_TK_F10        0x01000039
#define OWL_TK_F11        0x0100003a
#define OWL_TK_F12        0x0100003b
/*  — couverture clavier integrale. Memes valeurs que Qt::Key
 * (cf. qnamespace.h), comme les tk*  : mapping QKeyEvent trivial,
 * aucune collision ASCII. */
#define OWL_TK_INSERT     0x01000006
#define OWL_TK_PAUSE      0x01000008
#define OWL_TK_PRINT      0x01000009  /* Qt::Key_Print = Impr ecran */
#define OWL_TK_META       0x01000022  /* Cmd (macOS) / Super (Linux) / Windows */
#define OWL_TK_CAPSLOCK   0x01000024
#define OWL_TK_NUMLOCK    0x01000025
#define OWL_TK_SCROLLLOCK 0x01000026
#define OWL_TK_MENU       0x01000055  /* touche Menu contextuel (!= Alt) */
#define OWL_TK_F13        0x0100003c
#define OWL_TK_F14        0x0100003d
#define OWL_TK_F15        0x0100003e
#define OWL_TK_F16        0x0100003f
#define OWL_TK_F17        0x01000040
#define OWL_TK_F18        0x01000041
#define OWL_TK_F19        0x01000042
#define OWL_TK_F20        0x01000043
#define OWL_TK_F21        0x01000044
#define OWL_TK_F22        0x01000045
#define OWL_TK_F23        0x01000046
#define OWL_TK_F24        0x01000047
/* OWL_TK_MOUSE_LEFT / OWL_TK_MOUSE_RIGHT : voir owl_ui.h (codes sentinelles
 * boutons souris pour teBoutonG/teBoutonD). */

/* Macro helper : une constante clavier FR canon avec son alias EN.
 * Une seule entree registre ; l'alias EN runtime est auto-genere par
 * owl_registry (invariant bilingue n°3, .nameEN). Pas de doublon LSP. */
#define TK_PAIR(fr, en, val, dfr, den) \
    { .name = (fr), .category = "Clavier", .value = INTEGER_VAL(val), \
      .descFR = (dfr), .descEN = (den), .nameEN = (en) }
/* Constante clavier dont la forme EN == FR (re-set benin de .nameEN
 * pour expliciter l'invariant bilingue sur les noms deja symetriques). */
#define TK_SAME(nm, val, dfr, den) \
    { .name = (nm), .category = "Clavier", .value = INTEGER_VAL(val), \
      .descFR = (dfr), .descEN = (den), .nameEN = (nm) }

static const OwlConstDef KEY_CONSTS[] = {
    /* Directionnelles. */
    TK_PAIR("tkHaut",   "tkUp",    OWL_TK_UP,
            "Touche fleche Haut.", "Up arrow key."),
    TK_PAIR("tkBas",    "tkDown",  OWL_TK_DOWN,
            "Touche fleche Bas.", "Down arrow key."),
    TK_PAIR("tkGauche", "tkLeft",  OWL_TK_LEFT,
            "Touche fleche Gauche.", "Left arrow key."),
    TK_PAIR("tkDroite", "tkRight", OWL_TK_RIGHT,
            "Touche fleche Droite.", "Right arrow key."),
    /* Controle de flux. */
    TK_PAIR("tkEspace", "tkSpace", OWL_TK_SPACE,
            "Touche Espace.", "Space key."),
    TK_PAIR("tkEchap",  "tkEsc",   OWL_TK_ESCAPE,
            "Touche Echap.", "Escape key."),
    TK_PAIR("tkEntr\xc3\xa9""e", "tkEnter", OWL_TK_ENTER,
            "Touche Entree.", "Enter key."),
    /* tkTab : meme forme FR/EN. */
    TK_SAME("tkTab", OWL_TK_TAB, "Touche Tabulation.", "Tab key."),
    /* Edition. */
    TK_PAIR("tkRetourArri\xc3\xa8re", "tkBackspace", OWL_TK_BACKSPACE,
            "Touche Retour arriere.", "Backspace key."),
    TK_PAIR("tkSuppr",  "tkDelete", OWL_TK_DELETE,
            "Touche Suppr.", "Delete key."),
    TK_PAIR("tkD\xc3\xa9""but", "tkHome", OWL_TK_HOME,
            "Touche Debut.", "Home key."),
    TK_PAIR("tkFin",    "tkEnd",   OWL_TK_END,
            "Touche Fin.", "End key."),
    TK_PAIR("tkPagePr\xc3\xa9""c", "tkPageUp", OWL_TK_PAGEUP,
            "Touche Page precedente.", "Page Up key."),
    TK_PAIR("tkPageSuiv", "tkPageDown", OWL_TK_PAGEDOWN,
            "Touche Page suivante.", "Page Down key."),
    /* Modificateurs. */
    TK_PAIR("tkMaj",    "tkShift", OWL_TK_SHIFT,
            "Touche Majuscule (Shift).", "Shift key."),
    /* tkCtrl / tkAlt : meme forme FR/EN. */
    TK_SAME("tkCtrl", OWL_TK_CONTROL, "Touche Controle (Ctrl).", "Control key."),
    TK_SAME("tkAlt",  OWL_TK_ALT,     "Touche Alt.", "Alt key."),
    /* Touches de fonction F1..F12 (meme forme FR/EN). */
    TK_SAME("tkF1",  OWL_TK_F1,  "Touche de fonction F1.",  "Function key F1."),
    TK_SAME("tkF2",  OWL_TK_F2,  "Touche de fonction F2.",  "Function key F2."),
    TK_SAME("tkF3",  OWL_TK_F3,  "Touche de fonction F3.",  "Function key F3."),
    TK_SAME("tkF4",  OWL_TK_F4,  "Touche de fonction F4.",  "Function key F4."),
    TK_SAME("tkF5",  OWL_TK_F5,  "Touche de fonction F5.",  "Function key F5."),
    TK_SAME("tkF6",  OWL_TK_F6,  "Touche de fonction F6.",  "Function key F6."),
    TK_SAME("tkF7",  OWL_TK_F7,  "Touche de fonction F7.",  "Function key F7."),
    TK_SAME("tkF8",  OWL_TK_F8,  "Touche de fonction F8.",  "Function key F8."),
    TK_SAME("tkF9",  OWL_TK_F9,  "Touche de fonction F9.",  "Function key F9."),
    TK_SAME("tkF10", OWL_TK_F10, "Touche de fonction F10.", "Function key F10."),
    TK_SAME("tkF11", OWL_TK_F11, "Touche de fonction F11.", "Function key F11."),
    TK_SAME("tkF12", OWL_TK_F12, "Touche de fonction F12.", "Function key F12."),

    /*  — couverture clavier integrale (~49 concepts). */
    /* Navigation : insertion. */
    TK_PAIR("tkIns\xc3\xa9r", "tkInsert", OWL_TK_INSERT,
            "Touche Inser (insertion).", "Insert key."),
    /* Modificateur Meta : meme forme FR/EN (Cmd / Super / Windows). */
    TK_SAME("tkMeta", OWL_TK_META,
            "Touche Meta (Commande sur macOS, Super sous Linux, Windows).",
            "Meta key (Command on macOS, Super on Linux, Windows)."),
    /* Verrous. */
    TK_PAIR("tkVerrMaj", "tkCapsLock", OWL_TK_CAPSLOCK,
            "Touche Verrouillage majuscules.", "Caps Lock key."),
    TK_PAIR("tkVerrNum", "tkNumLock", OWL_TK_NUMLOCK,
            "Touche Verrouillage numerique.", "Num Lock key."),
    TK_PAIR("tkArr\xc3\xaatD\xc3\xa9""fil", "tkScrollLock", OWL_TK_SCROLLLOCK,
            "Touche Arret defilement.", "Scroll Lock key."),
    /* Systeme. */
    TK_PAIR("tkImpr\xc3\x89""cran", "tkPrintScreen", OWL_TK_PRINT,
            "Touche Impression ecran.", "Print Screen key."),
    /* tkPause : meme forme FR/EN. */
    TK_SAME("tkPause", OWL_TK_PAUSE, "Touche Pause.", "Pause key."),
    TK_PAIR("tkMenuContextuel", "tkContextMenu", OWL_TK_MENU,
            "Touche Menu contextuel.", "Context menu key."),
    /* Touches de fonction F13..F24 (meme forme FR/EN). */
    TK_SAME("tkF13", OWL_TK_F13, "Touche de fonction F13.", "Function key F13."),
    TK_SAME("tkF14", OWL_TK_F14, "Touche de fonction F14.", "Function key F14."),
    TK_SAME("tkF15", OWL_TK_F15, "Touche de fonction F15.", "Function key F15."),
    TK_SAME("tkF16", OWL_TK_F16, "Touche de fonction F16.", "Function key F16."),
    TK_SAME("tkF17", OWL_TK_F17, "Touche de fonction F17.", "Function key F17."),
    TK_SAME("tkF18", OWL_TK_F18, "Touche de fonction F18.", "Function key F18."),
    TK_SAME("tkF19", OWL_TK_F19, "Touche de fonction F19.", "Function key F19."),
    TK_SAME("tkF20", OWL_TK_F20, "Touche de fonction F20.", "Function key F20."),
    TK_SAME("tkF21", OWL_TK_F21, "Touche de fonction F21.", "Function key F21."),
    TK_SAME("tkF22", OWL_TK_F22, "Touche de fonction F22.", "Function key F22."),
    TK_SAME("tkF23", OWL_TK_F23, "Touche de fonction F23.", "Function key F23."),
    TK_SAME("tkF24", OWL_TK_F24, "Touche de fonction F24.", "Function key F24."),

    /* Constantes te* de controle (precedent canon ToucheEnfoncee).
     * Memes valeurs que les tk* modificateurs : ce sont les
     * memes touches physiques, exposees sous le nom historique te*. */
    { .name = "teShift", .category = "Clavier", .value = INTEGER_VAL(OWL_TK_SHIFT),
      .descFR = "Touche Majuscule (Shift), pour ToucheEnfoncee.",
      .descEN = "Shift key, for KeyPressed.", .nameEN = "teShift" },
    { .name = "teControl", .category = "Clavier", .value = INTEGER_VAL(OWL_TK_CONTROL),
      .descFR = "Touche Controle (Ctrl), pour ToucheEnfoncee.",
      .descEN = "Control key, for KeyPressed.", .nameEN = "teControl" },
    { .name = "teAlt", .category = "Clavier", .value = INTEGER_VAL(OWL_TK_ALT),
      .descFR = "Touche Alt, pour ToucheEnfoncee.",
      .descEN = "Alt key, for KeyPressed.", .nameEN = "teAlt" },
    { .name = "teEchap", .category = "Clavier", .value = INTEGER_VAL(OWL_TK_ESCAPE),
      .descFR = "Touche Echap, pour ToucheEnfoncee.",
      .descEN = "Escape key, for KeyPressed.", .nameEN = "teEsc" },
    /* Boutons souris. Prefixe te garde ; suffixe traduit. */
    { .name = "teBoutonG", .category = "Clavier", .value = INTEGER_VAL(OWL_TK_MOUSE_LEFT),
      .descFR = "Bouton gauche de la souris, pour ToucheEnfoncee.",
      .descEN = "Left mouse button, for KeyPressed.", .nameEN = "teLeftButton" },
    { .name = "teBoutonD", .category = "Clavier", .value = INTEGER_VAL(OWL_TK_MOUSE_RIGHT),
      .descFR = "Bouton droit de la souris, pour ToucheEnfoncee.",
      .descEN = "Right mouse button, for KeyPressed.", .nameEN = "teRightButton" },
};
#undef TK_PAIR

/* Enum `touche` : regroupe les constantes clavier tk et te en une famille
 * explorable (owl explain touche, list enums --cat Clavier) et permet de
 * declarer allowedBase sur les params clavier (EnvoieTouche, ToucheEnfoncee).
 *
 * Les constantes tk et te RESTENT des constantes nues (categorie Clavier) :
 * l'enum ne stocke que des references de noms. `CAS tkHaut`,
 * `EnvoieTouche(tkHaut)` restent inchanges.
 *
 * force_small_int : les valeurs sont des codes Qt::Key positifs (0x01000000+)
 * portant une semantique runtime (passees telles quelles au backend clavier),
 * donc hors zone sentinel. Opt-out explicite de la regle 20.
 *
 * combinable=false : on teste/injecte une touche a la fois (pas de bitmask). */
static const char* const E_touche_values[] = {
    /* Directionnelles. */
    "tkHaut", "tkBas", "tkGauche", "tkDroite",
    /* Controle de flux. */
    "tkEspace", "tkEchap", "tkEntr\xc3\xa9""e", "tkTab",
    /* Edition / navigation. */
    "tkRetourArri\xc3\xa8re", "tkSuppr", "tkD\xc3\xa9""but", "tkFin",
    "tkPagePr\xc3\xa9""c", "tkPageSuiv", "tkIns\xc3\xa9r",
    /* Modificateurs. */
    "tkMaj", "tkCtrl", "tkAlt", "tkMeta",
    /* Verrous. */
    "tkVerrMaj", "tkVerrNum", "tkArr\xc3\xaatD\xc3\xa9""fil",
    /* Systeme. */
    "tkImpr\xc3\x89""cran", "tkPause", "tkMenuContextuel",
    /* Fonctions F1..F24. */
    "tkF1", "tkF2", "tkF3", "tkF4", "tkF5", "tkF6", "tkF7", "tkF8",
    "tkF9", "tkF10", "tkF11", "tkF12", "tkF13", "tkF14", "tkF15", "tkF16",
    "tkF17", "tkF18", "tkF19", "tkF20", "tkF21", "tkF22", "tkF23", "tkF24",
    /* te* de controle (canon ToucheEnfoncee) + boutons souris. */
    "teShift", "teControl", "teAlt", "teEchap",
    "teBoutonG", "teBoutonD",
    NULL
};
static const OwlEnum E_touche = {
    .name="touche", .nameEN="key", .category="Clavier",
    .descFR="Touches du clavier et boutons souris (constantes tk*/te*). "
            "Une touche textuelle s'exprime par Asc(\"X\").",
    .descEN="Keyboard keys and mouse buttons (tk*/te* constants). "
            "A textual key is expressed with Asc(\"X\").",
    .values=E_touche_values, .combinable=false, .force_small_int=true
};
static const OwlEnum* const UI_KEY_ENUMS[] = { &E_touche };

static const OwlConstDef COPIE_CONSTS[] = {
    { .name = "themeD\xc3\xa9" "faut", .category = "Image",
      .value = INTEGER_VAL(OWL_THEME_DEFAUT),
      .descFR = "dCopieImageFenêtre/Champ/Ecran : thème par défaut (palette OS courante).",
      .descEN = "dCopyWindowImage/FieldImage/ScreenImage: default theme (current OS palette).",
      .nameEN = "themeDefault" },
    { .name = "themeClair", .category = "Image",
      .value = INTEGER_VAL(OWL_THEME_CLAIR),
      .descFR = "dCopieImageFenêtre/Champ/Ecran : capture en thème clair.",
      .descEN = "dCopyWindowImage/FieldImage/ScreenImage: capture in light theme.",
      .nameEN = "themeLight" },
    { .name = "themeSombre", .category = "Image",
      .value = INTEGER_VAL(OWL_THEME_SOMBRE),
      .descFR = "dCopieImageFenêtre/Champ/Ecran : capture en thème sombre.",
      .descEN = "dCopyWindowImage/FieldImage/ScreenImage: capture in dark theme.",
      .nameEN = "themeDark" },
};

/* Params / signatures dCopieImage* (Lot 2). */
static const OwlParam p_copie_fen[] = {
    {"fenêtre", "tout",   "Fenêtre source (FEN_X) ou nom de fenêtre (chaîne)"},
    {"thème",   "entier", "Thème de capture (themeDefaut|themeClair|themeSombre)",
                          .allowedBase=&E_ThemeSnapshot},
    {0}
};
static const OwlParam p_copie_champ[] = {
    {"champ", "tout",   "Champ source (référence FEN_X.CTRL_Y ou directe)"},
    {"thème", "entier", "Thème de capture (themeDefaut|themeClair|themeSombre)",
                        .allowedBase=&E_ThemeSnapshot},
    {0}
};
static const OwlParam p_copie_ecran[] = {
    {"thème", "entier", "Thème de capture (themeDefaut|themeClair|themeSombre)",
                        .allowedBase=&E_ThemeSnapshot},
    {0}
};
static const OwlSignature sig_copie_fen[]   = {
    { 1, p_copie_fen, "Image", "image capturée (Valide=Faux si fenêtre non ouverte)"},
    { 2, p_copie_fen, "Image", "+ Thème de capture"},
    {0}
};
static const OwlSignature sig_copie_champ[] = {
    { 1, p_copie_champ, "Image", "image capturée (Valide=Faux si champ non monté)"},
    { 2, p_copie_champ, "Image", "+ Thème de capture"},
    {0}
};
static const OwlSignature sig_copie_ecran[] = {
    { 0, p_copie_ecran, "Image", "image capturée du desktop (Valide=Faux en headless ou si screen indisponible)"},
    { 1, p_copie_ecran, "Image", "+ Thème de capture"},
    {0}
};

/* ====================================================================
 *   — controle taille / etat fenetre par programme.
 *
 *  FenTaille / WinSize : resize, deplacement, lecture/ecriture du mode
 *  d'affichage. Raccourcis Maximise / Iconise / Restaure.
 *
 *  Source de verite = le store d'instance fenetre (lu par FEN_X..Largeur
 *  etc.), avec reflet Qt live quand un widget est monte (window_set_prop_qt
 *  pour la geometrie, owl_ui_window_set_display_mode pour l'etat). En mode
 *  headless (owl test, TestModeHeadless(Vrai)) il n'y a pas de widget : seul
 *  le store est mis a jour, ce qui suffit aux lectures.
 * ==================================================================== */

/* Modes d'affichage : valeurs observables (retour de FenTaille en lecture). */
#define OWL_FENTAILLE_NORMALE 0
#define OWL_FENTAILLE_MINI    1
#define OWL_FENTAILLE_MAXI    2


static const char* const E_FenTaille_values[] = {
    "TailleNormale", "TailleMini", "TailleMaxi", NULL
};
static const OwlEnum E_FenTaille = {
    .name="modeTaille", .nameAscii="modeTaille", .nameEN="sizeMode",
    .category="UI",
    .descFR="Mode d'affichage d'une fenetre : normal, reduit (icone) ou agrandi.",
    .descEN="Window display mode: normal, minimized (icon) or maximized.",
    .values=E_FenTaille_values, .combinable=false, .force_small_int=true
};

#define C_FENTAILLE(nm, val, dfr, den, en) {nm, "UI", INTEGER_VAL(val), dfr, den, en}
static const OwlConstDef FENTAILLE_CONSTS[] = {
    C_FENTAILLE("TailleNormale", OWL_FENTAILLE_NORMALE,
        "Affiche la fenetre a sa taille normale (ni reduite, ni agrandie).",
        "Shows the window at its normal size (neither minimized nor maximized).",
        "normalSize"),
    C_FENTAILLE("TailleMini", OWL_FENTAILLE_MINI,
        "Reduit la fenetre sous forme d'icone.",
        "Minimizes the window to an icon.",
        "minSize"),
    C_FENTAILLE("TailleMaxi", OWL_FENTAILLE_MAXI,
        "Agrandit la fenetre a sa taille maximale.",
        "Maximizes the window to its largest size.",
        "maxSize"),
};

/* Resout la fenetre cible : "" ou echec de resolution => fenetre active. */

/* Met a jour un scalaire geometrie dans le store + reflet Qt live. */

/* Memorise le mode d'affichage dans le store + applique a Qt si monte. */



/*  : TestFenetreIconeLargeur(FEN_X) — observabilite test de l'icone
 * de fenetre. Retourne la largeur (px) de la plus grande taille disponible de
 * l'icone Qt courante : 0 si aucune icone, -1 si widget non monte (headless).
 * Permet de distinguer "icone posee" d'un "no-op silencieux" sur un widget
 * reel (TestModeHeadless(Faux) + OuvreSoeur). */

/* Raccourcis d'etat : Maximise / Iconise / Restaure ([fen]). */

static const OwlParam p_fentaille_lire[] = {
    {"fenetre", "tout", "Fenetre cible (FEN_X) ou \"\" pour la fenetre active. Omise : fenetre active."},
    {0}
};
static const OwlParam p_fentaille_mode[] = {
    {"fenetre", "tout", "Fenetre cible (FEN_X) ou \"\" pour la fenetre active."},
    {"mode", "entier", "Mode d'affichage (TailleNormale | TailleMini | TailleMaxi).",
     .allowedBase=&E_FenTaille},
    {0}
};
static const OwlParam p_fentaille_taille[] = {
    {"fenetre", "tout", "Fenetre cible (FEN_X) ou \"\" pour la fenetre active."},
    {"largeur", "entier", "Nouvelle largeur en pixels."},
    {"hauteur", "entier", "Nouvelle hauteur en pixels."},
    {0}
};
static const OwlParam p_fentaille_pos_taille[] = {
    {"fenetre", "tout", "Fenetre cible (FEN_X) ou \"\" pour la fenetre active."},
    {"x", "entier", "Nouvelle abscisse du coin haut-gauche en pixels."},
    {"y", "entier", "Nouvelle ordonnee du coin haut-gauche en pixels."},
    {"largeur", "entier", "Nouvelle largeur en pixels."},
    {"hauteur", "entier", "Nouvelle hauteur en pixels."},
    {0}
};
static const OwlParam p_test_fen_icone_largeur[] = {
    {"fenetre", "tout", "Fenetre cible (FEN_X) ou omise pour la fenetre active."},
    {0}
};
static const OwlSignature sig_test_fen_icone_largeur[] = {
    {0, p_test_fen_icone_largeur, "entier", "Largeur de l'icone de la fenetre active"},
    {1, p_test_fen_icone_largeur, "entier", "Largeur de l'icone de la fenetre"},
    {0}
};
static const OwlParam p_test_arbre_noeud_icone[] = {
    {"arbre",  "tout",   "Le Champ Arbre cible (référence ou nom)"},
    {"chemin", "chaîne", "Chemin du noeud, segments separes par une tabulation"},
    {0}
};
static const OwlSignature sig_test_arbre_noeud_icone[] = {
    {2, p_test_arbre_noeud_icone, "entier", "Largeur de l'icone du noeud"},
    {0}
};
static const OwlSignature sig_fentaille[] = {
    {0, p_fentaille_lire,       "entier", "Mode d'affichage courant de la fenetre active"},
    {1, p_fentaille_lire,       "entier", "Mode d'affichage courant de la fenetre"},
    {2, p_fentaille_mode,       "rien",   "Applique le mode d'affichage a la fenetre"},
    {3, p_fentaille_taille,     "rien",   "Redimensionne la fenetre"},
    {5, p_fentaille_pos_taille, "rien",   "Deplace et redimensionne la fenetre"},
    {0}
};

static const OwlParam p_fen_etat[] = {
    {"fenetre", "tout", "Fenetre cible (FEN_X) ou \"\" pour la fenetre active. Omise : fenetre active."},
    {0}
};
static const OwlSignature sig_fen_etat[] = {
    {0, p_fen_etat, "rien", "Sans fenetre cible : agit sur la fenetre active"},
    {1, p_fen_etat, "rien", "Agit sur la fenetre indiquee"},
    {0}
};

/* Champ Kanban — natives de peuplement (lot 2). */
static const OwlParam p_kanban_ajoute_liste[] = {
    {"kanban", "tout",   "Le Champ Kanban cible (référence ou nom)"},
    {"titre",  "chaîne", "Titre (en-tete) de la colonne creee"},
    {0}
};
static const OwlSignature sig_kanban_ajoute_liste[] = {
    {2, p_kanban_ajoute_liste, "Champ", "La colonne creee (exposee comme Champ)"},
    {0}
};
static const OwlParam p_kanban_ajoute_carte[] = {
    {"kanban",  "tout", "Le Champ Kanban cible (référence ou nom)"},
    {"colonne", "tout", "La colonne (renvoyee par KanbanAjouteListe) qui recoit la carte"},
    {"carte",   "kanbanCarte", "La carte a ajouter (ajoutee par copie)"},
    {0}
};
static const OwlSignature sig_kanban_ajoute_carte[] = {
    {3, p_kanban_ajoute_carte, "entier", "Indice 1-based de la carte ajoutee ; 0 si aucun ajout (NbCarteMax)"},
    {0}
};

/* Champ Kanban — natives de manipulation de cartes (lot 3a). */
static const OwlParam p_kanban_insere_carte[] = {
    {"kanban",   "tout",        "Le Champ Kanban cible (référence ou nom)"},
    {"colonne",  "tout",        "La colonne qui reçoit la carte"},
    {"position", "entier",      "Position 1-based d'insertion ; les cartes suivantes se décalent"},
    {"carte",    "kanbanCarte", "La carte à insérer (insérée par copie)"},
    {0}
};
static const OwlSignature sig_kanban_insere_carte[] = {
    {4, p_kanban_insere_carte, "entier",
     "Indice 1-based de la carte insérée ; 0 si aucune insertion (NbCarteMax)"},
    {0}
};
static const OwlParam p_kanban_supprime_carte_indice[] = {
    {"liste",  "tout",   "La colonne contenant la carte"},
    {"indice", "entier", "Indice 1-based de la carte à supprimer"},
    {0}
};
static const OwlParam p_kanban_supprime_carte_objet[] = {
    {"cible", "tout",        "Le Champ Kanban ou la colonne qui contient la carte"},
    {"carte", "kanbanCarte", "La carte à supprimer, désignée par objet"},
    {0}
};
static const OwlSignature sig_kanban_supprime_carte[] = {
    {2, p_kanban_supprime_carte_indice, "booléen", "Vrai si la carte a été supprimée"},
    {2, p_kanban_supprime_carte_objet,  "booléen", "Vrai si la carte a été supprimée"},
    {0}
};
static const OwlParam p_kanban_deplace_carte_pos[] = {
    {"kanban",   "tout",        "Le Champ Kanban cible (référence ou nom)"},
    {"carte",    "kanbanCarte", "La carte à déplacer"},
    {"position", "entier",      "Nouvelle position 1-based dans la même liste"},
    {0}
};
static const OwlParam p_kanban_deplace_carte_liste[] = {
    {"kanban",   "tout",        "Le Champ Kanban cible (référence ou nom)"},
    {"carte",    "kanbanCarte", "La carte à déplacer"},
    {"liste",    "tout",        "La colonne destination"},
    {"position", "entier",      "Position 1-based dans la colonne destination (par défaut en fin)"},
    {0}
};
static const OwlSignature sig_kanban_deplace_carte[] = {
    {3, p_kanban_deplace_carte_pos,   "booléen", "Vrai si le déplacement a réussi"},
    {3, p_kanban_deplace_carte_liste, "booléen", "Vrai si le déplacement a réussi"},
    {4, p_kanban_deplace_carte_liste, "booléen", "Vrai si le déplacement a réussi"},
    {0}
};

/* Champ Kanban — natives de manipulation de colonnes (lot 3b). */
static const OwlParam p_kanban_insere_liste[] = {
    {"kanban",   "tout",   "Le Champ Kanban cible (référence ou nom)"},
    {"position", "entier", "Position 1-based d'insertion ; les colonnes suivantes se décalent"},
    {"nomListe", "chaîne", "Titre (en-tête) de la colonne créée"},
    {0}
};
static const OwlSignature sig_kanban_insere_liste[] = {
    {3, p_kanban_insere_liste, "Champ", "La colonne insérée (exposée comme Champ)"},
    {0}
};
static const OwlParam p_kanban_supprime_liste_indice[] = {
    {"kanban", "tout",   "Le Champ Kanban cible (référence ou nom)"},
    {"indice", "entier", "Indice 1-based de la colonne à supprimer"},
    {0}
};
static const OwlParam p_kanban_supprime_liste_objet[] = {
    {"kanban", "tout", "Le Champ Kanban cible (référence ou nom)"},
    {"liste",  "tout", "La colonne à supprimer, désignée par objet"},
    {0}
};
static const OwlSignature sig_kanban_supprime_liste[] = {
    {2, p_kanban_supprime_liste_indice, "rien", ""},
    {2, p_kanban_supprime_liste_objet,  "rien", ""},
    {0}
};
static const OwlParam p_kanban_deplace_liste[] = {
    {"kanban",         "tout",   "Le Champ Kanban cible (référence ou nom)"},
    {"positionAvant",  "entier", "Position 1-based actuelle de la colonne à déplacer"},
    {"positionAprès",  "entier", "Nouvelle position 1-based de la colonne"},
    {0}
};
static const OwlSignature sig_kanban_deplace_liste[] = {
    {3, p_kanban_deplace_liste, "rien", ""},
    {0}
};

/* Champ Kanban — natives de requete / nettoyage (lot 3c-1). */

/* kanbanComptage — mode de comptage de KanbanOccurrence/KanbanCount : cartes ou
 * colonnes, total ou visibles. Nom public domaine-d'abord (coherence avec les
 * autres enums : zipFormat, xmlSourceMode…). Formes FR canon des constantes
 * conservees (prefixe ko, non de-abrege) ; formes EN canon gelees (prefixe kc :
 * divergence de prefixe FR/EN confirmee a la doc, refletee telle quelle). Sans
 * filtre actif, visible == total. */
static const char* const E_kanbanComptage_values[] = {
    "koCarteTotal", "koCarteVisible", "koListeTotal", "koListeVisible", NULL
};
static const OwlEnum E_kanbanComptage = {
    .name="kanbanComptage", .nameAscii="kanbanComptage", .nameEN="kanbanCounting",
    .category="UI",
    .descFR="Mode de comptage de KanbanOccurrence : cartes ou colonnes, totales "
            "ou visibles (sans filtre actif, le comptage visible egale le total).",
    .descEN="Counting mode for KanbanCount: cards or columns, total or visible "
            "(without an active filter, the visible count equals the total).",
    .values=E_kanbanComptage_values, .combinable=false
};
#define C_KANBAN_CMPT(nm, en, val, dfr, den) {nm, "UI", INTEGER_VAL(val), dfr, den, en}
static const OwlConstDef COMPTAGE_KANBAN_CONSTS[] = {
    C_KANBAN_CMPT("koCarteTotal", "kcCardTotal", OWL_KANBAN_CARTE_TOTAL,
        "KanbanOccurrence : nombre total de cartes, toutes colonnes confondues.",
        "KanbanCount: total number of cards across all columns."),
    C_KANBAN_CMPT("koCarteVisible", "kcCardVisible", OWL_KANBAN_CARTE_VISIBLE,
        "KanbanOccurrence : nombre de cartes visibles ; sans filtre actif, egal a koCarteTotal.",
        "KanbanCount: number of visible cards; without an active filter, equals kcCardTotal."),
    C_KANBAN_CMPT("koListeTotal", "kcListTotal", OWL_KANBAN_LISTE_TOTAL,
        "KanbanOccurrence : nombre total de colonnes du tableau.",
        "KanbanCount: total number of columns in the board."),
    C_KANBAN_CMPT("koListeVisible", "kcListVisible", OWL_KANBAN_LISTE_VISIBLE,
        "KanbanOccurrence : nombre de colonnes visibles ; sans filtre actif, egal a koListeTotal.",
        "KanbanCount: number of visible columns; without an active filter, equals kcListTotal."),
};
static const OwlParam p_kanban_occurrence[] = {
    {"kanban",   "tout",   "Le Champ Kanban cible (référence ou nom)"},
    {"comptage", "entier", "Ce qu'il faut compter : koCarteTotal, koCarteVisible, koListeTotal ou koListeVisible",
     .allowedBase=&E_kanbanComptage},
    {0}
};
static const OwlSignature sig_kanban_occurrence[] = {
    {2, p_kanban_occurrence, "entier", "Nombre de cartes ou de colonnes selon le mode de comptage"},
    {0}
};
static const OwlParam p_kanban_indice_liste_kanban[] = {
    {"kanban", "tout", "Le Champ Kanban cible (référence ou nom)"},
    {"liste",  "tout", "La colonne dont on cherche l'indice"},
    {0}
};
static const OwlParam p_kanban_indice_liste_seule[] = {
    {"liste", "tout", "La colonne dont on cherche l'indice"},
    {0}
};
static const OwlSignature sig_kanban_indice_liste[] = {
    {2, p_kanban_indice_liste_kanban, "entier", "Indice 1-based de la colonne ; 0 si introuvable"},
    {1, p_kanban_indice_liste_seule,  "entier", "Indice 1-based de la colonne ; 0 si introuvable"},
    {0}
};
static const OwlParam p_kanban_supprime_tout_carte[] = {
    {"cible", "tout", "Le Champ Kanban (vide toutes les colonnes) ou une colonne (vide cette colonne seule)"},
    {0}
};
static const OwlSignature sig_kanban_supprime_tout_carte[] = {
    {1, p_kanban_supprime_tout_carte, "rien", ""},
    {0}
};

/* Champ Kanban — filtre de visibilite des cartes (lot 3c-2). */
static const OwlParam p_kanban_filtre_chaine[] = {
    {"kanban", "tout",   "Le Champ Kanban cible (référence ou nom)"},
    {"filtre", "chaîne", "Texte recherché dans le titre ou le contenu des cartes ; chaîne vide annule le filtre (toutes les cartes redeviennent visibles)"},
    {0}
};
static const OwlParam p_kanban_filtre_chaine_option[] = {
    {"kanban", "tout",   "Le Champ Kanban cible (référence ou nom)"},
    {"filtre", "chaîne", "Texte recherché dans le titre ou le contenu des cartes ; chaîne vide annule le filtre"},
    {"option", "entier", "Options de comparaison combinables : insensibilité à la casse, aux accents ou aux espaces (constantes cc* additionnées)",
     .allowedOptions=&E_chaineCompare},
    {0}
};
static const OwlParam p_kanban_filtre_callback[] = {
    {"kanban",    "tout",      "Le Champ Kanban cible (référence ou nom)"},
    {"prédicat",  "procédure", "Procédure (carte est un kanbanCarte) : booléen ; la carte reste visible si elle renvoie Vrai"},
    {0}
};
static const OwlSignature sig_kanban_filtre[] = {
    {2, p_kanban_filtre_chaine,        "rien", ""},
    {3, p_kanban_filtre_chaine_option, "rien", ""},
    {2, p_kanban_filtre_callback,      "rien", ""},
    {0}
};

/* Champ Agenda — vues + navigation (lot 2). */
static const OwlParam p_agenda_change_mode[] = {
    {"agenda", "tout",   "Le Champ Agenda cible (référence ou nom)"},
    {"mode",   "entier", "Plage temporelle affichée : agzJour, agzSemaine, agzSemaineSur5, agzMois ou agzNbJourPersonnalisé"},
    {"nombreDeJours", "entier", "Nombre de jours affichés (agzSemaine ou agzNbJourPersonnalisé) ; agzSemaine avec 5 équivaut à agzSemaineSur5"},
    {0}
};
static const OwlSignature sig_agenda_change_mode[] = {
    {2, p_agenda_change_mode, "rien", ""},
    {3, p_agenda_change_mode, "rien", ""},
    {0}
};
static const OwlParam p_agenda_mode[] = {
    {"agenda", "tout", "Le Champ Agenda cible (référence ou nom)"},
    {0}
};
static const OwlSignature sig_agenda_mode[] = {
    {1, p_agenda_mode, "entier", "Mode de vue courant (constante agz*)"},
    {0}
};
static const OwlParam p_agenda_position_set[] = {
    {"agenda", "tout", "Le Champ Agenda cible (référence ou nom)"},
    {"date",   "tout", "Date à afficher (objet Date ou chaîne « AAAAMMJJ »)"},
    {0}
};
static const OwlParam p_agenda_position_lire[] = {
    {"agenda",       "tout",   "Le Champ Agenda cible (référence ou nom)"},
    {"dateRecherchée", "entier", "Date recherchée : agDateDébut (défaut), agDateFin, agDateHeure1erVisible ou agMoisEnCours"},
    {0}
};
static const OwlSignature sig_agenda_position[] = {
    {2, p_agenda_position_set,   "rien", ""},
    {1, p_agenda_position_lire,  "date", "Date (ou date-heure) de la borne demandée de la plage affichée"},
    {2, p_agenda_position_lire,  "date", "Date (ou date-heure) de la borne demandée de la plage affichée"},
    {0}
};
static const OwlParam p_agenda_periode[] = {
    {"agenda", "tout", "Le Champ Agenda cible (référence ou nom)"},
    {0}
};
static const OwlSignature sig_agenda_periode[] = {
    {1, p_agenda_periode, "rien", ""},
    {0}
};
static const OwlParam p_agenda_heure_affichee[] = {
    {"agenda",    "tout",   "Le Champ Agenda cible (référence ou nom)"},
    {"heureDébut", "chaîne", "Heure de début de la plage visible, au format « HHMM » ou « HH »"},
    {"heureFin",   "chaîne", "Heure de fin de la plage visible, au format « HHMM » ou « HH »"},
    {0}
};
static const OwlSignature sig_agenda_heure_affichee[] = {
    {3, p_agenda_heure_affichee, "rien", ""},
    {0}
};
/* Champ Agenda — rendez-vous (CRUD + liste, lot 3). */
static const OwlParam p_agenda_ajoute_rdv[] = {
    {"agenda",     "tout", "Le Champ Agenda cible (référence ou nom)"},
    {"rendezVous", "RendezVous", "Le rendez-vous à ajouter (ajouté par copie ; la fiche source n'est pas modifiée)"},
    {0}
};
static const OwlSignature sig_agenda_ajoute_rdv[] = {
    {2, p_agenda_ajoute_rdv, "chaîne", "Identité attribuée au rendez-vous dans le champ"},
    {0}
};
static const OwlParam p_agenda_liste_rdv[] = {
    {"agenda", "tout",   "Le Champ Agenda cible (référence ou nom)"},
    {"début",  "chaîne", "Début de la période, au format « AAAAMMJJHHMMSS » (borne incluse)"},
    {"fin",    "chaîne", "Fin de la période, au format « AAAAMMJJHHMMSS » (borne exclusive)"},
    {0}
};
static const OwlParam p_agenda_liste_rdv_sel[] = {
    {"agenda",        "tout",   "Le Champ Agenda cible (référence ou nom)"},
    {"typeRendezVous", "entier", "Rendez-vous recherché : agRdvSélectionné (sélectionné) ou agRdvSurvolé (survolé par la souris)"},
    {0}
};
static const OwlSignature sig_agenda_liste_rdv[] = {
    {3, p_agenda_liste_rdv,     "tableau", "Rendez-vous de la période (ordre chronologique)"},
    {2, p_agenda_liste_rdv_sel, "tableau", "Rendez-vous courant désigné par le type (0 ou 1 élément)"},
    {0}
};
static const OwlParam p_agenda_select_plus[] = {
    {"agenda", "tout",   "Le Champ Agenda cible (référence ou nom)"},
    {"id",     "chaîne", "Identité du rendez-vous à sélectionner (identité inconnue = sans effet)"},
    {0}
};
static const OwlSignature sig_agenda_select_plus[] = {
    {2, p_agenda_select_plus, "rien", ""},
    {0}
};
static const OwlParam p_agenda_select_moins[] = {
    {"agenda", "tout",   "Le Champ Agenda cible (référence ou nom)"},
    {"id",     "chaîne", "Identité à désélectionner ; omise, vide la sélection courante"},
    {0}
};
static const OwlSignature sig_agenda_select_moins[] = {
    {1, p_agenda_select_moins, "rien", ""},
    {2, p_agenda_select_moins, "rien", ""},
    {0}
};
static const OwlParam p_agenda_supprime_rdv[] = {
    {"agenda", "tout",   "Le Champ Agenda cible (référence ou nom)"},
    {"id",     "chaîne", "Identité du rendez-vous à retirer (identité inconnue = sans effet)"},
    {0}
};
static const OwlSignature sig_agenda_supprime_rdv[] = {
    {2, p_agenda_supprime_rdv, "rien", ""},
    {0}
};
static const OwlParam p_agenda_supprime_tout[] = {
    {"agenda", "tout", "Le Champ Agenda cible (référence ou nom)"},
    {0}
};
static const OwlSignature sig_agenda_supprime_tout[] = {
    {1, p_agenda_supprime_tout, "rien", ""},
    {0}
};
/* Champ Agenda — interactions (lot 5) : hit-test + plage sélectionnée. */
static const OwlParam p_agenda_info_xy[] = {
    {"agenda",         "tout",   "Le Champ Agenda cible (référence ou nom)"},
    {"typeInformation", "entier", "Information demandée : agiDateHeure (date-heure à la position) ou agiRendezVous (indice du rendez-vous à la position), combinable avec agiOrigineÉcran"},
    {"x",              "entier", "Coordonnée X en pixels à analyser (relative au champ sauf agiOrigineÉcran)"},
    {"y",              "entier", "Coordonnée Y en pixels à analyser (relative au champ sauf agiOrigineÉcran)"},
    {0}
};
static const OwlSignature sig_agenda_info_xy[] = {
    {4, p_agenda_info_xy, "tout", "Date-heure (agiDateHeure, chaîne vide si aucune) ou indice entier du rendez-vous (agiRendezVous, -1 si aucun)"},
    {0}
};
static const OwlParam p_agenda_plage_sel[] = {
    {"agenda",       "tout",   "Le Champ Agenda cible (référence ou nom)"},
    {"borne",        "entier", "Borne lue : agDateDébut (défaut) ou agDateFin"},
    {0}
};
static const OwlSignature sig_agenda_plage_sel[] = {
    {1, p_agenda_plage_sel, "dateheure", "Date-heure de début de la plage sélectionnée (Null si aucune sélection)"},
    {2, p_agenda_plage_sel, "dateheure", "Date-heure de la borne demandée de la plage sélectionnée (Null si aucune sélection)"},
    {0}
};

/* Champ Planning — ressources (lot 1, ). */
static const OwlParam p_planning_ajoute_res[] = {
    {"planning",  "tout",   "Le Champ Planning cible (référence ou nom)"},
    {"ressource", "chaîne", "Nom de la ressource à ajouter (salle, employé, machine...)"},
    {"image",     "chaîne", "Image d'en-tête optionnelle de la ressource (exploitée au rendu)"},
    {0}
};
static const OwlSignature sig_planning_ajoute_res[] = {
    {2, p_planning_ajoute_res, "entier", "Indice de la ressource ajoutée (1 pour le premier ajout)"},
    {3, p_planning_ajoute_res, "entier", "Indice de la ressource ajoutée (1 pour le premier ajout)"},
    {0}
};
static const OwlParam p_planning_supprime_res[] = {
    {"planning",  "tout",   "Le Champ Planning cible (référence ou nom)"},
    {"ressource", "chaîne", "Nom de la ressource à retirer"},
    {0}
};
static const OwlSignature sig_planning_supprime_res[] = {
    {2, p_planning_supprime_res, "booléen", "Vrai si une ressource a été retirée, Faux sinon"},
    {0}
};
static const OwlParam p_planning_supprime_tout[] = {
    {"planning", "tout", "Le Champ Planning cible (référence ou nom)"},
    {0}
};
static const OwlSignature sig_planning_supprime_tout[] = {
    {1, p_planning_supprime_tout, "rien", ""},
    {0}
};
static const OwlParam p_planning_position_res[] = {
    {"planning",  "tout",   "Le Champ Planning cible (référence ou nom)"},
    {"ressource", "chaîne", "Ressource à amener en première position visible (écriture)"},
    {0}
};
static const OwlSignature sig_planning_position_res[] = {
    {1, p_planning_position_res, "chaîne", "Nom de la première ressource visible (chaîne vide si aucune)"},
    {2, p_planning_position_res, "chaîne", "Nom de la première ressource visible après positionnement"},
    {0}
};
/* Champ Planning — rendez-vous (lot 1, ). */
static const OwlParam p_planning_ajoute_rdv_court[] = {
    {"planning",  "tout",   "Le Champ Planning cible (référence ou nom)"},
    {"ressource", "chaîne", "Ressource du rendez-vous (auto-créée si absente du champ)"},
    {"titre",     "chaîne", "Titre du rendez-vous"},
    {"dateDébut", "chaîne", "Début du rendez-vous, au format « AAAAMMJJHHMMSS »"},
    {"dateFin",   "chaîne", "Fin du rendez-vous, au format « AAAAMMJJHHMMSS » (optionnelle)"},
    {"catégorie", "chaîne", "Catégorie du rendez-vous (optionnelle)"},
    {0}
};
static const OwlParam p_planning_ajoute_rdv_objet[] = {
    {"planning",   "tout",       "Le Champ Planning cible (référence ou nom)"},
    {"rendezVous", "RendezVous", "Le rendez-vous à ajouter (ajouté par copie ; sa ressource est lue sur ..Ressource)"},
    {0}
};
static const OwlSignature sig_planning_ajoute_rdv[] = {
    {2, p_planning_ajoute_rdv_objet, "entier", "Indice du rendez-vous ajouté (1 pour le premier ajout)"},
    {4, p_planning_ajoute_rdv_court, "entier", "Indice du rendez-vous ajouté (1 pour le premier ajout)"},
    {5, p_planning_ajoute_rdv_court, "entier", "Indice du rendez-vous ajouté (1 pour le premier ajout)"},
    {6, p_planning_ajoute_rdv_court, "entier", "Indice du rendez-vous ajouté (1 pour le premier ajout)"},
    {0}
};
static const OwlParam p_planning_supprime_rdv[] = {
    {"planning", "tout",   "Le Champ Planning cible (référence ou nom)"},
    {"indice",   "entier", "Indice (base 1) du rendez-vous à retirer ; hors bornes = sans effet"},
    {0}
};
static const OwlSignature sig_planning_supprime_rdv[] = {
    {2, p_planning_supprime_rdv, "rien", ""},
    {0}
};
static const OwlParam p_planning_liste_rdv[] = {
    {"planning",  "tout",   "Le Champ Planning cible (référence ou nom)"},
    {"ressource", "chaîne", "Ressource filtrée ; chaîne vide = toutes les ressources"},
    {"début",     "chaîne", "Début de la période, au format « AAAAMMJJHHMMSS » (borne incluse)"},
    {"fin",       "chaîne", "Fin de la période, au format « AAAAMMJJHHMMSS » (borne exclue)"},
    {0}
};
static const OwlSignature sig_planning_liste_rdv[] = {
    {1, p_planning_liste_rdv, "tableau", "Tous les rendez-vous du champ"},
    {2, p_planning_liste_rdv, "tableau", "Rendez-vous de la ressource demandée"},
    {4, p_planning_liste_rdv, "tableau", "Rendez-vous de la ressource et de la période demandées"},
    {0}
};
static const OwlParam p_debug_planning_res[] = {
    {"planning", "tout", "Le Champ Planning dont on lit la liste ordonnée des ressources."},
    {0}
};
static const OwlSignature sig_debug_planning_res[] = {
    {1, p_debug_planning_res, "chaine", "Noms des ressources dans l'ordre, séparés par « | » (vide si aucune)"},
    {0}
};

/* Champ Planning — rendu multi-ressources (lot 2, ). */
static const OwlParam p_debug_planning_lanes[] = {
    {"planning", "tout", "Le Champ Planning dont on lit les lanes réellement rendues."},
    {0}
};
static const OwlSignature sig_debug_planning_lanes[] = {
    {1, p_debug_planning_lanes, "chaine", "Noms des lanes rendues dans l'ordre, séparés par « | » (vide si aucune)"},
    {0}
};
static const OwlParam p_debug_planning_card_lane[] = {
    {"planning", "tout",   "Le Champ Planning dont on lit le rendu."},
    {"indiceRdv", "entier", "Indice du rendez-vous (1-based, ordre du store)."},
    {0}
};
static const OwlSignature sig_debug_planning_card_lane[] = {
    {2, p_debug_planning_card_lane, "chaine", "Nom de la lane où la carte du rendez-vous est rendue (vide si hors plage ou non rendue)"},
    {0}
};
static const OwlParam p_debug_planning_lane_axe[] = {
    {"planning", "tout",    "Le Champ Planning dont on lit le rendu."},
    {"indiceLane", "entier", "Indice de la lane (1-based)."},
    {0}
};
static const OwlSignature sig_debug_planning_lane_axe[] = {
    {2, p_debug_planning_lane_axe, "chaine", "Descripteur d'axe temps de la lane : debut=AAAAMMJJ|jours=N (vide si hors plage)"},
    {0}
};
static const OwlParam p_debug_planning_lane_count[] = {
    {"planning", "tout",    "Le Champ Planning dont on lit le rendu."},
    {"indiceLane", "entier", "Indice de la lane (1-based)."},
    {0}
};
static const OwlSignature sig_debug_planning_lane_count[] = {
    {2, p_debug_planning_lane_count, "entier", "Nombre de rendez-vous de la lane comptes dans la periode visible (-1 si hors plage)"},
    {0}
};
static const OwlParam p_debug_planning_mois_cellule[] = {
    {"planning", "tout",    "Le Champ Planning dont on lit le rendu."},
    {"indiceLane", "entier", "Indice de la lane (1-based)."},
    {"jourDuMois", "entier", "Jour du mois (1..31)."},
    {0}
};
static const OwlSignature sig_debug_planning_mois_cellule[] = {
    {3, p_debug_planning_mois_cellule, "chaine", "Contenu rendu d'une cellule de la vue mois : total=T|visible=V|plus=P (vide hors plage ou hors vue mois)"},
    {0}
};
static const OwlParam p_debug_planning_card_box[] = {
    {"planning", "tout",    "Le Champ Planning dont on lit le rendu."},
    {"indiceRdv", "entier", "Indice du rendez-vous (1-based, ordre du store)."},
    {0}
};
static const OwlSignature sig_debug_planning_card_box[] = {
    {2, p_debug_planning_card_box, "chaine", "Placement horizontal de la carte : lane=L|x0=P|x1=Q en pour-mille de la plage visible (vide si hors plage ou non rendue)"},
    {0}
};
static const OwlParam p_debug_planning_band_allday[] = {
    {"planning",   "tout",   "Le Champ Planning dont on lit le rendu."},
    {"indiceLane", "entier", "Indice de la lane (1-based)."},
    {0}
};
static const OwlSignature sig_debug_planning_band_allday[] = {
    {2, p_debug_planning_band_allday, "chaine", "Contenu de la sous-bande journee entiere de la lane : n=N|overflow=K|ids=... (vide hors plage)"},
    {0}
};
static const OwlParam p_debug_planning_pixel_grille[] = {
    {"planning", "tout",   "Le Champ Planning dont on echantillonne le rendu."},
    {"xPm",      "entier", "Position horizontale en pour-mille de la grille partagee."},
    {"yPm",      "entier", "Position verticale en pour-mille de la grille partagee."},
    {0}
};
static const OwlSignature sig_debug_planning_pixel_grille[] = {
    {3, p_debug_planning_pixel_grille, "entier", "Entier couleur reellement peint a la position (-1 en headless / hors image)"},
    {0}
};
static const OwlParam p_debug_planning_aimante[] = {
    {"planning",   "tout",   "Le Champ Planning dont on applique l'aimantation du widget monte."},
    {"minuteBrute","entier", "Minute-du-jour brute a aimanter au pas de deplacement."},
    {0}
};
static const OwlSignature sig_debug_planning_aimante[] = {
    {2, p_debug_planning_aimante, "entier", "Minute-du-jour aimantee au pas de deplacement effectif (-1 si widget NULL)"},
    {0}
};
static const OwlParam p_debug_planning_resultat_deplacement[] = {
    {"planning",    "tout",   "Le Champ Planning dont on simule le deplacement d'une carte."},
    {"indiceRdv",   "entier", "Indice du rendez-vous (1-based, ordre du store)."},
    {"pressXPm",    "entier", "Saisie horizontale, en pour-mille de la largeur de la carte (<= 50 bord gauche, >= 950 bord droit = redimensionnement)."},
    {"pressYPm",    "entier", "Saisie verticale, en pour-mille de la hauteur de la ligne de ressource."},
    {"releaseXPm",  "entier", "Relachement horizontal, en pour-mille de la largeur de la carte."},
    {"releaseYPm",  "entier", "Relachement vertical, en pour-mille de la hauteur de la ligne de ressource."},
    {0}
};
static const OwlSignature sig_debug_planning_resultat_deplacement[] = {
    {6, p_debug_planning_resultat_deplacement, "chaine", "Descripteur ressource|debutKey|finKey de la position candidate (vide si hors plage ou non rendue)"},
    {0}
};
static const OwlParam p_debug_planning_applique_deplacement[] = {
    {"planning",    "tout",   "Le Champ Planning dont on applique le deplacement d'une carte."},
    {"indiceRdv",   "entier", "Indice du rendez-vous (1-based, ordre du store)."},
    {"pressXPm",    "entier", "Saisie horizontale, en pour-mille de la largeur de la carte (<= 50 bord gauche, >= 950 bord droit = redimensionnement)."},
    {"pressYPm",    "entier", "Saisie verticale, en pour-mille de la hauteur de la ligne de ressource."},
    {"releaseXPm",  "entier", "Relachement horizontal, en pour-mille de la largeur de la carte."},
    {"releaseYPm",  "entier", "Relachement vertical, en pour-mille de la hauteur de la ligne de ressource."},
    {0}
};
static const OwlSignature sig_debug_planning_applique_deplacement[] = {
    {6, p_debug_planning_applique_deplacement, "chaine", "Descripteur ressource|debutKey|finKey applique (vide si hors plage ou non rendue)"},
    {0}
};
static const OwlParam p_debug_planning_mois_resultat_deplacement[] = {
    {"planning",  "tout",   "Le Champ Planning (en vue mois) dont on simule le deplacement cellulaire d'une carte."},
    {"indiceRdv", "entier", "Indice du rendez-vous (1-based, ordre du store)."},
    {"cibleXPm",  "entier", "Colonne-jour cible, en pour-mille de la largeur des jours de la grille mois."},
    {"cibleYPm",  "entier", "Ligne-ressource cible, en pour-mille de la hauteur des ressources de la grille mois."},
    {0}
};
static const OwlSignature sig_debug_planning_mois_resultat_deplacement[] = {
    {4, p_debug_planning_mois_resultat_deplacement, "chaine", "Descripteur ressource|debutKey|finKey de la position candidate (vide hors vue mois / plage / non rendue)"},
    {0}
};
static const OwlParam p_debug_planning_mois_applique_deplacement[] = {
    {"planning",  "tout",   "Le Champ Planning (en vue mois) dont on applique le deplacement cellulaire d'une carte."},
    {"indiceRdv", "entier", "Indice du rendez-vous (1-based, ordre du store)."},
    {"cibleXPm",  "entier", "Colonne-jour cible, en pour-mille de la largeur des jours de la grille mois."},
    {"cibleYPm",  "entier", "Ligne-ressource cible, en pour-mille de la hauteur des ressources de la grille mois."},
    {0}
};
static const OwlSignature sig_debug_planning_mois_applique_deplacement[] = {
    {4, p_debug_planning_mois_applique_deplacement, "chaine", "Descripteur ressource|debutKey|finKey applique (vide hors vue mois / plage / non rendue)"},
    {0}
};
static const OwlParam p_debug_planning_applique_edition[] = {
    {"planning", "tout",   "Le Champ Planning dont on simule le double-clic d'edition."},
    {"xPm",      "entier", "Position horizontale, en pour-mille de la grille partagee (axe temps / jours)."},
    {"yPm",      "entier", "Position verticale, en pour-mille de la hauteur du champ (lignes de ressource)."},
    {0}
};
static const OwlSignature sig_debug_planning_applique_edition[] = {
    {3, p_debug_planning_applique_edition, "chaine", "Identite du rendez-vous double-clique (vide si aucune carte sous le point)"},
    {0}
};
static const OwlParam p_debug_planning_applique_creation[] = {
    {"planning",   "tout",   "Le Champ Planning dont on simule la creation sur plage vide (vue jour/semaine)."},
    {"pressXPm",   "entier", "Saisie horizontale, en pour-mille de la grille partagee (axe temps)."},
    {"pressYPm",   "entier", "Saisie verticale, en pour-mille de la hauteur du champ : designe la lane (ressource)."},
    {"releaseXPm", "entier", "Relachement horizontal, en pour-mille de la grille partagee (axe temps)."},
    {"releaseYPm", "entier", "Relachement vertical, en pour-mille de la hauteur du champ."},
    {0}
};
static const OwlSignature sig_debug_planning_applique_creation[] = {
    {5, p_debug_planning_applique_creation, "chaine", "Descripteur ressource|debutKey|finKey applique (vide sans lane)"},
    {0}
};
static const OwlParam p_debug_planning_mois_applique_creation[] = {
    {"planning", "tout",   "Le Champ Planning (en vue mois) dont on simule la creation sur cellule vide."},
    {"cibleXPm", "entier", "Colonne-jour cible, en pour-mille de la largeur des jours de la grille mois."},
    {"cibleYPm", "entier", "Ligne-ressource cible, en pour-mille de la hauteur des ressources de la grille mois."},
    {0}
};
static const OwlSignature sig_debug_planning_mois_applique_creation[] = {
    {3, p_debug_planning_mois_applique_creation, "chaine", "Descripteur ressource|debutKey|finKey applique (vide hors vue mois / grille)"},
    {0}
};

/* Champ Planning — navigation & periode (lot 3, ). */
static const OwlParam p_planning_change_mode[] = {
    {"planning", "tout",   "Le Champ Planning cible (référence ou nom)"},
    {"mode",     "entier", "Plage temporelle affichée : plnModeJournée, plnModeSemaine, plnModeMois, plnModeNbJourPersonnalisé ou plnModeSelonRdv"},
    {"nombreDeJours", "entier", "Nombre de jours affichés (plnModeSemaine : 5 ou 7, ou plnModeNbJourPersonnalisé) ; ignoré pour les autres modes"},
    {0}
};
static const OwlSignature sig_planning_change_mode[] = {
    {2, p_planning_change_mode, "rien", ""},
    {3, p_planning_change_mode, "rien", ""},
    {0}
};
static const OwlParam p_planning_mode[] = {
    {"planning", "tout", "Le Champ Planning cible (référence ou nom)"},
    {0}
};
static const OwlSignature sig_planning_mode[] = {
    {1, p_planning_mode, "entier", "Mode de vue courant (constante plnMode*)"},
    {0}
};
static const OwlParam p_planning_position_set[] = {
    {"planning", "tout", "Le Champ Planning cible (référence ou nom)"},
    {"date",     "tout", "Date à afficher (objet Date ou chaîne « AAAAMMJJ »)"},
    {0}
};
static const OwlParam p_planning_position_lire[] = {
    {"planning", "tout", "Le Champ Planning cible (référence ou nom)"},
    {0}
};
static const OwlSignature sig_planning_position[] = {
    {2, p_planning_position_set,  "rien", ""},
    {1, p_planning_position_lire, "date", "Premier jour de la plage affichée (date posée en vue jour, lundi en vue semaine, 1er du mois en vue mois)"},
    {0}
};
static const OwlParam p_planning_position_dateheure[] = {
    {"planning",  "tout", "Le Champ Planning cible (référence ou nom)"},
    {"dateheure", "tout", "Dateheure à afficher (objet DateHeure, objet Date, ou chaîne « AAAAMMJJ » / « AAAAMMJJHHMMSS »)"},
    {0}
};
static const OwlSignature sig_planning_position_dateheure[] = {
    {2, p_planning_position_dateheure, "rien", ""},
    {0}
};
static const OwlMethodBinding MB_Planning_PositionDateHeure[] = {
    {"ChampPlanning", "PositionDateHeure", 2},
    {"ChampPlanning", "PositionDateTime", 2},
    {NULL, NULL, 0}
};
static const OwlParam p_planning_periode[] = {
    {"planning", "tout", "Le Champ Planning cible (référence ou nom)"},
    {0}
};
static const OwlSignature sig_planning_periode[] = {
    {1, p_planning_periode, "rien", ""},
    {0}
};
static const OwlParam p_planning_date_visible[] = {
    {"planning", "tout",    "Le Champ Planning cible (référence ou nom)"},
    {"date",     "tout",    "Jour concerné (objet Date ou chaîne « AAAAMMJJ »)"},
    {"visible",  "booléen", "Vrai pour rendre le jour visible, Faux pour le masquer"},
    {0}
};
static const OwlSignature sig_planning_date_visible[] = {
    {2, p_planning_date_visible, "booléen", "Vrai si le jour est visible, Faux s'il est masqué"},
    {3, p_planning_date_visible, "rien", ""},
    {0}
};
static const OwlParam p_planning_heure_affichee[] = {
    {"planning",   "tout",   "Le Champ Planning cible (référence ou nom)"},
    {"heureDébut", "chaîne", "Heure de début de la plage visible, au format « HHMM » ou « HH »"},
    {"heureFin",   "chaîne", "Heure de fin de la plage visible, au format « HHMM » ou « HH »"},
    {0}
};
static const OwlSignature sig_planning_heure_affichee[] = {
    {1, p_planning_heure_affichee, "rien", ""},
    {3, p_planning_heure_affichee, "rien", ""},
    {0}
};
/* Champ Planning — heures ouvrables & couleur de fond (lot 4, ). */
static const OwlParam p_planning_heure_ouvrable[] = {
    {"planning",       "tout",   "Le Champ Planning cible (référence ou nom)"},
    {"heureDébutMatin","chaîne", "Heure de début de matinée, au format « HHMM »"},
    {"heureFinMatin",  "chaîne", "Heure de fin de matinée, au format « HHMM »"},
    {"heureDébutAM",   "chaîne", "Heure de début d'après-midi, au format « HHMM » (vide pour aucune plage d'après-midi)"},
    {"heureFinAM",     "chaîne", "Heure de fin d'après-midi, au format « HHMM » (vide pour aucune plage d'après-midi)"},
    {"jourSemaine",    "entier", "Jour de la semaine concerné (1 à 7) ; omis ou 0 = tous les jours"},
    {0}
};
static const OwlSignature sig_planning_heure_ouvrable[] = {
    {3, p_planning_heure_ouvrable, "rien", ""},
    {4, p_planning_heure_ouvrable, "rien", ""},
    {5, p_planning_heure_ouvrable, "rien", ""},
    {6, p_planning_heure_ouvrable, "rien", ""},
    {0}
};
static const OwlParam p_planning_heure_ouvrable_res[] = {
    {"planning",       "tout",   "Le Champ Planning cible (référence ou nom)"},
    {"ressource",      "chaîne", "Nom de la ressource concernée"},
    {"heureDébutMatin","chaîne", "Heure de début de matinée, au format « HHMM »"},
    {"heureFinMatin",  "chaîne", "Heure de fin de matinée, au format « HHMM »"},
    {"heureDébutAM",   "chaîne", "Heure de début d'après-midi, au format « HHMM » (vide pour aucune plage d'après-midi)"},
    {"heureFinAM",     "chaîne", "Heure de fin d'après-midi, au format « HHMM » (vide pour aucune plage d'après-midi)"},
    {"jourSemaine",    "entier", "Jour de la semaine concerné (1 à 7) ; omis ou 0 = tous les jours"},
    {0}
};
static const OwlSignature sig_planning_heure_ouvrable_res[] = {
    {4, p_planning_heure_ouvrable_res, "rien", ""},
    {5, p_planning_heure_ouvrable_res, "rien", ""},
    {6, p_planning_heure_ouvrable_res, "rien", ""},
    {7, p_planning_heure_ouvrable_res, "rien", ""},
    {0}
};
static const OwlParam p_planning_couleur_fond[] = {
    {"planning",   "tout",   "Le Champ Planning cible (référence ou nom)"},
    {"heureDébut", "chaîne", "Heure de début de la plage, au format « HHMM »"},
    {"heureFin",   "chaîne", "Heure de fin de la plage, au format « HHMM »"},
    {"ressource",  "chaîne", "Nom de la ressource concernée (chaîne vide = toutes les ressources)"},
    {"couleur",    "entier", "Couleur de fond appliquée à la plage"},
    {0}
};
static const OwlSignature sig_planning_couleur_fond[] = {
    {5, p_planning_couleur_fond, "rien", ""},
    {0}
};
static const OwlParam p_debug_planning_heure_ouvrable[] = {
    {"planning",    "tout",   "Le Champ Planning cible (référence ou nom)"},
    {"ressource",   "chaîne", "Nom de la ressource interrogée (chaîne vide = ignorer le réglage par ressource)"},
    {"jourSemaine", "entier", "Jour de la semaine interrogé (1 à 7)"},
    {0}
};
static const OwlSignature sig_debug_planning_heure_ouvrable[] = {
    {3, p_debug_planning_heure_ouvrable, "chaine", "Plage effective résolue « HHMM-HHMM » ou « HHMM-HHMM|HHMM-HHMM » (vide si aucune)"},
    {0}
};
/* Champ Planning — sélection + hit-test InfoXY (lot 5, ). */
static const OwlParam p_planning_select_plus[] = {
    {"planning", "tout", "Le Champ Planning cible (référence ou nom)"},
    {"rendezVous", "tout", "Rendez-vous à sélectionner : indice (base 1) ou variable RendezVous ; introuvable = sans effet"},
    {0}
};
static const OwlSignature sig_planning_select_plus[] = {
    {2, p_planning_select_plus, "rien", ""},
    {0}
};
static const OwlParam p_planning_select_moins[] = {
    {"planning", "tout", "Le Champ Planning cible (référence ou nom)"},
    {"rendezVous", "tout", "Rendez-vous à désélectionner : indice (base 1) ou variable RendezVous ; omis, vide la sélection courante"},
    {0}
};
static const OwlSignature sig_planning_select_moins[] = {
    {1, p_planning_select_moins, "rien", ""},
    {2, p_planning_select_moins, "rien", ""},
    {0}
};
static const OwlParam p_planning_info_xy[] = {
    {"planning", "tout", "Le Champ Planning cible (référence ou nom)"},
    {"typeInformation", "entier", "Information demandée : plnDateHeure (date-heure à la position), plnRendezVous (indice du rendez-vous à la position) ou plnRessource (ressource de la ligne), combinable avec plnOrigineÉcran"},
    {"x", "entier", "Coordonnée X en pixels à analyser (relative au champ sauf plnOrigineÉcran)"},
    {"y", "entier", "Coordonnée Y en pixels à analyser (relative au champ sauf plnOrigineÉcran)"},
    {0}
};
static const OwlSignature sig_planning_info_xy[] = {
    {4, p_planning_info_xy, "tout", "Date-heure (plnDateHeure, chaîne vide si aucune), indice entier du rendez-vous (plnRendezVous, -1 si aucun) ou nom de ressource (plnRessource, chaîne vide si aucune)"},
    {0}
};
static const OwlParam p_planning_plage_sel[] = {
    {"planning", "tout", "Le Champ Planning cible (référence ou nom)"},
    {"borne", "entier", "Borne lue : plnDateDébut (défaut) ou plnDateFin"},
    {0}
};
static const OwlSignature sig_planning_plage_sel[] = {
    {1, p_planning_plage_sel, "dateheure", "Date-heure de début de la plage horaire sélectionnée (Null si aucune sélection)"},
    {2, p_planning_plage_sel, "dateheure", "Date-heure de la borne demandée de la plage horaire sélectionnée (Null si aucune sélection)"},
    {0}
};
static const OwlParam p_debug_planning_selection[] = {
    {"planning", "tout", "Le Champ Planning dont on lit la sélection courante."},
    {0}
};
static const OwlSignature sig_debug_planning_selection[] = {
    {1, p_debug_planning_selection, "chaine", "Indice (base 1) du rendez-vous sélectionné, ou vide si aucun"},
    {0}
};
static const OwlParam p_debug_planning_info_xy[] = {
    {"planning", "tout", "Le Champ Planning monté interrogé."},
    {"typeInformation", "entier", "Information demandée (constante pln*)."},
    {"xPourMille", "entier", "Position horizontale en pour-mille de la plage horaire visible."},
    {"yPourMille", "entier", "Position verticale en pour-mille de la hauteur du champ."},
    {0}
};
static const OwlSignature sig_debug_planning_info_xy[] = {
    {4, p_debug_planning_info_xy, "tout", "Indice 1-based (plnRendezVous, -1 si aucun), nom de ressource (plnRessource) ou clé date-heure (plnDateHeure), vide si hors plage"},
    {0}
};
static const OwlParam p_debug_planning_hit_id[] = {
    {"planning", "tout", "Le Champ Planning monté interrogé."},
    {"xPourMille", "entier", "Position horizontale en pour-mille de la plage horaire visible."},
    {"yPourMille", "entier", "Position verticale en pour-mille de la hauteur du champ."},
    {0}
};
static const OwlSignature sig_debug_planning_hit_id[] = {
    {3, p_debug_planning_hit_id, "chaine", "Identité du rendez-vous dont la carte couvre la position, vide hors de toute carte"},
    {0}
};
static const OwlParam p_debug_planning_mois_hit_id[] = {
    {"planning", "tout", "Le Champ Planning monté interrogé (en vue mois)."},
    {"xPourMille", "entier", "Position horizontale en pour-mille de la largeur de la grille des jours."},
    {"yPourMille", "entier", "Position verticale en pour-mille de la hauteur de la grille des ressources."},
    {0}
};
static const OwlSignature sig_debug_planning_mois_hit_id[] = {
    {3, p_debug_planning_mois_hit_id, "chaine", "Identité du rendez-vous dont le bloc de la vue mois couvre la position, vide hors de tout bloc"},
    {0}
};
/*  — __DebugPlanningClicNavigation(champ, sens) : simule un clic sur la
 * fleche de navigation peinte (sens<0 precedente, sens>0 suivante), descripteur
 * debut=AAAAMMJJ|jours=N de la plage resultante (test-only). */
static const OwlParam p_debug_planning_clic_navigation[] = {
    {"planning", "tout",   "Champ Planning dont on clique une fleche de navigation."},
    {"sens",     "entier", "Sens de navigation : valeur negative = periode precedente, positive = suivante."},
    {0}
};
static const OwlSignature sig_debug_planning_clic_navigation[] = {
    {2, p_debug_planning_clic_navigation, "chaine", "Descripteur debut=AAAAMMJJ|jours=N de la plage après le clic"},
    {0}
};

static OwlNativeDef DEFS[] = {
    { .canonical="Info",          .nameEN="Info",
      .category="UI", .descFR="Boite d'information modale.",
      .descEN="Modal info dialog.",
      .signatures=sig_msg },
    { .canonical="Erreur",        .nameEN="Error",
      .category="UI", .descFR="Boite d'erreur modale.",
      .descEN="Modal error dialog.",
      .signatures=sig_msg },
    { .canonical="Avertissement", .nameEN="Warning",
      .category="UI", .descFR="Boite d'avertissement modale.",
      .descEN="Modal warning dialog.",
      .signatures=sig_msg },
    { .canonical="Sablier", .nameEN="HourGlass",
      .category="UI",
      .descFR="Transforme le curseur de la souris en curseur d'attente (sablier) pour signaler qu'un traitement long est en cours, et inversement. Sans argument ou avec Vrai : active le sablier. Avec Faux : restitue le curseur precedent. Les activations s'empilent : autant de restitutions que d'activations sont necessaires pour revenir au curseur d'origine.",
      .descEN="Turns the mouse cursor into a wait cursor (hourglass) to signal a long-running task, and back. With no argument or True: shows the hourglass. With False: restores the previous cursor. Activations stack: as many restorations as activations are needed to return to the original cursor.",
      .signatures=sig_sablier },
    { .canonical="ToastAffiche", .nameEN="ToastDisplay",
      .category="UI",
      .descFR="Affiche un message ephemere (toast) non bloquant, fade-out automatique. Cadrage et couleur de fond optionnels.",
      .descEN="Show a non-blocking ephemeral message (toast) with automatic fade-out. Optional alignment and background color.",
      .signatures=sig_toast },
    { .canonical="OuiNon",        .nameEN="YesNo",
      .category="UI",
      .descFR="Dialogue Oui/Non. Retour entier (Oui=1, Non=0).",
      .descEN="Yes/No dialog. Returns integer (Yes=1, No=0).",
      .signatures=sig_choice },
    { .canonical="Confirmer",     .nameEN="Confirm",
      .category="UI",
      .descFR="Dialogue Oui/Non/Annuler. Retour entier (Non=0, Oui=1, Annuler=2).",
      .descEN="Yes/No/Cancel dialog. Returns integer (No=0, Yes=1, Cancel=2).",
      .signatures=sig_choice },
    { .canonical="Saisie" "Cha\xc3\xae" "ne", .canonicalAscii="SaisieChaine", .nameEN="InputString",
      .category="UI",
      .descFR="Ouvre un dialogue modal demandant une chaîne de caractères et retourne la valeur saisie. La valeur par défaut optionnelle est proposée dans le champ ; elle est aussi la valeur retournée si l'utilisateur annule. Le paramètre Validé optionnel, passé par référence, vaut Faux en cas d'annulation. Un masque optionnel contraint la saisie (masque littéral à positions fixes, ou constante de forçage de casse).",
      .descEN="Opens a modal dialog asking for a string and returns the entered value. The optional default value is proposed in the field; it is also the value returned if the user cancels. The optional Validated parameter, passed by reference, is False when canceled. An optional mask constrains the input (fixed-position literal mask, or case-forcing constant).",
      .signatures=sig_saisie_chaine,
      .flags=OWL_NAT_OUT_PARAMS, .firstOutParamArg=2, .lastOutParamArg=2 },
    { .canonical="SaisieEntier", .nameEN="InputInteger",
      .category="UI",
      .descFR="Ouvre un dialogue modal demandant un nombre entier et retourne la valeur saisie. La valeur par défaut optionnelle est proposée ; elle est aussi retournée si l'utilisateur annule. Le paramètre Validé optionnel, passé par référence, vaut Faux en cas d'annulation.",
      .descEN="Opens a modal dialog asking for an integer and returns the entered value. The optional default value is proposed; it is also returned if the user cancels. The optional Validated parameter, passed by reference, is False when canceled.",
      .signatures=sig_saisie_entier,
      .flags=OWL_NAT_OUT_PARAMS, .firstOutParamArg=2, .lastOutParamArg=2 },
    { .canonical="SaisieNum\xc3\xa9" "rique", .canonicalAscii="SaisieNumerique", .nameEN="InputNumeric",
      .category="UI",
      .descFR="Ouvre un dialogue modal demandant une valeur décimale exacte et retourne la valeur saisie. La valeur par défaut optionnelle est proposée ; elle est aussi retournée si l'utilisateur annule. Le paramètre Validé optionnel, passé par référence, vaut Faux en cas d'annulation. Le retour se convertit proprement en réel, monétaire ou entier.",
      .descEN="Opens a modal dialog asking for an exact decimal value and returns the entered value. The optional default value is proposed; it is also returned if the user cancels. The optional Validated parameter, passed by reference, is False when canceled. The return coerces cleanly to real, currency or integer.",
      .signatures=sig_saisie_numerique,
      .flags=OWL_NAT_OUT_PARAMS, .firstOutParamArg=2, .lastOutParamArg=2 },
    { .canonical="SaisieDate", .nameEN="InputDate",
      .category="UI",
      .descFR="Ouvre un dialogue modal demandant une date et retourne la valeur saisie. La valeur par défaut optionnelle est proposée ; elle est aussi retournée si l'utilisateur annule. Le paramètre Validé optionnel, passé par référence, vaut Faux en cas d'annulation. Un format local optionnel interprète la saisie ; à défaut, le format du projet puis JJ/MM/AAAA.",
      .descEN="Opens a modal dialog asking for a date and returns the entered value. The optional default value is proposed; it is also returned if the user cancels. The optional Validated parameter, passed by reference, is False when canceled. An optional local format interprets the input; otherwise the project format, then DD/MM/YYYY.",
      .signatures=sig_saisie_date,
      .flags=OWL_NAT_OUT_PARAMS, .firstOutParamArg=2, .lastOutParamArg=2 },
    { .canonical="SaisieBool\xc3\xa9" "en", .canonicalAscii="SaisieBooleen", .nameEN="InputBoolean",
      .category="UI",
      .descFR="Ouvre un dialogue modal avec une case à cocher et retourne l'état choisi. L'état par défaut optionnel est proposé ; il est aussi retourné si l'utilisateur annule. Le paramètre Validé optionnel, passé par référence, vaut Faux en cas d'annulation.",
      .descEN="Opens a modal dialog with a check box and returns the chosen state. The optional default state is proposed; it is also returned if the user cancels. The optional Validated parameter, passed by reference, is False when canceled.",
      .signatures=sig_saisie_booleen,
      .flags=OWL_NAT_OUT_PARAMS, .firstOutParamArg=2, .lastOutParamArg=2 },
    { .canonical="__DebugSaisieInjecte", .canonicalAscii="__DebugSaisieInjecte",
      .nameEN="__DebugInjectInput", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Met en file une réponse simulée pour le prochain dialogue Saisie en mode test (API interne de test).",
      .descEN="Queues a simulated answer for the next Input dialog in test mode (internal test API).",
      .signatures=sig_saisie_injecte },
    { .canonical="fS\xc3\xa9lecteur", .canonicalAscii="fSelecteur", .nameEN="fSelect",
      .category="Fichiers",
      .descFR="Ouvre la boite de dialogue systeme de selection de fichier. Retourne le chemin complet du fichier choisi, ou \"\" si l'utilisateur annule. En mode fselMulti, les chemins choisis sont joints par un retour chariot.",
      .descEN="Opens the system file selection dialog. Returns the full path of the chosen file, or \"\" if the user cancels. In fselMulti mode, the chosen paths are joined by a carriage return.",
      .signatures=sig_fsel },
    { .canonical="fR\xc3\xa9pertoireS\xc3\xa9lecteur", .canonicalAscii="fRepertoireSelecteur", .nameEN="fSelectDirectory",
      .category="Fichiers",
      .descFR="Ouvre la boite de dialogue systeme de selection de repertoire. Retourne le chemin du repertoire choisi, ou \"\" si l'utilisateur annule.",
      .descEN="Opens the system directory selection dialog. Returns the path of the chosen directory, or \"\" if the user cancels.",
      .signatures=sig_frepsel },
    { .canonical="TestModeHeadless", .nameEN="TestHeadlessMode",
      .category="Test",
      .descFR="Active ou desactive le mode headless. En mode headless, les dialogs (Info, Erreur, Confirmer, ...) et Ouvre() court-circuitent l'affichage reel et retournent un fallback silencieux (Null ou bouton par defaut). Appel sans argument : retourne l'etat courant. Par defaut : ON sous owl test (reset au debut de chaque fichier), OFF en GUI normale.",
      .descEN="Enables or disables headless mode. When headless, dialogs (Info, Error, Confirm, ...) and Open() bypass actual display and return a silent fallback (Null or default button). Call with no argument: returns the current state. Defaults: ON under owl test (reset at the start of each file), OFF in normal GUI mode.",
      .signatures=sig_test_headless },
    { .canonical="TestSimuleSouris", .nameEN="TestSimulateMouse",
      .category="Test",
      .descFR="Declenche une action souris sur un champ UI. Forme 2-args : clic/double-clic (gauche ou droit), sans coordonnees ; en mode graphique, si le champ est affiche, un vrai clic est envoye au champ et emprunte donc le meme chemin qu'une interaction utilisateur. Forme 4-args : actions a coordonnees BoutonGauche/BoutonDroit/SurvolSouris et molette MoletteHaut/MoletteBas (mouvement +1/-1 derive de l'enum) ; ces variantes appellent directement le callback, la position et le mouvement transmis n'etant pas reproductibles par un clic. En mode headless, ou si le champ n'est pas affiche, le callback est appele directement. Si le callback cible n'est pas declare : no-op silencieux.",
      .descEN="Triggers a mouse action on a UI control. 2-arg form: click/double-click (left or right), no coords; in graphical mode, if the control is displayed, a real click is sent to it and therefore follows the same path as a user interaction. 4-arg form: coordinate-based BoutonGauche/BoutonDroit/SurvolSouris and wheel MoletteHaut/MoletteBas (movement +1/-1 derived from the enum); these variants invoke the callback directly, since the position and movement they carry cannot be reproduced by a click. In headless mode, or when the control is not displayed, the callback is invoked directly. If the target callback is missing: silent no-op.",
      .signatures=sig_test_simule_souris },
    { .canonical="D\xc3\xa9""clenche\xc3\x89v\xc3\xa9nement", .canonicalAscii="DeclencheEvenement",
      .nameEN="TriggerEvent", .category="UI",
      .descFR="Declenche par code le handler d'un evenement d'un champ, sans interaction utilisateur. La cible est le champ en objet (BTN_x) ou son nom en chaine (indirection). L'evenement est designe par une constante evt* (evtClic, evtAChaqueModification, evtToucheAppuyee...). Les parametres supplementaires sont transmis au handler selon la signature de l'evenement. Marche en headless comme en GUI. Si le handler cible n'est pas declare : no-op silencieux.",
      .descEN="Triggers a control event's handler by code, without user interaction. The target is the control as an object (BTN_x) or its name as a string (indirection). The event is given by an evt* constant (evtClick, evtEachChange, evtKeyDown...). Extra parameters are passed to the handler according to the event signature. Works in headless or GUI mode. If the target handler is missing: silent no-op.",
      .signatures=sig_declenche_evenement },
    { .canonical="Intercepte\xc3\x89v\xc3\xa9nement", .canonicalAscii="IntercepteEvenement",
      .nameEN="InterceptEvent", .category="UI",
      .descFR="Attache par code un traitement a un evenement nomme d'un champ (clic, modification, relachement de touche...), dynamiquement. La cible est le champ en objet (BTN_x) ou son nom en chaine ; l'evenement est designe par une constante evt* (evtClic, evtAChaqueModification, evtToucheRelachee...). Quand l'evenement survient, la procedure interceptee s'execute AVANT le bloc statique existant du champ ; le bloc statique s'execute ensuite par defaut, sauf si la procedure interceptee renvoie Faux (retour-main optionnel : le bloc statique est alors supprime). Un evenement sans bloc statique execute simplement la procedure. Une seule interception par couple (champ, evenement) : re-attacher remplace la precedente. L'interception est remise a zero a l'ouverture de la fenetre ; IntercepteEvenementFin la detache. Cible uniquement des evenements de CHAMP (constantes evt*) : pour la logique au niveau fenetre (fermeture, autorisation de fermeture, redimensionnement, touches globales), utiliser les blocs d'evenement de la fenetre (Fermeture, AutorisationFermeture, surChangementTaille...) ; pour agir a l'ouverture d'une fenetre, placer le code dans son corps de premier niveau. Distinct de DeclencheEvenement, qui execute un handler deja cable.",
      .descEN="Attaches a handler to a named control event (click, change, key release...) by code, dynamically. The target is the control as an object (BTN_x) or its name as a string; the event is given by an evt* constant (evtClick, evtEachChange, evtKeyUp...). When the event occurs, the intercepting procedure runs BEFORE the control's existing static block; the static block then runs by default, unless the intercepting procedure returns False (optional takeover: the static block is then suppressed). An event with no static block simply runs the procedure. Only one interception per (control, event) pair: re-attaching replaces the previous one. Interception is reset when the window opens; InterceptEventEnd detaches it. Targets CONTROL events only (evt* constants): for window-level logic (closing, close authorization, resize, global keys), use the window's event blocks (Closing, CloseAuthorization, onResize...); to run code when a window opens, place it in the window's top-level body. Distinct from TriggerEvent, which runs an already-wired handler.",
      .signatures=sig_intercepte_evenement },
    { .canonical="Intercepte\xc3\x89v\xc3\xa9nementFin", .canonicalAscii="IntercepteEvenementFin",
      .nameEN="InterceptEventEnd", .category="UI",
      .descFR="Detache une interception posee par IntercepteEvenement. Avec un evenement precis (constante evt*) : detache le couple (champ, evenement). Sans evenement : detache tous les evenements interceptes du champ. Detacher un couple non attache est sans effet.",
      .descEN="Detaches an interception set by InterceptEvent. With a specific event (evt* constant): detaches the (control, event) pair. Without an event: detaches all intercepted events of the control. Detaching a pair that is not attached has no effect.",
      .signatures=sig_intercepte_evenement_fin },
    { .canonical="TestSimuleSaisie", .nameEN="TestSimulateInput",
      .category="Test",
      .descFR="Ecrit un texte dans la propriete ..Valeur d'un champ de saisie et declenche le callback Modification du champ. Marche en headless comme en GUI.",
      .descEN="Writes a text into an input control's ..Value property and triggers its Modification callback. Works in headless or GUI mode.",
      .signatures=sig_test_simule_saisie },
    { .canonical="TestSimuleMenu", .nameEN="TestSimulateMenu",
      .category="Test",
      .descFR="Declenche par code le callback surSelection d'une option de menu, sans interaction reelle, comme un clic sur cette option. L'option est designee par son nom (ex. \"OPT_Nouveau\") et recherchee dans l'arbre du menu principal ou des menus contextuels de la fenetre. Une 3e valeur optionnelle (colonne d'un Champ Table, forme TABLE.COL_X) fixe le contexte d'un menu de loupe : elle devient MoiMeme dans le surSelection declenche. Marche en mode headless comme en GUI. Erreur detectee si l'option est introuvable ou si la fenetre n'a pas de menu affecte.",
      .descEN="Triggers a menu option's onSelection callback by code, without real interaction, like a click on that option. The option is given by its name (e.g. \"OPT_Nouveau\") and searched throughout the window's main menu or context menu trees. An optional 3rd value (a Table column, form TABLE.COL_X) sets a magnifier menu's context: it becomes MySelf inside the triggered onSelection. Works in headless or GUI mode. Error is raised if the option is not found or if the window has no assigned menu.",
      .signatures=sig_test_simule_menu },
    { .canonical="TestFenetreIconeLargeur", .nameEN="TestWindowIconWidth",
      .category="Test",
      .descFR="Retourne la largeur en pixels de la plus grande taille disponible de l'icone de la fenetre : 0 si aucune icone, -1 si la fenetre n'a pas de champ monte. Sert a verifier qu'une icone a bien ete appliquee sur un champ reel (TestModeHeadless(Faux)).",
      .descEN="Returns the width in pixels of the largest available size of the window icon: 0 if no icon, -1 if the window has no mounted control. Used to check that an icon was actually applied on a real control (TestHeadlessMode(False)).",
      .signatures=sig_test_fen_icone_largeur },
    { .canonical="TestArbreNoeudIcone", .nameEN="TestTreeNodeIcon",
      .category="Test",
      .descFR="Retourne la largeur en pixels de l'icone affichee sur le noeud designe par son chemin (segments separes par une tabulation) : 0 si aucune icone, -1 si l'arbre n'a pas de champ monte. Sert a verifier qu'une icone a bien ete appliquee sur un noeud reel (TestModeHeadless(Faux)).",
      .descEN="Returns the width in pixels of the icon shown on the node addressed by its path (segments separated by a tab): 0 if no icon, -1 if the tree has no mounted control. Used to check that an icon was actually applied on a real node (TestHeadlessMode(False)).",
      .signatures=sig_test_arbre_noeud_icone },
    { .canonical="ChampsDe",      .nameEN="ControlsOf",
      .category="UI",
      .descFR="Renvoie le tableau des noms des champs directs d'une fenetre ou d'un champ conteneur, dans l'ordre de creation. Les champs internes a un conteneur ne figurent pas dans la liste de la fenetre : ils apparaissent dans la liste du conteneur lui-meme. Un parent sans champ direct renvoie un tableau vide. Chaque nom obtenu s'exploite ensuite par indirection scopee ({nom, indChamp}..Propriete).",
      .descEN="Returns the array of the direct control names of a window or a container control, in creation order. Controls nested inside a container are not part of the window's list: they appear in the container's own list. A parent with no direct control returns an empty array. Each returned name can then be used through scoped indirection ({name, indControl}..Property).",
      .signatures=sig_champs_de },
    { .canonical="DonneFocus",    .nameEN="SetFocus",
      .category="UI",
      .descFR="Donne le focus clavier a un champ de saisie. Le champ peut etre une reference (SAI_X), une forme qualifiee (FEN_X.SAI_Y) ou un nom en chaine. Sans argument : le focus revient au champ en cours. Declenche surSortie sur le champ quitte puis surEntree sur le champ vise (aucun evenement si le champ est deja le champ en cours). A l'ouverture d'une fenetre, le premier champ saisissable recoit le focus automatiquement.",
      .descEN="Gives keyboard focus to an input control. The control may be a reference (SAI_X), a qualified form (FEN_X.SAI_Y) or a name string. With no argument: focus returns to the current control. Triggers onExit on the control being left then onEntry on the target (no event if it is already the current control). When a window opens, the first input control receives focus automatically.",
      .signatures=sig_donne_focus },
    { .canonical="FenEtat",       .nameEN="WinStatus",
      .category="UI",
      .descFR="Identifie ou modifie l'etat d'une fenetre. Sans argument ou avec un seul argument fenetre : renvoie la constante d'etat courante (Actif, AffichageSeulement, Grisé, Invisible ou Inexistant si la fenetre est fermee ou jamais ouverte). La fonction sert ainsi de test d'existence sans lever d'erreur. Avec un second argument : applique le nouvel etat et renvoie l'etat obtenu. FenEtat(fenetre, Inexistant) ferme la fenetre. Les etats de positionnement (ActifDevant, Dessus, DessusTout, Normal) et HorsEcran dependent du systeme et du z-order.",
      .descEN="Identifies or changes a window's state. With no argument or only the window argument: returns the current state constant (Active, DisplayOnly, Grayed, Invisible, or NotFound if the window is closed or was never opened). The function thus doubles as an existence test without raising an error. With a second argument: applies the new state and returns the resulting state. WinStatus(window, NotFound) closes the window. Positioning states (TopActive, Above, AboveAll, Normal) and OutsideScreen depend on the OS and z-order.",
      .signatures=sig_fenetre_etat },
    { .canonical="DonneFocusEtRetourUtilisateur", .nameEN="SetFocusAndReturnToUserInput",
      .category="UI",
      .descFR="Donne le focus a un champ ou a une fenetre et permet a l'utilisateur de reprendre la saisie. L'element peut etre une reference de champ (SAI_X), une forme qualifiee (FEN_X.SAI_Y), un nom en chaine, ou une fenetre (FEN_X) : dans ce dernier cas la fenetre est activee et le focus va au dernier champ saisi, ou au premier champ pouvant le prendre. Sans argument : le focus revient au champ en cours. Contrairement au comportement de reference, le code qui suit l'appel continue de s'executer.",
      .descEN="Gives focus to a control or a window and lets the user resume input. The element may be a control reference (SAI_X), a qualified form (FEN_X.SAI_Y), a name string, or a window (FEN_X): in the latter case the window is activated and focus goes to the last edited control, or to the first control that can take it. With no argument: focus returns to the current control. Unlike the reference behavior, the code following the call keeps executing.",
      .signatures=sig_donne_focus_retour },
    { .canonical="__DebugFeuilleStyle", .canonicalAscii="__DebugFeuilleStyle",
      .nameEN="__DebugStyleSheet", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Feuille de style courante d'un champ (API interne de test).",
      .descEN="Current style sheet of a control (internal test API).",
      .signatures=sig_debug_feuille_style },
    { .canonical="__DebugFeuilleStyleMenu", .canonicalAscii="__DebugFeuilleStyleMenu",
      .nameEN="__DebugMenuStyleSheet", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Feuille de style courante de la barre de menu (API interne de test).",
      .descEN="Current style sheet of the menu bar (internal test API).",
      .signatures=sig_debug_feuille_style_menu },
    { .canonical="__DebugFeuilleStyleMenuContextuel",
      .canonicalAscii="__DebugFeuilleStyleMenuContextuel",
      .nameEN="__DebugContextMenuStyleSheet", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Feuille de style du panneau d'un menu contextuel de la fenetre courante (API interne de test).",
      .descEN="Style sheet of a context menu panel of the current window (internal test API).",
      .signatures=sig_debug_feuille_style_menu_ctx },
    { .canonical="__DebugPoliceBarreMenu", .canonicalAscii="__DebugPoliceBarreMenu",
      .nameEN="__DebugMenuBarFont", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Police effective de la barre de menu, descripteur famille|taille|gras|italique (API interne de test).",
      .descEN="Effective menu bar font, descriptor family|size|bold|italic (internal test API).",
      .signatures=sig_debug_police_barre_menu },
    { .canonical="__DebugPoliceSousMenu", .canonicalAscii="__DebugPoliceSousMenu",
      .nameEN="__DebugMenuSubmenuFont", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Police effective d'un deroulant de menu, descripteur famille|taille|gras|italique (API interne de test).",
      .descEN="Effective drop-down menu font, descriptor family|size|bold|italic (internal test API).",
      .signatures=sig_debug_police_sousmenu },
    { .canonical="__DebugPoliceChamp", .canonicalAscii="__DebugPoliceChamp",
      .nameEN="__DebugControlFont", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Police effective d'un champ, descripteur famille|taille|gras|italique (API interne de test).",
      .descEN="Effective control font, descriptor family|size|bold|italic (internal test API).",
      .signatures=sig_debug_police_champ },
    { .canonical="__DebugEncreBarreMenu", .canonicalAscii="__DebugEncreBarreMenu",
      .nameEN="__DebugMenuBarInk", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Hauteur d'encre peinte (px) du texte de la barre de menu, mesure du rendu reel (API interne de test).",
      .descEN="Painted ink height (px) of the menu bar text, measured from the real rendering (internal test API).",
      .signatures=sig_debug_encre_barre_menu },
    { .canonical="__DebugDernierMessage", .canonicalAscii="__DebugDernierMessage",
      .nameEN="__DebugLastMessage", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Dernier message compose par une boite de message (API interne de test).",
      .descEN="Last message composed by a message box (internal test API).",
      .signatures=sig_debug_dernier_message },
    { .canonical="__CaptureFen\xc3\xaatre", .canonicalAscii="__CaptureFenetre",
      .nameEN="__CaptureWindow", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Capture une fenetre ouverte vers un fichier PNG, offscreen (API interne de polissage visuel). La fenetre doit etre ouverte avant l'appel.",
      .descEN="Captures an open window to a PNG file, offscreen (internal visual-polish API). The window must be open before the call.",
      .signatures=sig_capture_fenetre },
    { .canonical="__CaptureSousMenu", .canonicalAscii="__CaptureSousMenu",
      .nameEN="__CaptureSubmenu", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Capture le panneau deroule d'un sous-menu nomme vers un fichier PNG, offscreen, en preservant l'alpha (API interne de polissage visuel).",
      .descEN="Captures the drop-down panel of a named submenu to a PNG file, offscreen, preserving alpha (internal visual-polish API).",
      .signatures=sig_capture_sousmenu },
    { .canonical="__DebugMenuIc\xc3\xb4ne", .canonicalAscii="__DebugMenuIcone",
      .nameEN="__DebugMenuIcon", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Indique si une option de menu porte une icone effectivement resolue (API interne de test).",
      .descEN="Whether a menu option carries an effectively resolved icon (internal test API).",
      .signatures=sig_debug_menu_icone },
    { .canonical="__DebugTableCelluleEditable", .canonicalAscii="__DebugTableCelluleEditable",
      .nameEN="__DebugTableCellEditable", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Indique si une cellule de Table s'ouvrirait en édition au double-clic (API interne de test).",
      .descEN="Whether a table cell would open for editing on double-click (internal test API).",
      .signatures=sig_debug_table_cellule_editable },
    { .canonical="__DebugTableCelluleCochable", .canonicalAscii="__DebugTableCelluleCochable",
      .nameEN="__DebugTableCellCheckable", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Indique si l'utilisateur peut basculer la case à cocher d'une cellule de Table (API interne de test).",
      .descEN="Whether the user can toggle a table cell's check box (internal test API).",
      .signatures=sig_debug_table_cellule_cochable },
    { .canonical="__DebugTableCelluleEtatCoche", .canonicalAscii="__DebugTableCelluleEtatCoche",
      .nameEN="__DebugTableCellCheckState", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="État d'affichage de la case à cocher d'une cellule de Table (API interne de test).",
      .descEN="Display state of a table cell's check box (internal test API).",
      .signatures=sig_debug_table_cellule_etat_coche },
    { .canonical="__DebugTableCelluleCadrage", .canonicalAscii="__DebugTableCelluleCadrage",
      .nameEN="__DebugTableCellAlignment", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Alignement réel du contenu d'une cellule de Table, axe horizontal ou vertical (API interne de test).",
      .descEN="Real content alignment of a table cell, horizontal or vertical axis (internal test API).",
      .signatures=sig_debug_table_cellule_cadrage },
    { .canonical="__DebugTableCelluleCaseCadrage", .canonicalAscii="__DebugTableCelluleCaseCadrage",
      .nameEN="__DebugTableCellCheckAlignment", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Position horizontale réelle de l'indicateur de case d'une cellule booléenne de Table (API interne de test).",
      .descEN="Real horizontal position of a boolean table cell's check indicator (internal test API).",
      .signatures=sig_debug_table_cellule_case_cadrage },
    { .canonical="__DebugTableCelluleMasque", .canonicalAscii="__DebugTableCelluleMasque",
      .nameEN="__DebugTableCellMask", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Masque de saisie effectif de l'éditeur d'une cellule de Table (API interne de test).",
      .descEN="Effective input mask of a table cell editor (internal test API).",
      .signatures=sig_debug_table_cellule_masque },
    { .canonical="__DebugTableCelluleValideSaisie", .canonicalAscii="__DebugTableCelluleValideSaisie",
      .nameEN="__DebugTableCellValidatesInput", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Indique si le validateur de l'éditeur d'une cellule de Table accepte un texte donné (API interne de test).",
      .descEN="Whether a table cell editor's validator accepts a given text (internal test API).",
      .signatures=sig_debug_table_cellule_valide_saisie },
    { .canonical="__DebugTableCelluleTexteAffiche", .canonicalAscii="__DebugTableCelluleTexteAffiche",
      .nameEN="__DebugTableCellDisplayedText", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Texte effectivement affiché par une cellule de Table hors édition (API interne de test).",
      .descEN="Text actually displayed by a table cell outside editing (internal test API).",
      .signatures=sig_debug_table_cellule_texte_affiche },
    { .canonical="__DebugTableCelluleComboOptions", .canonicalAscii="__DebugTableCelluleComboOptions",
      .nameEN="__DebugTableCellComboOptions", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Options du déroulant permanent d'une cellule de Table combo, jointes par saut de ligne (API interne de test).",
      .descEN="Options of a combo table cell's permanent drop-down, joined by newline (internal test API).",
      .signatures=sig_debug_table_cellule_combo_options },
    { .canonical="__DebugTableCelluleComboSelection", .canonicalAscii="__DebugTableCelluleComboSelection",
      .nameEN="__DebugTableCellComboSelection", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Texte sélectionné du déroulant permanent d'une cellule de Table combo (API interne de test).",
      .descEN="Selected text of a combo table cell's permanent drop-down (internal test API).",
      .signatures=sig_debug_table_cellule_combo_selection },
    { .canonical="__DebugTableFiltreIN", .canonicalAscii="__DebugTableFiltreIN",
      .nameEN="__DebugTableFilterIN", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Pose un filtre multi-valeurs sur une colonne de Table via le chemin de filtrage réel (API interne de test).",
      .descEN="Sets a multi-value filter on a table column through the real filtering path (internal test API).",
      .signatures=sig_debug_table_filtre_in },
    { .canonical="__DebugTableColonneVisible", .canonicalAscii="__DebugTableColonneVisible",
      .nameEN="__DebugTableColumnVisible", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Valeurs d'une colonne pour les lignes non masquées de la Table montée (API interne de test).",
      .descEN="Column values for the non-hidden rows of the mounted table (internal test API).",
      .signatures=sig_debug_table_colonne_visible },
    { .canonical="__DebugTableValeursDistinctes", .canonicalAscii="__DebugTableValeursDistinctes",
      .nameEN="__DebugTableDistinctValues", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Valeurs distinctes d'une colonne (ordre de 1ère apparition), vides au-delà du seuil de cardinalité (API interne de test).",
      .descEN="Distinct values of a column (first-appearance order), empty beyond the cardinality threshold (internal test API).",
      .signatures=sig_debug_table_valeurs_distinctes },
    { .canonical="__DebugTableFiltreType", .canonicalAscii="__DebugTableFiltreType",
      .nameEN="__DebugTableFilterType", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Type du filtre actif sur une colonne de Table (constante filtre*, 0 si aucun) via le pont réel (API interne de test).",
      .descEN="Active filter type on a table column (filter* constant, 0 if none) through the real bridge (internal test API).",
      .signatures=sig_debug_table_filtre_type },
    { .canonical="__DebugPositionImageBouton", .canonicalAscii="__DebugPositionImageBouton",
      .nameEN="__DebugButtonImagePosition", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Position d'image appliquee a un bouton (API interne de test).",
      .descEN="Applied image position of a button (internal test API).",
      .signatures=sig_debug_position_image_bouton },
    { .canonical="__DebugBoutonIconeSurvol", .canonicalAscii="__DebugBoutonIconeSurvol",
      .nameEN="__DebugButtonHoverIcon", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Indique si une icone de survol est armee sur un bouton (API interne de test).",
      .descEN="Whether a hover icon is armed on a button (internal test API).",
      .signatures=sig_debug_bouton_icone_survol },
    { .canonical="__DebugBoutonCalendrier", .canonicalAscii="__DebugBoutonCalendrier",
      .nameEN="__DebugCalendarButton", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Indique si le bouton calendrier est materialise sur un champ de saisie (API interne de test).",
      .descEN="Whether the calendar button is materialized on an input field (internal test API).",
      .signatures=sig_debug_bouton_calendrier },
    { .canonical="__DebugBoutonCalendrierChoisir", .canonicalAscii="__DebugBoutonCalendrierChoisir",
      .nameEN="__DebugCalendarButtonPick", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Simule la selection d'une date dans l'assistant d'un champ de saisie (API interne de test).",
      .descEN="Simulates picking a date in an input field's assistant (internal test API).",
      .signatures=sig_debug_bouton_calendrier_choisir },
    { .canonical="__DebugCalendrierEtat", .canonicalAscii="__DebugCalendrierEtat",
      .nameEN="__DebugCalendarState", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Etat effectif du widget calendrier monte : selection, mois affiche, bornes, 1er jour (API interne de test).",
      .descEN="Effective state of the mounted calendar widget: selection, shown month, bounds, first day (internal test API).",
      .signatures=sig_debug_calendrier_etat },
    { .canonical="__DebugCalendrierSimuleClicJour", .canonicalAscii="__DebugCalendrierSimuleClicJour",
      .nameEN="__DebugCalendarSimulateDayClick", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Emet le signal de clic d'un jour sur un champ calendrier monte pour declencher surSelectionJour (API interne de test).",
      .descEN="Emits a day-click signal on a mounted calendar field to trigger onDaySelected (internal test API).",
      .signatures=sig_debug_calendrier_simule_clic },
    { .canonical="__DebugCalendrierSimuleAffichageMois", .canonicalAscii="__DebugCalendrierSimuleAffichageMois",
      .nameEN="__DebugCalendarSimulateMonthShown", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Emet le signal de changement de mois affiche sur un champ calendrier monte pour declencher surAffichageMois (API interne de test).",
      .descEN="Emits a shown-month change signal on a mounted calendar field to trigger onMonthShown (internal test API).",
      .signatures=sig_debug_calendrier_simule_mois },
    { .canonical="__DebugCalendrierLocale", .canonicalAscii="__DebugCalendrierLocale",
      .nameEN="__DebugCalendarLocale", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Nom de la locale effective du widget calendrier monte, ex. fr_FR (API interne de test).",
      .descEN="Effective locale name of the mounted calendar widget, e.g. fr_FR (internal test API).",
      .signatures=sig_debug_calendrier_locale },
    { .canonical="__DebugCalendrierTaille", .canonicalAscii="__DebugCalendrierTaille",
      .nameEN="__DebugCalendarSize", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Taille effective du widget calendrier monte, descripteur largeur|hauteur (API interne de test).",
      .descEN="Effective size of the mounted calendar widget, width|height descriptor (internal test API).",
      .signatures=sig_debug_calendrier_taille },
    { .canonical="__DebugCalendrierPixelJour", .canonicalAscii="__DebugCalendrierPixelJour",
      .nameEN="__DebugCalendarDayPixel", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Couleur de fond reellement peinte pour un jour precis du calendrier monte, echantillonnee sur un grab offscreen (entier couleur, -1 si hors page affichee) (API interne de test).",
      .descEN="Background color actually painted for a specific day of the mounted calendar, sampled on an offscreen grab (color integer, -1 if off the shown page) (internal test API).",
      .signatures=sig_debug_calendrier_pixel_jour },
    { .canonical="__DebugAgendaEtat", .canonicalAscii="__DebugAgendaEtat",
      .nameEN="__DebugOrganizerState", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Plage visible effective du widget agenda monte, descripteur debut=AAAAMMJJ|jours=N ou mois en vue mois (API interne de test).",
      .descEN="Effective visible range of the mounted organizer widget, descriptor debut=AAAAMMJJ|jours=N or mois in month view (internal test API).",
      .signatures=sig_debug_agenda_etat },
    { .canonical="__DebugAgendaStyle", .canonicalAscii="__DebugAgendaStyle",
      .nameEN="__DebugOrganizerStyle", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Style effectif du widget agenda monte, descripteur header_h|time_col_w|card_radius (API interne de test).",
      .descEN="Effective style of the mounted organizer widget, header_h|time_col_w|card_radius descriptor (internal test API).",
      .signatures=sig_debug_agenda_style },
    { .canonical="__DebugAgendaMoisChrome", .canonicalAscii="__DebugAgendaMoisChrome",
      .nameEN="__DebugOrganizerMonthChrome", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Dimensions reelles de l'en-tete compact de la vue mois du widget agenda monte, descripteur entete_h|semcol_w (hauteur de la rangee des jours, largeur de la colonne numero de semaine) (API interne de test).",
      .descEN="Actual dimensions of the compact month-view header of the mounted organizer widget, entete_h|semcol_w descriptor (day-row height, week-number column width) (internal test API).",
      .signatures=sig_debug_agenda_mois_chrome },
    { .canonical="__DebugAgendaMoisPixelJour", .canonicalAscii="__DebugAgendaMoisPixelJour",
      .nameEN="__DebugOrganizerMonthDayPixel", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Couleur de fond reellement peinte pour un jour de la vue mois du widget agenda monte, echantillonnee sur un grab offscreen (entier couleur, -1 si hors page affichee) (API interne de test).",
      .descEN="Background color actually painted for a day of the mounted organizer month view, sampled on an offscreen grab (color integer, -1 if off the shown page) (internal test API).",
      .signatures=sig_debug_agenda_mois_pixel_jour },
    { .canonical="__DebugAgendaMoisSimuleThemeSombre", .canonicalAscii="__DebugAgendaMoisSimuleThemeSombre",
      .nameEN="__DebugOrganizerMonthSimulateDarkTheme", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Force un theme systeme sombre sur le calendrier enfant de la vue mois du widget agenda monte, pour exposer le fond de cellule reellement peint sous une base de palette sombre (API interne de test).",
      .descEN="Forces a dark system theme on the mounted organizer month-view child calendar, to expose the cell background actually painted under a dark palette base (internal test API).",
      .signatures=sig_debug_agenda_mois_simule_sombre },
    { .canonical="__DebugAgendaResultatDeplacement", .canonicalAscii="__DebugAgendaResultatDeplacement",
      .nameEN="__DebugOrganizerMoveResult", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Resultat d'un deplacement simule (saisie->relachement en pour-mille de la hauteur de la carte) sur le premier rendez-vous du widget agenda monte, descripteur debutKey|finKey (API interne de test).",
      .descEN="Result of a simulated move (press->release in per-mille of the card height) on the first appointment of the mounted organizer widget, debutKey|finKey descriptor (internal test API).",
      .signatures=sig_debug_agenda_resultat_deplacement },
    { .canonical="__DebugAgendaCurseur", .canonicalAscii="__DebugAgendaCurseur",
      .nameEN="__DebugOrganizerCursor", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Forme d'interaction resolue au survol du premier rendez-vous du widget agenda monte, resize (bord = redimensionnement) / move (corps = deplacement) / defaut (hors carte ou vue mois), pour un point donne en pour-mille de la hauteur de la carte (API interne de test).",
      .descEN="Interaction shape resolved when hovering the first appointment of the mounted organizer widget, resize (edge = resize) / move (body = drag) / defaut (outside a card or month view), for a point given in per-mille of the card height (internal test API).",
      .signatures=sig_debug_agenda_curseur },
    { .canonical="__DebugAgendaAimante", .canonicalAscii="__DebugAgendaAimante",
      .nameEN="__DebugOrganizerSnap", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Aimantation effective du widget agenda monte appliquee a une valeur brute en minutes, descripteur dep=N|dur=M (debut au pas de deplacement, duree au pas de duree) (API interne de test).",
      .descEN="Effective snapping of the mounted organizer widget applied to a raw minute value, dep=N|dur=M descriptor (start on the move step, duration on the duration step) (internal test API).",
      .signatures=sig_debug_agenda_aimante },
    { .canonical="__DebugAgendaClicNavigation", .canonicalAscii="__DebugAgendaClicNavigation",
      .nameEN="__DebugOrganizerNavClick", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Simule un clic sur la fleche de navigation peinte du widget agenda monte (sens negatif = periode precedente, positif = suivante) et retourne la plage visible resultante debut=AAAAMMJJ|jours=N (API interne de test).",
      .descEN="Simulates a click on the painted navigation arrow of the mounted organizer widget (negative = previous period, positive = next) and returns the resulting visible range debut=AAAAMMJJ|jours=N (internal test API).",
      .signatures=sig_debug_agenda_clic_navigation },
    { .canonical="__DebugPlanningRessources", .canonicalAscii="__DebugPlanningRessources",
      .nameEN="__DebugSchedulerResources", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Liste ordonnee des noms de ressources d'un Champ Planning, jointe par « | » (chaine vide si aucune) (API interne de test).",
      .descEN="Ordered list of resource names of a Scheduler field, joined by « | » (empty string if none) (internal test API).",
      .signatures=sig_debug_planning_res },
    { .canonical="__DebugPlanningLanes", .canonicalAscii="__DebugPlanningLanes",
      .nameEN="__DebugSchedulerLanes", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Noms des lanes reellement rendues d'un Champ Planning monte (une par ressource, ordre preserve), jointes par « | » (chaine vide si aucune). Lit le widget, pas le store (API interne de test).",
      .descEN="Names of the lanes actually rendered by a mounted Scheduler field (one per resource, order preserved), joined by « | » (empty string if none). Reads the widget, not the store (internal test API).",
      .signatures=sig_debug_planning_lanes },
    { .canonical="__DebugPlanningCardLane", .canonicalAscii="__DebugPlanningCardLane",
      .nameEN="__DebugSchedulerCardLane", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Nom de la lane (ressource) ou la carte du rendez-vous d'indice donne (1-based, ordre du store) est rendue dans un Champ Planning monte ; chaine vide si l'indice est hors plage ou la carte non rendue. Lit le widget (API interne de test).",
      .descEN="Name of the lane (resource) where the card of the appointment at the given index (1-based, store order) is rendered in a mounted Scheduler field; empty string if the index is out of range or the card is not rendered. Reads the widget (internal test API).",
      .signatures=sig_debug_planning_card_lane },
    { .canonical="__DebugPlanningLaneAxe", .canonicalAscii="__DebugPlanningLaneAxe",
      .nameEN="__DebugSchedulerLaneAxis", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Descripteur d'axe temps de la lane d'indice donne (1-based) d'un Champ Planning monte, au format debut=AAAAMMJJ|jours=N ; chaine vide si l'indice est hors plage. Lit le widget, pas le store (API interne de test).",
      .descEN="Time-axis descriptor of the lane at the given index (1-based) of a mounted Scheduler field, formatted debut=AAAAMMJJ|jours=N; empty string if the index is out of range. Reads the widget, not the store (internal test API).",
      .signatures=sig_debug_planning_lane_axe },
    { .canonical="__DebugPlanningLaneCompte", .canonicalAscii="__DebugPlanningLaneCompte",
      .nameEN="__DebugSchedulerLaneCount", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Nombre de rendez-vous comptes dans le sous-titre « N rendez-vous » de la lane d'indice donne (1-based) d'un Champ Planning monte, soit ceux de la periode temporelle reellement visible (jour, semaine ou mois selon la vue) ; -1 si l'indice est hors plage. Lit le widget, pas le store (API interne de test).",
      .descEN="Number of appointments counted in the « N appointments » subtitle of the lane at the given index (1-based) of a mounted Scheduler field, i.e. those in the actually visible time period (day, week or month depending on the view); -1 if the index is out of range. Reads the widget, not the store (internal test API).",
      .signatures=sig_debug_planning_lane_count },
    { .canonical="__DebugPlanningMoisCellule", .canonicalAscii="__DebugPlanningMoisCellule",
      .nameEN="__DebugSchedulerMonthCell", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Contenu rendu d'une cellule de la vue mois d'un Champ Planning monte (ligne d'indice donne 1-based, jour du mois 1..31), au format total=T|visible=V|plus=P ou T est le nombre de rendez-vous du jour pour la ressource, V le nombre de blocs effectivement peints et P le nombre masque par le badge « +P » ; chaine vide si l'indice est hors plage ou le champ n'est pas en vue mois. Lit le widget, pas le store (API interne de test).",
      .descEN="Rendered content of a cell of the month view of a mounted Scheduler field (row at the given index 1-based, day of month 1..31), formatted total=T|visible=V|plus=P where T is the number of that day's appointments for the resource, V the number of blocks actually painted and P the number hidden behind the « +P » badge; empty string if the index is out of range or the field is not in month view. Reads the widget, not the store (internal test API).",
      .signatures=sig_debug_planning_mois_cellule },
    { .canonical="__DebugPlanningCardBox", .canonicalAscii="__DebugPlanningCardBox",
      .nameEN="__DebugSchedulerCardBox", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Placement HORIZONTAL de la carte du rendez-vous d'indice donne (1-based, ordre du store) dans un Champ Planning monte, au format lane=L|x0=P|x1=Q ou L est l'indice de ligne (ressource) et P, Q les positions de debut et de fin en pour-mille de la plage horaire visible ; chaine vide si l'indice est hors plage ou la carte non rendue. Lit le widget, pas le store (API interne de test).",
      .descEN="HORIZONTAL placement of the card of the appointment at the given index (1-based, store order) in a mounted Scheduler field, formatted lane=L|x0=P|x1=Q where L is the row (resource) index and P, Q are the start and end positions in per-mille of the visible time range; empty string if the index is out of range or the card is not rendered. Reads the widget, not the store (internal test API).",
      .signatures=sig_debug_planning_card_box },
    { .canonical="__DebugPlanningBandeAllDay", .canonicalAscii="__DebugPlanningBandeAllDay",
      .nameEN="__DebugSchedulerAllDayBand", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Contenu de la sous-bande journee entiere en tete de la lane d'indice donne (1-based) d'un Champ Planning monte, au format n=N|overflow=K|ids=... ou N est le nombre de rendez-vous journee entiere de la lane visibles dans la bande, K le nombre masque au-dela des voies affichees (badge « +K ») et ids leurs identites separees par des virgules en ordre de store ; chaine vide si l'indice est hors plage. Lit le widget, pas le store (API interne de test).",
      .descEN="Content of the all-day sub-band at the head of the lane at the given index (1-based) of a mounted Scheduler field, formatted n=N|overflow=K|ids=... where N is the number of all-day appointments of the lane visible in the band, K the number hidden beyond the displayed rows (« +K » badge) and ids their comma-separated identities in store order; empty string if the index is out of range. Reads the widget, not the store (internal test API).",
      .signatures=sig_debug_planning_band_allday },
    { .canonical="__DebugPlanningPixelGrille", .canonicalAscii="__DebugPlanningPixelGrille",
      .nameEN="__DebugSchedulerGridPixel", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Couleur reellement peinte a une position de la grille partagee d'un Champ Planning monte (xPm, yPm en pour-mille de la grille), echantillonnee sur un grab offscreen : fond de carte surchargeable, shading des heures ouvrables. Entier couleur, -1 en headless ou hors de l'image. Lit le widget, pas le store (API interne de test).",
      .descEN="Color actually painted at a position of the shared grid of a mounted Scheduler field (xPm, yPm in per-mille of the grid), sampled on an offscreen grab: overridable card background, working-hours shading. Color integer, -1 in headless or outside the image. Reads the widget, not the store (internal test API).",
      .signatures=sig_debug_planning_pixel_grille },
    { .canonical="__DebugPlanningAimante", .canonicalAscii="__DebugPlanningAimante",
      .nameEN="__DebugSchedulerSnap", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Aimantation EFFECTIVE du debut (pas de deplacement) du widget Planning monte appliquee a une minute-du-jour brute : verrouille que la granularite posee par propriete pilote bien le pas. Entier minute-du-jour aimante, -1 si le widget est absent. Lit le widget, pas le store (API interne de test).",
      .descEN="Effective start snapping (movement step) of the mounted Scheduler widget applied to a raw minute-of-day: locks that the granularity set via property actually drives the step. Snapped minute-of-day integer, -1 if the widget is absent. Reads the widget, not the store (internal test API).",
      .signatures=sig_debug_planning_aimante },
    { .canonical="__DebugPlanningResultatDeplacement", .canonicalAscii="__DebugPlanningResultatDeplacement",
      .nameEN="__DebugSchedulerMoveResult", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Resultat d'un deplacement ou redimensionnement simule (saisie->relachement, X/Y en pour-mille de la largeur de la carte et de la hauteur de la ligne de ressource) de la carte du rendez-vous d'indice donne (1-based, ordre du store) dans un Champ Planning monte. La saisie en X resout le geste (bord gauche/droit = redimensionnement d'une seule borne, corps = deplacement du debut et de la fin avec eventuel changement de ligne). Descripteur ressource|debutKey|finKey (cles AAAAMMJJHHMMSS), chaine vide si l'indice est hors plage ou la carte non rendue. Ne mute pas le modele, lit le widget (API interne de test).",
      .descEN="Result of a simulated move or resize (press->release, X/Y in per-mille of the card width and of the resource row height) of the card of the appointment at the given index (1-based, store order) in a mounted Scheduler field. The X press resolves the gesture (left/right edge = resize of a single bound, body = move of both start and end with a possible row change). Descriptor resource|startKey|endKey (AAAAMMJJHHMMSS keys), empty string if the index is out of range or the card is not rendered. Does not mutate the model, reads the widget (internal test API).",
      .signatures=sig_debug_planning_resultat_deplacement },
    { .canonical="__DebugPlanningAppliqueDeplacement", .canonicalAscii="__DebugPlanningAppliqueDeplacement",
      .nameEN="__DebugSchedulerApplyMove", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Applique un deplacement ou redimensionnement simule (meme math que __DebugPlanningResultatDeplacement) a la carte du rendez-vous d'indice donne (1-based, ordre du store) d'un Champ Planning monte : mute le rendez-vous (DateDebut/DateFin, et Ressource si la carte change de ligne), re-synchronise le widget et declenche surDeplacementRendezVous, sauf si le geste laisse la carte a sa position (aucune mutation ni evenement). Renvoie le descripteur ressource|debutKey|finKey applique, chaine vide si l'indice est hors plage ou la carte non rendue (API interne de test).",
      .descEN="Applies a simulated move or resize (same math as __DebugSchedulerMoveResult) to the card of the appointment at the given index (1-based, store order) of a mounted Scheduler field: mutates the appointment (StartDate/EndDate, and Resource if the card moves to another row), re-synchronizes the widget and fires onMoveAppointment, unless the gesture leaves the card in place (no mutation nor event). Returns the applied descriptor resource|startKey|endKey, empty string if the index is out of range or the card is not rendered (internal test API).",
      .signatures=sig_debug_planning_applique_deplacement },
    { .canonical="__DebugPlanningMoisResultatDeplacement", .canonicalAscii="__DebugPlanningMoisResultatDeplacement",
      .nameEN="__DebugSchedulerMonthMoveResult", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Resultat d'un deplacement cellulaire simule (vue mois) de la carte du rendez-vous d'indice donne (1-based, ordre du store) d'un Champ Planning monte vers la cellule designee par cibleXPm/cibleYPm en pour-mille de la grille mois (x = largeur des colonnes-jours, y = hauteur des lignes-ressources). Le nouveau jour est la colonne cible, l'heure-de-jour et la duree d'origine sont conservees (pas de snap horaire : la granularite est le jour), la ressource devient la ligne cible. Descripteur ressource|debutKey|finKey (cles AAAAMMJJHHMMSS), chaine vide hors vue mois, hors plage ou carte non rendue. Ne mute pas le modele, lit le widget (API interne de test).",
      .descEN="Result of a simulated cellular move (month view) of the card of the appointment at the given index (1-based, store order) of a mounted Scheduler field towards the cell designated by cibleXPm/cibleYPm in per-mille of the month grid (x = day columns width, y = resource rows height). The new day is the target column, the time-of-day and the original duration are preserved (no time snapping: granularity is the day), the resource becomes the target row. Descriptor resource|startKey|endKey (AAAAMMJJHHMMSS keys), empty string outside month view, out of range or when the card is not rendered. Does not mutate the model, reads the widget (internal test API).",
      .signatures=sig_debug_planning_mois_resultat_deplacement },
    { .canonical="__DebugPlanningMoisAppliqueDeplacement", .canonicalAscii="__DebugPlanningMoisAppliqueDeplacement",
      .nameEN="__DebugSchedulerMonthApplyMove", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Applique un deplacement cellulaire simule (meme math que __DebugPlanningMoisResultatDeplacement) a la carte du rendez-vous d'indice donne (1-based, ordre du store) d'un Champ Planning monte en vue mois : mute le rendez-vous (DateDebut/DateFin avec heure-de-jour et duree conservees, et Ressource si la cellule change de ligne), re-synchronise le widget et declenche surDeplacementRendezVous, sauf si la cellule cible egale la cellule d'origine (aucune mutation ni evenement). Renvoie le descripteur ressource|debutKey|finKey applique, chaine vide hors vue mois, hors plage ou carte non rendue (API interne de test).",
      .descEN="Applies a simulated cellular move (same math as __DebugSchedulerMonthMoveResult) to the card of the appointment at the given index (1-based, store order) of a mounted Scheduler field in month view: mutates the appointment (StartDate/EndDate with preserved time-of-day and duration, and Resource if the cell moves to another row), re-synchronizes the widget and fires onMoveAppointment, unless the target cell equals the origin cell (no mutation nor event). Returns the applied descriptor resource|startKey|endKey, empty string outside month view, out of range or when the card is not rendered (internal test API).",
      .signatures=sig_debug_planning_mois_applique_deplacement },
    { .canonical="__DebugPlanningAppliqueEdition", .canonicalAscii="__DebugPlanningAppliqueEdition",
      .nameEN="__DebugSchedulerApplyEdit", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Synthetise un double-clic au point (xPm, yPm) en pour-mille de la grille partagee d'un Champ Planning monte, passe par le hit-test de production (carte en vue jour/semaine, bloc en vue mois) et declenche surEditionRendezVous via le meme pont que la souris. Renvoie l'identite du rendez-vous double-clique, chaine vide si aucune carte ne couvre le point. Ne mute pas le modele (API interne de test).",
      .descEN="Synthesizes a double-click at point (xPm, yPm) in per-mille of the shared grid of a mounted Scheduler field, goes through the production hit-test (card in day/week view, block in month view) and fires onEditAppointment via the same bridge as the mouse. Returns the identity of the double-clicked appointment, empty string if no card covers the point. Does not mutate the model (internal test API).",
      .signatures=sig_debug_planning_applique_edition },
    { .canonical="__DebugPlanningAppliqueCreation", .canonicalAscii="__DebugPlanningAppliqueCreation",
      .nameEN="__DebugSchedulerApplyCreate", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Applique un glisser sur une plage vide (vue jour/semaine) d'un Champ Planning monte : la ressource est la lane de saisie (pressYPm), la plage l'intervalle de temps saisie->relachement sur l'axe horizontal (aimante au pas de deplacement, un clic simple cree un creneau d'un pas de granularite). Pose ..DateDebut/..DateFin et declenche surCreationRendezVous(ressource, debut, fin). Renvoie le descripteur ressource|debutKey|finKey applique, chaine vide sans lane (API interne de test).",
      .descEN="Applies a drag over an empty range (day/week view) of a mounted Scheduler field: the resource is the press lane (pressYPm), the range is the press->release time interval on the horizontal axis (snapped to the move step, a plain click creates a one-granularity-step slot). Sets ..StartDate/..EndDate and fires onCreateAppointment(resource, start, end). Returns the applied descriptor resource|startKey|endKey, empty string without a lane (internal test API).",
      .signatures=sig_debug_planning_applique_creation },
    { .canonical="__DebugPlanningMoisAppliqueCreation", .canonicalAscii="__DebugPlanningMoisAppliqueCreation",
      .nameEN="__DebugSchedulerMonthApplyCreate", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Applique un clic sur une cellule vide de la vue mois d'un Champ Planning monte : la ressource est la ligne cible (cibleYPm), le jour la colonne cible (cibleXPm), le creneau par defaut debute a l'heure de debut de plage visible (duree = un pas de granularite). Pose ..DateDebut/..DateFin et declenche surCreationRendezVous(ressource, debut, fin). Renvoie le descripteur ressource|debutKey|finKey applique, chaine vide hors vue mois ou hors grille (API interne de test).",
      .descEN="Applies a click on an empty cell of the month view of a mounted Scheduler field: the resource is the target row (cibleYPm), the day the target column (cibleXPm), the default slot starts at the visible range start hour (duration = one granularity step). Sets ..StartDate/..EndDate and fires onCreateAppointment(resource, start, end). Returns the applied descriptor resource|startKey|endKey, empty string outside month view or off-grid (internal test API).",
      .signatures=sig_debug_planning_mois_applique_creation },
    { .canonical="__DebugPlanningHeureOuvrable", .canonicalAscii="__DebugPlanningHeureOuvrable",
      .nameEN="__DebugSchedulerWorkingHour", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Plage horaire travaillee EFFECTIVE resolue d'un Champ Planning pour une ressource et un jour de semaine donnes, apres application de la priorite ressource > jour > style. Format HHMM-HHMM (une tranche) ou HHMM-HHMM|HHMM-HHMM (matin|apres-midi), chaine vide si aucune. Une ressource vide ignore le palier par ressource (API interne de test).",
      .descEN="EFFECTIVE resolved working time range of a Scheduler field for a given resource and day of week, after applying the resource > day > style priority. Format HHMM-HHMM (one slice) or HHMM-HHMM|HHMM-HHMM (morning|afternoon), empty string if none. An empty resource ignores the per-resource tier (internal test API).",
      .signatures=sig_debug_planning_heure_ouvrable },
    { .canonical="__DebugPlanningSelection", .canonicalAscii="__DebugPlanningSelection",
      .nameEN="__DebugSchedulerSelection", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Indice (base 1) du rendez-vous actuellement selectionne d'un Champ Planning (selection unique), chaine vide si aucun. Lit le store (API interne de test).",
      .descEN="Index (1-based) of the currently selected appointment of a Scheduler field (single selection), empty string if none. Reads the store (internal test API).",
      .signatures=sig_debug_planning_selection },
    { .canonical="__DebugPlanningInfoXY", .canonicalAscii="__DebugPlanningInfoXY",
      .nameEN="__DebugSchedulerInfoXY", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Hit-test INVERSE du placement des cartes d'un Champ Planning monte, dans le meme repere pour-mille que __DebugPlanningCardBox (x = pour-mille de la plage horaire visible, y = pour-mille de la hauteur du champ, lignes de ressource reparties egalement). Selon le type demande : plnRendezVous renvoie l'indice 1-based de la carte couvrant la position (-1 si aucune), plnRessource le nom de la ressource de la ligne (chaine vide hors plage), plnDateHeure la cle AAAAMMJJHHMMSS a la position (chaine vide hors plage). Lit le widget, pas le store (API interne de test).",
      .descEN="INVERSE hit-test of the card placement of a mounted Scheduler field, in the same per-mille frame as __DebugSchedulerCardBox (x = per-mille of the visible time range, y = per-mille of the field height, resource rows evenly split). Depending on the requested type: plnRendezVous returns the 1-based index of the card covering the position (-1 if none), plnRessource the name of the row's resource (empty string out of range), plnDateHeure the AAAAMMJJHHMMSS key at the position (empty string out of range). Reads the widget, not the store (internal test API).",
      .signatures=sig_debug_planning_info_xy },
    { .canonical="__DebugPlanningHitId", .canonicalAscii="__DebugPlanningHitId",
      .nameEN="__DebugSchedulerHitId", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Identite du rendez-vous dont la carte couvre la position dans un Champ Planning monte, dans le meme repere pour-mille que __DebugPlanningCardBox (x = pour-mille de la plage horaire visible, y = pour-mille de la hauteur du champ, lignes de ressource reparties egalement) ; chaine vide hors de toute carte. C'est cette identite qui designe la carte lors d'un deplacement souris, puis sert a appliquer le geste. Lit le widget, pas le store (API interne de test).",
      .descEN="Identity of the appointment whose card covers the position in a mounted Scheduler field, in the same per-mille frame as __DebugSchedulerCardBox (x = per-mille of the visible time range, y = per-mille of the field height, resource rows evenly split); empty string outside any card. This identity designates the card during a mouse move, then is used to apply the gesture. Reads the widget, not the store (internal test API).",
      .signatures=sig_debug_planning_hit_id },
    { .canonical="__DebugPlanningMoisHitId", .canonicalAscii="__DebugPlanningMoisHitId",
      .nameEN="__DebugSchedulerMonthHitId", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Identite du rendez-vous dont le bloc empile de la vue mois d'un Champ Planning monte couvre la position, dans le repere pour-mille de la grille (x = pour-mille de la largeur des jours, y = pour-mille de la hauteur des lignes de ressource) ; chaine vide hors de tout bloc, hors vue mois ou widget non monte. C'est l'identite designee par un clic de selection en vue mois. Lit le widget, pas le store (API interne de test).",
      .descEN="Identity of the appointment whose stacked block of the month view of a mounted Scheduler field covers the position, in the per-mille frame of the grid (x = per-mille of the day columns width, y = per-mille of the resource rows height); empty string outside any block, out of month view or when the widget is not mounted. This is the identity designated by a selection click in month view. Reads the widget, not the store (internal test API).",
      .signatures=sig_debug_planning_mois_hit_id },
    { .canonical="__DebugPlanningClicNavigation", .canonicalAscii="__DebugPlanningClicNavigation",
      .nameEN="__DebugSchedulerNavClick", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Simule un clic sur la fleche de navigation peinte du widget Planning monte (sens negatif = periode precedente, positif = suivante) et retourne la plage visible resultante debut=AAAAMMJJ|jours=N (API interne de test).",
      .descEN="Simulates a click on the painted navigation arrow of the mounted Scheduler widget (negative = previous period, positive = next) and returns the resulting visible range debut=AAAAMMJJ|jours=N (internal test API).",
      .signatures=sig_debug_planning_clic_navigation },
    { .canonical="__DebugFenetreMinTaille", .canonicalAscii="__DebugFenetreMinTaille",
      .nameEN="__DebugWindowMinSize", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Taille minimale effective de la fenetre courante, descripteur largeur|hauteur (API interne de test).",
      .descEN="Effective minimum size of the current window, width|height descriptor (internal test API).",
      .signatures=sig_debug_fenetre_min_taille },
    { .canonical="__DebugOmbreFlou", .canonicalAscii="__DebugOmbreFlou",
      .nameEN="__DebugShadowBlur", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Rayon de flou de l'ombre portee courante d'un champ (API interne de test).",
      .descEN="Blur radius of a control's current drop shadow (internal test API).",
      .signatures=sig_debug_ombre_flou },
    { .canonical="__DebugRendCanevas", .canonicalAscii="__DebugRendCanevas",
      .nameEN="__DebugRenderCanvas", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Pompe des frames synchrones de surRendu sur un Champ Canevas, sans compositeur ni Timer (API interne de test).",
      .descEN="Pumps synchronous onRender frames on a Canvas field, without compositor or Timer (internal test API).",
      .signatures=sig_debug_rend_canevas },
    { .canonical="__DebugCanevasRatioDevice", .canonicalAscii="__DebugCanevasRatioDevice",
      .nameEN="__DebugCanvasDeviceRatio", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Ratio device/logique du backing d'un Champ Canevas (API interne de test).",
      .descEN="Device/logical ratio of a Canvas field backing (internal test API).",
      .signatures=sig_debug_canevas_ratio },
    { .canonical="__DebugCanevasLargeurBackingPx", .canonicalAscii="__DebugCanevasLargeurBackingPx",
      .nameEN="__DebugCanvasBackingWidthPx", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Largeur en pixels device du backing d'un Champ Canevas (API interne de test).",
      .descEN="Backing width in device pixels of a Canvas field (internal test API).",
      .signatures=sig_debug_canevas_largeur_backing },
    { .canonical="__DebugCanevasHauteurBackingPx", .canonicalAscii="__DebugCanevasHauteurBackingPx",
      .nameEN="__DebugCanvasBackingHeightPx", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Hauteur en pixels device du backing d'un Champ Canevas (API interne de test).",
      .descEN="Backing height in device pixels of a Canvas field (internal test API).",
      .signatures=sig_debug_canevas_hauteur_backing },
    { .canonical="__DebugPoliceHandleCanevas", .canonicalAscii="__DebugPoliceHandleCanevas",
      .nameEN="__DebugCanvasFontHandle", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Identifiant de la police en cache du backing d'un Champ Canevas (API interne de test).",
      .descEN="Cached font identifier of a Canvas field backing (internal test API).",
      .signatures=sig_debug_police_handle_canevas },
    { .canonical="__SimuleInteraction", .canonicalAscii="__SimuleInteraction",
      .nameEN="__SimulateInteraction", .category="Test", .flags=OWL_NAT_INTERNAL,
      .descFR="Pousse un evenement souris (survol/quitte/appui/relache) sur un champ pour exercer l'ombre dynamique (API interne de test).",
      .descEN="Pushes a mouse event (enter/leave/press/release) on a control to exercise dynamic shadow (internal test API).",
      .signatures=sig_simule_interaction },
    { .canonical="ToucheEnfonc\xc3\xa9" "e", .canonicalAscii="ToucheEnfoncee",
      .nameEN="KeyPressed",
      .category="UI",
      .descFR="Indique si une touche du clavier est physiquement enfoncee a l'instant de l'appel. La touche est designee par une constante tk*/te* ou un code ASCII (Asc(\"X\")). Renvoie Faux hors interaction utilisateur reelle (notamment sous test automatise). Un code hors-domaine renvoie Faux sans declencher d'erreur.",
      .descEN="Tells whether a keyboard key is physically held down at call time. The key is given as a tk*/te* constant or an ASCII code (Asc(\"X\")). Returns False outside real user interaction (notably under automated tests). An out-of-range code returns False without raising an error.",
      .signatures=sig_touche_enfoncee },
    { .canonical="EnvoieTouche", .nameEN="SendKey",
      .category="UI",
      .descFR="Injecte une frappe clavier complete (appui puis relachement) vers la fenetre active ou le champ qui a le focus. La touche est designee par une constante tk* ou un code ASCII (Asc(\"X\")). Permet de piloter par programme les touches sans caractere textuel (fleches, Echap, Entree). Si le champ focuse possede un handler surToucheAppuyee, il recoit la touche ; sinon elle remonte a la fenetre. Sans fenetre ouverte : sans effet, sans erreur.",
      .descEN="Injects a complete key stroke (press then release) toward the active window or the focused control. The key is given as a tk* constant or an ASCII code (Asc(\"X\")). Lets a program drive non-textual keys (arrows, Esc, Enter). If the focused control has an onKeyDown handler, it receives the key; otherwise it bubbles up to the window. With no open window: no effect, no error.",
      .signatures=sig_envoie_touche },
    { .canonical="Ouvre",         .nameEN="Open",
      .category="UI",
      .descFR="Ouvre une fenetre modale.",
      .descEN="Open a modal window.",
      .signatures=sig_ouvre },
    { .canonical="OuvreFille",    .nameEN="OpenChild",
      .category="UI",
      .descFR="Ouvre une fenetre fille non-modale : la fenetre s'affiche en parallele et l'appel rend la main immediatement. Chaque appel cree une instance independante.",
      .descEN="Open a non-modal child window: it shows alongside the caller and the call returns immediately. Each call creates an independent instance.",
      .signatures=sig_ouvre },
    { .canonical="OuvreSoeur",    .nameEN="OpenSibling",
      .category="UI",
      .descFR="Ouvre une fenetre soeur non-modale : comme OuvreFille mais sans relation hierarchique avec l'appelant. Ouvrir la meme fenetre plusieurs fois cree autant d'instances independantes.",
      .descEN="Open a non-modal sibling window: like OpenChild but without a hierarchical link to the caller. Opening the same window several times creates that many independent instances.",
      .signatures=sig_ouvre },
    { .canonical="Ferme",         .nameEN="Close",
      .category="UI",
      .descFR="Ferme la fenetre courante.",
      .descEN="Close the current window.",
      .signatures=sig_close },
    { .canonical="PoliceCharge",  .canonicalAscii="PoliceCharge",
      .nameEN="FontLoad",         .category="UI",
      .descFR="Charge un fichier de police (.ttf/.otf/.woff2) et renvoie son nom de famille, reutilisable comme valeur de la propriete Police..Nom d'un champ. Renvoie une chaine vide et signale une erreur lorsque le fichier est absent ou illisible.",
      .descEN="Loads a font file (.ttf/.otf/.woff2) and returns its family name, reusable as the value of a control's Font..Name property. Returns an empty string and reports an error when the file is missing or unreadable.",
      .signatures=sig_police_charge },
    { .canonical="DemandeMiseAJourIHM", .canonicalAscii="DemandeMiseAJourIHM",
      .nameEN="RequestUpdateUI",
      .category="UI",
      .descFR="Demande l'execution de l'evenement DemandeMiseAJour de la fenetre courante, pour rafraichir l'affichage apres un changement de donnees. L'evenement est execute immediatement, avant le retour de l'appel. Sans fenetre ouverte, ou si la fenetre ne declare pas cet evenement : sans effet et sans erreur.",
      .descEN="Requests execution of the current window's RequestRefresh event, to refresh the display after a data change. The event runs immediately, before the call returns. With no open window, or when the window declares no such event: no effect, no error.",
      .signatures=sig_demande_maj_ihm },
    { .canonical="FinProgramme",  .nameEN="EndProgram",
      .category="UI",
      .descFR="Termine l'application (avec message d'erreur optionnel).",
      .descEN="End the application (with optional error message).",
      .signatures=sig_fin },
    { .canonical="FenTaille",     .nameEN="WinSize",
      .category="UI",
      .descFR="Redimensionne, deplace, ou lit/fixe le mode d'affichage d'une fenetre. Sans dimensions : retourne le mode courant (TailleNormale | TailleMini | TailleMaxi). Fenetre omise ou \"\" : agit sur la fenetre active.",
      .descEN="Resizes, moves, or reads/sets the display mode of a window. Without dimensions: returns the current mode (normalSize | minSize | maxSize). Window omitted or \"\": acts on the active window.",
      .signatures=sig_fentaille },
    { .canonical="Maximise",      .nameEN="Maximize",
      .category="UI",
      .descFR="Agrandit la fenetre a sa taille maximale. Fenetre omise : fenetre active.",
      .descEN="Maximizes the window to its largest size. Window omitted: active window.",
      .signatures=sig_fen_etat },
    { .canonical="Iconise",       .nameEN="Iconize",
      .category="UI",
      .descFR="Reduit la fenetre sous forme d'icone. Fenetre omise : fenetre active.",
      .descEN="Minimizes the window to an icon. Window omitted: active window.",
      .signatures=sig_fen_etat },
    { .canonical="Restaure",      .nameEN="Restore",
      .category="UI",
      .descFR="Restaure la fenetre a sa taille normale depuis l'etat reduit ou agrandi. Fenetre omise : fenetre active.",
      .descEN="Restores the window to its normal size from the minimized or maximized state. Window omitted: active window.",
      .signatures=sig_fen_etat },

    /* Champ Table V1 — toutes les natives suivent le canon. */
    { .canonical="TableAjouteLigne", .nameEN="TableAddLine",
      .category="UI",
      .descFR="Ajoute une ligne en fin de table avec une valeur par colonne.",
      .descEN="Append a row to the table with one value per column.",
      .signatures=sig_table_add },
    { .canonical="TableIns\xc3\xa8reLigne", .canonicalAscii="TableInsereLigne",
      .nameEN="TableInsertLine",
      .category="UI",
      .descFR="Insere une ligne a l'indice indique (1-based), decalant les "
              "lignes suivantes. Indice absent ou -1 : avant la ligne en cours "
              "(aucune : a la fin). 0 : au debut. Superieur au nombre de "
              "lignes : a la fin. Valeurs optionnelles, une par colonne.",
      .descEN="Insert a row at the given 1-based index, shifting the following "
              "rows. Index omitted or -1: before the current row (none: at the "
              "end). 0: at the start. Greater than the row count: at the end. "
              "Optional values, one per column.",
      .signatures=sig_table_insert },
    { .canonical="TableSupprime", .nameEN="TableDelete",
      .category="UI",
      .descFR="Supprime la ligne specifiee (1-based).",
      .descEN="Remove the specified row (1-based).",
      .signatures=sig_table_rm },
    { .canonical="TableSupprimeTout", .nameEN="TableDeleteAll",
      .category="UI",
      .descFR="Vide la table de toutes ses lignes (conserve les colonnes).",
      .descEN="Empty all rows from the table (keeps columns).",
      .signatures=sig_table_simple },
    { .canonical="TableOccurrence", .nameEN="TableCount",
      .category="UI",
      .descFR="Nombre selon l'info (toTotal/toAffichee/toColonne/toVisible).",
      .descEN="Count by info type (toTotal/toShown/toColumn/toVisible).",
      .signatures=sig_table_occ },
    { .canonical="TableCherche", .nameEN="TableSearch",
      .category="UI",
      .descFR="Cherche une valeur dans une colonne (TABLE.COL) : indice 1-based "
              "de la premiere ligne correspondante, -1 sinon.",
      .descEN="Search a value in a column (TABLE.COL): 1-based index of the "
              "first matching row, -1 otherwise.",
      .signatures=sig_table_cherche },
    { .canonical="TableCherchePartout", .nameEN="TableSearchEverywhere",
      .category="UI",
      .descFR="Cherche une valeur dans TOUTES les colonnes d'une Table : indice "
              "1-based de la premiere ligne correspondante, -1 sinon "
              "(type par defaut : contient).",
      .descEN="Search a value across ALL columns of a Table: 1-based index of "
              "the first matching row, -1 otherwise (default mode: contains).",
      .signatures=sig_table_cherche_partout },
    { .canonical="TableModifieLigne", .nameEN="TableModifyLine",
      .category="UI",
      .descFR="Modifie les valeurs d'une ligne existante (1-based).",
      .descEN="Modify cell values of an existing row (1-based).",
      .signatures=sig_table_mod },
    { .canonical="TableEchangeLigne", .nameEN="TableSwapLine",
      .category="UI",
      .descFR="Échange deux lignes de la table identifiées par leur numéro (1-based).",
      .descEN="Swap two table rows identified by their number (1-based).",
      .signatures=sig_table_swap },
    { .canonical="TableD\xc3\xa9placeLigne", .canonicalAscii="TableDeplaceLigne",
      .nameEN="TableMoveLine",
      .category="UI",
      .descFR="Deplace une ligne avec decalage de l'intervalle. Destination = "
              "indice 1-based ou cible relative (tdSuivant, tdPremier, ...). "
              "Operation = tdDeplace (defaut), tdEchange, tdAfficheDestination "
              "(combinables). Retourne le nouvel indice de la ligne.",
      .descEN="Move a row, shifting the in-between rows. Destination = 1-based "
              "index or relative target (tdSuivant, tdPremier, ...). Operation = "
              "tdDeplace (default), tdEchange, tdAfficheDestination (combinable). "
              "Returns the row's new index.",
      .signatures=sig_table_deplace },
    { .canonical="TableSelectPlus", .nameEN="TableSelectPlus",
      .category="UI",
      .descFR="Selectionne la ligne specifiee. En multi, ajoute a la selection.",
      .descEN="Select the row. In multi-select, adds to selection.",
      .signatures=sig_table_sel },
    { .canonical="TableSelectMoins", .nameEN="TableSelectMinus",
      .category="UI",
      .descFR="De-selectionne la ligne specifiee.",
      .descEN="Deselect the row.",
      .signatures=sig_table_sel },
    { .canonical="TableSelect", .nameEN="TableSelected",
      .category="UI",
      .descFR="Indice de l'element selectionne, -1 si rien.",
      .descEN="Selected element index, -1 if none.",
      .signatures=sig_table_selN },
    { .canonical="TableSelectOccurrence", .nameEN="TableSelectCount",
      .category="UI",
      .descFR="Nombre d'elements selectionnes (multi-select).",
      .descEN="Number of selected elements (multi-select).",
      .signatures=sig_table_selOcc },
    { .canonical="TableTrie", .nameEN="TableSort",
      .category="UI",
      .descFR="Trie la table : '+NomColonne' croissant, '-NomColonne' decroissant.",
      .descEN="Sort table : '+ColumnName' ascending, '-ColumnName' descending.",
      .signatures=sig_table_sort },
    { .canonical="TableActiveFiltre", .nameEN="TableEnableFilter",
      .category="UI",
      .descFR="Active un filtre utilisateur sur une colonne (TABLE.COL, filtre*). "
              "Valeur vide retire le filtre.",
      .descEN="Enable a user filter on a column (TABLE.COL, filtre*). "
              "Empty value removes the filter.",
      .signatures=sig_table_filter },
    { .canonical="TableSaisieLoupe", .nameEN="TableInputSearch",
      .category="UI",
      .descFR="Passe une colonne (TABLE.COL) en saisie loupe, comme un clic sur "
              "l'icone loupe. Avec un operateur filtre* + valeur, applique le "
              "filtre ; avec un type recherche* (defaut), passe en mode "
              "recherche. Annulee par TableDesactiveFiltre.",
      .descEN="Switch a column (TABLE.COL) to search-icon input, as if the user "
              "clicked the magnifier. With a filtre* operator + value, applies "
              "the filter; with a recherche* type (default), enters search mode. "
              "Cancelled by TableDisableFilter.",
      .signatures=sig_table_saisie_loupe },
    { .canonical="TableD\xc3\xa9sactiveFiltre", .canonicalAscii="TableDesactiveFiltre",
      .nameEN="TableDisableFilter",
      .category="UI",
      .descFR="Retire les filtres d'une Table : tous (TABLE) ou celui d'une "
              "colonne (TABLE.COL).",
      .descEN="Remove Table filters: all of them (TABLE) or a single column's "
              "one (TABLE.COL).",
      .signatures=sig_table_disable_filter },
    { .canonical="TableColonnesFiltr\xc3\xa9""es", .canonicalAscii="TableColonnesFiltrees",
      .nameEN="TableFilteredColumn",
      .category="UI",
      .descFR="Rend les colonnes ayant un filtre actif : une entree "
              "\"<colonne>;<type>;<valeur>\" par RC, \"\" si aucune.",
      .descEN="Return columns with an active filter: one "
              "\"<column>;<type>;<value>\" entry per CR, \"\" if none.",
      .signatures=sig_table_filtered_col },
    { .canonical="TablePosition", .nameEN="TablePosition",
      .category="UI",
      .descFR="Affiche la table a partir d'une ligne, ou retourne la 1ere ligne visible.",
      .descEN="Show table from row, or return first visible row.",
      .signatures=sig_table_pos },
    { .canonical="TableInfoXY", .nameEN="TableInfoXY",
      .category="UI",
      .descFR="Info au point pixel (X,Y) : tiNumLigne/tiNumColonne/tiNomColonne.",
      .descEN="Info at pixel point (X,Y) : tiNumLine/tiNumColumn/tiNameColumn.",
      .signatures=sig_table_xy },
    { .canonical="TableVersExcel", .nameEN="TableToExcel",
      .category="UI",
      .descFR="Exporte le contenu de la table (entetes + donnees) vers un "
              "classeur Excel (.xlsx) relisable. Retourne Vrai si le fichier a "
              "ete ecrit, Faux + ErreurDetectee sur chemin invalide.",
      .descEN="Export the table content (headers + data) to a readable Excel "
              "workbook (.xlsx). Returns True if the file was written, False + "
              "ErrorDetected on an invalid path.",
      .signatures=sig_table_vers_excel,
      .methodBindings=MB_Table_VersExcel },
    { .canonical="TableVersPressePapier", .nameEN="TableToClipboard",
      .category="UI",
      .descFR="Copie le contenu de la table dans le presse-papier au format "
              "texte : entetes en premiere ligne, colonnes separees par une "
              "tabulation, lignes par un saut de ligne. Retourne Vrai si copie.",
      .descEN="Copy the table content to the clipboard as text: headers on the "
              "first line, columns separated by a tab, rows by a line feed. "
              "Returns True if copied.",
      .signatures=sig_table_vers_pp,
      .methodBindings=MB_Table_VersPressePapier },

    /* Champ Liste V1 — natives canon doc Collections (ListeXXX). */
    { .canonical="ListeAjoute", .nameEN="ListAdd",
      .category="UI",
      .descFR="Ajoute un element en fin de liste. Si Triee, repositionne automatiquement.",
      .descEN="Append an item to the list. If Sorted, auto-repositions.",
      .signatures=sig_liste_add,
      .methodBindings=MB_Liste_Ajoute },
    { .canonical="ListeIns\xc3\xa8re", .canonicalAscii="ListeInsere",
      .nameEN="ListInsert",
      .category="UI",
      .descFR="Insere un element a l'indice specifie (1-based).",
      .descEN="Insert an item at the specified 1-based index.",
      .signatures=sig_liste_insere,
      .methodBindings=MB_Liste_Insere },
    { .canonical="ListeSupprime", .nameEN="ListDelete",
      .category="UI",
      .descFR="Supprime l'element a l'indice specifie (1-based).",
      .descEN="Remove the item at the 1-based index.",
      .signatures=sig_liste_rm,
      .methodBindings=MB_Liste_Supprime },
    { .canonical="ListeSupprimeTout", .nameEN="ListDeleteAll",
      .category="UI",
      .descFR="Vide la liste de tous ses elements.",
      .descEN="Empty the list of all items.",
      .signatures=sig_liste_simple,
      .methodBindings=MB_Liste_SupprimeTout },
    { .canonical="ListeModifie", .nameEN="ListModify",
      .category="UI",
      .descFR="Modifie le texte d'un element existant (1-based).",
      .descEN="Modify the text of an existing item (1-based).",
      .signatures=sig_liste_modifie,
      .methodBindings=MB_Liste_Modifie },
    { .canonical="ListeAffiche", .nameEN="ListDisplay",
      .category="UI",
      .descFR="Force le rafraichissement de l'affichage de la liste.",
      .descEN="Force a redraw of the list display.",
      .signatures=sig_liste_simple,
      .methodBindings=MB_Liste_Affiche },
    { .canonical="ListeCherche", .nameEN="ListSeek",
      .category="UI",
      .descFR="Recherche un element par valeur. Retourne l'indice 1-based ou -1.",
      .descEN="Search for an item by value. Returns 1-based index or -1.",
      .signatures=sig_liste_cherche,
      .methodBindings=MB_Liste_Cherche },
    { .canonical="ListeOccurrence", .nameEN="ListCount",
      .category="UI",
      .descFR="Retourne le nombre d'elements dans la liste.",
      .descEN="Return the number of items in the list.",
      .signatures=sig_liste_occ,
      .methodBindings=MB_Liste_Occurrence },
    { .canonical="ListeTrie", .nameEN="ListSort",
      .category="UI",
      .descFR="Trie la liste alphabetiquement (asc par defaut).",
      .descEN="Sort the list alphabetically (asc by default).",
      .signatures=sig_liste_trie,
      .methodBindings=MB_Liste_Trie },
    { .canonical="ListeSelect", .nameEN="ListSelected",
      .category="UI",
      .descFR="Sans 2eme arg : indice 1-based de l'element selectionne (0 si rien). Avec : positionne la selection.",
      .descEN="Without 2nd arg: 1-based index of selected item (0 if none). With: positions selection.",
      .signatures=sig_liste_select,
      .methodBindings=MB_Liste_Select },
    { .canonical="ListeSelectPlus", .nameEN="ListSelectPlus",
      .category="UI",
      .descFR="Ajoute la ligne a la selection (mode multiselection). Accepte ligneSelectionnee.",
      .descEN="Add the row to the selection (multi-selection mode). Accepts ligneSelectionnee.",
      .signatures=sig_liste_sel_idx,
      .methodBindings=MB_Liste_SelectPlus },
    { .canonical="ListeSelectMoins", .nameEN="ListSelectMinus",
      .category="UI",
      .descFR="Retire la ligne de la selection (mode multiselection).",
      .descEN="Remove the row from the selection (multi-selection mode).",
      .signatures=sig_liste_sel_idx,
      .methodBindings=MB_Liste_SelectMoins },
    { .canonical="ListeSelectOccurrence", .nameEN="ListSelectCount",
      .category="UI",
      .descFR="Sans 2eme arg : nombre de lignes selectionnees. Avec rang : indice 1-based de la rang-eme ligne selectionnee.",
      .descEN="Without 2nd arg: number of selected rows. With rang: 1-based index of the rang-th selected row.",
      .signatures=sig_liste_sel_occ,
      .methodBindings=MB_Liste_SelectOccurrence },
    { .canonical="ListeD\xc3\xa9placeLigne", .canonicalAscii="ListeDeplaceLigne",
      .nameEN="ListMoveLine",
      .category="UI",
      .descFR="Deplace ou echange une ligne. Destination = indice 1-based ou cible relative (tdSuivant, tdPremier, ...). Operation = tdDeplace (defaut), tdEchange, tdAfficheDestination (combinables).",
      .descEN="Move or swap a row. Destination = 1-based index or relative target (tdSuivant, tdPremier, ...). Operation = tdDeplace (default), tdEchange, tdAfficheDestination (combinable).",
      .signatures=sig_liste_deplace,
      .methodBindings=MB_Liste_DeplaceLigne },
    { .canonical="ListeInfoXY", .nameEN="ListInfoXY",
      .category="UI",
      .descFR="Indice 1-based de la ligne au point pixel (X, Y) relatif au champ. -1 si zone vide.",
      .descEN="1-based row index at pixel point (X, Y) relative to the field. -1 if empty area.",
      .signatures=sig_liste_info_xy,
      .methodBindings=MB_Liste_InfoXY },

    /* Champ Arbre — natives Arbre* (MVP : peupler / vider / compter). */
    { .canonical="ArbreAjoute", .nameEN="TreeAdd",
      .category="UI",
      .descFR="Ajoute un noeud a l'arbre, designe par son chemin (segments separes par une tabulation). Cree les noeuds intermediaires manquants ; sans effet si le chemin existe deja.",
      .descEN="Adds a node to the tree, addressed by its path (segments separated by a tab). Creates missing intermediate nodes; no effect if the path already exists.",
      .signatures=sig_arbre_ajoute },
    { .canonical="ArbreSupprimeTout", .nameEN="TreeDeleteAll",
      .category="UI",
      .descFR="Vide l'arbre de tous ses noeuds.",
      .descEN="Empties the tree of all its nodes.",
      .signatures=sig_arbre_simple },
    { .canonical="ArbreSupprime", .nameEN="TreeDelete",
      .category="UI",
      .descFR="Retire de l'arbre le noeud designe par son chemin (segments separes par une tabulation) ainsi que tous ses descendants. Retourne Vrai si le noeud existait, Faux sinon (arbre inchange). Une selection portant sur le noeud supprime ou l'un de ses descendants est effacee.",
      .descEN="Removes from the tree the node addressed by its path (segments separated by a tab) together with all its descendants. Returns True if the node existed, False otherwise (tree unchanged). A selection on the deleted node or one of its descendants is cleared.",
      .signatures=sig_arbre_select_path },
    { .canonical="ArbreModifie", .nameEN="TreeModify",
      .category="UI",
      .descFR="Renomme le noeud designe par son chemin (segments separes par une tabulation) avec un nouveau libelle, en conservant ses fils, qui deviennent accessibles sous le nouveau chemin parent. Retourne Vrai si le noeud existait, Faux sinon (arbre inchange). Une selection portant sur le noeud ou l'un de ses descendants suit le renommage.",
      .descEN="Renames the node addressed by its path (segments separated by a tab) with a new label, keeping its children, which become reachable under the new parent path. Returns True if the node existed, False otherwise (tree unchanged). A selection on the node or one of its descendants follows the rename.",
      .signatures=sig_arbre_modifie },
    { .canonical="ArbreOccurrence", .nameEN="TreeCount",
      .category="UI",
      .descFR="Retourne le nombre total de noeuds de l'arbre (racines, intermediaires et feuilles).",
      .descEN="Returns the total number of nodes in the tree (roots, intermediate nodes and leaves).",
      .signatures=sig_arbre_occ },
    { .canonical="ArbreID", .nameEN="TreeID",
      .category="UI",
      .descFR="Construit, a partir d'un identifiant, un fragment de chemin a concatener a un segment (\"A\" + ArbreID(\"id2\")) pour designer precisement le noeud portant cet identifiant parmi des homonymes. Sans effet sur un noeud sans identifiant.",
      .descEN="Builds, from an identifier, a path fragment to concatenate to a segment (\"A\" + TreeID(\"id2\")) to address precisely the node bearing that identifier among homonyms. No effect on a node without an identifier.",
      .signatures=sig_arbre_id },
    { .canonical="ArbreR\xc3\xa9" "cup\xc3\xa8reIdentifiant", .canonicalAscii="ArbreRecupereIdentifiant",
      .nameEN="TreeIdentifier",
      .category="UI",
      .descFR="Retourne l'identifiant du noeud designe par son chemin (segments separes par une tabulation). Un chemin nu renvoie l'identifiant du premier noeud portant ce libelle ; un chemin qualifie par ArbreID cible l'homonyme exact. Chaine vide si le noeud n'a aucun identifiant ou si le chemin est introuvable.",
      .descEN="Returns the identifier of the node addressed by its path (segments separated by a tab). A bare path returns the identifier of the first node bearing that label; a path qualified by TreeID targets the exact homonym. Empty string if the node has no identifier or if the path is not found.",
      .signatures=sig_arbre_recupere_id },
    { .canonical="ArbreSelectPlus", .nameEN="TreeSelectPlus",
      .category="UI",
      .descFR="Selectionne le noeud designe par son chemin (segments separes par une tabulation) ; remplace la selection courante. Retourne Vrai si le noeud existe, Faux sinon (selection inchangee).",
      .descEN="Selects the node addressed by its path (segments separated by a tab); replaces the current selection. Returns True if the node exists, False otherwise (selection unchanged).",
      .signatures=sig_arbre_select_path },
    { .canonical="ArbreSelect", .nameEN="TreeSelect",
      .category="UI",
      .descFR="Retourne le chemin (segments separes par une tabulation) d'un noeud selectionne. Appele avec le seul arbre, renvoie le premier element de la selection. Appele avec (arbre, doublons, rang), renvoie le rang-ieme element selectionne (1-based, dans l'ordre d'ajout a la selection). Chaine vide si aucun noeud n'est selectionne ou si le rang est hors bornes.",
      .descEN="Returns the path (segments separated by a tab) of a selected node. Called with only the tree, returns the first element of the selection. Called with (tree, duplicates, rank), returns the rank-th selected element (1-based, in the order it was added to the selection). Empty string when no node is selected or when the rank is out of bounds.",
      .signatures=sig_arbre_select },
    { .canonical="ArbreSelectOccurrence", .nameEN="TreeSelectCount",
      .category="UI",
      .descFR="Retourne le nombre de noeuds actuellement selectionnes : 0 si aucun, 1 en selection unique, N en multi-selection.",
      .descEN="Returns the number of currently selected nodes: 0 if none, 1 in single selection, N in multi-selection.",
      .signatures=sig_arbre_select_occ },
    { .canonical="ArbreSelectMoins", .nameEN="TreeSelectMinus",
      .category="UI",
      .descFR="Deselectionne le noeud designe par son chemin (segments separes par une tabulation). Retourne Vrai si le noeud etait selectionne, Faux si le chemin n'existe pas.",
      .descEN="Clears the selection of the node addressed by its path (segments separated by a tab). Returns True if the node was selected, False if the path does not exist.",
      .signatures=sig_arbre_select_path },
    { .canonical="ArbreIns\xc3\xa8re", .canonicalAscii="ArbreInsere",
      .nameEN="TreeInsert",
      .category="UI",
      .descFR="Insere une nouvelle feuille comme frere du noeud designe par son chemin (segments separes par une tabulation), positionnee juste apres lui. Ne controle pas les doublons : un libelle deja present sous le meme parent cree un second noeud. Retourne Vrai si insere, Faux si le chemin frere n'existe pas (arbre inchange).",
      .descEN="Inserts a new leaf as a sibling of the node addressed by its path (segments separated by a tab), positioned right after it. Does not check for duplicates: a label already present under the same parent creates a second node. Returns True if inserted, False if the sibling path does not exist (tree unchanged).",
      .signatures=sig_arbre_insere },
    { .canonical="ArbreR\xc3\xa9" "cup\xc3\xa8reFils", .canonicalAscii="ArbreRecupereFils",
      .nameEN="TreeGiveChild",
      .category="UI",
      .descFR="Parcourt les fils directs du noeud designe par son chemin (segments separes par une tabulation ; vide pour la racine), dans l'ordre d'insertion. Avec aPremier, reinitialise le curseur et retourne le 1er fils ; avec aSuivant, retourne le fils suivant. Retourne une chaine vide une fois les fils epuises, sur une feuille ou sur un chemin inexistant.",
      .descEN="Iterates over the direct children of the node addressed by its path (segments separated by a tab; empty for the root), in insertion order. With tvFirst, resets the cursor and returns the first child; with tvNext, returns the next child. Returns an empty string once the children are exhausted, on a leaf or on a nonexistent path.",
      .signatures=sig_arbre_recupere_fils },
    { .canonical="ArbreD\xc3\xa9roule", .canonicalAscii="ArbreDeroule",
      .nameEN="TreeExpand",
      .category="UI",
      .descFR="Deroule (deplie) le noeud designe par son chemin (segments separes par une tabulation), sans toucher a l'etat de ses parents, freres ou fils. Retourne Vrai si le noeud existe, Faux sinon (aucun etat cree). Appel idempotent sur un noeud deja deroule.",
      .descEN="Expands (unfolds) the node addressed by its path (segments separated by a tab), leaving the state of its parents, siblings and children untouched. Returns True if the node exists, False otherwise (no state created). Idempotent on an already expanded node.",
      .signatures=sig_arbre_etat_set },
    { .canonical="ArbreEnroule", .nameEN="TreeCollapse",
      .category="UI",
      .descFR="Enroule (plie) le noeud designe par son chemin (segments separes par une tabulation), sans toucher a l'etat de ses parents, freres ou fils. Retourne Vrai si le noeud existe, Faux sinon.",
      .descEN="Collapses (folds) the node addressed by its path (segments separated by a tab), leaving the state of its parents, siblings and children untouched. Returns True if the node exists, False otherwise.",
      .signatures=sig_arbre_etat_set },
    { .canonical="ArbreEtat", .nameEN="TreeStatus",
      .category="UI",
      .descFR="Retourne l'etat pli/depli propre au noeud designe par son chemin (segments separes par une tabulation) : aEnroulé (plie, etat par defaut), aDéroulé (deplie), ou aErreur si le noeud n'existe pas. L'etat est independant de celui des parents et des fils.",
      .descEN="Returns the fold/unfold state of the node addressed by its path (segments separated by a tab): tvCollapse (folded, default state), tvExpand (unfolded), or tvError if the node does not exist. The state is independent of that of parents and children.",
      .signatures=sig_arbre_etat_get },
    { .canonical="ArbreCherche", .nameEN="TreeFind",
      .category="UI",
      .descFR="Recherche un element (noeud ou feuille) par son libelle exact (sensible a la casse) et retourne le chemin complet (segments separes par une tabulation) du premier element trouve dans l'ordre de parcours. Retourne une chaine vide si aucun element ne porte ce libelle.",
      .descEN="Searches for an element (node or leaf) by its exact label (case-sensitive) and returns the full path (segments separated by a tab) of the first element found in traversal order. Returns an empty string if no element bears that label.",
      .signatures=sig_arbre_cherche },
    { .canonical="ArbreTrie", .nameEN="TreeSort",
      .category="UI",
      .descFR="Trie les elements de l'arbre par libelle croissant, a tous les niveaux, sans creer ni supprimer de noeud : seul l'ordre des freres change, la hierarchie est preservee. Retourne toujours Vrai.",
      .descEN="Sorts the elements of the tree by ascending label, at every level, without creating or removing any node: only the order of siblings changes, the hierarchy is preserved. Always returns True.",
      .signatures=sig_arbre_trie },

    /* Champ Kanban — natives de peuplement (lot 2). */
    { .canonical="KanbanAjouteListe", .nameEN="KanbanAddList",
      .category="UI",
      .descFR="Ajoute une colonne (« liste ») au Champ Kanban, avec le titre donne, et renvoie la colonne creee (exposee comme Champ). La colonne est ajoutee en derniere position ; deux colonnes de meme titre restent distinctes.",
      .descEN="Adds a column (« list ») to the Kanban field, with the given title, and returns the created column (exposed as a Field). The column is appended last; two columns with the same title stay distinct.",
      .signatures=sig_kanban_ajoute_liste },
    { .canonical="KanbanAjouteCarte", .nameEN="KanbanAddCard",
      .category="UI",
      .descFR="Ajoute une carte (par copie) a une colonne du Champ Kanban et renvoie son indice 1-based dans la colonne. Respecte NbCarteMax de la colonne : 0 interdit tout ajout, N>0 plafonne a N cartes, -1 est illimite ; renvoie 0 si la carte n'est pas ajoutee.",
      .descEN="Adds a card (by copy) to a column of the Kanban field and returns its 1-based index within the column. Honors the column's NbCarteMax: 0 forbids any addition, N>0 caps at N cards, -1 is unlimited; returns 0 when the card is not added.",
      .signatures=sig_kanban_ajoute_carte },
    { .canonical="KanbanIns" "\xc3\xa8" "reCarte", .canonicalAscii="KanbanInsereCarte",
      .nameEN="KanbanInsertCard",
      .category="UI",
      .descFR="Insère une carte (par copie) à la position 1-based donnée dans une colonne du Champ Kanban et renvoie son indice ; les cartes suivantes se décalent. Respecte NbCarteMax de la colonne : 0 interdit toute insertion, N>0 plafonne à N cartes, -1 est illimité ; renvoie 0 si la carte n'est pas insérée.",
      .descEN="Inserts a card (by copy) at the given 1-based position in a column of the Kanban field and returns its index; the following cards shift down. Honors the column's NbCarteMax: 0 forbids any insertion, N>0 caps at N cards, -1 is unlimited; returns 0 when the card is not inserted.",
      .signatures=sig_kanban_insere_carte },
    { .canonical="KanbanSupprimeCarte", .nameEN="KanbanDeleteCard",
      .category="UI",
      .descFR="Supprime une carte d'une colonne du Champ Kanban, soit par son indice 1-based, soit en désignant directement l'objet carte (via la colonne ou le Champ Kanban). Les cartes restantes sont conservées et réindexées. Renvoie Vrai si une carte a été supprimée.",
      .descEN="Deletes a card from a column of the Kanban field, either by its 1-based index or by designating the card object directly (through the column or the Kanban field). Remaining cards are kept and reindexed. Returns True when a card was deleted.",
      .signatures=sig_kanban_supprime_carte },
    { .canonical="KanbanD" "\xc3\xa9" "placeCarte", .canonicalAscii="KanbanDeplaceCarte",
      .nameEN="KanbanMoveCard",
      .category="UI",
      .descFR="Déplace une carte dans sa colonne (réordonnancement par position) ou vers une autre colonne du même Champ Kanban (changement de liste, avec position facultative dans la colonne destination). Met à jour la liste d'appartenance et les indices des cartes. Renvoie Vrai si le déplacement a réussi.",
      .descEN="Moves a card within its column (reordering by position) or to another column of the same Kanban field (list change, with an optional position in the destination column). Updates the owning list and the card indices. Returns True when the move succeeded.",
      .signatures=sig_kanban_deplace_carte },

    /* Champ Kanban — natives de manipulation de colonnes (lot 3b). */
    { .canonical="KanbanIns" "\xc3\xa8" "reListe", .canonicalAscii="KanbanInsereListe",
      .nameEN="KanbanInsertList",
      .category="UI",
      .descFR="Insère une colonne (« liste ») à la position 1-based donnée dans le Champ Kanban, avec le titre donné, et renvoie la colonne créée (exposée comme Champ) ; les colonnes suivantes se décalent. Un titre vide est accepté tel quel.",
      .descEN="Inserts a column (« list ») at the given 1-based position in the Kanban field, with the given title, and returns the created column (exposed as a Field); the following columns shift along. An empty title is accepted as-is.",
      .signatures=sig_kanban_insere_liste },
    { .canonical="KanbanSupprimeListe", .nameEN="KanbanDeleteList",
      .category="UI",
      .descFR="Supprime une colonne du Champ Kanban, soit par son indice 1-based, soit en désignant directement la colonne (objet Champ) : la colonne et toutes ses cartes disparaissent, les colonnes restantes sont réindexées. Aucun retour ; un échec (indice hors bornes, colonne inconnue) est signalé via ErreurDétectée.",
      .descEN="Deletes a column from the Kanban field, either by its 1-based index or by designating the column directly (Field object): the column and all its cards are removed, and the remaining columns are reindexed. No return value; a failure (out-of-range index, unknown column) is reported through the detected-error flag.",
      .signatures=sig_kanban_supprime_liste },
    { .canonical="KanbanD" "\xc3\xa9" "placeListe", .canonicalAscii="KanbanDeplaceListe",
      .nameEN="KanbanMoveList",
      .category="UI",
      .descFR="Déplace une colonne du Champ Kanban d'une position 1-based à une autre et réordonne les colonnes en conséquence. Le nombre de colonnes est inchangé ; déplacer une colonne ne modifie pas le titre des listes ni l'appartenance des cartes.",
      .descEN="Moves a column of the Kanban field from one 1-based position to another and reorders the columns accordingly. The column count is unchanged; moving a column leaves the list titles and the cards' ownership untouched.",
      .signatures=sig_kanban_deplace_liste },

    /* Champ Kanban — natives de requete / nettoyage (lot 3c-1). */
    { .canonical="KanbanOccurrence", .nameEN="KanbanCount",
      .category="UI",
      .descFR="Compte les cartes ou les colonnes d'un Champ Kanban selon la constante de comptage : koCarteTotal (toutes cartes, toutes colonnes), koListeTotal (nombre de colonnes), koCarteVisible / koListeVisible (sans filtre actif, identiques aux totaux).",
      .descEN="Counts the cards or columns of a Kanban field according to the counting constant: kcCardTotal (all cards, all columns), kcListTotal (number of columns), kcCardVisible / kcListVisible (without an active filter, identical to the totals).",
      .signatures=sig_kanban_occurrence },
    { .canonical="KanbanIndiceListe", .nameEN="KanbanListIndex",
      .category="UI",
      .descFR="Renvoie l'indice d'édition 1-based d'une colonne dans le Champ Kanban, soit en désignant le tableau et la colonne, soit en passant la colonne seule. Renvoie 0 si la colonne est introuvable (indépendamment de sa visibilité).",
      .descEN="Returns the 1-based edit index of a column in the Kanban field, either by designating the board and the column, or by passing the column alone. Returns 0 when the column is not found (regardless of its visibility).",
      .signatures=sig_kanban_indice_liste },
    { .canonical="KanbanSupprimeToutCarte", .nameEN="KanbanDeleteAllCard",
      .category="UI",
      .descFR="Vide toutes les cartes d'une colonne, ou de toutes les colonnes du Champ Kanban si on passe directement le tableau. Les colonnes elles-mêmes sont conservées ; une colonne déjà vide reste sans effet de bord.",
      .descEN="Empties all cards of a column, or of every column of the Kanban field when the board itself is passed. The columns are kept in place; an already empty column is left untouched.",
      .signatures=sig_kanban_supprime_tout_carte },
    { .canonical="KanbanFiltre", .nameEN="KanbanFilter",
      .category="UI",
      .descFR="Restreint la visibilité des cartes d'un Champ Kanban. Forme chaîne : les cartes dont le titre ou le contenu contient le texte restent visibles, les autres passent à ..Visible = Faux ; une chaîne vide annule le filtre. Une option de comparaison combinable (ccSansCasse, ccSansAccent, ...) affine le test. Forme procédure : un prédicat reçoit chaque carte et renvoie Vrai pour la garder visible. koCarteVisible reflète le filtre actif.",
      .descEN="Restricts the visibility of a Kanban field's cards. String form: cards whose title or content contains the text stay visible, the others switch to ..Visible = False; an empty string clears the filter. A combinable comparison option (ccIgnoreCase, ccIgnoreAccent, ...) refines the test. Procedure form: a predicate receives each card and returns True to keep it visible. kcCardVisible reflects the active filter.",
      .signatures=sig_kanban_filtre },

    /* Champ Agenda — vues + navigation (lot 2 ; sans rendez-vous). */
    { .canonical="AgendaChangeMode", .nameEN="OrganizerChangeMode",
      .category="UI",
      .descFR="Modifie la plage temporelle affichée par un Champ Agenda (jour, semaine, semaine sur 5 jours, mois, ou nombre de jours personnalisé). Un nombre de jours facultatif précise la largeur des vues agzSemaine et agzNbJourPersonnalisé ; agzSemaine avec 5 jours équivaut à agzSemaineSur5.",
      .descEN="Changes the time range shown by an Organizer field (day, week, week on 5 days, month, or a custom number of days). An optional day count sets the width of the agzSemaine and agzNbJourPersonnalisé views; agzSemaine with 5 days is equivalent to agzSemaineSur5.",
      .signatures=sig_agenda_change_mode },
    { .canonical="AgendaMode", .nameEN="OrganizerMode",
      .category="UI",
      .descFR="Renvoie le mode de vue courant d'un Champ Agenda, sous forme d'une constante agz* (agzJour, agzSemaine, agzSemaineSur5, agzMois ou agzNbJourPersonnalisé).",
      .descEN="Returns the current view mode of an Organizer field, as an agz* constant (agzJour, agzSemaine, agzSemaineSur5, agzMois or agzNbJourPersonnalisé).",
      .signatures=sig_agenda_mode },
    { .canonical="AgendaPosition", .nameEN="OrganizerPosition",
      .category="UI",
      .descFR="Positionne ou lit la date affichée par un Champ Agenda. Avec une date (objet Date ou chaîne « AAAAMMJJ »), positionne la plage affichée sur cette date. En lecture, renvoie une borne de la plage affichée : première date affichée (agDateDébut, par défaut), dernière date affichée (agDateFin), première date-heure visible (agDateHeure1erVisible) ou premier jour du mois affiché (agMoisEnCours).",
      .descEN="Sets or reads the date displayed by an Organizer field. Given a date (Date object or « AAAAMMJJ » string), positions the displayed range on that date. When reading, returns a bound of the displayed range: first displayed date (agDateDébut, default), last displayed date (agDateFin), first visible date-time (agDateHeure1erVisible), or first day of the displayed month (agMoisEnCours).",
      .signatures=sig_agenda_position },
    { .canonical="AgendaAfficheP" "\xc3\xa9" "riodeSuivante",
      .canonicalAscii="AgendaAffichePeriodeSuivante",
      .nameEN="OrganizerDisplayNextPeriod",
      .category="UI",
      .descFR="Décale la plage affichée par un Champ Agenda vers la période suivante selon le mode courant : un jour en vue jour, une semaine en vue semaine, un mois en vue mois.",
      .descEN="Shifts the range shown by an Organizer field to the next period according to the current mode: one day in day view, one week in week view, one month in month view.",
      .signatures=sig_agenda_periode },
    { .canonical="AgendaAfficheP" "\xc3\xa9" "riodePr" "\xc3\xa9" "c" "\xc3\xa9" "dente",
      .canonicalAscii="AgendaAffichePeriodePrecedente",
      .nameEN="OrganizerDisplayPreviousPeriod",
      .category="UI",
      .descFR="Décale la plage affichée par un Champ Agenda vers la période précédente selon le mode courant : un jour en vue jour, une semaine en vue semaine, un mois en vue mois.",
      .descEN="Shifts the range shown by an Organizer field to the previous period according to the current mode: one day in day view, one week in week view, one month in month view.",
      .signatures=sig_agenda_periode },
    { .canonical="AgendaHeureAffich" "\xc3\xa9" "e",
      .canonicalAscii="AgendaHeureAffichee",
      .nameEN="OrganizerTimeDisplayed",
      .category="UI",
      .descFR="Fixe la plage horaire visible (heure de début, heure de fin) des vues jour et semaine d'un Champ Agenda. Les heures sont fournies au format « HHMM » ou « HH ».",
      .descEN="Sets the visible time range (start hour, end hour) of the day and week views of an Organizer field. Hours are given in « HHMM » or « HH » format.",
      .signatures=sig_agenda_heure_affichee },

    /* Champ Agenda — rendez-vous (CRUD + liste, lot 3). */
    { .canonical="AgendaAjouteRendezVous", .nameEN="OrganizerAddAppointment",
      .category="UI",
      .descFR="Ajoute un rendez-vous à un Champ Agenda. Le rendez-vous est ajouté par copie (la fiche source n'est pas modifiée) et reçoit une identité propre au champ, renvoyée sous forme de chaîne. Cette identité sert ensuite à retrouver ou retirer le rendez-vous.",
      .descEN="Adds an appointment to an Organizer field. The appointment is added by copy (the source record is not modified) and receives a field-scoped identity, returned as a string. This identity is then used to find or remove the appointment.",
      .signatures=sig_agenda_ajoute_rdv },
    { .canonical="AgendaListeRendezVous", .nameEN="OrganizerListAppointment",
      .category="UI",
      .descFR="Renvoie les rendez-vous d'un Champ Agenda dans un tableau, selon deux formes. Avec une période (début, fin), renvoie les rendez-vous dont la période recoupe l'intervalle : les bornes de fin sont exclusives des deux côtés (un rendez-vous qui démarre à la date de fin de l'intervalle, ou qui se termine à sa date de début, n'est pas renvoyé), et le résultat est en ordre chronologique. Les rendez-vous récurrents sont développés en occurrences : chaque occurrence comprise dans l'intervalle est renvoyée séparément, dans les limites de la répétition (nombre d'occurrences, date de fin) et en excluant les dates d'exception. Avec un type de rendez-vous (agRdvSélectionné ou agRdvSurvolé), renvoie le rendez-vous courant désigné : un tableau de 0 ou 1 élément.",
      .descEN="Returns the appointments of an Organizer field in an array, in two forms. With a period (start, end), returns the appointments whose period overlaps the interval: end bounds are exclusive on both sides (an appointment starting at the interval's end date, or ending at its start date, is not returned), and the result is in chronological order. Recurring appointments are expanded into occurrences: each occurrence falling within the interval is returned separately, within the repetition limits (occurrence count, end date) and excluding exception dates. With an appointment type (agRdvSélectionné or agRdvSurvolé), returns the designated current appointment: an array of 0 or 1 element.",
      .signatures=sig_agenda_liste_rdv },
    { .canonical="AgendaSelectPlus", .nameEN="OrganizerSelectPlus",
      .category="UI",
      .descFR="Sélectionne, dans un Champ Agenda, le rendez-vous désigné par son identité. La sélection est unique : elle remplace le rendez-vous précédemment sélectionné. Une identité inconnue laisse la sélection inchangée, sans erreur. Le rendez-vous sélectionné se relit via AgendaListeRendezVous(champ, agRdvSélectionné).",
      .descEN="Selects, in an Organizer field, the appointment designated by its identity. The selection is single: it replaces the previously selected appointment. An unknown identity leaves the selection unchanged, without error. The selected appointment is read back via AgendaListeRendezVous(field, agRdvSélectionné).",
      .signatures=sig_agenda_select_plus },
    { .canonical="AgendaSelectMoins", .nameEN="OrganizerSelectMinus",
      .category="UI",
      .descFR="Désélectionne un rendez-vous d'un Champ Agenda. Sans identité, vide la sélection courante. Avec une identité, ne vide la sélection que si elle correspond au rendez-vous actuellement sélectionné ; sinon, la sélection reste inchangée. Désélectionner sans sélection préalable est sans effet et sans erreur.",
      .descEN="Clears the selection of an appointment in an Organizer field. Without an identity, empties the current selection. With an identity, clears the selection only if it matches the currently selected appointment; otherwise the selection stays unchanged. Clearing with no prior selection is a no-op without error.",
      .signatures=sig_agenda_select_moins },
    { .canonical="AgendaSupprimeRendezVous", .nameEN="OrganizerDeleteAppointment",
      .category="UI",
      .descFR="Retire d'un Champ Agenda le rendez-vous désigné par son identité. Une identité inconnue laisse le champ inchangé, sans erreur.",
      .descEN="Removes from an Organizer field the appointment designated by its identity. An unknown identity leaves the field unchanged, without error.",
      .signatures=sig_agenda_supprime_rdv },
    { .canonical="AgendaSupprimeTout", .nameEN="OrganizerDeleteAll",
      .category="UI",
      .descFR="Retire tous les rendez-vous d'un Champ Agenda en un seul appel. Vider un champ déjà vide est sans effet et sans erreur.",
      .descEN="Removes all appointments of an Organizer field in a single call. Emptying an already empty field is a no-op without error.",
      .signatures=sig_agenda_supprime_tout },
    { .canonical="AgendaInfoXY", .nameEN="OrganizerInfoXY",
      .category="UI",
      .descFR="Renvoie une information pour une position (en pixels) d'un Champ Agenda. Avec agiRendezVous, renvoie l'indice du rendez-vous situé à cette position, ou -1 si aucun. Avec agiDateHeure, renvoie la date-heure correspondant à cette position, ou une chaîne vide si la position ne désigne aucune date. agiOrigineÉcran, combinée par addition, rend les coordonnées relatives à l'écran au lieu du champ ; elle ne s'emploie pas seule.",
      .descEN="Returns information for a position (in pixels) of an Organizer field. With agiRendezVous, returns the index of the appointment at that position, or -1 if none. With agiDateHeure, returns the date-time matching that position, or an empty string if the position designates no date. agiOrigineÉcran, combined by addition, makes the coordinates relative to the screen instead of the field; it cannot be used on its own.",
      .signatures=sig_agenda_info_xy },
    { .canonical="AgendaPlageS\xc3\xa9lectionn\xc3\xa9""e", .canonicalAscii="AgendaPlageSelectionnee", .nameEN="OrganizerSelectedRange",
      .category="UI",
      .descFR="Renvoie une borne de la plage de période sélectionnée d'un Champ Agenda : date-heure de début (agDateDébut, par défaut) ou de fin (agDateFin). Renvoie Null si aucune plage n'est sélectionnée. La plage se pose par programme (propriétés ..DateDébut/..DateFin du champ) ou par glisser-sélection à la souris.",
      .descEN="Returns a bound of the selected period range of an Organizer field: start date-time (agDateDébut, default) or end date-time (agDateFin). Returns Null when no range is selected. The range is set programmatically (the field's ..DateDébut/..DateFin properties) or by mouse range selection.",
      .signatures=sig_agenda_plage_sel },

    /* Champ Planning — ressources + rendez-vous (lot 1, ). */
    { .canonical="PlanningAjouteRessource", .nameEN="SchedulerAddResource",
      .category="UI",
      .descFR="Ajoute une ressource (salle, employé, machine...) à un Champ Planning et renvoie son indice (1 pour le premier ajout). L'ordre d'ajout des ressources est préservé. Une image d'en-tête optionnelle peut être fournie (exploitée au rendu).",
      .descEN="Adds a resource (room, employee, machine...) to a Scheduler field and returns its index (1 for the first add). The order in which resources are added is preserved. An optional header image can be supplied (used when rendering).",
      .signatures=sig_planning_ajoute_res },
    { .canonical="PlanningSupprimeRessource", .nameEN="SchedulerDeleteResource",
      .category="UI",
      .descFR="Retire d'un Champ Planning la ressource désignée par son nom. Renvoie Vrai si une ressource a été retirée, Faux si le nom est inconnu. Les ressources restantes conservent leur ordre.",
      .descEN="Removes from a Scheduler field the resource designated by its name. Returns True if a resource was removed, False if the name is unknown. Remaining resources keep their order.",
      .signatures=sig_planning_supprime_res },
    { .canonical="PlanningSupprimeTout", .nameEN="SchedulerDeleteAll",
      .category="UI",
      .descFR="Vide un Champ Planning en un seul appel : tous les rendez-vous ET toutes les ressources sont retirés. Vider un champ déjà vide est sans effet et sans erreur.",
      .descEN="Empties a Scheduler field in a single call: all appointments AND all resources are removed. Emptying an already empty field is a no-op without error.",
      .signatures=sig_planning_supprime_tout },
    { .canonical="PlanningPositionRessource", .nameEN="SchedulerPositionResource",
      .category="UI",
      .descFR="En lecture, renvoie le nom de la première ressource positionnée en tête d'un Champ Planning (chaîne vide si le champ ne contient aucune ressource). En écriture, avec un nom de ressource, amène cette ressource en première position visible.",
      .descEN="When read, returns the name of the first resource positioned at the top of a Scheduler field (empty string if the field has no resource). When written, given a resource name, brings that resource to the first visible position.",
      .signatures=sig_planning_position_res },
    { .canonical="PlanningAjouteRendezVous", .nameEN="SchedulerAddAppointment",
      .category="UI",
      .descFR="Ajoute un rendez-vous à un Champ Planning, sous deux formes. Forme courte : la ressource, le titre et la date de début sont donnés directement (date de fin et catégorie optionnelles). Forme objet : un RendezVous est ajouté par copie, sa ressource étant lue sur ..Ressource. Si la ressource nommée n'existe pas encore dans le champ, elle est automatiquement créée. Renvoie l'indice du rendez-vous ajouté (1 pour le premier ajout).",
      .descEN="Adds an appointment to a Scheduler field, in two forms. Short form: the resource, title and start date are given directly (end date and category optional). Object form: an Appointment is added by copy, its resource being read from ..Resource. If the named resource does not yet exist in the field, it is automatically created. Returns the index of the added appointment (1 for the first add).",
      .signatures=sig_planning_ajoute_rdv },
    { .canonical="PlanningSupprimeRendezVous", .nameEN="SchedulerDeleteAppointment",
      .category="UI",
      .descFR="Retire d'un Champ Planning le rendez-vous désigné par son indice (1 pour le premier rendez-vous ajouté). Un indice hors bornes laisse le champ inchangé, sans erreur.",
      .descEN="Removes from a Scheduler field the appointment designated by its index (1 for the first added appointment). An out-of-range index leaves the field unchanged, without error.",
      .signatures=sig_planning_supprime_rdv },
    { .canonical="PlanningListeRendezVous", .nameEN="SchedulerListAppointment",
      .category="UI",
      .descFR="Renvoie, dans un tableau, les rendez-vous d'un Champ Planning. Sans argument supplémentaire, tous les rendez-vous de toutes les ressources sont renvoyés. Un nom de ressource restreint le résultat à cette ressource (une chaîne vide équivaut à aucun filtre). Une période (début incluse, fin exclue) filtre en plus sur la date de début des rendez-vous.",
      .descEN="Returns, in an array, the appointments of a Scheduler field. With no extra argument, all appointments of all resources are returned. A resource name restricts the result to that resource (an empty string is equivalent to no filter). A period (start included, end excluded) further filters on the appointments' start date.",
      .signatures=sig_planning_liste_rdv },

    /* Champ Planning — navigation & periode (lot 3, ). */
    { .canonical="PlanningChangeMode", .nameEN="SchedulerChangeMode",
      .category="UI",
      .descFR="Modifie la plage temporelle affichée par un Champ Planning (jour, semaine, mois, nombre de jours personnalisé, ou ajustée aux rendez-vous présents). Le mode est partagé par toutes les ressources. Un nombre de jours facultatif précise la largeur des vues plnModeSemaine (5 ou 7 jours) et plnModeNbJourPersonnalisé ; il est ignoré pour les autres modes.",
      .descEN="Changes the time range shown by a Scheduler field (day, week, month, custom number of days, or fitted to the present appointments). The mode is shared by every resource. An optional day count sets the width of the plnModeSemaine (5 or 7 days) and plnModeNbJourPersonnalisé views; it is ignored for the other modes.",
      .signatures=sig_planning_change_mode },
    { .canonical="PlanningMode", .nameEN="SchedulerMode",
      .category="UI",
      .descFR="Renvoie le mode de vue courant d'un Champ Planning, sous forme d'une constante plnMode* (plnModeJournée, plnModeSemaine, plnModeMois, plnModeNbJourPersonnalisé ou plnModeSelonRdv). Une semaine réduite à 5 jours reste plnModeSemaine.",
      .descEN="Returns the current view mode of a Scheduler field, as a plnMode* constant (plnModeJournée, plnModeSemaine, plnModeMois, plnModeNbJourPersonnalisé or plnModeSelonRdv). A week shortened to 5 days stays plnModeSemaine.",
      .signatures=sig_planning_mode },
    { .canonical="PlanningPosition", .nameEN="SchedulerPosition",
      .category="UI",
      .descFR="Positionne ou lit la date affichée par un Champ Planning. Avec une date (objet Date ou chaîne « AAAAMMJJ »), positionne la plage affichée sur cette date. En lecture, renvoie le premier jour de la plage affichée : la date posée en vue jour, le lundi de la semaine en vue semaine, le premier jour du mois en vue mois.",
      .descEN="Sets or reads the date displayed by a Scheduler field. Given a date (Date object or « AAAAMMJJ » string), positions the displayed range on that date. When reading, returns the first day of the displayed range: the set date in day view, the week's Monday in week view, the first day of the month in month view.",
      .signatures=sig_planning_position },
    { .canonical="PlanningPositionDateHeure", .nameEN="SchedulerPositionDateTime",
      .category="UI",
      .descFR="Positionne la vue d'un Champ Planning sur une dateheure. Le jour de la dateheure (objet DateHeure, objet Date, ou chaîne « AAAAMMJJ » / « AAAAMMJJHHMMSS ») devient le jour d'ancrage de la plage affichée ; l'heure est une précision secondaire. Également disponible en forme préfixe « <Champ Planning>.PositionDateHeure(<dateheure>) ».",
      .descEN="Positions the view of a Scheduler field on a datetime. The day of the datetime (DateTime object, Date object, or « AAAAMMJJ » / « AAAAMMJJHHMMSS » string) becomes the anchor day of the displayed range; the hour is a secondary precision. Also available in prefix form « <Scheduler field>.PositionDateTime(<datetime>) ».",
      .signatures=sig_planning_position_dateheure,
      .methodBindings=MB_Planning_PositionDateHeure },
    { .canonical="PlanningAfficheP" "\xc3\xa9" "riodeSuivante",
      .canonicalAscii="PlanningAffichePeriodeSuivante",
      .nameEN="SchedulerDisplayNextPeriod",
      .category="UI",
      .descFR="Décale la plage affichée par un Champ Planning vers la période suivante selon le mode courant : un jour en vue jour, une semaine en vue semaine, un mois en vue mois. Le décalage s'applique à toutes les ressources.",
      .descEN="Shifts the range shown by a Scheduler field to the next period according to the current mode: one day in day view, one week in week view, one month in month view. The shift applies to every resource.",
      .signatures=sig_planning_periode },
    { .canonical="PlanningAfficheP" "\xc3\xa9" "riodePr" "\xc3\xa9" "c" "\xc3\xa9" "dente",
      .canonicalAscii="PlanningAffichePeriodePrecedente",
      .nameEN="SchedulerDisplayPreviousPeriod",
      .category="UI",
      .descFR="Décale la plage affichée par un Champ Planning vers la période précédente selon le mode courant : un jour en vue jour, une semaine en vue semaine, un mois en vue mois. Le décalage s'applique à toutes les ressources.",
      .descEN="Shifts the range shown by a Scheduler field to the previous period according to the current mode: one day in day view, one week in week view, one month in month view. The shift applies to every resource.",
      .signatures=sig_planning_periode },
    { .canonical="PlanningDateVisible", .nameEN="SchedulerDateVisible",
      .category="UI",
      .descFR="Rend un jour visible ou invisible dans un Champ Planning (trois arguments), ou relit cet état (deux arguments). Un jour jamais modifié est visible par défaut.",
      .descEN="Shows or hides a day in a Scheduler field (three arguments), or reads that state back (two arguments). A day that was never changed is visible by default.",
      .signatures=sig_planning_date_visible },
    { .canonical="PlanningHeureAffich" "\xc3\xa9" "e",
      .canonicalAscii="PlanningHeureAffichee",
      .nameEN="SchedulerTimeDisplayed",
      .category="UI",
      .descFR="Fixe la plage horaire visible (heure de début, heure de fin) des vues jour et semaine d'un Champ Planning. Les heures sont fournies au format « HHMM » ou « HH ».",
      .descEN="Sets the visible time range (start hour, end hour) of the day and week views of a Scheduler field. Hours are given in « HHMM » or « HH » format.",
      .signatures=sig_planning_heure_affichee },
    /* Champ Planning — heures ouvrables & couleur de fond (lot 4, ). */
    { .canonical="PlanningHeureOuvrable", .nameEN="SchedulerWorkingHour",
      .category="UI",
      .descFR="Fixe la plage horaire travaillée d'un Champ Planning : une tranche de matinée, et en option une tranche d'après-midi. Les heures sont fournies au format « HHMM ». Sans jour de la semaine (ou avec 0), la plage s'applique à tous les jours ; un jour de 1 à 7 ne règle que ce jour. Une plage posée pour une ressource précise (PlanningHeureOuvrableRessource) l'emporte sur la plage du jour, qui l'emporte sur la plage globale du style.",
      .descEN="Sets the working time range of a Scheduler field: a morning slice, and optionally an afternoon slice. Hours are given in « HHMM » format. With no day of week (or 0), the range applies to every day; a day from 1 to 7 sets only that day. A range set for a specific resource (SchedulerWorkingHourResource) takes precedence over the day range, which takes precedence over the style's global range.",
      .signatures=sig_planning_heure_ouvrable },
    { .canonical="PlanningHeureOuvrableRessource", .nameEN="SchedulerWorkingHourResource",
      .category="UI",
      .descFR="Fixe la plage horaire travaillée d'une ressource précise d'un Champ Planning : une tranche de matinée, et en option une tranche d'après-midi, au format « HHMM ». Sans jour de la semaine (ou avec 0), la plage s'applique à tous les jours pour cette ressource ; un jour de 1 à 7 ne règle que ce jour. La plage d'une ressource l'emporte sur la plage du jour et sur la plage globale du style.",
      .descEN="Sets the working time range of a specific resource of a Scheduler field: a morning slice, and optionally an afternoon slice, in « HHMM » format. With no day of week (or 0), the range applies to every day for that resource; a day from 1 to 7 sets only that day. A resource's range takes precedence over the day range and the style's global range.",
      .signatures=sig_planning_heure_ouvrable_res },
    { .canonical="PlanningCouleurFond", .nameEN="SchedulerBackgroundColor",
      .category="UI",
      .descFR="Applique une couleur de fond sur une plage horaire d'un Champ Planning (pause déjeuner, jour férié...), au format « HHMM ». Avec un nom de ressource, la couleur ne vise que cette ressource ; une chaîne vide vise toutes les ressources.",
      .descEN="Applies a background color over a time range of a Scheduler field (lunch break, public holiday...), in « HHMM » format. Given a resource name, the color targets only that resource; an empty string targets every resource.",
      .signatures=sig_planning_couleur_fond },

    /* Champ Planning — selection de rendez-vous + hit-test InfoXY (lot 5, ). */
    { .canonical="PlanningSelectPlus", .nameEN="SchedulerSelectPlus",
      .category="UI",
      .descFR="Sélectionne, dans un Champ Planning, un rendez-vous désigné par son indice (1 pour le premier rendez-vous ajouté) ou par une variable RendezVous. La sélection est unique : elle remplace le rendez-vous précédemment sélectionné. Un indice hors plage ou un rendez-vous introuvable laisse la sélection inchangée, sans erreur.",
      .descEN="Selects, in a Scheduler field, an appointment designated by its index (1 for the first added appointment) or by an Appointment variable. The selection is single: it replaces the previously selected appointment. An out-of-range index or an unknown appointment leaves the selection unchanged, without error.",
      .signatures=sig_planning_select_plus },
    { .canonical="PlanningSelectMoins", .nameEN="SchedulerSelectMinus",
      .category="UI",
      .descFR="Désélectionne un rendez-vous d'un Champ Planning. Sans second argument, vide la sélection courante. Avec un indice ou une variable RendezVous, ne vide la sélection que s'il correspond au rendez-vous actuellement sélectionné ; sinon, la sélection reste inchangée. Désélectionner sans sélection préalable est sans effet et sans erreur.",
      .descEN="Clears the selection of an appointment in a Scheduler field. Without a second argument, empties the current selection. With an index or an Appointment variable, clears the selection only if it matches the currently selected appointment; otherwise the selection stays unchanged. Clearing with no prior selection is a no-op without error.",
      .signatures=sig_planning_select_moins },
    { .canonical="PlanningInfoXY", .nameEN="SchedulerInfoXY",
      .category="UI",
      .descFR="Renvoie une information pour une position (en pixels) d'un Champ Planning. Avec plnRendezVous, renvoie l'indice du rendez-vous situé à cette position, ou -1 si aucun. Avec plnDateHeure, renvoie la date-heure correspondant à la position horizontale sur l'axe temps, ou une chaîne vide si la position ne désigne aucune date. Avec plnRessource, renvoie le nom de la ressource de la ligne survolée (axe vertical propre au Planning), ou une chaîne vide. plnOrigineÉcran, combinée par addition, rend les coordonnées relatives à l'écran au lieu du champ ; elle ne s'emploie pas seule.",
      .descEN="Returns information for a position (in pixels) of a Scheduler field. With plnRendezVous, returns the index of the appointment at that position, or -1 if none. With plnDateHeure, returns the date-time matching the horizontal position on the time axis, or an empty string if the position designates no date. With plnRessource, returns the name of the resource of the hovered row (the Scheduler's own vertical axis), or an empty string. plnOrigineÉcran, combined by addition, makes the coordinates relative to the screen instead of the field; it cannot be used on its own.",
      .signatures=sig_planning_info_xy },
    { .canonical="PlanningPlageS\xc3\xa9lectionn\xc3\xa9""e", .canonicalAscii="PlanningPlageSelectionnee", .nameEN="SchedulerSelectedRange",
      .category="UI",
      .descFR="Renvoie une borne de la plage horaire sélectionnée d'un Champ Planning : date-heure de début (plnDateDébut, par défaut) ou de fin (plnDateFin). Renvoie Null si aucune plage n'est sélectionnée. La plage se pose par programme (propriétés ..DateDébut/..DateFin du champ) ou par glisser-sélection à la souris ; elle est indépendante des rendez-vous sélectionnés.",
      .descEN="Returns a bound of the selected time range of a Scheduler field: start date-time (plnDateDébut, default) or end date-time (plnDateFin). Returns Null when no range is selected. The range is set programmatically (the field's ..DateDébut/..DateFin properties) or by mouse range selection; it is independent of the selected appointments.",
      .signatures=sig_planning_plage_sel },

    /* Champ Combo V1 — natives Combo-specifiques (canon). */
    { .canonical="ComboOuvre", .nameEN="ComboOpen",
      .category="UI",
      .descFR="Ouvre la zone deroulee de la combo (force showPopup).",
      .descEN="Opens the dropdown zone of the combo (forces showPopup).",
      .signatures=sig_combo_simple,
      .methodBindings=MB_Combo_Ouvre },
    { .canonical="ComboFerme", .nameEN="ComboClose",
      .category="UI",
      .descFR="Ferme la zone deroulee de la combo (force hidePopup).",
      .descEN="Closes the dropdown zone of the combo (forces hidePopup).",
      .signatures=sig_combo_simple,
      .methodBindings=MB_Combo_Ferme },

    /* Champ Selecteur — natives canon. */
    { .canonical="S\xc3\xa9lecteurAjoute", .canonicalAscii="SelecteurAjoute",
      .nameEN="RadioButtonAdd",
      .category="UI",
      .descFR="Ajoute une option a la fin du Champ Selecteur. Retourne l'indice 1-based ajoute, -1 si erreur.",
      .descEN="Append an option to the RadioGroup control. Returns the 1-based index added, -1 on error.",
      .signatures=sig_sel_add,
      .methodBindings=MB_Sel_Ajoute },
    { .canonical="S\xc3\xa9lecteurIns\xc3\xa8re", .canonicalAscii="SelecteurInsere",
      .nameEN="RadioButtonInsert",
      .category="UI",
      .descFR="Insere une option a l'indice specifie. Retourne l'indice 1-based, -1 si erreur.",
      .descEN="Insert an option at the specified index. Returns the 1-based index, -1 on error.",
      .signatures=sig_sel_insere,
      .methodBindings=MB_Sel_Insere },
    { .canonical="S\xc3\xa9lecteurSupprime", .canonicalAscii="SelecteurSupprime",
      .nameEN="RadioButtonDelete",
      .category="UI",
      .descFR="Supprime une option du Champ Selecteur (indice 1-based).",
      .descEN="Remove an option from the Champ Selecteur (1-based index).",
      .signatures=sig_sel_rm,
      .methodBindings=MB_Sel_Supprime },
    { .canonical="S\xc3\xa9lecteurOccurrence", .canonicalAscii="SelecteurOccurrence",
      .nameEN="RadioButtonCount",
      .category="UI",
      .descFR="Nombre d'options dans le Champ Selecteur.",
      .descEN="Number of options in the Champ Selecteur.",
      .signatures=sig_sel_occ,
      .methodBindings=MB_Sel_Occurrence },

    /* Champ Interrupteur — natives canon. */
    { .canonical="InterrupteurAjoute", .nameEN="CheckBoxAdd",
      .category="UI",
      .descFR="Ajoute une option au Champ Interrupteur. Retourne l'indice 1-based, -1 si erreur.",
      .descEN="Add an option to the CheckBox group. Returns 1-based index, -1 on error.",
      .signatures=sig_int_add,
      .methodBindings=MB_Int_Ajoute },
    { .canonical="InterrupteurIns\xc3\xa8re", .canonicalAscii="InterrupteurInsere",
      .nameEN="CheckBoxInsert",
      .category="UI",
      .descFR="Insere une option a l'indice specifie.",
      .descEN="Insert an option at the specified index.",
      .signatures=sig_int_insere,
      .methodBindings=MB_Int_Insere },
    { .canonical="InterrupteurSupprime", .nameEN="CheckBoxDelete",
      .category="UI",
      .descFR="Supprime une option du Champ Interrupteur.",
      .descEN="Remove an option from the CheckBox group.",
      .signatures=sig_int_rm,
      .methodBindings=MB_Int_Supprime },
    { .canonical="InterrupteurOccurrence", .nameEN="CheckBoxCount",
      .category="UI",
      .descFR="Nombre d'options dans le Champ Interrupteur.",
      .descEN="Number of options in the CheckBox group.",
      .signatures=sig_int_occ,
      .methodBindings=MB_Int_Occurrence },

    /* Champ ZoneRepetee — natives canon. */
    { .canonical="ZoneR\xc3\xa9p\xc3\xa9t\xc3\xa9" "eAjouteLigne",
      .canonicalAscii="ZoneRepeteeAjouteLigne",
      .nameEN="LooperAddLine",
      .category="UI",
      .descFR="Ajoute une repetition vide au Champ ZoneRepetee. Retourne "
              "l'indice 1-based de la repetition ajoutee.",
      .descEN="Append an empty repetition to the Looper field. Returns the "
              "1-based index of the new repetition.",
      .signatures=sig_zr_simple,
      .methodBindings=MB_Zr_AjouteLigne },
    { .canonical="ZoneR\xc3\xa9p\xc3\xa9t\xc3\xa9" "eIns\xc3\xa8re",
      .canonicalAscii="ZoneRepeteeInsere",
      .nameEN="LooperInsert",
      .category="UI",
      .descFR="Insere une repetition vide a l'indice specifie. Retourne "
              "l'indice 1-based de la repetition ajoutee.",
      .descEN="Insert an empty repetition at the specified index.",
      .signatures=sig_zr_insere,
      .methodBindings=MB_Zr_Insere },
    { .canonical="ZoneR\xc3\xa9p\xc3\xa9t\xc3\xa9" "eSupprime",
      .canonicalAscii="ZoneRepeteeSupprime",
      .nameEN="LooperDelete",
      .category="UI",
      .descFR="Supprime la repetition d'indice 1-based.",
      .descEN="Remove the repetition at the given 1-based index.",
      .signatures=sig_zr_rm,
      .methodBindings=MB_Zr_Supprime },
    { .canonical="ZoneR\xc3\xa9p\xc3\xa9t\xc3\xa9" "eSupprimeTout",
      .canonicalAscii="ZoneRepeteeSupprimeTout",
      .nameEN="LooperDeleteAll",
      .category="UI",
      .descFR="Supprime toutes les repetitions du Champ ZoneRepetee.",
      .descEN="Removes all repetitions from the Looper field.",
      .signatures=sig_zr_void,
      .methodBindings=MB_Zr_SupprimeTout },
    { .canonical="ZoneR\xc3\xa9p\xc3\xa9t\xc3\xa9" "eOccurrence",
      .canonicalAscii="ZoneRepeteeOccurrence",
      .nameEN="LooperCount",
      .category="UI",
      .descFR="Nombre de repetitions courantes du Champ ZoneRepetee.",
      .descEN="Current repetition count of the Looper field.",
      .signatures=sig_zr_simple,
      .methodBindings=MB_Zr_Occurrence },
    { .canonical="ZoneR\xc3\xa9p\xc3\xa9t\xc3\xa9" "eAffiche",
      .canonicalAscii="ZoneRepeteeAffiche",
      .nameEN="LooperDisplay",
      .category="UI",
      .descFR="Force le rafraichissement de l'affichage. Generalement no-op "
              "(le moteur d'affichage batche deja les repaints).",
      .descEN="Forces a display refresh. Usually no-op (the display engine batches repaints).",
      .signatures=sig_zr_void,
      .methodBindings=MB_Zr_Affiche },
    { .canonical="ZoneR\xc3\xa9p\xc3\xa9t\xc3\xa9" "eSelect",
      .canonicalAscii="ZoneRepeteeSelect",
      .nameEN="LooperSelected",
      .category="UI",
      .descFR="Indice 1-based de la repetition selectionnee (0 si aucune). "
              "Avec un rang : indice de la rang-eme repetition selectionnee.",
      .descEN="1-based index of the selected repetition (0 if none). "
              "With a rang argument: index of the rang-th selected repetition.",
      .signatures=sig_zr_select },
    { .canonical="ZoneR\xc3\xa9p\xc3\xa9t\xc3\xa9" "eSelectPlus",
      .canonicalAscii="ZoneRepeteeSelectPlus",
      .nameEN="LooperSelectPlus",
      .category="UI",
      .descFR="Selectionne la repetition d'indice 1-based.",
      .descEN="Select the repetition at the given 1-based index.",
      .signatures=sig_zr_sel_idx },
    { .canonical="ZoneR\xc3\xa9p\xc3\xa9t\xc3\xa9" "eSelectMoins",
      .canonicalAscii="ZoneRepeteeSelectMoins",
      .nameEN="LooperSelectMinus",
      .category="UI",
      .descFR="Deselectionne la repetition d'indice 1-based.",
      .descEN="Deselect the repetition at the given 1-based index.",
      .signatures=sig_zr_sel_idx },
    { .canonical="ZoneR\xc3\xa9p\xc3\xa9t\xc3\xa9" "eSelectOccurrence",
      .canonicalAscii="ZoneRepeteeSelectOccurrence",
      .nameEN="LooperSelectCount",
      .category="UI",
      .descFR="Nombre de repetitions selectionnees.",
      .descEN="Number of selected repetitions.",
      .signatures=sig_zr_sel_occ },
    /*  Lot 2 — capture image fenetre / champ / ecran. */
    { .canonical="dCopieImageFen\xc3\xaatre",
      .canonicalAscii="dCopieImageFenetre",
      .nameEN="dCopyWindowImage",
      .category="Image",
      .descFR="Capture le rendu d'une fenêtre ouverte sous la forme d'une Image manipulable (sauvegardable via dSauveImagePNG, transformable comme toute autre Image). Le second paramètre optionnel sélectionne le thème de capture.",
      .descEN="Capture the rendering of an open window as a manipulable Image (saveable via dSavePNGImage, transformable like any other Image). The optional second parameter selects the capture theme.",
      .signatures=sig_copie_fen },
    { .canonical="dCopieImageChamp",
      .nameEN="dCopyFieldImage",
      .category="Image",
      .descFR="Capture le rendu d'un champ sous la forme d'une Image manipulable. Le champ doit appartenir à une fenêtre ouverte. Le second paramètre optionnel sélectionne le thème de capture.",
      .descEN="Capture the rendering of a field as a manipulable Image. The field must belong to an open window. The optional second parameter selects the capture theme.",
      .signatures=sig_copie_champ },
    { .canonical="dCopieImageEcran",
      .nameEN="dCopyScreenImage",
      .category="Image",
      .descFR="Capture l'écran entier sous la forme d'une Image manipulable. Indisponible en mode test headless (pas de display physique).",
      .descEN="Capture the entire screen as a manipulable Image. Unavailable in headless test mode (no physical display).",
      .signatures=sig_copie_ecran },
};

/* Pose l'impl d'une native UI dans DEFS, par nom canonique ou ascii.
 * Appele par stdlib_ui_impls_wire() (GUI) AVANT stdlib_ui_defs_register(). */
void stdlib_ui_defs_set_impl(const char* canonical, NativeFn fn) {
    if (canonical == NULL) return;
    int n = (int)(sizeof(DEFS) / sizeof(DEFS[0]));
    for (int i = 0; i < n; i++) {
        OwlNativeDef* d = &DEFS[i];
        if ((d->canonical && strcmp(d->canonical, canonical) == 0) ||
            (d->canonicalAscii && strcmp(d->canonicalAscii, canonical) == 0)) {
            d->impl = fn;
            return;
        }
    }
}

bool stdlib_ui_defs_contains(const char* canonical) {
    if (canonical == NULL) return false;
    int n = (int)(sizeof(DEFS) / sizeof(DEFS[0]));
    for (int i = 0; i < n; i++) {
        const OwlNativeDef* d = &DEFS[i];
        if ((d->canonical && strcmp(d->canonical, canonical) == 0) ||
            (d->canonicalAscii && strcmp(d->canonicalAscii, canonical) == 0)) {
            return true;
        }
    }
    return false;
}

void stdlib_ui_defs_register(void) {
    owl_registry_register_module(DEFS, (int)(sizeof(DEFS) / sizeof(DEFS[0])));
    /* Enums + constantes UI : INCONDITIONNELS (console comme GUI) pour que la
     * validation d'appartenance d'enum des parametres resolve a l'identique.
     * Migres depuis stdlib_ui_init (ou ils etaient gates OWL_HAS_GUI). */
    owl_registry_register_enums(COPIE_ENUMS,
                                (int)(sizeof(COPIE_ENUMS)/sizeof(COPIE_ENUMS[0])));
    owl_registry_register_consts(COPIE_CONSTS,
                                 (int)(sizeof(COPIE_CONSTS)/sizeof(COPIE_CONSTS[0])));
    {
        static const OwlEnum* const FSEL_ENUMS[] = { &E_fsel };
        owl_registry_register_enums(FSEL_ENUMS,
                                    (int)(sizeof(FSEL_ENUMS)/sizeof(FSEL_ENUMS[0])));
    }
    owl_registry_register_consts(FSEL_CONSTS,
                                 (int)(sizeof(FSEL_CONSTS)/sizeof(FSEL_CONSTS[0])));
    owl_registry_register_consts(KEY_CONSTS,
                                 (int)(sizeof(KEY_CONSTS)/sizeof(KEY_CONSTS[0])));
    owl_registry_register_enums(UI_KEY_ENUMS,
                                (int)(sizeof(UI_KEY_ENUMS)/sizeof(UI_KEY_ENUMS[0])));
    {
        static const OwlEnum* const FENTAILLE_ENUMS[] = { &E_FenTaille };
        owl_registry_register_enums(FENTAILLE_ENUMS,
                                    (int)(sizeof(FENTAILLE_ENUMS)/sizeof(FENTAILLE_ENUMS[0])));
    }
    owl_registry_register_consts(FENTAILLE_CONSTS,
                                 (int)(sizeof(FENTAILLE_CONSTS)/sizeof(FENTAILLE_CONSTS[0])));
    {
        static const OwlEnum* const RECHERCHE_TABLE_ENUMS[] = { &E_rechercheTable };
        owl_registry_register_enums(RECHERCHE_TABLE_ENUMS,
                                    (int)(sizeof(RECHERCHE_TABLE_ENUMS)/sizeof(RECHERCHE_TABLE_ENUMS[0])));
    }
    owl_registry_register_consts(RECHERCHE_TABLE_CONSTS,
                                 (int)(sizeof(RECHERCHE_TABLE_CONSTS)/sizeof(RECHERCHE_TABLE_CONSTS[0])));
    {
        static const OwlEnum* const ARBRE_ITER_ENUMS[] = { &E_arbreIteration };
        owl_registry_register_enums(ARBRE_ITER_ENUMS,
                                    (int)(sizeof(ARBRE_ITER_ENUMS)/sizeof(ARBRE_ITER_ENUMS[0])));
    }
    owl_registry_register_consts(ARBRE_ITER_CONSTS,
                                 (int)(sizeof(ARBRE_ITER_CONSTS)/sizeof(ARBRE_ITER_CONSTS[0])));
    owl_registry_register_consts(ARBRE_ETAT_CONSTS,
                                 (int)(sizeof(ARBRE_ETAT_CONSTS)/sizeof(ARBRE_ETAT_CONSTS[0])));
    owl_registry_register_consts(ARBRE_IMAGE_CONSTS,
                                 (int)(sizeof(ARBRE_IMAGE_CONSTS)/sizeof(ARBRE_IMAGE_CONSTS[0])));
    owl_registry_register_consts(ARBRE_ADD_CONSTS,
                                 (int)(sizeof(ARBRE_ADD_CONSTS)/sizeof(ARBRE_ADD_CONSTS[0])));
    {
        static const OwlEnum* const COMPTAGE_KANBAN_ENUMS[] = { &E_kanbanComptage };
        owl_registry_register_enums(COMPTAGE_KANBAN_ENUMS,
                                    (int)(sizeof(COMPTAGE_KANBAN_ENUMS)/sizeof(COMPTAGE_KANBAN_ENUMS[0])));
    }
    owl_registry_register_consts(COMPTAGE_KANBAN_CONSTS,
                                 (int)(sizeof(COMPTAGE_KANBAN_CONSTS)/sizeof(COMPTAGE_KANBAN_CONSTS[0])));

    /*  — constantes de masque de saisie de forçage de casse. Valeur de
     * type chaîne (MasqueSaisie est une prop STRING) : le token stocké pilote le
     * rendu ..ValeurAffichée casse-forcé, ..Valeur restant la forme brute. Noms
     * EN canon sourcés de la doc en ligne (3021016 : maskUpper/maskLower/
     * maskFUpper). Construites au runtime car OBJ_VAL(string) est interdit en
     * initialiseur statique ; chaque chaîne est rootée pendant le remplissage. */
    {
        static OwlConstDef g_case_mask_consts[3];
        static const char* const CM_NAME[3] = {"maskMajus", "maskMinus", "maskPMajus"};
        static const char* const CM_EN[3]   = {"maskUpper", "maskLower", "maskFUpper"};
        static const char* const CM_FR[3] = {
            "Masque de saisie : rendu ..ValeurAffichée tout en majuscules (..Valeur conserve la casse d'origine).",
            "Masque de saisie : rendu ..ValeurAffichée tout en minuscules (..Valeur conserve la casse d'origine).",
            "Masque de saisie : rendu ..ValeurAffichée avec la première lettre en majuscule (..Valeur conserve la casse d'origine).",
        };
        static const char* const CM_ENDESC[3] = {
            "Input mask: ..DisplayedValue rendered all uppercase (..Value keeps the original case).",
            "Input mask: ..DisplayedValue rendered all lowercase (..Value keeps the original case).",
            "Input mask: ..DisplayedValue rendered with the first letter uppercase (..Value keeps the original case).",
        };
        int pushed = 0;
        for (int i = 0; i < 3; i++) {
            ObjString* v = obj_copy_string(CM_NAME[i], (int)strlen(CM_NAME[i]));
            vm_push(OBJ_VAL(v));
            pushed++;
            g_case_mask_consts[i].name     = CM_NAME[i];
            g_case_mask_consts[i].category = "Saisie";
            g_case_mask_consts[i].value    = OBJ_VAL(v);
            g_case_mask_consts[i].descFR   = CM_FR[i];
            g_case_mask_consts[i].descEN   = CM_ENDESC[i];
            g_case_mask_consts[i].nameEN   = CM_EN[i];
        }
        owl_registry_register_consts(g_case_mask_consts, 3);
        for (int i = 0; i < pushed; i++) vm_pop();
    }

    /*  — maskMotsMajus/maskWordsUpper : extension OWL (aucun équivalent
     * canon). Title-case par mot = maskPMajus appliqué à la 1ère lettre de chaque
     * mot (séparateur espace), reste inchangé. ..Valeur préservée comme les autres
     * masques de casse. Même construction runtime rootée que le bloc ci-dessus. */
    {
        static OwlConstDef g_words_mask_const;
        static const char* const WM_NAME = "maskMotsMajus";
        ObjString* v = obj_copy_string(WM_NAME, (int)strlen(WM_NAME));
        vm_push(OBJ_VAL(v));
        g_words_mask_const.name     = WM_NAME;
        g_words_mask_const.category = "Saisie";
        g_words_mask_const.value    = OBJ_VAL(v);
        g_words_mask_const.descFR   = "Masque de saisie : rendu ..ValeurAffichée avec la première lettre de chaque mot en majuscule (..Valeur conserve la casse d'origine).";
        g_words_mask_const.descEN   = "Input mask: ..DisplayedValue rendered with the first letter of each word uppercase (..Value keeps the original case).";
        g_words_mask_const.nameEN   = "maskWordsUpper";
        owl_registry_register_consts(&g_words_mask_const, 1);
        vm_pop();
    }
}
