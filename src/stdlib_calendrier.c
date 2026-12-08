// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
/* stdlib_calendrier.c — natives du Champ Calendrier (vue mois permanente).
 *
 * Lot 1 : etat logique headless (aucun Qt). La selection et le mois affiche
 * vivent dans le headless_store du controle, exactement comme les proprietes
 * declaratives ; le rendu QCalendarWidget est un lot ulterieur.
 *
 * Decision D1 (cf. cadrage) : la valeur du champ et les retours des natives
 * sont un `date` OWL fort, pas une chaine. `FormatMémorisé` reste expose
 * (relecture/affichage) mais la valeur canonique est typee.
 *
 *   - CalendrierSelectPlus(cal, date) : pose la date selectionnee (..Valeur) et
 *     repositionne le mois affiche sur le mois de cette date. Selection simple
 *     (V1) : un second appel remplace la selection precedente.
 *   - CalendrierSelect(cal)   : rend la date actuellement selectionnee.
 *   - CalendrierPosition(cal)  : rend le 1er jour du mois affiche. Comme le mois
 *     affiche suit la derniere selection (V1), c'est le 1er du mois de la date
 *     selectionnee.
 */

#include "owl_stdlib.h"
#include "owl_registry.h"
#include "object.h"
#include "ui_decl.h"
#include "vm.h"

#include <stddef.h>
#include <stdio.h>

/* Pont GUI optionnel (cf. object.h) : branche par stdlib_ui.c dans owl.exe,
 * NULL en console / owl-cli. Repousse le modele vers le QCalendarWidget reel. */
void (*owl_calendrier_gui_sync)(ObjUiControlInstance*) = NULL;

/*  — pont GUI du stylage par jour (CAL[date]..prop). NULL hors GUI. */
void (*owl_calendrier_day_gui_sync)(ObjUiControlInstance*, int, int, int) = NULL;

/*  — pont GUI du selecteur de date modal (CalendrierSelecteur). NULL
 * hors GUI : la native degrade sur un retour direct de la date initiale. */
int (*owl_calendrier_picker_gui)(int hasInit, int iy, int im, int id,
                                 const char* title_utf8,
                                 int* oy, int* om, int* od) = NULL;

/* Resout l'argument widget (reference globale ou instance) en ObjUiControl
 * instance d'un Champ Calendrier. NULL si l'argument n'est pas un Calendrier. */
static ObjUiControlInstance* calendrier_uici_from_arg(Value v) {
    ObjUiControlInstance* uici = NULL;
    if (IS_UI_CONTROL_REF(v))            uici = resolve_ui_ref(AS_UI_CONTROL_REF(v));
    else if (IS_UI_CONTROL_INSTANCE(v))  uici = AS_UI_CONTROL_INSTANCE(v);
    if (!uici || !uici->decl || uici->decl->kind != OWL_CONTROL_CALENDRIER)
        return NULL;
    return uici;
}

/* Lit la date selectionnee du store (..Valeur). Rend true + *out si presente. */
static bool calendrier_selected_date(ObjUiControlInstance* uici, Value* out) {
    return obj_ui_control_instance_headless_get(uici, "Valeur", out);
}

static Value fn_calendrier_select_plus(int argCount, Value* args) {
    if (argCount < 2) {
        fprintf(stderr, "[CalendrierSelectPlus] Attendu 2 arguments (calendrier, date).\n");
        return NIL_VAL;
    }
    ObjUiControlInstance* uici = calendrier_uici_from_arg(args[0]);
    if (!uici) {
        fprintf(stderr, "[CalendrierSelectPlus] Argument 1 doit etre un Champ Calendrier.\n");
        return NIL_VAL;
    }
    /* La valeur du champ EST la date selectionnee (D1). Le mois affiche est
     * derive de cette date (cf. CalendrierPosition) : selection simple V1, pas
     * d'etat de mois independant. */
    obj_ui_control_instance_headless_set(uici, "Valeur", args[1]);
    /* GUI : repercute la selection (et le repositionnement du mois) sur le
     * QCalendarWidget reel. No-op en headless / console (pont NULL). */
    if (owl_calendrier_gui_sync != NULL) owl_calendrier_gui_sync(uici);
    return NIL_VAL;
}

static Value fn_calendrier_select(int argCount, Value* args) {
    if (argCount < 1) {
        fprintf(stderr, "[CalendrierSelect] Attendu 1 argument (calendrier).\n");
        return NIL_VAL;
    }
    ObjUiControlInstance* uici = calendrier_uici_from_arg(args[0]);
    if (!uici) {
        fprintf(stderr, "[CalendrierSelect] Argument 1 doit etre un Champ Calendrier.\n");
        return NIL_VAL;
    }
    Value d;
    if (calendrier_selected_date(uici, &d)) return d;
    return NIL_VAL;
}

static Value fn_calendrier_position(int argCount, Value* args) {
    if (argCount < 1) {
        fprintf(stderr, "[CalendrierPosition] Attendu 1 argument (calendrier).\n");
        return NIL_VAL;
    }
    ObjUiControlInstance* uici = calendrier_uici_from_arg(args[0]);
    if (!uici) {
        fprintf(stderr, "[CalendrierPosition] Argument 1 doit etre un Champ Calendrier.\n");
        return NIL_VAL;
    }
    Value d;
    if (!calendrier_selected_date(uici, &d) || !IS_DATE(d)) return NIL_VAL;
    ObjDate* sel = AS_DATE(d);
    /* 1er du mois de la date selectionnee = mois affiche (V1). */
    return OBJ_VAL(obj_new_date(sel->year, sel->month, 1));
}

/*  — CalendrierSelecteur([<dateInit> [, <titre>]]) : ouvre une fenetre
 * MODALE autonome de choix de date et renvoie la date choisie (date fort, D1),
 * ou Null si l'utilisateur annule / ferme. Autonome : n'exige ni Champ Calendrier
 * ni Champ Date.
 *
 * Headless (owl test / TestModeHeadless(Vrai)) ou console sans backend Qt (pont
 * NULL) : AUCUNE modale n'est ouverte (sinon la batterie se bloquerait). On rend
 * directement la date initiale si fournie, sinon Null. La native reste donc
 * appelable et testable sans GUI. */
static Value fn_calendrier_selecteur(int argCount, Value* args) {
    bool hasInit = false;
    int iy = 0, im = 0, id = 0;
    if (argCount >= 1 && IS_DATE(args[0])) {
        ObjDate* d = AS_DATE(args[0]);
        iy = d->year; im = d->month; id = d->day;
        hasInit = true;
    }
    const char* title = NULL;
    if (argCount >= 2 && IS_STRING(args[1])) title = AS_CSTRING(args[1]);

    /* Pas de modale en headless / console : retour direct, non bloquant. */
    if (vm.headless_mode || owl_calendrier_picker_gui == NULL)
        return hasInit ? args[0] : NIL_VAL;

    int oy = 0, om = 0, od = 0;
    if (owl_calendrier_picker_gui(hasInit ? 1 : 0, iy, im, id, title, &oy, &om, &od))
        return OBJ_VAL(obj_new_date(oy, om, od));
    return NIL_VAL;
}

void stdlib_calendrier_init(void) {
    static const OwlParam p_cal[] = {
        { "calendrier", "tout", "Le Champ Calendrier cible (reference ou nom)" },
        { 0 }
    };
    static const OwlParam p_cal_date[] = {
        { "calendrier", "tout", "Le Champ Calendrier cible (reference ou nom)" },
        { "date",       "date", "La date a selectionner" },
        { 0 }
    };
    static const OwlSignature sig_select_plus[] = {
        { 2, p_cal_date, "rien", NULL },
        { 0 }
    };
    static const OwlSignature sig_select[] = {
        { 1, p_cal, "date", "La date actuellement selectionnee" },
        { 0 }
    };
    static const OwlSignature sig_position[] = {
        { 1, p_cal, "date", "Le 1er jour du mois affiche" },
        { 0 }
    };
    static const OwlParam p_selecteur[] = {
        { "dateInitiale", "date",   "Optionnel. Date pre-selectionnee a l'ouverture de la fenetre" },
        { "titre",        "cha\xc3\xaene", "Optionnel. Titre de la fenetre de selection" },
        { 0 }
    };
    static const OwlSignature sig_selecteur[] = {
        { 0, p_selecteur, "date", "La date choisie, ou Null si la selection est annulee" },
        { 1, p_selecteur, "date", "La date choisie, ou Null si la selection est annulee" },
        { 2, p_selecteur, "date", "La date choisie, ou Null si la selection est annulee" },
        { 0 }
    };

    static const OwlNativeDef DEFS[] = {
        { .canonical  = "CalendrierSelectPlus",
          .nameEN     = "CalendarSelectPlus",
          .category   = "UI",
          .descFR     = "Selectionne une date dans un Champ Calendrier et repositionne la vue sur le mois de cette date. En selection simple, un nouvel appel remplace la selection precedente.",
          .descEN     = "Selects a date in a Calendar field and repositions the view on that date's month. In single selection, a new call replaces the previous selection.",
          .signatures = sig_select_plus,
          .impl       = fn_calendrier_select_plus },
        { .canonical  = "CalendrierSelect",
          .nameEN     = "CalendarSelect",
          .category   = "UI",
          .descFR     = "Renvoie la date actuellement selectionnee dans un Champ Calendrier (type date).",
          .descEN     = "Returns the date currently selected in a Calendar field (date type).",
          .signatures = sig_select,
          .impl       = fn_calendrier_select },
        { .canonical  = "CalendrierPosition",
          .nameEN     = "CalendarPosition",
          .category   = "UI",
          .descFR     = "Renvoie le premier jour du mois actuellement affiche par un Champ Calendrier (type date).",
          .descEN     = "Returns the first day of the month currently shown by a Calendar field (date type).",
          .signatures = sig_position,
          .impl       = fn_calendrier_position },
        { .canonical      = "CalendrierS\xc3\xa9lecteur",
          .canonicalAscii = "CalendrierSelecteur",
          .nameEN         = "CalendarPicker",
          .category       = "UI",
          .descFR         = "Ouvre une fenetre modale autonome de choix de date (avec un calendrier et les boutons Valider / Annuler) et renvoie la date choisie. Renvoie Null si la selection est annulee. Un argument facultatif pre-selectionne une date, un second definit le titre de la fenetre.",
          .descEN         = "Opens a standalone modal date-picker window (a calendar with OK / Cancel buttons) and returns the chosen date. Returns Null if the selection is cancelled. An optional argument pre-selects a date, a second one sets the window title.",
          .signatures     = sig_selecteur,
          .impl           = fn_calendrier_selecteur },
    };

    owl_registry_register_module(DEFS, (int)(sizeof(DEFS) / sizeof(DEFS[0])));
}
