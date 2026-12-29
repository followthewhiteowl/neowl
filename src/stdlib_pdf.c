// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
/* stdlib_pdf.c - Natives canon pour Etats / Impression / PDF.
 *
 * Flow canon pour Etat libre :
 *   1. iConfigure() [optionnel]
 *   2. iDestination(iPDFGenerique, "fichier.pdf") <- ouvre le doc
 *   3. iCreePolice(id, taille_pt, style, famille_ou_nom)
 *   4. iMarge(haut, bas, gauche, droite)
 *   5. iImprime(iPolice(1) + iPosX(50) + "texte"), iLigne, iCadre, ...
 *   6. iFinImprime() <- finalise + ecrit le fichier
 *
 * iPolice/iPosX/iPosY retournent une chaine de controle "\x1F<TYPE><VAL>\x1E"
 * que iImprime/iImprimeMot parse en debut de string. Permet le pattern
 * canon : iImprime(iPolice(1) + iPosX(20) + "texte").
 *
 * iImprimeEtat (V2) execute un Etat declare via le DSL 'ETAT_X est un
 * Etat(...) ... FIN'.
 */

#include "stdlib_pdf.h"
#include "stdlib_pdf_defs.h"  /* DEFS + wire des impls (donnees de registre Qt-free) */
#include "owl_stdlib.h"
#include "owl_errors.h"
#include "owl_registry.h"
#include "owl_os.h"   /* owl_fichier_temp_cree, owl_remove — frontiere OS */
#include "owl_pdf.h"
#include "owl_image.h"     /* render_etat_image : owl_image_save_png pour ObjImage */
#include "pdf_postprocess.h"
#include "vm.h"
#include "object.h"
#include "memory.h"
#include "sentinels.h"
#include "etat_decl.h"
#include "scanner.h"       /*  : scanner_strip_accents (match de nom de champ) */
#include "stdlib_ui.h"     /*  : owl_etat_prepare_props */
#include "ui_catalog.h"    /*  : lookup props bilingue via catalogue */
#include "owl_ui.h"        /*  : owl_ui_apercu_show (fenetre d'apercu) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*  — manipulation de PDF externes (comptage de pages, fusion) via qpdf.
 * La lib qpdf est linkee statiquement dans le build GUI (OWL_HAS_QPDF). En
 * l'absence de qpdf (ne devrait pas arriver pour ce module, compile GUI-only),
 * les natives posent une soft-error propre. */
#ifdef OWL_HAS_QPDF
#  include <qpdf/qpdf-c.h>
#  include <qpdf/qpdfjob-c.h>
#  include <qpdf/Constants.h>
#endif

static OwlPdfDoc* g_doc = NULL;
/* Chemin du PDF en cours d'ecriture. Capture par iDestination, lu par
 * iFinImprime pour le hook qpdf post-traitement. */
static char g_doc_path[1024] = "";

/* Defini dans stdlib_image.c (cf. extern dans stdlib_ui.c). Wrap un
 * OwlImage* en ObjInstance "Image" prete a partir dans un ObjArray. */
extern ObjInstance* image_make_instance(OwlImage* img);

/*  — mode iImageMemoire : tableau utilisateur cible des pages
 * rasterisees. Pose par iDestination(iImageMemoire, tabPages), reset par
 * iFinImprime ou par un nouvel iDestination. Le callback C i_dest_img_
 * on_page (defini plus bas) recoit chaque OwlImage*, la wrappe via
 * image_make_instance et fait obj_array_push. */
static ObjArray* g_doc_img_target = NULL;

/* Destination du doc actuellement ouvert, pour le getter iDestination() sans
 * argument. Reflete la derniere ouverture reussie ; remis a iImprimante (valeur
 * canon par defaut) a la fermeture. */
static int g_doc_dest = OWL_IDEST_IMPRIMANTE;

/*  — config de la fenetre de progression (iFenetreAbandon). Affichee
 * par defaut (comme le canon) ; persiste jusqu'au prochain appel. Titre/texte
 * vides => defaut localise a l'impression. */
static int  g_abort_show = 1;
static char g_abort_title[256] = "";
static char g_abort_text[512]  = "";

/*  — destination CONFIGUREE (persistante), réutilisée par chaque
 * iImprimeEtat qui s'auto-finalise. iDestination la pose ; elle survit à la
 * finalisation (contrairement à g_doc_path/g_doc_img_target qui décrivent le
 * doc OUVERT). Défaut = imprimante (canon : iImprimeEtat seul imprime). */
static int      g_cfg_dest = OWL_IDEST_IMPRIMANTE;
static char     g_cfg_path[1024] = "";
static ObjArray* g_cfg_img = NULL;

/* Config de la fenetre du visualisateur de rapports (iDestination(iVisualisateur,
 * ...)). Posee par fn_i_destination, consommee par finalize_print quand la
 * destination armee est le visualisateur. width/height <= 0 => fenetre maximisee
 * (aucune taille explicite fournie). zoomMode : 0=libre (zoom %), 1=largeur page,
 * 2=page entiere (cf owl_ui_apercu_show). */
typedef struct {
    int  zoom;        /* 10..999 (%) */
    int  zoomMode;    /* 0=libre, 1=largeur page, 2=page entiere */
    char title[256];
    bool buttons;
    int  posX, posY;
    int  width, height;
} ApercuParams;
static ApercuParams g_apercu = { .zoom = 100, .zoomMode = 0, .buttons = true,
                                 .posX = 100, .posY = 100,
                                 .width = 0, .height = 0 };

/* Pages rendues pour l'apercu ecran : tableau C d'OwlImage* (pas d'Obj OWL ->
 * aucune racine GC requise). i_apercu_on_page y accumule chaque page rasterisee ;
 * finalize_print les montre dans la fenetre puis les libere. */
static OwlImage** g_apercu_pages_arr = NULL;
static int        g_apercu_pages_count = 0;
static int        g_apercu_pages_cap = 0;

static void apercu_pages_reset(void) {
    for (int i = 0; i < g_apercu_pages_count; i++) {
        if (g_apercu_pages_arr[i]) owl_image_free(g_apercu_pages_arr[i]);
    }
    free(g_apercu_pages_arr);
    g_apercu_pages_arr = NULL;
    g_apercu_pages_count = 0;
    g_apercu_pages_cap = 0;
}

/* Callback de rasterisation pour l'apercu : prend possession de l'OwlImage*
 * (liberee par apercu_pages_reset). Chemin 100% C, pas de wrap Obj/GC. */
static void i_apercu_on_page(OwlImage* page, void* userdata) {
    (void)userdata;
    if (!page) return;
    if (g_apercu_pages_count >= g_apercu_pages_cap) {
        int ncap = g_apercu_pages_cap ? g_apercu_pages_cap * 2 : 8;
        OwlImage** grown = (OwlImage**)realloc(g_apercu_pages_arr,
                                               (size_t)ncap * sizeof(OwlImage*));
        if (!grown) { owl_image_free(page); return; }
        g_apercu_pages_arr = grown;
        g_apercu_pages_cap = ncap;
    }
    g_apercu_pages_arr[g_apercu_pages_count++] = page;
}

/*  — enchaînement d'états. File lazy : chaque entrée est une array OWL
 * [nomEtat, param1, …]. Racinée via vm.globals ("$enchainement") pour survivre
 * au GC entre deux appels natifs ; le '$' n'est pas un octet d'identifiant
 * (cf. scanner is_ident_char) donc ce nom ne peut entrer en collision avec un
 * global utilisateur. Accédée directement (le mark-and-sweep ne déplace pas).
 * g_in_enchainement : pendant iEnchaînementImprime, iImprimeEtat rend dans le
 * doc commun sans le finaliser (un seul document pour toute la séquence). */
static ObjArray* g_ench_queue = NULL;
static int       g_in_enchainement = 0;
/* Posé par iEnchaînementImprime avant chaque état > 1 : demande à iImprimeEtat
 * d'ouvrir une page neuve APRÈS avoir posé la mise en page de l'état (ordre
 * obligatoire — un QPdfWriter fige la taille d'une page au newPage, et chaque
 * état de la chaîne garde donc SA propre mise en page). */
static int       g_ench_break_before = 0;

/*  — config PHYSIQUE (duplex/couleur/bac) capturée PAR état au moment
 * du iEnchaînementAjoute. Tableau C parallèle à g_ench_queue (scalaires, aucune
 * racine GC nécessaire). iEnchaînementImprime segmente alors la séquence : des
 * états consécutifs à config identique = un seul job de spool ; un changement
 * ouvre un nouveau job (Qt fige duplex/couleur/bac au niveau job — impossible
 * de les changer en cours). La coupure n'est pas ressentie côté application
 * (fenêtre de progression + numérotation de page continues). Cf. . */
typedef struct { int duplex; int color; int paperSource; } OwlEnchJobCfg;
static OwlEnchJobCfg* g_ench_cfg = NULL;
static int            g_ench_cfg_count = 0;
static int            g_ench_cfg_cap = 0;

static void i_dest_img_on_page(OwlImage* page, void* userdata) {
    ObjArray* target = (ObjArray*)userdata;
    if (!target) { /* pas de cible : drop pour eviter le leak. */
        /* image_make_instance prendrait possession en mode normal — ici on
         * laisse owl_image_new_from_rgba avoir alloue et on ne reference pas
         * l'OwlImage* donc on ne peut pas appeler de free public ; le wrap
         * via image_make_instance + GC s'en chargera... mais sans wrap on
         * fuirait. Solution : wrapper meme si pas de target pour laisser le
         * GC l'attraper au prochain cycle. */
        if (page) {
            ObjInstance* inst = image_make_instance(page);
            (void)inst;  /* visible du GC root pile ? non. Mais sans target
                          * c'est un cas de programmation (iDestination sans
                          * 2e arg en mode img) — pas grave. */
        }
        return;
    }
    if (!page) return;
    ObjInstance* inst = image_make_instance(page);
    vm_push(OBJ_VAL(inst));  /* GC root pendant obj_array_push (peut grow) */
    obj_array_push(target, OBJ_VAL(inst));
    vm_pop();
}

/* Etat global iParametrePDF (canon). Pose AVANT iDestination,
 * applique au doc PDF lors de son ouverture. Reset par iRAZ ou reapose par
 * un nouveau iParametrePDF.
 *
 * V1 (Qt6 seul) : seul grayscale + pdfA1b ont effet runtime. Les autres
 * options sont memorisees pour V2 qpdf (chiffrement, signets, attachments). */
typedef struct {
    /* Format/encodage — effet Qt6 partiel. */
    bool grayscale;        /* iPDFNiveauGris */
    bool pdfA1b;           /* iPDFA / iPDFA1b */
    bool pdfA3b;           /* iPDFA3b — V2 qpdf */
    /* Signets — V2 qpdf. */
    bool signetPage;       /* iSignetPage */
    /* Protection — V2 qpdf. */
    int  protectionFlags;  /* bitmask OWL_PDF_PROT_* */
    char passwordOpen[128];
    char passwordOwner[128];
    bool hasParams;        /* Vrai si une config a ete posee */
} PdfParams;

static PdfParams g_pdf_params = {0};

static void pdf_params_reset(void) {
    memset(&g_pdf_params, 0, sizeof(g_pdf_params));
}

/* Applique au doc Qt les options Qt-supportees. Doit etre appele juste
 * apres owl_pdf_open, avant la 1ere primitive d'impression. Warne sur
 * stderr pour les options non-supportees Qt6. */
static void pdf_params_apply(OwlPdfDoc* d) {
    if (!d || !g_pdf_params.hasParams) return;
    /* Effets Qt6 reels. */
    if (g_pdf_params.grayscale) owl_pdf_set_grayscale(d, 1);
    if (g_pdf_params.pdfA1b)    owl_pdf_set_pdf_a1b(d, 1);
    /* Options Qt6 partiel : on warn avec mention "qpdf-only" si build sans
     * qpdf, sinon le post-traitement les prendra a iFinImprime. */
    bool hasQpdf = owl_pdf_has_qpdf();
    if (g_pdf_params.pdfA3b) {
        /* PDF/A-3b reste limite meme avec qpdf (validation profil ICC out
         * of scope V2). On marque PDF/A-1b cote Qt et qpdf laisse passer. */
        owl_pdf_set_pdf_a1b(d, 1);
    }
    if (!hasQpdf) {
        if (g_pdf_params.signetPage) {
            fprintf(stderr,
                "[iParametrePDF] iSignetPage : qpdf non disponible au build, "
                "le PDF sera genere sans signets.\n");
        }
        if (g_pdf_params.protectionFlags != 0) {
            fprintf(stderr,
                "[iParametrePDF] Options de protection : qpdf non disponible "
                "au build, le PDF sera genere sans protection.\n");
        }
        if (g_pdf_params.passwordOpen[0] || g_pdf_params.passwordOwner[0]) {
            fprintf(stderr,
                "[iParametrePDF] Mot de passe : qpdf non disponible au build, "
                "le PDF sera genere sans chiffrement.\n");
        }
    }
    /* Si hasQpdf, les options seront appliquees par owl_pdf_postprocess
     * dans iFinImprime — silencieux ici. */
}

/* iPoliceDidot : flag global. Si Vrai, iCreePolice interprete <taille>
 * comme des points DIDOT (1 didot = 0.376 mm) au lieu des points pica
 * Qt natifs (1 pica = 0.353 mm). Conversion appliquee au moment du
 * font_create. */
static bool g_use_didot_units = false;

static double arg_num(Value v, double dflt) {
    if (IS_INTEGER(v)) return (double)AS_INTEGER(v);
    if (IS_REAL(v))    return AS_REAL(v);
    return dflt;
}
static const char* arg_str(Value v, const char* dflt) {
    if (IS_STRING(v)) return AS_CSTRING(v);
    return dflt;
}

static OwlPdfDoc* require_doc(const char* fnName) {
    if (!g_doc) {
        fprintf(stderr,
            "[%s] aucun doc d'impression ouvert. Appeler iDestination(...) avant.\n", fnName);
        return NULL;
    }
    return g_doc;
}

/* ============================================================
 * Parser des chaines de controle (iPolice/iPosX/iPosY prefixes).
 *
 * Format : "\x1F<TYPE><VAL>\x1E" ou TYPE = 'P' (police), 'X' (posX),
 * 'Y' (posY). VAL est decimal ASCII. Tokens dispersables n'importe ou
 * dans la string — pas seulement en debut (canon multi-segment).
 *
 * Le caractere Caract(10) ('\n') dans le texte est interprete comme un
 * saut de ligne explicite (canon).
 * ============================================================ */

/* Applique un token de controle isole (pose le curseur ou la police). */
static void apply_control_token(OwlPdfDoc* d, char type, const char* val) {
    switch (type) {
        case 'P': owl_pdf_font_use(d, atoi(val)); break;
        case 'X': owl_pdf_set_cursor_x(d, atof(val)); break;
        case 'Y': owl_pdf_set_cursor_y(d, atof(val)); break;
        default: break;
    }
}

/* Imprime une string contenant 0+ tokens de controle intercales avec
 * du texte. Pour chaque token : applique le change. Pour chaque chunk
 * de texte (jusqu'au prochain token ou '\n') : print_word. '\n' force
 * un saut de ligne intermediaire. Si end_with_newline, ajoute un saut
 * apres tout (true=iImprime, false=iImprimeMot). */
static void print_with_controls(OwlPdfDoc* d, const char* s, bool end_with_newline) {
    if (!s) {
        if (end_with_newline) owl_pdf_newline(d);
        return;
    }
    char buf[4096];
    int len = 0;
    while (*s) {
        if (*s == '\x1F') {
            /* Flush du chunk en cours avant d'appliquer le control. */
            if (len > 0) { buf[len] = 0; owl_pdf_print_word(d, buf); len = 0; }
            char type = s[1];
            if (!type) break;
            const char* p = s + 2;
            const char* end = p;
            while (*end && *end != '\x1E') end++;
            if (*end != '\x1E') break;  /* malforme : abandon */
            char ctrl[32];
            int n = (int)(end - p);
            if (n >= (int)sizeof(ctrl)) n = sizeof(ctrl) - 1;
            memcpy(ctrl, p, n);
            ctrl[n] = 0;
            apply_control_token(d, type, ctrl);
            s = end + 1;
            continue;
        }
        if (*s == '\n') {
            /* Caract(10) -> saut de ligne explicite. */
            if (len > 0) { buf[len] = 0; owl_pdf_print_word(d, buf); len = 0; }
            owl_pdf_newline(d);
            s++;
            continue;
        }
        if (len < (int)sizeof(buf) - 1) buf[len++] = *s;
        s++;
    }
    if (len > 0) { buf[len] = 0; owl_pdf_print_word(d, buf); }
    if (end_with_newline) owl_pdf_newline(d);
}

/* Strip de tous les tokens de controle d'une string. Retourne la longueur
 * du resultat ecrit dans dst (tronque si > capacite). Utilise par
 * iLargeurTexte qui mesure la largeur du texte sans les controls. */
static int strip_controls(const char* s, char* dst, int dstSize) {
    if (!s || dstSize <= 0) { if (dstSize > 0) dst[0] = 0; return 0; }
    int len = 0;
    while (*s && len < dstSize - 1) {
        if (*s == '\x1F') {
            const char* end = s + 2;
            while (*end && *end != '\x1E') end++;
            if (*end == '\x1E') { s = end + 1; continue; }
            break;
        }
        dst[len++] = *s++;
    }
    dst[len] = 0;
    return len;
}

/* ============================================================
 * Lifecycle d'une session d'impression
 * ============================================================ */

/* iConfigure — canon.
 *   Syntaxe 1 : iConfigure() -> ouvre le dialog standard de config impression
 *               (Vrai si validé, Faux si annulé).
 *   Syntaxe 2 : iConfigure(<nom>) -> sélectionne l'imprimante par son nom
 *               système (Vrai si trouvée + activée). Modification process-local
 *               uniquement.
 *
 * Divergence canon (cf docs/VISION.md §5bis) : le 2e arg <modif_temporaire>
 * de canon n'est pas exposé — Qt::PrintSupport n'expose pas
 * SetDefaultPrinter cross-platform. Le compilateur rejette toute syntaxe
 * a 2 args (la signature catalog declare 0 ou 1 args strict). */
static Value fn_i_configure(int argCount, Value* args) {
    if (argCount == 0) {
        return BOOL_VAL(owl_printer_configure_dialog() != 0);
    }
    /* 1 arg garanti par la signature stricte. Type chaine attendu. */
    if (!IS_STRING(args[0])) return BOOL_VAL(false);
    const char* name = AS_CSTRING(args[0]);
    return BOOL_VAL(owl_printer_set_by_name(name, /*persistent=*/0) != 0);
}

/*  — resout le titre et le texte de la fenetre de progression :
 * valeurs fournies par l'app telles quelles, sinon defaut localise selon la
 * langue runtime courante. */
static void abort_resolve_strings(const char** outTitle, const char** outText) {
    const char* lang = owl_i18n_langue_courante();
    int en = (lang && (lang[0] == 'e' || lang[0] == 'E')
                   && (lang[1] == 'n' || lang[1] == 'N'));
    *outTitle = g_abort_title[0] ? g_abort_title : (en ? "Printing" : "Impression");
    *outText  = g_abort_text[0]  ? g_abort_text
                                 : (en ? "Printing page #P" : "Impression de la page #P");
}

/* iFenetreAbandon(affichage [, titre [, texte]]) — configure la fenetre de
 * progression affichee pendant l'impression physique. #P dans le texte =
 * numero de page. A appeler avant l'impression. */
static Value fn_i_fenetre_abandon(int argCount, Value* args) {
    if (argCount >= 1 && IS_BOOL(args[0])) {
        g_abort_show = AS_BOOL(args[0]) ? 1 : 0;
    }
    if (argCount >= 2) {
        if (IS_STRING(args[1])) {
            strncpy(g_abort_title, AS_CSTRING(args[1]), sizeof(g_abort_title) - 1);
            g_abort_title[sizeof(g_abort_title) - 1] = '\0';
        } else {
            g_abort_title[0] = '\0';   /* non-chaine => defaut localise */
        }
    }
    if (argCount >= 3) {
        if (IS_STRING(args[2])) {
            strncpy(g_abort_text, AS_CSTRING(args[2]), sizeof(g_abort_text) - 1);
            g_abort_text[sizeof(g_abort_text) - 1] = '\0';
        } else {
            g_abort_text[0] = '\0';
        }
    }
    return NIL_VAL;
}

/* iParametre(iAlimentationPapier) : map constante OWL <-> code neutre backend
 * (OwlPrnPaperSource).  Lot 2. */
static const struct { int owl; int code; } k_papersrc_map[] = {
    { OWL_IALIMP_AUTO,             OWL_PRN_SRC_AUTO },
    { OWL_IALIMP_BAS,              OWL_PRN_SRC_LOWER },
    { OWL_IALIMP_CASSETTE,         OWL_PRN_SRC_CASSETTE },
    { OWL_IALIMP_ENVELOPPE,        OWL_PRN_SRC_ENVELOPE },
    { OWL_IALIMP_ENVELOPPE_MANUEL, OWL_PRN_SRC_ENVELOPE_MANUAL },
    { OWL_IALIMP_GRANDE_CAPACITE,  OWL_PRN_SRC_LARGE_CAPACITY },
    { OWL_IALIMP_GRAND_FORMAT,     OWL_PRN_SRC_LARGE_FORMAT },
    { OWL_IALIMP_HAUT,             OWL_PRN_SRC_UPPER },
    { OWL_IALIMP_MANUEL,           OWL_PRN_SRC_MANUAL },
    { OWL_IALIMP_MILIEU,           OWL_PRN_SRC_MIDDLE },
    { OWL_IALIMP_PETIT_FORMAT,     OWL_PRN_SRC_SMALL_FORMAT },
    { OWL_IALIMP_TRACTEUR,         OWL_PRN_SRC_TRACTOR },
    { OWL_IALIMP_UNE_SEULE,        OWL_PRN_SRC_ONLY_ONE },
};
static int papersrc_owl_to_code(int owl) {
    for (size_t i = 0; i < sizeof(k_papersrc_map)/sizeof(k_papersrc_map[0]); i++)
        if (k_papersrc_map[i].owl == owl) return k_papersrc_map[i].code;
    return -1;
}
static int papersrc_code_to_owl(int code) {
    for (size_t i = 0; i < sizeof(k_papersrc_map)/sizeof(k_papersrc_map[0]); i++)
        if (k_papersrc_map[i].code == code) return k_papersrc_map[i].owl;
    return OWL_IALIMP_AUTO;
}

/* iParametre(selecteur [, valeur]) — getter (1 arg) / setter (2 args).
 *  : recto-verso (iRectoVerso), couleur (iCouleur) et bac/source
 * papier (iAlimentationPapier) pilotes. Mappe les constantes OWL vers les
 * codes neutres owl_printer_* (QPrinter). */
static Value fn_i_parametre(int argCount, Value* args) {
    if (!IS_INTEGER(args[0])) {
        fprintf(stderr, "[iParametre] parametre doit etre une constante (iRectoVerso, iCouleur).\n");
        return (argCount >= 2) ? BOOL_VAL(false) : INTEGER_VAL(0);
    }
    int sel = (int)AS_INTEGER(args[0]);

    if (argCount == 1) {
        /* Getter : valeur courante du parametre. */
        if (sel == OWL_IPARAM_RECTOVERSO) {
            switch (owl_printer_get_duplex()) {
                case OWL_PRN_DUPLEX_LONG:  return INTEGER_VAL(OWL_IDUPLEX_VERTICAL);
                case OWL_PRN_DUPLEX_SHORT: return INTEGER_VAL(OWL_IDUPLEX_HORIZONTAL);
                default:                   return INTEGER_VAL(OWL_IDUPLEX_SIMPLE);
            }
        }
        if (sel == OWL_IPARAM_COULEUR) {
            return INTEGER_VAL(owl_printer_get_color() == OWL_PRN_GRAY
                               ? OWL_ICOULIMPR_MONO : OWL_ICOULIMPR_COULEUR);
        }
        if (sel == OWL_IPARAM_ALIMPAPIER) {
            return INTEGER_VAL(papersrc_code_to_owl(owl_printer_get_paper_source()));
        }
        fprintf(stderr, "[iParametre] parametre %d non pilote (iRectoVerso, iCouleur, iAlimentationPapier).\n", sel);
        return INTEGER_VAL(0);
    }

    /* Setter (2 args). */
    if (!IS_INTEGER(args[1])) {
        fprintf(stderr, "[iParametre] valeur doit etre une constante.\n");
        return BOOL_VAL(false);
    }
    int val = (int)AS_INTEGER(args[1]);

    if (sel == OWL_IPARAM_RECTOVERSO) {
        int mode;
        switch (val) {
            case OWL_IDUPLEX_SIMPLE:     mode = OWL_PRN_DUPLEX_NONE;  break;
            case OWL_IDUPLEX_VERTICAL:   mode = OWL_PRN_DUPLEX_LONG;  break;
            case OWL_IDUPLEX_HORIZONTAL: mode = OWL_PRN_DUPLEX_SHORT; break;
            default:
                fprintf(stderr, "[iParametre] valeur recto-verso invalide.\n");
                return BOOL_VAL(false);
        }
        return BOOL_VAL(owl_printer_set_duplex(mode) != 0);
    }
    if (sel == OWL_IPARAM_COULEUR) {
        int mode;
        switch (val) {
            case OWL_ICOULIMPR_COULEUR: mode = OWL_PRN_COLOR; break;
            case OWL_ICOULIMPR_MONO:    mode = OWL_PRN_GRAY;  break;
            default:
                fprintf(stderr, "[iParametre] valeur couleur invalide.\n");
                return BOOL_VAL(false);
        }
        return BOOL_VAL(owl_printer_set_color(mode) != 0);
    }
    if (sel == OWL_IPARAM_ALIMPAPIER) {
        int code = papersrc_owl_to_code(val);
        if (code < 0) {
            fprintf(stderr, "[iParametre] valeur bac/source papier invalide.\n");
            return BOOL_VAL(false);
        }
        return BOOL_VAL(owl_printer_set_paper_source(code) != 0);
    }
    fprintf(stderr, "[iParametre] parametre %d non pilote (iRectoVerso, iCouleur, iAlimentationPapier).\n", sel);
    return BOOL_VAL(false);
}

/*  — ouvre un doc à la destination CONFIGUREE (g_cfg_*). Applique les
 * options PDF et démarre la fenêtre de progression (imprimante). Pose g_doc +
 * l'état du doc ouvert. Retourne g_doc (NULL si échec). */
static OwlPdfDoc* open_dest(void) {
    switch (g_cfg_dest) {
        case OWL_IDEST_PDF_GENERIQUE:
        case OWL_IDEST_PDF:
            g_doc_img_target = NULL;
            g_doc = owl_pdf_open(g_cfg_path);
            if (g_doc) {
                strncpy(g_doc_path, g_cfg_path, sizeof(g_doc_path) - 1);
                g_doc_path[sizeof(g_doc_path) - 1] = '\0';
                pdf_params_apply(g_doc);
            }
            g_doc_dest = OWL_IDEST_PDF_GENERIQUE;
            break;
        case OWL_IDEST_IMAGE_MEMOIRE:
            g_doc_path[0] = '\0';
            g_doc_img_target = g_cfg_img;
            g_doc = owl_pdf_open_image_memory(300, i_dest_img_on_page, (void*)g_cfg_img);
            if (!g_doc) g_doc_img_target = NULL;
            g_doc_dest = OWL_IDEST_IMAGE_MEMOIRE;
            break;
        case OWL_IDEST_VISUALISATEUR:
            /* Visualisateur ecran : meme rasterisation que l'image memoire, mais
             * vers un tableau C interne (pas de cible utilisateur). 150 dpi :
             * resolution ecran suffisante, pages plus legeres que le 300 dpi PDF. */
            g_doc_path[0] = '\0';
            g_doc_img_target = NULL;
            apercu_pages_reset();
            g_doc = owl_pdf_open_image_memory(150, i_apercu_on_page, NULL);
            g_doc_dest = OWL_IDEST_VISUALISATEUR;
            break;
        case OWL_IDEST_IMPRIMANTE:
        default:
            g_doc_img_target = NULL;
            g_doc_path[0] = '\0';   /* flux imprimante : pas de post-traitement qpdf */
            g_doc = owl_pdf_open_printer();
            g_doc_dest = OWL_IDEST_IMPRIMANTE;
            /* En enchaînement, la fenêtre de progression est pilotée une seule
             * fois par iEnchaînementImprime (continue sur toute la séquence) :
             * open_dest ne la démarre donc pas par segment. */
            if (g_doc && g_abort_show && !g_in_enchainement) {
                const char *t, *x;
                abort_resolve_strings(&t, &x);
                owl_printer_progress_begin(t, x);
            }
            break;
    }
    return g_doc;
}

/*  — garantit un doc ouvert pour un état : réutilise le doc courant
 * (ouvert par iDestination) ou en ouvre un à la destination configurée. */
static OwlPdfDoc* ensure_etat_doc(void) {
    if (g_doc) return g_doc;
    return open_dest();
}

/*  — finalise le document courant : écrit/spoole, post-traitement qpdf,
 * ferme la fenêtre de progression, remet l'état du doc ouvert à zéro. No-op si
 * aucun doc ouvert (iFinImprime toléré après un iImprimeEtat déjà finalisé).
 * Partagé par iImprimeEtat (auto-finalisation) et iFinImprime (flux manuel). */
static void finalize_print(void) {
    if (!g_doc) return;
    int wasDest = g_doc_dest;   /* capture avant le reset plus bas (apercu) */
    owl_pdf_close(g_doc);       /* flush de la derniere page -> i_apercu_on_page */
    owl_printer_progress_end();
    g_doc = NULL;
    if (g_doc_path[0] && g_pdf_params.hasParams) {
        bool needsQpdf = (g_pdf_params.passwordOpen[0] != 0) ||
                         (g_pdf_params.passwordOwner[0] != 0) ||
                         (g_pdf_params.protectionFlags != 0) ||
                         (g_pdf_params.signetPage) ||
                         (g_pdf_params.pdfA3b);
        if (needsQpdf) {
            OwlPdfPostOptions opt = {0};
            opt.passwordOpen    = g_pdf_params.passwordOpen[0] ? g_pdf_params.passwordOpen : NULL;
            opt.passwordOwner   = g_pdf_params.passwordOwner[0] ? g_pdf_params.passwordOwner : NULL;
            opt.protectionFlags = g_pdf_params.protectionFlags;
            opt.signetPage      = g_pdf_params.signetPage;
            opt.pdfA3b          = g_pdf_params.pdfA3b;
            int rc = owl_pdf_postprocess(g_doc_path, g_doc_path, &opt);
            if (rc != 0) {
                fprintf(stderr, "[impression] qpdf post-traitement code=%d.\n", rc);
            }
        }
    }
    g_doc_path[0] = '\0';
    g_doc_dest = OWL_IDEST_IMPRIMANTE;
    g_doc_img_target = NULL;
    pdf_params_reset();

    /* Visualisateur ecran : les pages rendues sont dans g_apercu_pages_arr.
     * En mode headless (owl test / TestModeHeadless(Vrai)), on NE montre PAS de
     * fenetre (elle bloquerait la boucle d'event -> hang de la campagne) : le
     * pipeline a tourne, on libere juste les pages. En UI reelle, on ouvre la
     * fenetre du visualisateur (bloquante jusqu'a fermeture par l'utilisateur). */
    if (wasDest == OWL_IDEST_VISUALISATEUR) {
        if (!vm.headless_mode && g_apercu_pages_count > 0) {
            owl_ui_apercu_show(g_apercu_pages_arr, g_apercu_pages_count,
                               g_apercu.zoom, g_apercu.zoomMode, g_apercu.title,
                               g_apercu.buttons ? 1 : 0,
                               g_apercu.posX, g_apercu.posY,
                               g_apercu.width, g_apercu.height);
        }
        apercu_pages_reset();
    }
}

/* Resout le 2e argument Zoom de iDestination(iVisualisateur, <Zoom>, ...) vers un
 * couple (pourcentage initial, mode). Accepte un pourcentage brut 10..999 (mode
 * libre) ou un preset nomme (OWL_IZOOM_*). zoomMode : 0=libre (le % prime),
 * 1=largeur de page, 2=page entiere. */
static void vis_resolve_zoom(int z, int* outPct, int* outMode) {
    switch (z) {
        case OWL_IZOOM_100:          *outPct = 100; *outMode = 0; return;
        case OWL_IZOOM_LARGEUR_PAGE: *outPct = 100; *outMode = 1; return;
        case OWL_IZOOM_PAGE:         *outPct = 100; *outMode = 2; return;
        case OWL_IZOOM_DEFAUT:       *outPct = 100; *outMode = 2; return;  /* defaut = page entiere */
        default:
            /* Pourcentage brut (borne 10..999, mode libre). */
            if (z < 10)  z = 10;
            if (z > 999) z = 999;
            *outPct = z; *outMode = 0;
            return;
    }
}

/* iDestination([type [, cible]]) — canon + extension OWL.  : mémorise
 * la destination (g_cfg_*) pour les iImprimeEtat suivants ET ouvre le document
 * (flux manuel + 1er iImprimeEtat).
 *
 * Sans args : retourne la destination courante (entier). */
static Value fn_i_destination(int argCount, Value* args) {
    /* Getter (sans args) : retourne la destination courante (doc ouvert) ou
     * configurée ( : persiste entre les iImprimeEtat autonomes). */
    if (argCount == 0) {
        return INTEGER_VAL(g_doc ? g_doc_dest : g_cfg_dest);
    }
    if (!IS_INTEGER(args[0])) {
        fprintf(stderr, "[iDestination] type doit etre une constante (iPDFGenerique, iImageMemoire, ...).\n");
        return INTEGER_VAL(OWL_IDEST_IMPRIMANTE);
    }
    int type = (int)AS_INTEGER(args[0]);

    /* Valide la cible et mémorise la destination configurée (g_cfg_*), qui
     * survit aux finalisations pour que chaque iImprimeEtat la réutilise. */
    if (type == OWL_IDEST_PDF_GENERIQUE || type == OWL_IDEST_PDF) {
        const char* path = (argCount >= 2 && IS_STRING(args[1])) ? AS_CSTRING(args[1]) : NULL;
        if (!path || !*path) {
            fprintf(stderr, "[iDestination] PDF : chemin de sortie attendu.\n");
            return INTEGER_VAL(OWL_IDEST_IMPRIMANTE);
        }
        g_cfg_dest = OWL_IDEST_PDF_GENERIQUE;
        strncpy(g_cfg_path, path, sizeof(g_cfg_path) - 1);
        g_cfg_path[sizeof(g_cfg_path) - 1] = '\0';
        g_cfg_img = NULL;
    } else if (type == OWL_IDEST_IMAGE_MEMOIRE) {
        /* Extension OWL  : 2e arg = tableau de Image (sera peuple). */
        if (argCount < 2 || !IS_ARRAY(args[1])) {
            fprintf(stderr, "[iDestination] iImageMemoire : tableau de Image attendu en 2e argument.\n");
            return INTEGER_VAL(OWL_IDEST_IMPRIMANTE);
        }
        g_cfg_dest = OWL_IDEST_IMAGE_MEMOIRE;
        g_cfg_img = AS_ARRAY(args[1]);
        g_cfg_path[0] = '\0';
    } else if (type == OWL_IDEST_IMPRIMANTE) {
        g_cfg_dest = OWL_IDEST_IMPRIMANTE;
        g_cfg_img = NULL;
        g_cfg_path[0] = '\0';
    } else if (type == OWL_IDEST_VISUALISATEUR) {
        /* Visualisateur de rapports a l'ecran : l'État rendu par iImprimeEtat est
         * rasterise page par page (meme chemin qu'iImageMemoire), et iFinImprime
         * ouvre la fenetre du visualisateur empilant les pages (navigation +
         * zoom). Params optionnels : Zoom, Titre, Boutons, PosX, PosY, Largeur,
         * Hauteur. Sans Largeur/Hauteur, la fenetre s'ouvre maximisee. */
        g_apercu.zoom     = 100;
        g_apercu.zoomMode = 0;
        g_apercu.title[0] = '\0';
        g_apercu.buttons  = true;
        g_apercu.posX     = 100;
        g_apercu.posY     = 100;
        g_apercu.width    = 0;   /* 0 => fenetre maximisee (aucune taille fournie) */
        g_apercu.height   = 0;
        if (argCount >= 2 && IS_INTEGER(args[1])) {
            vis_resolve_zoom((int)AS_INTEGER(args[1]), &g_apercu.zoom, &g_apercu.zoomMode);
        }
        if (argCount >= 3 && IS_STRING(args[2])) {
            strncpy(g_apercu.title, AS_CSTRING(args[2]), sizeof(g_apercu.title) - 1);
            g_apercu.title[sizeof(g_apercu.title) - 1] = '\0';
        }
        if (argCount >= 4 && IS_BOOL(args[3]))    g_apercu.buttons = AS_BOOL(args[3]);
        if (argCount >= 5 && IS_INTEGER(args[4])) g_apercu.posX   = (int)AS_INTEGER(args[4]);
        if (argCount >= 6 && IS_INTEGER(args[5])) g_apercu.posY   = (int)AS_INTEGER(args[5]);
        if (argCount >= 7 && IS_INTEGER(args[6])) g_apercu.width  = (int)AS_INTEGER(args[6]);
        if (argCount >= 8 && IS_INTEGER(args[7])) g_apercu.height = (int)AS_INTEGER(args[7]);
        g_cfg_dest = OWL_IDEST_VISUALISATEUR;
        g_cfg_img  = NULL;
        g_cfg_path[0] = '\0';
    } else {
        fprintf(stderr,
            "[iDestination] type %d non supporte (iPDFGenerique/iImageMemoire/iImprimante/iVisualisateur implem).\n", type);
        return INTEGER_VAL(OWL_IDEST_IMPRIMANTE);
    }

    /* Ferme (sans reset qpdf/params : ceux-ci valent pour le PROCHAIN doc) un
     * doc resté ouvert, puis ouvre à la nouvelle destination — flux manuel et
     * 1er iImprimeEtat. */
    if (g_doc) {
        owl_pdf_close(g_doc);
        owl_printer_progress_end();
        g_doc = NULL;
        g_doc_img_target = NULL;
        g_doc_path[0] = '\0';
    }
    if (!open_dest()) {
        fprintf(stderr, "[iDestination] echec ouverture de la destination.\n");
        return INTEGER_VAL(OWL_IDEST_IMPRIMANTE);
    }
    return INTEGER_VAL(g_cfg_dest);
}

/* iFinImprime() — finalise + ecrit le fichier + libere les ressources.
 * Ferme le doc PDF courant. Hook qpdf post-traitement si iParametrePDF
 * a pose des options qui necessitent du post-traitement (chiffrement,
 * signets, PDF/A-3b). */
static Value fn_i_fin_imprime(int argCount, Value* args) {
    (void)argCount; (void)args;
    /*  : flux manuel (iImprime/iLigne…). No-op toléré après un
     * iImprimeEtat déjà auto-finalisé. Toute la finalisation (close + qpdf +
     * fermeture fenêtre progression + reset params) vit dans finalize_print. */
    finalize_print();
    return NIL_VAL;
}

/* iParametrePDF — canon. Pose les options du PDF a generer.
 * Doit etre appelee AVANT iDestination (sinon les options sont memorisees
 * mais s'appliquent au prochain doc).
 *
 * Trois syntaxes canon :
 *   1. iParametrePDF(<pdfParametre>)                     — variable struct (V2 qpdf)
 *   2. iParametrePDF(<MotDePasse>[, <MdpProt>][, <Qual>]) — protection par mdp
 *   3. iParametrePDF(<OptionsProt>[, <Mdp>, <MdpProt>][, <Qual>]) — protection bitwise
 *
 * V1 (Qt6 seul) : iPDFNiveauGris + iPDFA1b ont effet reel. Les autres
 * options (mdp, signets, protection, A3b) sont memorisees mais warnent
 * au runtime — V2 via qpdf.
 *
 * Detection syntaxe : args[0] est-il une CHAINE (mot de passe) ou un
 * ENTIER (constante d'options) ? */
static bool pdf_arg_is_protection_const(Value v) {
    if (!IS_INTEGER(v)) return false;
    int64_t i = AS_INTEGER(v);
    /* Sentinel zone (format/qualite/signet INT32_MIN+offset). */
    if (i >= OWL_PDF_PARAM_BASE && i <= OWL_PDF_PARAM_BASE + 30) return true;
    /* Petits flags combinables (protection 1/2/4/8, max 0xFF). */
    if (i >= 0 && i <= OWL_PDF_PROT_MASK) return true;
    return false;
}

/* Applique une constante OWL_PDF_* au state g_pdf_params. Detecte la
 * famille selon la valeur (sentinel zone vs petits flags protection). */
static void pdf_params_apply_const(int64_t v) {
    if (v == OWL_PDF_NIVEAU_GRIS)       g_pdf_params.grayscale = true;
    else if (v == OWL_PDF_A1B)          g_pdf_params.pdfA1b = true;
    else if (v == OWL_PDF_A3B)          g_pdf_params.pdfA3b = true;
    else if (v == OWL_PDF_SIGNET_AUCUN) g_pdf_params.signetPage = false;
    else if (v == OWL_PDF_SIGNET_PAGE)  g_pdf_params.signetPage = true;
    else if (v >= 0 && v <= OWL_PDF_PROT_MASK) {
        /* Petits flags combinables (canon '+' bitwise). */
        g_pdf_params.protectionFlags |= (int)v;
    }
}

static Value fn_i_parametre_pdf(int argCount, Value* args) {
    if (argCount == 0) {
        owl_emit_native_error(E_NATIVE_ARG_MISSING, "iParametrePDF",
                              "native", "iParametrePDF",
                              "arg", "1",
                              NULL);
        return NIL_VAL;
    }
    pdf_params_reset();
    g_pdf_params.hasParams = true;

    /* Detection de la syntaxe selon le 1er arg. */
    if (IS_STRING(args[0])) {
        /* Syntaxe 2 : iParametrePDF(<MdpOuvre>[, <MdpProt>][, <Qual>]) */
        const char* mdp = AS_CSTRING(args[0]);
        if (mdp) strncpy(g_pdf_params.passwordOpen, mdp,
                          sizeof(g_pdf_params.passwordOpen) - 1);
        if (argCount >= 2 && IS_STRING(args[1])) {
            const char* mdpProt = AS_CSTRING(args[1]);
            strncpy(g_pdf_params.passwordOwner, mdpProt,
                    sizeof(g_pdf_params.passwordOwner) - 1);
        }
        /* 3eme arg = combinaison qualite/signet/format. */
        for (int i = 2; i < argCount; i++) {
            if (IS_INTEGER(args[i])) pdf_params_apply_const(AS_INTEGER(args[i]));
        }
    } else if (pdf_arg_is_protection_const(args[0])) {
        /* Syntaxe 3 : iParametrePDF(<OptProt>[, <Mdp>, <MdpProt>][, <Qual>]) */
        for (int i = 0; i < argCount; i++) {
            if (IS_INTEGER(args[i])) pdf_params_apply_const(AS_INTEGER(args[i]));
            else if (IS_STRING(args[i])) {
                /* 1er string = mdp ouvre, 2eme = mdp owner. */
                if (!g_pdf_params.passwordOpen[0]) {
                    strncpy(g_pdf_params.passwordOpen, AS_CSTRING(args[i]),
                            sizeof(g_pdf_params.passwordOpen) - 1);
                } else {
                    strncpy(g_pdf_params.passwordOwner, AS_CSTRING(args[i]),
                            sizeof(g_pdf_params.passwordOwner) - 1);
                }
            }
        }
    } else if (IS_INSTANCE(args[0])) {
        /* Syntaxe 1 : iParametrePDF(<pdfParametre>) — canon. */
        ObjInstance* p = AS_INSTANCE(args[0]);
        Value v;
        ObjString* k;

        /* Mots de passe. */
        k = obj_copy_string("MotDePasseOuverture", 19);
        if (table_get(&p->fields, k, &v) && IS_STRING(v)) {
            const char* s = AS_CSTRING(v);
            if (s) strncpy(g_pdf_params.passwordOpen, s,
                            sizeof(g_pdf_params.passwordOpen) - 1);
        }
        k = obj_copy_string("MotDePasseModification", 22);
        if (table_get(&p->fields, k, &v) && IS_STRING(v)) {
            const char* s = AS_CSTRING(v);
            if (s) strncpy(g_pdf_params.passwordOwner, s,
                            sizeof(g_pdf_params.passwordOwner) - 1);
        }

        /* Protection (combinaison Format + iProtection*). */
        k = obj_copy_string("Protection", 10);
        if (table_get(&p->fields, k, &v) && IS_INTEGER(v)) {
            int64_t prot = AS_INTEGER(v);
            /* Petits flags iProtection* (combinable). */
            if (prot >= 0 && prot <= OWL_PDF_PROT_MASK) {
                g_pdf_params.protectionFlags |= (int)prot;
            }
            /* Format A/A1b/A3b. */
            else if (prot == OWL_PDF_A1B) g_pdf_params.pdfA1b = true;
            else if (prot == OWL_PDF_A3B) g_pdf_params.pdfA3b = true;
        }

        /* Signet (booleen). */
        k = obj_copy_string("Signet", 6);
        if (table_get(&p->fields, k, &v) && IS_BOOL(v) && AS_BOOL(v)) {
            g_pdf_params.signetPage = true;
        }

        /* Unicode : OWL UTF-8 natif, no-op silencieux. */
    } else {
        owl_emit_native_error(E_NATIVE_ARG_TYPE_MISMATCH, "iParametrePDF",
                              "native", "iParametrePDF",
                              "arg", "1",
                              "expected", "chaine | entier | pdfParametre",
                              "actual", "autre",
                              NULL);
        return NIL_VAL;
    }

    /* Si un doc est deja ouvert, on applique immediatement. Sinon les
     * options seront appliquees au prochain iDestination. */
    if (g_doc) pdf_params_apply(g_doc);
    return NIL_VAL;
}

/* Helper : appelle une ObjFunction sans args en mode re-entrant.
 * La VM gere son frame stack — on push, on call, on pop le resultat. */
static void call_etat_block_fn(ObjFunction* fn) {
    if (!fn) return;
    Value fnVal = OBJ_VAL(fn);
    vm_push(fnVal);
    if (vm_call_reentrant(fnVal, 0) == INTERPRET_OK) {
        vm_pop();  /* result */
    }
}

/* Lookup d'une propriete dans un OwlControlDecl par nom, bilingue FR/EN.
 *
 *  — le nom d'une prop est stocke verbatim dans l'IR (forme FR ou EN
 * telle que tapee, accents strippes au parse) ; le sink doit accepter les DEUX
 * formes canon. Chokepoint : on matche si le nom stocke et le nom recherche
 * designent la meme entree de catalogue (owl_control_catalog_find est deja
 * bilingue -> find("Largeur") == find("Width")). Repli sur egalite exacte pour
 * les noms hors catalogue. */
static const OwlPropertyInit* ctrl_find_prop(const OwlControlDecl* c, const char* name) {
    if (!c || !name) return NULL;
    const OwlControlPropDef* target = owl_control_catalog_find(c->kind, name);
    for (int i = 0; i < c->property_count; i++) {
        const char* stored = c->properties[i].name;
        if (strcasecmp(stored, name) == 0) return &c->properties[i];
        if (target && owl_control_catalog_find(c->kind, stored) == target)
            return &c->properties[i];
    }
    return NULL;
}

/* Resout la valeur effective d'une propriete : constante directe ou eval
 * dynamique (ObjFunction* 0-arg). Renvoie NIL_VAL si p est NULL. */
static Value prop_resolve(const OwlPropertyInit* p) {
    if (!p) return NIL_VAL;
    if (p->is_constant) return p->const_value;
    if (p->eval) {
        Value fnVal = OBJ_VAL(p->eval);
        vm_push(fnVal);
        if (vm_call_reentrant(fnVal, 0) == INTERPRET_OK) {
            return vm_pop();
        }
    }
    return NIL_VAL;
}

/* Convertit Value en double (pour X/Y/Largeur/Hauteur). dflt si type incompatible. */
static double prop_num(const OwlPropertyInit* p, double dflt) {
    if (!p) return dflt;
    Value v = prop_resolve(p);
    return arg_num(v, dflt);
}

/* Convertit Value en chaine UTF-8 (pour Texte/Libellé). Buffer alloue par le
 * caller si numerique (formatte via Numerique->Chaine). NULL si NIL. */
static const char* prop_str(const OwlPropertyInit* p, char* buf, size_t bufSize) {
    if (!p) return NULL;
    Value v = prop_resolve(p);
    if (IS_STRING(v)) return AS_CSTRING(v);
    if (IS_INTEGER(v)) {
        snprintf(buf, bufSize, "%lld", (long long)AS_INTEGER(v));
        return buf;
    }
    if (IS_REAL(v)) {
        owl_real_to_str(AS_REAL(v), buf, bufSize);
        return buf;
    }
    if (IS_BOOL(v)) {
        return AS_BOOL(v) ? "Vrai" : "Faux";
    }
    if (IS_NIL(v)) return NULL;
    return NULL;
}

/* Imprime un Libelle d'Etat : applique iPolice si Police = N, puis appelle
 * iImprimeZone(text, X, Y, X+Largeur, Y+Hauteur, alignement). Le contenu
 * vient de la prop "Libellé" (canon) ou "Texte" (alias accepte). */
static const char* family_name_from_int(int v);  /* defini plus bas */
static double pica_to_mm(double pica);            /* defini plus bas (primitives PDF) */

/* Id reserve pour le font cree dynamiquement par chaque Libelle. Reutilise
 * d'un Libelle a l'autre — chaque render reconstruit le font. */
#define ETAT_LABEL_FONT_ID 9990

/* Convertit la valeur d'une prop (chaine "Arial" ou constante OWL_IPOL_*) en
 * nom de famille pour owl_pdf_font_create. NULL si type invalide. */
static const char* prop_family_name(const OwlPropertyInit* p, char* tmp, size_t tmpSize) {
    if (!p) return NULL;
    Value v = prop_resolve(p);
    if (IS_STRING(v)) return AS_CSTRING(v);
    if (IS_INTEGER(v)) {
        const char* fam = family_name_from_int((int)AS_INTEGER(v));
        if (fam) return fam;
        snprintf(tmp, tmpSize, "%lld", (long long)AS_INTEGER(v));
        return tmp;
    }
    return NULL;
}

static bool prop_bool(const OwlPropertyInit* p) {
    if (!p) return false;
    Value v = prop_resolve(p);
    if (IS_BOOL(v)) return AS_BOOL(v);
    if (IS_INTEGER(v)) return AS_INTEGER(v) != 0;
    return false;
}

/*  — retrouve l'instance runtime materialisee (ObjUiControlInstance)
 * d'un sous-champ d'Etat a partir de son decl compile-time. L'Etat vivant est
 * au sommet de vm.etat_stack (push par fn_i_imprime_etat), ses controls[] sont
 * construits dans l'ordre blocs/controls et stockent chacun leur decl. Le match
 * se fait par pointeur de decl. NULL hors impression (Etat standalone). */
static ObjUiControlInstance* etat_inst_for_ctrl(const OwlControlDecl* ctrl) {
    ObjEtatInstance* inst = vm_etat_stack_top();
    if (!inst || !ctrl) return NULL;
    for (int i = 0; i < inst->control_count; i++) {
        ObjUiControlInstance* uici = inst->controls[i];
        if (uici && uici->decl == ctrl) return uici;
    }
    return NULL;
}

/*  — convertit une Value du casier d'instance en chaine affichable.
 * NULL si le type n'est pas rendable en texte (NIL, instance...) → le caller
 * retombe sur le decl. */
static const char* value_disp_str(Value v, char* buf, size_t bufSize) {
    if (IS_STRING(v)) return AS_CSTRING(v);
    if (IS_INTEGER(v)) { snprintf(buf, bufSize, "%lld", (long long)AS_INTEGER(v)); return buf; }
    if (IS_REAL(v))    { owl_real_to_str(AS_REAL(v), buf, bufSize); return buf; }
    if (IS_BOOL(v))    return AS_BOOL(v) ? "Vrai" : "Faux";
    return NULL;
}

/*  — lecture LIVE d'une prop textuelle : casier d'instance (ecriture
 * runtime `LIB..Libelle =`, seed declaratif, valeur variant par ligne) d'abord,
 * repli sur le decl compile-time (comportement statique historique). Lu a
 * CHAQUE rendu de bloc → jamais gele. */
static const char* prop_str_live(ObjUiControlInstance* uici,
                                 const OwlControlDecl* ctrl, const char* name,
                                 char* buf, size_t bufSize) {
    Value v;
    if (uici && obj_ui_control_instance_headless_get(uici, name, &v)) {
        const char* s = value_disp_str(v, buf, bufSize);
        if (s) return s;
    }
    return prop_str(ctrl_find_prop(ctrl, name), buf, bufSize);
}

/*  — lecture LIVE d'une prop couleur (entier BGR) : casier d'instance
 * d'abord, repli decl. dflt si absente des deux. */
static int prop_color_live(ObjUiControlInstance* uici,
                           const OwlControlDecl* ctrl, const char* name, int dflt) {
    Value v;
    if (uici && obj_ui_control_instance_headless_get(uici, name, &v)) {
        if (IS_INTEGER(v)) return (int)AS_INTEGER(v);
        return dflt;
    }
    const OwlPropertyInit* p = ctrl_find_prop(ctrl, name);
    if (!p) return dflt;
    Value rv = prop_resolve(p);
    if (IS_INTEGER(rv)) return (int)AS_INTEGER(rv);
    return dflt;
}

/* Y de depart du bloc en cours d'impression (mm relatif a la marge haute).
 * Snapshote par run_etat_block AVANT execution du body / render des controls.
 * Permet aux widgets WYSIWYG d'avoir des coords Y locales au bloc parent
 * (Y=0 = haut du bandeau). Le runtime fait l'addition Y_widget + Y_origin
 * avant impression. */
static double g_current_block_y_origin_mm = 0.0;
static int    g_in_block_render = 0;

/*  +  : bordure Cadre (descripteur compose) en sortie PDF.
 * Symetrique du rendu Fenetre (apply_cadre_instance_to_widget, stdlib_ui.c).
 * La prop "Cadre" est une ObjInstance (cascade `Cadre..Epaisseur` fusionnee
 * par owl_etat_prepare_props). On lit Epaisseur/Couleur/Trait/Arrondi/Bords
 * et on trace un rectangle de bordure autour de la zone (x,y,x2,y2).
 *
 * Helper partage : appele par render_etat_label, render_etat_image, etc.
 * Chaque appelant calcule sa zone et passe ses 4 coins. */
static void render_etat_cadre(OwlPdfDoc* d, const OwlControlDecl* ctrl,
                              double x, double y, double x2, double y2) {
    /*  — lecture STORE-FIRST du composite Cadre (parite 
     * pour les scalaires). Le casier headless porte l'instance overridee par
     * cascade imperative (`..Cadre..Couleur =`, sticky via mark_override) ;
     * repli sur le composite materialise du decl quand aucun override. Sans
     * ce store-first, le rendu lisait const_value (reseede a chaque bloc) et
     * ignorait l'ecriture cascade sur le sous-champ. */
    ObjInstance* cadre = NULL;
    ObjUiControlInstance* uici = etat_inst_for_ctrl(ctrl);
    Value sv;
    if (uici && obj_ui_control_instance_headless_get(uici, "Cadre", &sv)
        && IS_INSTANCE(sv)) {
        cadre = AS_INSTANCE(sv);
    } else {
        const OwlPropertyInit* pCadre = ctrl_find_prop(ctrl, "Cadre");
        if (!pCadre) return;
        Value cv = prop_resolve(pCadre);
        if (!IS_INSTANCE(cv)) return;
        cadre = AS_INSTANCE(cv);
    }
    Value fv;
    #define CADRE_GET(NAME) (table_get(&cadre->fields, obj_copy_string(NAME, (int)strlen(NAME)), &fv))
    int epaisseur = 0;
    if (CADRE_GET("Epaisseur") && IS_INTEGER(fv)) epaisseur = (int)AS_INTEGER(fv);
    int couleur = -1;  /* < 0 = noir par defaut (owl_pdf_rect) */
    if (CADRE_GET("Couleur") && IS_INTEGER(fv)) couleur = (int)AS_INTEGER(fv);
    /* Trait : enum traitCadre. Defaut Continu (cf build_Cadre_template).
     * TraitAucun = pas de bordure (semantique preservee, volet 1). */
    int traitCadre = OWL_TC_CONTINU;
    if (CADRE_GET("Trait") && IS_INTEGER(fv)) traitCadre = (int)AS_INTEGER(fv);
    int bords = 0x0F;  /* tous bords par defaut */
    if (CADRE_GET("Bords") && IS_INTEGER(fv)) {
        int b = (int)AS_INTEGER(fv);
        if (b > 0) bords = b & 0x0F;
    }
    /*  : Arrondi global (rayon en pixels, comme Epaisseur).
     * Per-angle CoinHautGauche/etc portent un sous-objet Coin (Largeur/Hauteur
     * en pixels). owl_pdf_rounded_rect ne prend qu'un rayonX/rayonY global :
     * si les coins per-angle different, on approxime avec le premier coin
     * defini (limite assumee, doc). On lit aussi l'Arrondi global comme
     * fallback. */
    int arrondi = 0;
    if (CADRE_GET("Arrondi") && IS_INTEGER(fv)) arrondi = (int)AS_INTEGER(fv);
    int rayon_w_px = 0, rayon_h_px = 0;
    {
        /* Premier coin per-angle defini -> rayon X/Y (Largeur/Hauteur). */
        static const char* coins[] = { "CoinHautGauche", "CoinHautDroite",
                                       "CoinBasGauche", "CoinBasDroite" };
        for (int i = 0; i < 4 && rayon_w_px == 0 && rayon_h_px == 0; i++) {
            if (CADRE_GET(coins[i]) && IS_INSTANCE(fv)) {
                ObjInstance* coin = AS_INSTANCE(fv);
                Value lw, lh;
                ObjString* kw = obj_copy_string("Largeur", 7);
                ObjString* kh = obj_copy_string("Hauteur", 7);
                if (table_get(&coin->fields, kw, &lw) && IS_INTEGER(lw))
                    rayon_w_px = (int)AS_INTEGER(lw);
                if (table_get(&coin->fields, kh, &lh) && IS_INTEGER(lh))
                    rayon_h_px = (int)AS_INTEGER(lh);
            }
        }
    }
    #undef CADRE_GET
    /* Arrondi global s'applique aux deux axes si aucun coin per-angle. */
    if (rayon_w_px == 0 && rayon_h_px == 0 && arrondi > 0) {
        rayon_w_px = arrondi;
        rayon_h_px = arrondi;
    }

    if (traitCadre == OWL_TC_AUCUN || epaisseur <= 0) return;

    /* Map traitCadre -> trait_style PDF (Qt PenStyle) :
     * Continu/Double -> 0 (solid), Tiret -> 1, Pointille -> 2. */
    int trait_style = 0;
    if (traitCadre == OWL_TC_TIRET)          trait_style = 1;
    else if (traitCadre == OWL_TC_POINTILLE) trait_style = 2;
    double thick_mm = pica_to_mm((double)epaisseur);

    /* Arrondi : owl_pdf_rounded_rect trace les 4 cotes (pas de border_mask,
     * cf canon). Donc incompatible avec des bords partiels — DECISION :
     * les bords partiels priment, on retombe sur owl_pdf_rect (coins droits)
     * des que Bords != 0x0F. Le cadre rectangulaire coins droits du MVP
     *  (pas d'arrondi) passe donc par owl_pdf_rect a l'identique. */
    if ((rayon_w_px > 0 || rayon_h_px > 0) && bords == 0x0F) {
        double rayon_w_mm = pica_to_mm((double)rayon_w_px);
        double rayon_h_mm = pica_to_mm((double)rayon_h_px);
        owl_pdf_rounded_rect(d, x, y, x2, y2, rayon_w_mm, rayon_h_mm,
                             thick_mm, couleur, -1, trait_style, 0);
    } else {
        owl_pdf_rect(d, x, y, x2, y2, thick_mm, couleur, -1,
                     trait_style, 0, bords);
    }
}

static void render_etat_label(OwlPdfDoc* d, const OwlControlDecl* ctrl) {
    if (!d || !ctrl) return;

    /*  — instance runtime du sous-champ (casier headless). Les props
     * textuelles + CouleurFond sont lues LIVE depuis ce casier (ecriture par
     * code, valeur variant par ligne), avec repli sur le decl statique. */
    ObjUiControlInstance* uici = etat_inst_for_ctrl(ctrl);

    /* Le texte affiche : "Libellé" en canon, "Texte" en alias pratique. */
    char tbuf[256];
    const char* text = prop_str_live(uici, ctrl, "Libelle", tbuf, sizeof(tbuf));
    if (!text) text = prop_str_live(uici, ctrl, "Texte", tbuf, sizeof(tbuf));
    if (!text) text = "";  /* Libelle sans texte = OK (espace reserve) */

    double x = prop_num(ctrl_find_prop(ctrl, "X"), 0);
    double y = prop_num(ctrl_find_prop(ctrl, "Y"), 0);
    double w = prop_num(ctrl_find_prop(ctrl, "Largeur"), 0);
    double h = prop_num(ctrl_find_prop(ctrl, "Hauteur"), 0);

    /* Coord Y locale au bloc : ajouter l'origine du bloc parent.
     * X reste absolu (relatif a la marge gauche, comme tous les iLigne /
     * iCadre / iImprimeZone). Si on n'est pas dans un render bloc (cas
     * theorique : Etat libre sans DSL, label rendered standalone), on ne
     * decale pas. */
    if (g_in_block_render) {
        y += g_current_block_y_origin_mm;
    }

    /* Police : 3 modes possibles (du plus specifique au plus generique).
     *
     * Mode A — raccourcis sucre directs (canon OWL pratique) :
     *   PoliceNom / PoliceTaille / PoliceGras / PoliceItalique /
     *   PoliceSoulignée / PoliceBarrée. Le plus court à ecrire.
     *
     * Mode A' — descripteur composé Police (canon) :
     *   p est un Police; p..Nom = "Arial"; p..Taille = 14; ...
     *   Lu depuis ObjInstance fields. Equivalent runtime au mode A.
     *
     * Mode B — Police = entier (id deja cree par iCréePolice). Legacy. */
    const OwlPropertyInit* pNom    = ctrl_find_prop(ctrl, "PoliceNom");
    const OwlPropertyInit* pTaille = ctrl_find_prop(ctrl, "PoliceTaille");
    const OwlPropertyInit* pGras   = ctrl_find_prop(ctrl, "PoliceGras");
    const OwlPropertyInit* pItal   = ctrl_find_prop(ctrl, "PoliceItalique");
    const OwlPropertyInit* pSoul   = ctrl_find_prop(ctrl, "PoliceSoulignee");
    const OwlPropertyInit* pBarr   = ctrl_find_prop(ctrl, "PoliceBarree");

    bool modeA = (pNom || pTaille || pGras || pItal || pSoul || pBarr);
    bool fontApplied = false;

    if (modeA) {
        char famTmp[64];
        const char* family = prop_family_name(pNom, famTmp, sizeof(famTmp));
        if (!family) family = "";  /* default Qt */
        double size = prop_num(pTaille, 11);
        int style = 0;
        if (prop_bool(pGras))  style |= 1;
        if (prop_bool(pItal))  style |= 2;
        if (prop_bool(pSoul))  style |= 4;
        if (prop_bool(pBarr))  style |= 8;
        owl_pdf_font_create(d, ETAT_LABEL_FONT_ID, size, style, family);
        owl_pdf_font_use(d, ETAT_LABEL_FONT_ID);
        fontApplied = true;
    }

    if (!fontApplied) {
        const OwlPropertyInit* pPolice = ctrl_find_prop(ctrl, "Police");
        if (pPolice) {
            Value pv = prop_resolve(pPolice);
            /* Mode A' : descripteur composé Police (canon). */
            if (IS_INSTANCE(pv)) {
                ObjInstance* poly = AS_INSTANCE(pv);
                Value v;
                /* Helper inline : lire un sous-champ via accent-strip. */
                #define POL_GET(NAME) (table_get(&poly->fields, obj_copy_string(NAME, (int)strlen(NAME)), &v))
                const char* family = "";
                char famBuf[64] = {0};
                if (POL_GET("Nom") && IS_STRING(v)) {
                    family = AS_CSTRING(v);
                } else if (POL_GET("Nom") && IS_INTEGER(v)) {
                    /* Constante iPolice* (entier) — convertir en nom famille. */
                    int fid = (int)AS_INTEGER(v);
                    const char* mapped = family_name_from_int(fid);
                    if (mapped) {
                        strncpy(famBuf, mapped, sizeof(famBuf)-1);
                        family = famBuf;
                    }
                }
                double size = 11;
                if (POL_GET("Taille") && IS_INTEGER(v)) size = (double)AS_INTEGER(v);
                else if (POL_GET("Taille") && IS_REAL(v)) size = AS_REAL(v);
                int style = 0;
                if (POL_GET("Gras")     && IS_BOOL(v) && AS_BOOL(v)) style |= 1;
                if (POL_GET("Italique") && IS_BOOL(v) && AS_BOOL(v)) style |= 2;
                if ((POL_GET("Souligne") || POL_GET("Soulign\xc3\xa9")) && IS_BOOL(v) && AS_BOOL(v)) style |= 4;
                if ((POL_GET("Barre") || POL_GET("Barr\xc3\xa9")) && IS_BOOL(v) && AS_BOOL(v)) style |= 8;
                #undef POL_GET
                owl_pdf_font_create(d, ETAT_LABEL_FONT_ID, size, style, family);
                owl_pdf_font_use(d, ETAT_LABEL_FONT_ID);
                fontApplied = true;
            }
            /* Mode B : entier (id pre-cree). */
            else if (IS_INTEGER(pv)) {
                owl_pdf_font_use(d, (int)AS_INTEGER(pv));
                fontApplied = true;
            }
        }
    }

    if (!fontApplied) {
        /* Aucune police declaree : reset a la police par defaut de l'Etat
         * (Liberation Sans 11pt, sans style). Sans ce reset, le champ heriterait
         * de la police du champ precedent -> fuite de taille/style entre champs
         * et entre Etats (symptome : texte geant tronque sur le champ suivant). */
        owl_pdf_font_create(d, ETAT_LABEL_FONT_ID, 11, 0, "");
        owl_pdf_font_use(d, ETAT_LABEL_FONT_ID);
    }

    /* Alignement combinable iGauche/Droite/CentreH + iHaut/Bas/CentreV.
     * V2 PoC : on lit un "Alignement" entier (bitmask). Sinon defaut 0. */
    int align = 0;
    const OwlPropertyInit* pAlign = ctrl_find_prop(ctrl, "Alignement");
    if (pAlign) {
        Value av = prop_resolve(pAlign);
        if (IS_INTEGER(av)) align = (int)AS_INTEGER(av);
    }

    /* Si Largeur/Hauteur non specifiees : zone degeneree, on imprime quand meme
     * a (x, y) en utilisant un grand rectangle pour eviter le clip a 0. */
    double x2 = (w > 0) ? x + w : x + 200;
    double y2 = (h > 0) ? y + h : y + 20;

    /*  (bug D) — CouleurFond de champ : rectangle plein derriere le
     * texte, AVANT owl_pdf_print_zone. Meme motif que le fond de bloc
     * (run_etat_block) : border < 0 = pas de bord, fill = couleur, brush plein.
     * Lu LIVE (instance puis decl) : une ecriture runtime `LIB..CouleurFond`
     * est honoree comme le libelle. < 0 (absente) = pas de fond peint → flux
     * identique a la baseline sans CouleurFond (non-regression). */
    int couleur_fond_champ = prop_color_live(uici, ctrl, "CouleurFond", -1);
    if (couleur_fond_champ >= 0) {
        owl_pdf_rect(d, x, y, x2, y2, 0, -1, couleur_fond_champ, 0, 0, 0);
    }

    /* Couleur du texte (propriete Couleur). -1 = defaut (noir). Posee par champ,
     * jamais heritee (symetrie avec CouleurFond). */
    owl_pdf_set_text_color(d, prop_color_live(uici, ctrl, "Couleur", -1));
    owl_pdf_print_zone(d, text, x, y, x2, y2, align);

    render_etat_cadre(d, ctrl, x, y, x2, y2);
}

/* Imprime un sous-control Champ Image dans un bloc Etat.
 *
 * V1 : positionnement (X/Y/Largeur/Hauteur en mm) + source Image (chemin
 * de fichier OU instance Image en memoire) + Cadrage. Pas d'animation
 * ni d'event souris (PDF = sortie statique).
 *
 * Pour les Image en memoire (ObjImage), on sauve un PNG temporaire,
 * on le passe a owl_pdf_image, puis on supprime. C'est moins efficace
 * qu'un draw direct depuis le buffer mais reutilise toute l'infra
 * existante. Optimisation possible plus tard si besoin. */
static void render_etat_image(OwlPdfDoc* d, const OwlControlDecl* ctrl) {
    if (!d || !ctrl) return;

    double x = prop_num(ctrl_find_prop(ctrl, "X"), 0);
    double y = prop_num(ctrl_find_prop(ctrl, "Y"), 0);
    double w = prop_num(ctrl_find_prop(ctrl, "Largeur"), 0);
    double h = prop_num(ctrl_find_prop(ctrl, "Hauteur"), 0);

    if (g_in_block_render) y += g_current_block_y_origin_mm;

    /*  : le Cadre est une decoration de zone, independante de
     * l'image source. Il doit s'afficher dans TOUS les cas (image presente
     * ou non) et, quand une image est rendue, passer PAR-DESSUS elle (sinon
     * l'image recouvre la bordure). Zone deduite de X/Y/Largeur/Hauteur :
     * fallback grand rectangle si dimensions absentes (comme le libelle).
     * On trace le cadre :
     *   - juste avant chaque early-return (pas d'image source / save echoue),
     *   - apres owl_pdf_image dans le cas nominal. */
    double cx2 = (w > 0) ? x + w : x + 200;
    double cy2 = (h > 0) ? y + h : y + 20;

    /* Cadrage : 0=cadCentre (taille native, position fixe — owl_pdf_image
     * mode 0 + zoom 100), 1=cadEtire (mode 0 etire dans la zone),
     * 2=cadHomothetique (mode 2 = homothetique centre). */
    int cadrage = 0;
    const OwlPropertyInit* pCad = ctrl_find_prop(ctrl, "Cadrage");
    if (pCad) {
        Value cv = prop_resolve(pCad);
        if (IS_INTEGER(cv)) cadrage = (int)AS_INTEGER(cv);
    }
    int pdfMode = (cadrage == 2) ? 2 : 0;  /* 2 = homothetique centre */

    /* Lookup source. Le cadre est tracé sur chaque sortie anticipée (pas
     * d'image source / save echoue) pour rester une decoration de zone. */
    const OwlPropertyInit* pImg = ctrl_find_prop(ctrl, "Image");
    if (!pImg) { render_etat_cadre(d, ctrl, x, y, cx2, cy2); return; }
    Value iv = prop_resolve(pImg);

    char tmpPath[512] = {0};
    const char* path = NULL;

    if (IS_STRING(iv)) {
        path = AS_CSTRING(iv);
    } else if (stdlib_image_is_instance(iv)) {
        OwlImage* handle = stdlib_image_get_handle(iv);
        if (!handle) { render_etat_cadre(d, ctrl, x, y, cx2, cy2); return; }
        /* Tempfile PNG : nom imprévisible + création atomique exclusive (CWE-377). */
        if (!owl_fichier_temp_cree("owl_etat_img", "png", tmpPath, sizeof(tmpPath))) {
            render_etat_cadre(d, ctrl, x, y, cx2, cy2);
            return;  /* Réservation temp échouée — on skip silencieusement. */
        }
        if (!owl_image_save_png(handle, tmpPath)) {
            render_etat_cadre(d, ctrl, x, y, cx2, cy2);
            return;  /* Sauvegarde echouee — on skip silencieusement. */
        }
        path = tmpPath;
    }

    if (!path) { render_etat_cadre(d, ctrl, x, y, cx2, cy2); return; }

    /* cadCentre = mode 0 sans zone (taille native) si w/h=0, sinon etire.
     * Pour vrai "centré" non-deformé en V1 on utilise cadHomothetique (mode 2)
     * qui est l'option canonique canon pour ce cas. */
    double x2 = (w > 0) ? x + w : 0;
    double y2 = (h > 0) ? y + h : 0;
    owl_pdf_image(d, path, x, y, x2, y2, pdfMode, 100);

    /* Cadre PAR-DESSUS l'image (sinon l'image recouvre la bordure). */
    render_etat_cadre(d, ctrl, x, y, cx2, cy2);

    /* Cleanup tempfile. */
    if (tmpPath[0]) owl_remove(tmpPath);
}

/*  — Champ CodeBarres dans un Etat : parite avec le Champ Image.
 * Le pipeline code-barres (zint, pur C, headless) produit deja une ObjImage ;
 * on la draine vers le PDF exactement comme render_etat_image (temp PNG ->
 * owl_pdf_image). Source : descripteur instance (prop par defaut CodeBarres)
 * ou props plates (TypeCodeBarres/Contenu/CorrectionErreur/Option). Homothetique
 * force (mode 2) : un code-barres ne se deforme pas. */
extern Value owl_codebarre_image_value_from_params(int64_t cbType, int64_t ecc,
                                                   int64_t options,
                                                   const char* contenu, int contenuLen,
                                                   int largeurMax, int hauteurMax);
extern Value owl_codebarre_image_value_from_instance(ObjInstance* cb);

static void render_etat_codebarre(OwlPdfDoc* d, const OwlControlDecl* ctrl) {
    if (!d || !ctrl) return;

    double x = prop_num(ctrl_find_prop(ctrl, "X"), 0);
    double y = prop_num(ctrl_find_prop(ctrl, "Y"), 0);
    double w = prop_num(ctrl_find_prop(ctrl, "Largeur"), 0);
    double h = prop_num(ctrl_find_prop(ctrl, "Hauteur"), 0);
    if (g_in_block_render) y += g_current_block_y_origin_mm;

    double cx2 = (w > 0) ? x + w : x + 200;
    double cy2 = (h > 0) ? y + h : y + 20;

    /* Source 1 : descripteur instance (prop par defaut CodeBarres/BarCodes). */
    Value imgV = NIL_VAL;
    const OwlPropertyInit* pDesc = ctrl_find_prop(ctrl, "CodeBarres");
    if (!pDesc) pDesc = ctrl_find_prop(ctrl, "BarCodes");
    if (pDesc) {
        Value dv = prop_resolve(pDesc);
        if (IS_INSTANCE(dv))
            imgV = owl_codebarre_image_value_from_instance(AS_INSTANCE(dv));
    }
    /* Source 2 : props plates (TypeCodeBarres/Contenu/CorrectionErreur/Option). */
    if (!stdlib_image_is_instance(imgV)) {
        int64_t cbType = OWL_CB_QRCODE, ecc = OWL_QR_ECC_M, opts = 0;
        Value tv = prop_resolve(ctrl_find_prop(ctrl, "TypeCodeBarres"));
        if (!IS_INTEGER(tv)) tv = prop_resolve(ctrl_find_prop(ctrl, "TypeBarCode"));
        if (IS_INTEGER(tv)) cbType = AS_INTEGER(tv);
        Value ev = prop_resolve(ctrl_find_prop(ctrl, "CorrectionErreur"));
        if (!IS_INTEGER(ev)) ev = prop_resolve(ctrl_find_prop(ctrl, "CorrectionError"));
        if (IS_INTEGER(ev)) ecc = AS_INTEGER(ev);
        Value ov = prop_resolve(ctrl_find_prop(ctrl, "Option"));
        if (IS_INTEGER(ov)) opts = AS_INTEGER(ov);
        char cbuf[512];
        const char* contenu = prop_str(ctrl_find_prop(ctrl, "Contenu"), cbuf, sizeof(cbuf));
        if (!contenu) contenu = prop_str(ctrl_find_prop(ctrl, "Content"), cbuf, sizeof(cbuf));
        if (contenu && *contenu)
            imgV = owl_codebarre_image_value_from_params(
                cbType, ecc, opts, contenu, (int)strlen(contenu), 0, 0);
    }

    /* Pas d'image produite (contenu vide/invalide) : juste le cadre de zone. */
    if (!stdlib_image_is_instance(imgV)) {
        render_etat_cadre(d, ctrl, x, y, cx2, cy2);
        return;
    }

    /* ObjImage fraiche non referencee ailleurs -> root pendant save + draw. */
    vm_push(imgV);
    OwlImage* handle = stdlib_image_get_handle(imgV);
    char tmpPath[512] = {0};
    if (handle) {
        /* Tempfile PNG : nom imprévisible + création atomique exclusive (CWE-377). */
        if (owl_fichier_temp_cree("owl_etat_cb", "png", tmpPath, sizeof(tmpPath))
            && owl_image_save_png(handle, tmpPath)) {
            double x2 = (w > 0) ? x + w : 0;
            double y2 = (h > 0) ? y + h : 0;
            owl_pdf_image(d, tmpPath, x, y, x2, y2, 2, 100);
        } else {
            tmpPath[0] = '\0';
        }
    }
    vm_pop();

    /* Cadre PAR-DESSUS l'image (decoration de zone, comme le Champ Image). */
    render_etat_cadre(d, ctrl, x, y, cx2, cy2);
    if (tmpPath[0]) owl_remove(tmpPath);
}

/* Trigger l'event 'AvantImpression' (canon) sur un sous-control Etat
 * avant son rendu PDF. Permet a l'utilisateur de modifier les props du
 * control au dernier moment (ex: changer le Libellé selon une variable
 * d'iteration). */
/*  — controle d'etat dont le code (top_level) s'execute actuellement.
 * Pose par run_etat_controls_top_level autour de chaque corps de champ ; lu par
 * la native cachee __etat_ancetre_champ (appel `Ancetre()` nu) pour retrouver le
 * corps du champ homonyme du modele parent. NULL hors execution de corps. */
static const OwlControlDecl* g_etat_current_control = NULL;

static void trigger_avant_impression(const OwlControlDecl* c) {
    if (!c) return;
    for (int i = 0; i < c->event_count; i++) {
        const OwlEventBlock* e = &c->events[i];
        if (strcasecmp(e->name, "AvantImpression") == 0 ||
            strcasecmp(e->name, "BeforePrint") == 0) {
            if (e->impl) {
                /* Even-style call : MaFenetre + MonChamp en NIL_VAL.
                 * Le user peut acceder aux globales/variables Etat. */
                vm_push(OBJ_VAL(e->impl));
                vm_push(NIL_VAL);   /* MaFenetre */
                vm_push(NIL_VAL);   /* MonChamp */
                vm_call_reentrant(OBJ_VAL(e->impl), 2);
                vm_pop();           /* return value */
            }
            return;
        }
    }
}

/* Imprime tous les controls d'un sub-bloc apres l'execution de son body
 * code canon. AvantImpression event de chaque control est invoque juste
 * avant son rendu (canon). */
static void render_etat_block_controls(OwlPdfDoc* d, const OwlEtatBlockDecl* b) {
    if (!d || !b) return;
    for (int i = 0; i < b->control_count; i++) {
        OwlControlDecl* c = b->controls[i];
        if (!c) continue;
        trigger_avant_impression(c);
        if (c->kind == OWL_CONTROL_LABEL) {
            render_etat_label(d, c);
        } else if (c->kind == OWL_CONTROL_IMAGE) {
            render_etat_image(d, c);
        } else if (c->kind == OWL_CONTROL_CODEBARRE) {
            render_etat_codebarre(d, c);
        }
        /* V2.x : Calcule, Predefini, etc. */
    }
}

/* Execute le top-level (code d'init de niveau 0) de chaque sous-champ de
 * tous les blocs d'un Etat : 1x a l'ouverture de l'Etat, apres l'Ouverture
 * de l'Etat et avant le 1er rendu de bloc, dans l'ordre d'ecriture (blocs
 * puis controls dans chaque bloc). Le top-level manipule l'UI (props par
 * nom) avant tout rendu.
 *
 *  — push event_sender_stack avec le sous-champ uici autour de
 * chaque top-level pour que MoiMême resolve au sous-champ courant. L'ordre
 * d'iteration matche exactement la construction de etat_inst->controls[]
 * dans fn_i_imprime_etat (boucle bi, ci identique) : on peut donc indexer
 * en parallele. */
static void run_etat_controls_top_level(const OwlEtatDecl* etat,
                                        ObjEtatInstance* etat_inst) {
    (void)etat_inst;  /*  — actuellement inutilise : on push le
                       * ObjUiControlRef global plutot que l'instance, par
                       * symetrie stricte avec open_window_instance. Garde
                       * le param pour evolution future (push instance si
                       * OP_STRUCT_GET/SET gere IS_UI_CONTROL_INSTANCE). */
    if (!etat) return;
    for (int b = 0; b < etat->block_count; b++) {
        const OwlEtatBlockDecl* blk = &etat->blocks[b];
        for (int i = 0; i < blk->control_count; i++) {
            const OwlControlDecl* c = blk->controls[i];
            if (!c) continue;
            if (c->top_level) {
                /*  — sender = ObjUiControlRef pose par le compilo
                 * dans vm.globals[<name>] (symetrie open_window_instance).
                 * resolve_ui_ref consultera vm.etat_stack (deja push par
                 * fn_i_imprime_etat) pour retomber sur l'ObjUiControlInstance
                 * du sous-champ. */
                Value sender = owl_moimeme_widget_value_for_name(c->name);
                vm_event_sender_push(sender);
                const OwlControlDecl* prevCtrl = g_etat_current_control;
                g_etat_current_control = c;   /*  — cible de Ancetre() */
                call_etat_block_fn(c->top_level);
                g_etat_current_control = prevCtrl;
                vm_event_sender_pop();
            }
        }
    }
}

/* Forward decl : etat_page_break_with_hook utilise plus bas par run_etat_block. */
static void etat_page_break_with_hook(OwlPdfDoc* d);

/* Etat courant en cours d'impression. Pose par fn_i_imprime_etat au debut,
 * reset a NULL a la fin. Utilise par fn_i_imprime_bloc pour resoudre le nom
 * du bloc demande sans repasser par vm_etat_lookup, et par run_etat_block
 * pour localiser le BasDePage a reserver lors de la pagination automatique. */
static const OwlEtatDecl* g_current_etat = NULL;

/*  — rect du fond image composite au DERNIER iImprimeEtat, en mm
 * (origine coin haut-gauche de la page physique). Expose par le hook
 * iEtatFondRect pour verifier le calage. g_etat_fond_present=false si aucun
 * fond n'a ete emis (ImageFondImprimee=Faux ou ImageFond vide/introuvable). */
static bool   g_etat_fond_present = false;
static double g_etat_fond_rect[4] = {0, 0, 0, 0};

/* Garde-fou anti-recursion pour le hook iSautePage : quand le hook s'execute
 * (BasDePage -> saut -> HautDePage), un appel iSautePage fait depuis le
 * code de BasDePage/HautDePage doit faire un saut "brut" sans relancer le
 * hook (sinon recursion infinie). Gate aussi la pagination automatique :
 * pendant le replay pied/entete on ne teste PAS le debordement. */
static bool g_in_page_hook = false;

/* ============================================================
 *  — moteur de rupture programmee
 *
 * Avant chaque rendu de Corps (appels iImprimeBloc("Corps") ET le rendu
 * automatique de fin de cycle), on evalue les ruptures de l'exterieur vers
 * l'interieur (ordre de declaration). Le hook ValeurDeRupture() de chaque
 * rupture renvoie Vrai = rupture ici. Un cassage externe FORCE le cassage de
 * tous les niveaux internes : on ferme les groupes ouverts de l'interne vers
 * l'externe jusqu'au niveau cassant, puis on rouvre de l'externe vers l'interne
 * a partir de ce niveau. A iFinImprime (fin du cycle), on vide les groupes
 * encore ouverts de l'interne vers l'externe.
 *
 * Etat par rupture = un simple booleen "groupe ouvert ?" ; le dev gere sa
 * propre valeur precedente (cf. scenarios). Pas de nesting d'etats dans ces
 * flux ; par prudence on sauve/restaure g_ruptures autour du cycle.
 * ============================================================ */
typedef struct {
    const char*             name;   /* nom de rupture (pointe dans le decl) */
    const OwlEtatBlockDecl* debut;  /* bande DebutDeRupture (ou NULL) */
    const OwlEtatBlockDecl* fin;    /* bande FinDeRupture (ou NULL) */
    ObjFunction*            hook;   /* ValeurDeRupture() resolu (Debut sinon Fin) */
    bool                    open;   /* groupe actuellement ouvert ? */
} OwlRuptureRT;

static OwlRuptureRT* g_ruptures = NULL;
static int           g_rupture_count = 0;
static int           g_in_rupture_emit = 0;

static void run_etat_block(OwlPdfDoc* d, const OwlEtatBlockDecl* b);  /* fwd */
static void etat_calc_reset_rupture(int idx);                         /* fwd */
static void etat_calc_accumulate_corps(const OwlEtatBlockDecl* b);    /* fwd */

/*  — etat des accumulateurs de champs calcules (declare ici car lu par
 * etat_ruptures_evaluate ci-dessous ; helpers definis plus bas). Un accumulateur
 * par sous-champ du Corps (cle = instance), somme document + somme par rupture.
 * Les compteurs de Corps (par document / par rupture) et l'indice de la rupture
 * dont la bande s'execute vivent a cote. Cf. le bloc de helpers pour le detail. */
typedef struct {
    ObjUiControlInstance* ctrl;      /* cle : instance de sous-champ du Corps */
    double  total_sum;               /* cumul document (jamais RAZ) */
    double* rupt_sum;                /* cumul par rupture [g_rupture_count], RAZ a la casse */
} OwlCalcAccum;

static OwlCalcAccum* g_calc_accums = NULL;
static int           g_calc_count = 0;
static int           g_calc_cap = 0;
static long          g_calc_corps_total = 0;      /* Corps imprimes (document) */
static long*         g_calc_corps_rupt = NULL;    /* Corps imprimes par rupture */
static int           g_calc_cur_rupture_idx = -1; /* rupture dont la bande s'execute */

/* Construit la table des ruptures de l'etat courant (ordre de declaration =
 * ordre d'imbrication, externe d'abord). Alloue g_ruptures ; libere par le
 * teardown de fn_i_imprime_etat. */
static void etat_ruptures_build(const OwlEtatDecl* etat) {
    g_ruptures = NULL;
    g_rupture_count = 0;
    int cap = 0;
    for (int i = 0; i < etat->block_count; i++) {
        OwlEtatBlockKind k = etat->blocks[i].kind;
        if (k == OWL_ETAT_BLOCK_DEBUT_RUPTURE || k == OWL_ETAT_BLOCK_FIN_RUPTURE) cap++;
    }
    if (cap == 0) return;
    g_ruptures = (OwlRuptureRT*)calloc((size_t)cap, sizeof(OwlRuptureRT));
    if (!g_ruptures) return;
    for (int i = 0; i < etat->block_count; i++) {
        const OwlEtatBlockDecl* b = &etat->blocks[i];
        if (b->kind != OWL_ETAT_BLOCK_DEBUT_RUPTURE &&
            b->kind != OWL_ETAT_BLOCK_FIN_RUPTURE) continue;
        const char* rn = b->rupture_name ? b->rupture_name : "";
        int idx = -1;
        for (int j = 0; j < g_rupture_count; j++) {
            if (strcmp(g_ruptures[j].name, rn) == 0) { idx = j; break; }
        }
        if (idx < 0) {
            idx = g_rupture_count++;
            g_ruptures[idx].name  = rn;
            g_ruptures[idx].debut = NULL;
            g_ruptures[idx].fin   = NULL;
            g_ruptures[idx].hook  = NULL;
            g_ruptures[idx].open  = false;
        }
        if (b->kind == OWL_ETAT_BLOCK_DEBUT_RUPTURE) g_ruptures[idx].debut = b;
        else                                         g_ruptures[idx].fin   = b;
    }
    /* hook : celui de la bande Debut si presente, sinon celui de la Fin. */
    for (int j = 0; j < g_rupture_count; j++) {
        if (g_ruptures[j].debut && g_ruptures[j].debut->rupture_hook)
            g_ruptures[j].hook = g_ruptures[j].debut->rupture_hook;
        else if (g_ruptures[j].fin && g_ruptures[j].fin->rupture_hook)
            g_ruptures[j].hook = g_ruptures[j].fin->rupture_hook;
    }
}

/* Appelle le hook ValeurDeRupture() et renvoie son booleen (Faux si absent ou
 * erreur d'execution). Modele re-entrant identique a call_etat_block_fn. */
static bool rupture_hook_true(const OwlRuptureRT* r) {
    if (!r->hook) return false;
    Value fnVal = OBJ_VAL(r->hook);
    vm_push(fnVal);
    bool res = false;
    if (vm_call_reentrant(fnVal, 0) == INTERPRET_OK) {
        Value v = vm_peek(0);
        res = IS_BOOL(v) ? AS_BOOL(v) : false;
        vm_pop();  /* resultat */
    }
    return res;
}

/* Evalue les ruptures avant un rendu de Corps. */
static void etat_ruptures_evaluate(OwlPdfDoc* d) {
    if (g_rupture_count == 0) return;
    /* Niveau le plus EXTERNE qui casse (premier Vrai en ordre de declaration).
     * Un cassage externe force le cassage de tous les niveaux internes. */
    int level = -1;
    for (int i = 0; i < g_rupture_count; i++) {
        if (rupture_hook_true(&g_ruptures[i])) { level = i; break; }
    }
    if (level < 0) return;
    g_in_rupture_emit = 1;
    /* Ferme les groupes ouverts de l'INTERNE vers l'EXTERNE jusqu'au niveau.
     *  — RAZ de l'accumulateur de rupture APRES que sa bande Fin l'a lu. */
    for (int i = g_rupture_count - 1; i >= level; i--) {
        if (g_ruptures[i].open) {
            g_calc_cur_rupture_idx = i;
            if (g_ruptures[i].fin) run_etat_block(d, g_ruptures[i].fin);
            etat_calc_reset_rupture(i);
            g_ruptures[i].open = false;
        }
    }
    /* Rouvre de l'EXTERNE vers l'INTERNE a partir du niveau. */
    for (int i = level; i < g_rupture_count; i++) {
        g_calc_cur_rupture_idx = i;
        if (g_ruptures[i].debut) run_etat_block(d, g_ruptures[i].debut);
        g_ruptures[i].open = true;
    }
    g_calc_cur_rupture_idx = -1;
    g_in_rupture_emit = 0;
}

/* ============================================================
 *  — champs calcules d'Etat (native iCalcul + enum etatCalcul)
 *
 * A chaque impression de Corps, on capture la valeur du/des champ(s) du Corps
 * (coercion value_to_real, non-numerique -> 0) et on cumule dans des
 * accumulateurs. Deux portees :
 *   - Totale  : cumul sur tout le document, jamais remis a zero.
 *   - Rupture : remis a zero quand SA rupture casse (apres que la bande Fin l'a
 *     lu). La rupture concernee est celle de la bande d'ou iCalcul est appele :
 *     on trace l'indice de rupture dont la bande Debut/Fin s'execute
 *     (g_calc_cur_rupture_idx). Deux sites d'appel sur le MEME champ mais dans
 *     des ruptures differentes lisent donc des accumulateurs independants
 *     (cle = champ x rupture), sans effet de bord l'un sur l'autre.
 *
 * Les sommes sont par champ (indexees par l'instance de sous-champ resolue) ;
 * les compteurs sont par document / par rupture (nombre de Corps imprimes).
 * Moyenne = somme / compteur de la meme portee.
 * ============================================================ */

/* Alloue les compteurs de rupture pour CE cycle d'impression. A appeler apres
 * etat_ruptures_build (g_rupture_count connu). */
static void etat_calc_build(void) {
    g_calc_accums = NULL;
    g_calc_count = 0;
    g_calc_cap = 0;
    g_calc_corps_total = 0;
    g_calc_cur_rupture_idx = -1;
    g_calc_corps_rupt = NULL;
    if (g_rupture_count > 0) {
        g_calc_corps_rupt = (long*)calloc((size_t)g_rupture_count, sizeof(long));
    }
}

static void etat_calc_free(void) {
    for (int i = 0; i < g_calc_count; i++) free(g_calc_accums[i].rupt_sum);
    free(g_calc_accums);
    free(g_calc_corps_rupt);
    g_calc_accums = NULL;
    g_calc_count = g_calc_cap = 0;
    g_calc_corps_rupt = NULL;
}

/* Accumulateur du champ `ctrl` : lookup, ou NULL si absent (lecture). */
static OwlCalcAccum* etat_calc_find(ObjUiControlInstance* ctrl) {
    for (int i = 0; i < g_calc_count; i++)
        if (g_calc_accums[i].ctrl == ctrl) return &g_calc_accums[i];
    return NULL;
}

/* Accumulateur du champ `ctrl` : lookup, cree si absent (accumulation). */
static OwlCalcAccum* etat_calc_find_or_create(ObjUiControlInstance* ctrl) {
    OwlCalcAccum* a = etat_calc_find(ctrl);
    if (a) return a;
    if (g_calc_count >= g_calc_cap) {
        int nc = g_calc_cap < 4 ? 4 : g_calc_cap * 2;
        OwlCalcAccum* grown = (OwlCalcAccum*)realloc(g_calc_accums,
                                                     sizeof(OwlCalcAccum) * (size_t)nc);
        if (!grown) return NULL;
        g_calc_accums = grown;
        g_calc_cap = nc;
    }
    a = &g_calc_accums[g_calc_count++];
    a->ctrl = ctrl;
    a->total_sum = 0;
    a->rupt_sum = NULL;
    if (g_rupture_count > 0)
        a->rupt_sum = (double*)calloc((size_t)g_rupture_count, sizeof(double));
    return a;
}

/* Valeur agregeable d'un sous-champ : coercion reel de sa valeur affichee
 * (Libelle, sinon Texte, sinon Valeur). Non-numerique / absente -> 0. */
static double etat_calc_capture_real(ObjUiControlInstance* uici) {
    static const char* const keys[] = { "Libelle", "Texte", "Valeur" };
    Value v;
    for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
        if (obj_ui_control_instance_headless_get(uici, keys[k], &v)) {
            double r;
            if (value_to_real(v, &r)) return r;
            return 0;  /* present mais non convertible : zero, pas d'erreur */
        }
    }
    return 0;
}

/* A chaque impression de Corps : incremente les compteurs et cumule la valeur
 * de chaque sous-champ du Corps dans son accumulateur (total + chaque rupture). */
static void etat_calc_accumulate_corps(const OwlEtatBlockDecl* b) {
    g_calc_corps_total++;
    for (int r = 0; r < g_rupture_count; r++) g_calc_corps_rupt[r]++;
    for (int ci = 0; ci < b->control_count; ci++) {
        const OwlControlDecl* c = b->controls[ci];
        if (!c) continue;
        ObjUiControlInstance* uici = etat_inst_for_ctrl(c);
        if (!uici) continue;
        double v = etat_calc_capture_real(uici);
        OwlCalcAccum* a = etat_calc_find_or_create(uici);
        if (!a) continue;
        a->total_sum += v;
        if (a->rupt_sum)
            for (int r = 0; r < g_rupture_count; r++) a->rupt_sum[r] += v;
    }
}

/* Remet a zero les accumulateurs de la rupture `idx` (apres que sa bande Fin
 * les a lus). Portee Totale non concernee. */
static void etat_calc_reset_rupture(int idx) {
    if (idx < 0 || idx >= g_rupture_count) return;
    if (g_calc_corps_rupt) g_calc_corps_rupt[idx] = 0;
    for (int i = 0; i < g_calc_count; i++)
        if (g_calc_accums[i].rupt_sum) g_calc_accums[i].rupt_sum[idx] = 0;
}

/* Vide les groupes encore ouverts, de l'INTERNE vers l'EXTERNE (fin de cycle). */
static void etat_ruptures_flush(OwlPdfDoc* d) {
    if (g_rupture_count == 0) return;
    g_in_rupture_emit = 1;
    for (int i = g_rupture_count - 1; i >= 0; i--) {
        if (g_ruptures[i].open) {
            g_calc_cur_rupture_idx = i;
            if (g_ruptures[i].fin) run_etat_block(d, g_ruptures[i].fin);
            etat_calc_reset_rupture(i);
            g_ruptures[i].open = false;
        }
    }
    g_calc_cur_rupture_idx = -1;
    g_in_rupture_emit = 0;
}

/* Lookup d'une prop boolean dans les props d'un bloc. dflt si absente. */
/* Lookup d'une prop de bloc par nom, bilingue FR/EN via le catalogue (meme
 * chokepoint que ctrl_find_prop, cf. ). owl_etat_block_catalog_find
 * matche nameFR ET nameEN -> "Height" et "Hauteur" resolvent la meme def. */
static const OwlPropertyInit* block_find_prop(const OwlEtatBlockDecl* b, const char* name) {
    if (!b || !name) return NULL;
    const OwlControlPropDef* target = owl_etat_block_catalog_find(name);
    for (int i = 0; i < b->property_count; i++) {
        const char* stored = b->properties[i].name;
        if (strcasecmp(stored, name) == 0) return &b->properties[i];
        if (target && owl_etat_block_catalog_find(stored) == target)
            return &b->properties[i];
    }
    return NULL;
}

static bool block_prop_bool(const OwlEtatBlockDecl* b, const char* name, bool dflt) {
    const OwlPropertyInit* p = block_find_prop(b, name);
    if (!p) return dflt;
    if (p->is_constant && IS_BOOL(p->const_value)) return AS_BOOL(p->const_value);
    return dflt;
}

/* Lookup d'une prop numerique dans les props d'un bloc. dflt si absente. */
static double block_prop_num(const OwlEtatBlockDecl* b, const char* name, double dflt) {
    const OwlPropertyInit* p = block_find_prop(b, name);
    if (!p || !p->is_constant) return dflt;
    if (IS_INTEGER(p->const_value)) return (double)AS_INTEGER(p->const_value);
    if (IS_REAL(p->const_value))    return AS_REAL(p->const_value);
    return dflt;
}

/* Place reservee au BasDePage en bas de chaque page, en mm. La pagination
 * automatique ne laisse pas une bande repetable mordre sur cette
 * zone. 0 si l'Etat courant ne declare pas de BasDePage. Hauteur par defaut
 * alignee sur le placement du pied (step 7 de fn_i_imprime_etat). */
static double etat_reserve_bas(void) {
    if (!g_current_etat) return 0;
    const OwlEtatBlockDecl* bp =
        owl_etat_decl_find_canon_block(g_current_etat, OWL_ETAT_BLOCK_BASPAGE);
    if (!bp) return 0;
    return block_prop_num(bp, "Hauteur", 25);
}

/* Wrapper : appelle le body code canon puis rend les controls WYSIWYG. Respecte
 * les props canon :
 *  - Visible = Faux : bloc skip integralement
 *  - SautDePageApresBloc = Vrai : page break apres l'impression
 *  - Pagination automatique : une bande repetable (Corps/Iteration) qui
 *    deborderait le bas de la zone utile saute de page avant son rendu.
 *
 * Sécable : prop acceptee au compile, effet runtime V2.x (necessite gestion
 * d'espace vertical, pas dispo en V2 PoC). Autres props pagination
 * (repetition/conservation/reset) seront introduites avec iImprimeEtat. */
static void run_etat_block(OwlPdfDoc* d, const OwlEtatBlockDecl* b) {
    if (!b) return;
    /*  — avant tout rendu de Corps (appel manuel iImprimeBloc OU rendu
     * automatique de fin de cycle), evaluer les ruptures. Jamais pendant le
     * replay pied/entete (g_in_page_hook) ni pendant l'emission des bandes de
     * rupture elles-memes (g_in_rupture_emit, anti-recursion). */
    if (b->kind == OWL_ETAT_BLOCK_CORPS && !g_in_page_hook && !g_in_rupture_emit) {
        etat_ruptures_evaluate(d);
    }
    /* Respect Visible : Faux = skip total. */
    if (!block_prop_bool(b, "Visible", true)) return;

    double declared_h = block_prop_num(b, "Hauteur", 0);

    /*  — pagination automatique sur debordement d'une bande repetable
     * de contenu (Corps, Iteration). Si la bande, rendue a la position courante,
     * depasserait le bas de la zone utile (hauteur utile moins la place reservee
     * au pied de page), on saute de page AVANT de la rendre : pied de la page
     * courante -> nouvelle page -> entete de la nouvelle page, puis rendu sur la
     * page fraiche. iSautePage / SautDePageApresBloc restent inchanges (ils
     * cassent eux-memes, donc la bande suivante ne deborde plus).
     *
     * Jamais pendant le replay pied/entete (g_in_page_hook) : BasDePage/HautDePage
     * ne sont de toute facon pas repetables, mais le gate evite tout double-saut.
     *
     * Edge bande geante (plus haute que la zone utile entiere, ne rentre sur
     * AUCUNE page) : on saute UNE seule fois puis on rend quand meme — pas de
     * re-test apres le saut, donc pas de boucle infinie.
     *
     * Hauteur=0 : bande sans espace reserve (ex. Corps vide servant de slot) —
     * elle n'occupe rien et ne peut donc pas deborder, jamais de saut auto. */
    if (!g_in_page_hook && declared_h > 0 &&
        (b->kind == OWL_ETAT_BLOCK_CORPS || b->kind == OWL_ETAT_BLOCK_ITERATION)) {
        double cursor_y = owl_pdf_get_cursor_y(d);
        double bas_zone_utile = owl_pdf_page_height_mm(d) - etat_reserve_bas();
        if (cursor_y + declared_h > bas_zone_utile) {
            etat_page_break_with_hook(d);
        }
    }

    /* Snapshot Y au debut du bloc pour render les widgets WYSIWYG en local.
     * Le body code canon peut ensuite faire avancer le curseur (iImprime,
     * iSauteLigne) — les widgets WYSIWYG eux restent en local du bloc. */
    double y_start = owl_pdf_get_cursor_y(d);

    /* Dessine d'abord le fond CouleurFond du bloc en absolu (canon).
     * Rectangle plein sur toute la largeur utilisable, hauteur
     * du bloc. Ne dessine rien si CouleurFond absente ou < 0. */
    int couleur_fond = -1;
    {
        const OwlPropertyInit* p = block_find_prop(b, "CouleurFond");
        if (p && p->is_constant && IS_INTEGER(p->const_value))
            couleur_fond = (int)AS_INTEGER(p->const_value);
    }
    if (couleur_fond >= 0 && declared_h > 0) {
        double page_w = owl_pdf_page_width_mm(d);
        /* fill_color_bgr=couleur_fond, border<0=pas de bord, brush=plein. */
        owl_pdf_rect(d, 0, y_start, page_w, y_start + declared_h,
                     0, -1, couleur_fond, 0, 0, 0);
    }

    double saved_origin = g_current_block_y_origin_mm;
    int    saved_flag   = g_in_block_render;
    g_current_block_y_origin_mm = y_start;
    g_in_block_render = 1;

    if (b->body) call_etat_block_fn(b->body);

    /*  — degel des expressions PROPRIETES : a chaque rendu du bloc, une
     * prop de sous-champ declaree comme expression (`Libelle = sVal`) se
     * re-evalue avec la valeur COURANTE des variables, au lieu d'etre gelee a
     * la 1re resolution (owl_etat_resolve_control_props, 1x par iImprimeEtat).
     *
     * Le render lit le casier headless store-first : ce casier
     * contient AUSSI la valeur seedee de l'expression (, necessaire aux
     * lectures `LIB..Libelle` par code). Il faut donc re-seeder le casier apres
     * chaque re-evaluation — SANS ecraser un override imperatif `..prop =` pose
     * par l'utilisateur ( : l'imperatif PRIME toujours).
     *
     * Override distingue par le FAIT d'ecriture, jamais par la valeur : une prop
     * ecrite imperativement est marquee override dans l'instance (,
     * mark_override cote vm.c). is_override(prop) => on ne touche pas (sticky,
     * meme si la valeur coincide avec l'expression). Sinon on re-seede la valeur
     * fraiche via le setter NON marquant. Litteraux purs (eval == NULL) :
     * ignores, rendu statique inchange. */
    for (int ci = 0; ci < b->control_count; ci++) {
        const OwlControlDecl* c = b->controls[ci];
        if (!c) continue;
        ObjUiControlInstance* uici = etat_inst_for_ctrl(c);
        for (int pi = 0; pi < c->property_count; pi++) {
            OwlPropertyInit* p = &c->properties[pi];
            if (!p->eval) continue;  /* literal pur : jamais gele, jamais re-seede */
            owl_etat_prop_reeval(p);  /* const_value <- valeur courante */
            if (uici && !obj_ui_control_instance_is_override(uici, p->name)) {
                obj_ui_control_instance_headless_set(uici, p->name, p->const_value);
            }
        }
    }
    render_etat_block_controls(d, b);

    /*  — impression effective d'un Corps : capture la valeur de ses
     * sous-champs (deja posee par le body ci-dessus) pour les champs calcules.
     * Meme gate que l'evaluation de rupture : jamais pendant le replay
     * pied/entete ni l'emission des bandes de rupture elles-memes. */
    if (b->kind == OWL_ETAT_BLOCK_CORPS && !g_in_page_hook && !g_in_rupture_emit) {
        etat_calc_accumulate_corps(b);
    }

    g_current_block_y_origin_mm = saved_origin;
    g_in_block_render = saved_flag;

    /* Avance le curseur de la hauteur du bloc (canon : chaque bloc
     * occupe une bande verticale de Hauteur mm sur la page, et le bloc
     * suivant commence en-dessous). Sans ca, tous les blocs s'imprimeraient
     * a la meme position absolue Y et se chevaucheraient.
     *
     * Note : le body canon peut deja avoir avance le curseur (iImprime,
     * iSauteLigne...). On respecte la position max entre :
     *   - y_start + Hauteur (espace reserve par le bloc)
     *   - cursor_y courant   (position posee par le body)
     * Ainsi un Corps avec body iImprime() qui depasse Hauteur ne se fait
     * pas tronquer artificiellement. */
    double y_end_block = y_start + declared_h;
    double y_now = owl_pdf_get_cursor_y(d);
    double y_after = y_now > y_end_block ? y_now : y_end_block;
    owl_pdf_set_cursor_y(d, y_after);

    /* Respect SautDePageApresBloc : trigger un saut apres impression
     * (avec hook multi-page si dans un Etat). */
    if (block_prop_bool(b, "SautDePageApresBloc", false)) {
        etat_page_break_with_hook(d);
    }
}

/* Hook multi-page : si on est dans un Etat actif, un saut de page replay
 * automatiquement BasDePage (page courante) -> page_break -> HautDePage
 * (nouvelle page). Sinon saut simple. */
static void etat_page_break_with_hook(OwlPdfDoc* d) {
    if (!d) return;
    if (!g_current_etat || g_in_page_hook) {
        owl_pdf_new_page(d);
        return;
    }
    g_in_page_hook = true;
    const OwlEtatBlockDecl* bp = owl_etat_decl_find_canon_block(g_current_etat, OWL_ETAT_BLOCK_BASPAGE);
    if (bp) run_etat_block(d, bp);
    owl_pdf_new_page(d);
    const OwlEtatBlockDecl* hp = owl_etat_decl_find_canon_block(g_current_etat, OWL_ETAT_BLOCK_HAUTPAGE);
    if (hp) run_etat_block(d, hp);
    g_in_page_hook = false;
}

/* Convertit une constante de format de page en dimensions mm (largeur, hauteur)
 * en orientation portrait. Pour paysage, le caller echange w<->h. */
static void etat_format_dimensions(int format_const, double* w_mm, double* h_mm) {
    switch (format_const) {
        case OWL_ETAT_FORMAT_A3:     *w_mm = 297;  *h_mm = 420;   break;
        case OWL_ETAT_FORMAT_A5:     *w_mm = 148;  *h_mm = 210;   break;
        case OWL_ETAT_FORMAT_LETTER: *w_mm = 215.9; *h_mm = 279.4; break;
        case OWL_ETAT_FORMAT_LEGAL:  *w_mm = 215.9; *h_mm = 355.6; break;
        case OWL_ETAT_FORMAT_A4:
        default:                     *w_mm = 210;  *h_mm = 297;   break;
    }
}

/* Applique les PROPRIETES Format/Orientation/MargeXxx du decl Etat sur le
 * document PDF courant. */
/* Lookup d'une prop de conteneur Etat par nom, bilingue FR/EN via le catalogue
 * (meme chokepoint que ctrl_find_prop/block_find_prop, cf. ).
 * owl_etat_catalog_find matche nameFR ET nameEN -> "TopMargin" et "MargeHaut"
 * resolvent la meme def. */
static const OwlPropertyInit* etat_find_prop(const OwlEtatDecl* etat, const char* name) {
    if (!etat || !name) return NULL;
    const OwlControlPropDef* target = owl_etat_catalog_find(name);
    for (int i = 0; i < etat->property_count; i++) {
        const char* stored = etat->properties[i].name;
        if (strcasecmp(stored, name) == 0) return &etat->properties[i];
        if (target && owl_etat_catalog_find(stored) == target)
            return &etat->properties[i];
    }
    return NULL;
}

static void apply_etat_properties(OwlPdfDoc* d, const OwlEtatDecl* etat) {
    if (!d || !etat) return;
    int format = OWL_ETAT_FORMAT_A4;
    int orient = OWL_ETAT_ORIENT_PORTRAIT;
    const OwlPropertyInit* p;
    if ((p = etat_find_prop(etat, "Format")) && p->is_constant && IS_INTEGER(p->const_value))
        format = (int)AS_INTEGER(p->const_value);
    if ((p = etat_find_prop(etat, "Orientation")) && p->is_constant && IS_INTEGER(p->const_value))
        orient = (int)AS_INTEGER(p->const_value);
    double mh = 0, mb = 0, mg = 0, md = 0;
    bool hasMarges = false;
    if ((p = etat_find_prop(etat, "MargeHaut"))   && p->is_constant) { mh = arg_num(p->const_value, 0); hasMarges = true; }
    if ((p = etat_find_prop(etat, "MargeBas"))    && p->is_constant) { mb = arg_num(p->const_value, 0); hasMarges = true; }
    if ((p = etat_find_prop(etat, "MargeGauche")) && p->is_constant) { mg = arg_num(p->const_value, 0); hasMarges = true; }
    if ((p = etat_find_prop(etat, "MargeDroite")) && p->is_constant) { md = arg_num(p->const_value, 0); hasMarges = true; }
    double w = 210, h = 297;
    etat_format_dimensions(format, &w, &h);
    if (orient == OWL_ETAT_ORIENT_PAYSAGE) {
        double tmp = w; w = h; h = tmp;
    }
    owl_pdf_set_page_size_mm(d, w, h);
    if (hasMarges) owl_pdf_set_margins(d, mh, mb, mg, md);
}

/*  — chemin du fond image dont le chargement a echoue au dernier
 * iImprimeEtat (sinon NULL). L'erreur est levee en FIN d'iImprimeEtat, pas dans
 * composite_etat_background : le rendu du corps qui suit dispatche des natives,
 * chacune RAZ le flag soft-error (owl_clear_error), ce qui effacerait
 * ErreurDetectee avant le retour. On differe donc l'emission apres tout rendu.
 * Le pointeur vise la const_value (ObjString) de la prop ImageFond, racinee par
 * le decl (vm.etats) le temps de l'impression. */
static const char* g_etat_fond_err_path = NULL;

/*  — compose le fond image pre-imprime de l'Etat, plein-page et SOUS
 * le corps (empile en premier, avant tout rendu de bloc). Lit ImageFond
 * (chemin) et ImageFondImprimee (booleen). Memorise le rect composite pour le
 * hook iEtatFondRect. A appeler APRES owl_etat_prepare_props (les props a
 * evaluateur, type `fRepTemp() + "..."`, sont alors resolues en const_value)
 * et APRES apply_etat_properties (la taille de page est fixee).
 *
 * - ImageFondImprimee != Vrai        -> aucun fond (cas papier pre-imprime).
 * - ImageFond vide / non chaine       -> aucun fond.
 * - fichier introuvable / pas image   -> pose g_etat_fond_err_path (erreur
 *                                        differee en fin d'iImprimeEtat), pas de
 *                                        fond, jamais de crash.
 * - sinon                             -> fond plein-page [0,0,page_w,page_h]. */
static void composite_etat_background(OwlPdfDoc* d, const OwlEtatDecl* etat) {
    g_etat_fond_present = false;
    g_etat_fond_rect[0] = g_etat_fond_rect[1] = 0;
    g_etat_fond_rect[2] = g_etat_fond_rect[3] = 0;
    g_etat_fond_err_path = NULL;
    if (!d || !etat) return;

    const OwlPropertyInit* pPrn = etat_find_prop(etat, "ImageFondImprimee");
    bool printed = pPrn && pPrn->is_constant && IS_BOOL(pPrn->const_value)
                   && AS_BOOL(pPrn->const_value);
    if (!printed) return;

    const OwlPropertyInit* pImg = etat_find_prop(etat, "ImageFond");
    if (!pImg || !pImg->is_constant || !IS_STRING(pImg->const_value)) return;
    const char* path = AS_CSTRING(pImg->const_value);
    if (!path || path[0] == '\0') return;  /* ImageFond vide -> pas de fond */

    /* Dimensions PHYSIQUES (marges non deduites) : le fond couvre toute la
     * feuille, les marges ne cadrent que les champs. */
    double w = owl_pdf_paper_width_mm(d);
    double h = owl_pdf_paper_height_mm(d);
    if (!owl_pdf_image_fullpage(d, path, w, h)) {
        g_etat_fond_err_path = path;  /* erreur levee en fin d'iImprimeEtat */
        return;
    }
    g_etat_fond_rect[0] = 0; g_etat_fond_rect[1] = 0;
    g_etat_fond_rect[2] = w; g_etat_fond_rect[3] = h;
    g_etat_fond_present = true;
}

/* ============================================================
 *  — heritage d'etats par modele (aplatissement)
 * ============================================================ */

/* Nom de propriete present (sans distinction casse) dans la liste d'un bloc. */
static bool block_has_prop_named(const OwlEtatBlockDecl* b, const char* name) {
    for (int i = 0; i < b->property_count; i++) {
        if (strcasecmp(b->properties[i].name, name) == 0) return true;
    }
    return false;
}

/* Nom de propriete present (sans distinction casse) dans un controle. */
static bool ctrl_has_prop_named(const OwlControlDecl* c, const char* name) {
    for (int i = 0; i < c->property_count; i++) {
        if (strcasecmp(c->properties[i].name, name) == 0) return true;
    }
    return false;
}

/* Controle d'un bloc par nom (casse/accents ignores via strip). NULL si absent. */
static OwlControlDecl* block_find_ctrl_by_name(const OwlEtatBlockDecl* b,
                                               const char* name) {
    if (!b || !name) return NULL;
    char sa[256];
    int na = scanner_strip_accents(name, (int)strlen(name), sa, sizeof(sa));
    for (int i = 0; i < b->control_count; i++) {
        OwlControlDecl* c = b->controls[i];
        if (!c || !c->name) continue;
        char sb[256];
        int nb = scanner_strip_accents(c->name, (int)strlen(c->name), sb, sizeof(sb));
        if (na == nb && strncasecmp(sa, sb, (size_t)na) == 0) return c;
    }
    return NULL;
}

/* Override partiel : le controle enfant 'cc' surcharge le controle modele 'mc'.
 * Les props du modele absentes chez l'enfant cascadent (ajoutees) ; l'enfant
 * garde la main sur les props qu'il pose. Le code du champ modele devient le
 * corps-ancetre appele par Ancetre() depuis le code de l'enfant. */
static void flatten_override_control(OwlControlDecl* cc, const OwlControlDecl* mc) {
    for (int i = 0; i < mc->property_count; i++) {
        const OwlPropertyInit* mp = &mc->properties[i];
        if (ctrl_has_prop_named(cc, mp->name)) continue;   /* enfant gagne */
        owl_control_decl_add_property(cc, mp->name, mp->const_value, mp->eval,
                                      mp->is_constant, mp->line);
    }
    cc->ancestor_top_level = mc->top_level;
}

/* Fusionne un bloc canon du modele (mblk) dans le bloc homonyme de l'etat
 * (cblk) : props de bloc en cascade (enfant gagne), controles reordonnes
 * modele-d'abord. Un controle de meme nom = override partiel (child-owned,
 * conserve) ; sinon le controle modele est insere emprunte. Les controles
 * propres a l'etat non surcharges suivent, dans leur ordre d'ecriture. */
static void flatten_merge_canon_block(OwlEtatBlockDecl* cblk,
                                      const OwlEtatBlockDecl* mblk) {
    /* 1. Props de bloc (Hauteur...) : le modele comble les trous. */
    for (int i = 0; i < mblk->property_count; i++) {
        const OwlPropertyInit* mp = &mblk->properties[i];
        if (block_has_prop_named(cblk, mp->name)) continue;
        owl_etat_block_decl_add_property(cblk, mp->name, mp->const_value,
                                         mp->eval, mp->is_constant, mp->line);
    }
    /* 2. Controles : nouvel ordre [modele (ou override) ...][enfant restants]. */
    int childN = cblk->control_count;
    int newCap = mblk->control_count + childN;
    if (newCap < 1) return;
    OwlControlDecl** nc = (OwlControlDecl**)malloc(sizeof(OwlControlDecl*) * (size_t)newCap);
    bool* no = (bool*)malloc(sizeof(bool) * (size_t)newCap);
    bool* childUsed = (bool*)calloc((size_t)(childN > 0 ? childN : 1), sizeof(bool));
    int n = 0;
    for (int mi = 0; mi < mblk->control_count; mi++) {
        OwlControlDecl* mc = mblk->controls[mi];
        if (!mc) continue;
        /* Index enfant du meme nom (override) ? */
        int ccIdx = -1;
        OwlControlDecl* cc = block_find_ctrl_by_name(cblk, mc->name);
        if (cc) {
            for (int ci = 0; ci < childN; ci++) {
                if (cblk->controls[ci] == cc) { ccIdx = ci; break; }
            }
        }
        if (cc && ccIdx >= 0) {
            flatten_override_control(cc, mc);
            nc[n] = cc; no[n] = cblk->controls_owned[ccIdx]; n++;
            childUsed[ccIdx] = true;
        } else {
            nc[n] = mc; no[n] = false; n++;   /* emprunte au modele */
        }
    }
    for (int ci = 0; ci < childN; ci++) {
        if (childUsed[ci]) continue;
        nc[n] = cblk->controls[ci]; no[n] = cblk->controls_owned[ci]; n++;
    }
    free(cblk->controls);
    free(cblk->controls_owned);
    free(childUsed);
    cblk->controls = nc;
    cblk->controls_owned = no;
    cblk->control_count = n;
    cblk->control_capacity = newCap;
}

/* Adopte un bloc entier du modele dans l'etat (bloc canon absent chez l'enfant,
 * ou bloc Iteration jamais fusionne) : cree un bloc neuf, emprunte le body
 * (ObjFunction GC-managee, partagee), copie les props, emprunte les controles. */
static void flatten_append_borrowed_block(OwlEtatDecl* child,
                                          const OwlEtatBlockDecl* mblk) {
    OwlEtatBlockDecl* nb = owl_etat_decl_add_block(child, mblk->kind,
                                                   mblk->name, mblk->line);
    if (!nb) return;
    nb->body = mblk->body;   /* partage le bytecode (pas libere par le bloc) */
    for (int i = 0; i < mblk->property_count; i++) {
        const OwlPropertyInit* mp = &mblk->properties[i];
        owl_etat_block_decl_add_property(nb, mp->name, mp->const_value,
                                         mp->eval, mp->is_constant, mp->line);
    }
    for (int i = 0; i < mblk->control_count; i++) {
        if (mblk->controls[i])
            owl_etat_block_decl_add_borrowed_control(nb, mblk->controls[i]);
    }
}

/*  — `target` est-il atteignable dans l'ascendance de `node` (chaine
 * `Herite de` multi-parents) ? DFS borne en profondeur : le plafond tient lieu
 * de cap anti-boucle.  : la circularite est signalee au COMPILE ; ce
 * test ne sert plus qu'a couper une recursion cyclique au runtime (defensif,
 * sans message). */
static bool etat_ancestry_reaches(const OwlEtatDecl* node,
                                  const OwlEtatDecl* target, int depth) {
    if (node == NULL) return false;
    if (depth >= 64) return true;            /* plafond atteint = cycle */
    if (node == target) return true;
    for (int i = 0; i < node->parent_name_count; i++) {
        const OwlEtatDecl* p = vm_etat_lookup(node->parent_names[i]);
        if (etat_ancestry_reaches(p, target, depth + 1)) return true;
    }
    return false;
}

/* Aplatit un etat heritier : resout les modeles cites par `Herite de A, B`,
 * fusionne leurs blocs/champs/props dans le decl de l'etat (ordre d'inclusion ;
 * modele PRINCIPAL = le premier). Idempotent (child->flattened), lazy (1er
 * iImprimeEtat, quand tous les fichiers voisins sont compiles -> ordre de
 * compilation indifferent). Gardes runtime restantes : modele introuvable /
 * non-modele. Circularite, collision de globale/champ et iteration de meme
 * nom sont desormais des erreurs de COMPILATION. */
static bool owl_etat_flatten(OwlEtatDecl* child) {
    if (!child || child->flattened) return true;
    child->flattened = true;                 /* idempotence meme en cas d'erreur */
    if (child->parent_name_count == 0) return true;

    bool ok = true;

    /* 1. Resout + valide chaque modele parent (ordre d'inclusion). Chaque modele
     * est aplati d'abord (il peut lui-meme heriter : modele-de-modeles). */
    const OwlEtatDecl* resolved[OWL_ETAT_MAX_PARENTS];
    int nResolved = 0;
    for (int pi = 0; pi < child->parent_name_count; pi++) {
        const char* pname = child->parent_names[pi];
        const OwlEtatDecl* parent = vm_etat_lookup(pname);
        if (!parent) {
            owl_emit_native_error(E_SEM_ETAT_HERITAGE_PARENT_INCONNU, "iImprimeEtat",
                                  "name", child->name, "parent", pname, NULL);
            ok = false;
            continue;
        }
        if (!parent->is_template) {
            owl_emit_native_error(E_SEM_ETAT_HERITAGE_PARENT_NON_MODELE, "iImprimeEtat",
                                  "name", child->name, "parent", pname, NULL);
            ok = false;
            continue;
        }
        /*  — la circularite est desormais une erreur de COMPILATION
         * (compiler_validate_etat_inheritance). Ce test ne subsiste qu'en cap
         * anti-boucle SILENCIEUX : si un cycle atteignait malgre tout le
         * runtime, on saute le parent cyclique sans recurser (pas de message,
         * pas de hang). Collisions de globale/champ : idem, migrees au compile. */
        if (etat_ancestry_reaches(parent, child, 0)) {
            continue;
        }
        if (!owl_etat_flatten((OwlEtatDecl*)parent)) ok = false;
        if (nResolved < OWL_ETAT_MAX_PARENTS) resolved[nResolved++] = parent;
    }
    if (!ok) return false;

    /* Memorise les modeles resolus (parents[0] = principal). */
    if (nResolved > 0) {
        child->parents =
            (const OwlEtatDecl**)malloc(sizeof(OwlEtatDecl*) * (size_t)nResolved);
        for (int r = 0; r < nResolved; r++) child->parents[r] = resolved[r];
        child->parent_count = nResolved;
    }

    /* 4. Fusion des blocs/champs : ordre d'inclusion final [modele0][modele1]
     * ...[etat]. flatten_merge_canon_block insere les champs du modele fusionne
     * AVANT ceux deja presents -> on fusionne les modeles en ordre INVERSE pour
     * que le premier modele (principal) finisse en tete. */
    for (int r = nResolved - 1; r >= 0; r--) {
        const OwlEtatDecl* parent = resolved[r];
        for (int pb = 0; pb < parent->block_count; pb++) {
            const OwlEtatBlockDecl* mblk = &parent->blocks[pb];
            if (mblk->kind == OWL_ETAT_BLOCK_ITERATION) {
                /*  — collision d'Iteration = erreur de COMPILATION.
                 * Au runtime on se contente de ne pas dupliquer (defensif). */
                if (owl_etat_decl_find_block_by_name(child, mblk->name) != NULL) {
                    continue;   /* non fusionne, non duplique */
                }
                flatten_append_borrowed_block(child, mblk);
                continue;
            }
            OwlEtatBlockDecl* cblk =
                (OwlEtatBlockDecl*)owl_etat_decl_find_canon_block(child, mblk->kind);
            if (cblk == NULL) flatten_append_borrowed_block(child, mblk);
            else              flatten_merge_canon_block(cblk, mblk);
        }
    }

    /* 5. Proprietes top-level (Format/Orientation/Marges) : le modele PRINCIPAL
     * (resolved[0]) gouverne ; l'enfant garde la main sur ce qu'il pose, le
     * principal comble les trous. Sans cette propagation, un etat sans PROPRIETES
     * propres n'heritait ni l'orientation ni le format du modele (MediaBox). */
    if (nResolved > 0) {
        const OwlEtatDecl* principal = resolved[0];
        for (int i = 0; i < principal->property_count; i++) {
            const OwlPropertyInit* mp = &principal->properties[i];
            bool seen = false;
            for (int j = 0; j < child->property_count; j++) {
                if (strcasecmp(child->properties[j].name, mp->name) == 0) { seen = true; break; }
            }
            if (!seen) {
                owl_etat_decl_add_property(child, mp->name, mp->const_value, mp->eval,
                                           mp->is_constant, mp->line);
            }
        }
    }

    /* 6. user_procs des modeles : references dans le decl enfant pour les lookups
     * (Lecture/Filtre). Ouverture/Fermeture restent traitees a part (ordre
     * cumulatif) dans iImprimeEtat. */
    for (int r = 0; r < nResolved; r++) {
        const OwlEtatDecl* parent = resolved[r];
        for (int i = 0; i < parent->user_proc_count; i++) {
            bool dup = false;
            for (int j = 0; j < child->user_proc_count; j++) {
                if (strcasecmp(child->user_procs[j].name, parent->user_procs[i].name) == 0) {
                    dup = true; break;
                }
            }
            if (!dup) {
                owl_etat_decl_add_user_proc(child, parent->user_procs[i].name,
                                            parent->user_procs[i].impl,
                                            parent->user_procs[i].line);
            }
        }
    }
    return ok;
}

/* __etat_ancetre_champ() — native cachee emise par le compilo pour `Ancetre()`
 * nu dans le code d'un champ d'etat surcharge. Appelle le corps du champ
 * homonyme du modele (pose sur ancestor_top_level au flatten). Silencieux si
 * hors contexte ou sans ancetre (le champ n'override rien). */
static Value fn_etat_ancetre_champ(int argCount, Value* args) {
    (void)argCount; (void)args;
    const OwlControlDecl* c = g_etat_current_control;
    if (c && c->ancestor_top_level) {
        call_etat_block_fn(c->ancestor_top_level);
    }
    return NIL_VAL;
}

/*  — code d'ouverture (top-level) cumulatif des modeles parents, en
 * ordre topologique : les ASCENDANTS d'abord (principal -> secondaires, et pour
 * un modele-de-modeles le grand-parent avant le parent), puis `node`. Une seule
 * fois par process (top_level_done) : initialise notamment les globales
 * top-level du modele (slot partage `<MODELE>$<var>`) avant que l'etat ne les
 * lise. Appele AVANT le top-level de l'etat lui-meme. */
static void run_etat_parent_top_levels(const OwlEtatDecl* node) {
    if (!node) return;
    for (int pi = 0; pi < node->parent_count; pi++) {
        run_etat_parent_top_levels(node->parents[pi]);
    }
    if (node->top_level && !node->top_level_done) {
        ((OwlEtatDecl*)node)->top_level_done = true;
        call_etat_block_fn(node->top_level);
    }
}

/*  — Fermeture cumulative des modeles parents en ordre INVERSE de
 * l'ouverture : `node` d'abord, puis ses ascendants (descendants avant
 * ascendants). Appele APRES la Fermeture de l'etat, pour chaque parent en ordre
 * d'inclusion inverse. */
static void run_etat_parent_closings(const OwlEtatDecl* node, Value sender) {
    if (!node) return;
    const OwlEventBlock* ev = owl_etat_decl_find_event(node, "Fermeture");
    if (!ev) ev = owl_etat_decl_find_event(node, "Closing");
    if (ev && ev->impl) {
        vm_event_sender_push(sender);
        call_etat_block_fn(ev->impl);
        vm_event_sender_pop();
    }
    for (int pi = node->parent_count - 1; pi >= 0; pi--) {
        run_etat_parent_closings(node->parents[pi], sender);
    }
}

/* iImprimeEtat(<Etat> [, <param1>, <param2>, ...]) — canon.
 *
 * Execute un Etat declare via 'ETAT_X est un Etat(<params>) ... FIN'.
 * Necessite qu'iDestination ait ete appele avant (le doc PDF doit exister).
 * L'utilisateur appelle iFinImprime() apres pour finaliser le PDF.
 *
 * Ordre d'execution :
 *   1. Inject params dans globales
 *   2. Apply PROPRIETES (Format/Orientation/Marges)
 *   3. Ouverture (top-level code de l'Etat)
 *   4. EnTeteDocument
 *   5. HautDePage
 *   6. PROCEDURE Lecture (slot pour code de chargement de donnees, 1 fois)
 *   7. PROCEDURE Filtre  (slot pour pre-filtrage, 1 fois)
 *   8. Corps
 *   9. BasDePage
 *  10. FinDeDocument
 *  11. PROCEDURE Fermeture
 *
 * Note OWL : pas de databinding magique automatique. Lecture/Filtre sont
 * juste des slots dans la sequence. Si le dev veut repeter le Corps, il
 * appelle iImprimeBloc("nomCorps") manuellement depuis Lecture. */
static Value fn_i_imprime_etat(int argCount, Value* args) {
    /*  : iImprimeEtat est autonome. Il ouvre un doc à la destination
     * configurée (défaut imprimante) si aucun n'est ouvert, et le finalise
     * lui-même en fin de rendu (pas besoin de iFinImprime). */
    OwlPdfDoc* d = ensure_etat_doc();
    if (!d) {
        fprintf(stderr, "[iImprimeEtat] aucune destination d'impression disponible.\n");
        return BOOL_VAL(false);
    }
    if (argCount < 1) {
        owl_emit_native_error(E_NATIVE_ARG_MISSING, "iImprimeEtat",
                              "native", "iImprimeEtat",
                              "arg", "1",
                              NULL);
        return BOOL_VAL(false);
    }
    if (!IS_STRING(args[0])) {
        owl_emit_native_error(E_NATIVE_ARG_TYPE_MISMATCH, "iImprimeEtat",
                              "native", "iImprimeEtat",
                              "arg", "1",
                              "expected", "chaine",
                              "actual", "autre",
                              NULL);
        return BOOL_VAL(false);
    }
    const char* etatName = AS_CSTRING(args[0]);
    const OwlEtatDecl* etat = vm_etat_lookup(etatName);
    if (!etat) {
        owl_emit_native_error(E_NATIVE_PDF_ETAT_NOT_FOUND, "iImprimeEtat",
                              "native", "iImprimeEtat",
                              "name", etatName,
                              NULL);
        return BOOL_VAL(false);
    }

    /*  — qu'un ModeleEtat ne s'imprime pas nu est verifie au COMPILE
     * (garde #2, compiler_validate_etat_inheritance). Plus de garde runtime ici. */

    /*  — aplatit l'heritage de modele (1x, lazy) : fusionne le modele
     * parent dans le decl avant toute materialisation / rendu. Une garde en
     * echec (modele introuvable / non-modele) avorte l'impression (soft-error
     * deja posee). Circularite + collisions sont desormais attrapees au compile
     *. */
    if (!owl_etat_flatten((OwlEtatDecl*)etat)) {
        return BOOL_VAL(false);
    }

    /* Inject les valeurs des params utilisateur dans les globales declarees
     * lors du parse. Itere sur TOUS les params declares : arg fourni -> valeur
     * fournie ; sinon si le param a une valeur par defaut -> le
     * defaut ; sinon -> NIL_VAL (reset explicite pour ne pas heriter d'une
     * valeur laissee par une impression precedente). */
    int provided = argCount - 1;
    for (int i = 0; i < etat->param_count; i++) {
        Value v;
        if (i < provided)                    v = args[i + 1];
        else if (etat->params[i].has_default) v = etat->params[i].default_value;
        else                                 v = NIL_VAL;
        /*  : delegue au canon obj_globals_set. */
        obj_globals_set(etat->params[i].name, v);
    }

    /*  - Resout les eval dynamiques + fusionne les cascades
     * homonymes (Cadre..Epaisseur + Cadre..Couleur sur 2 lignes) sur les
     * 3 niveaux de l'Etat AVANT tout acces aux props. Symetrique du fix
     * Fenetre  dans build_window(). Sans ca, ctrl_find_prop
     * (lookup first-match) ne voyait que la 1ere cascade et le rendu PDF
     * perdait les autres sous-champs. Cast const-off : l'IR Etat est
     * stocke const dans vm.etats mais owl_etat_prepare_props mute les
     * const_value des props in-place (memes regles que build_window). */
    owl_etat_prepare_props((OwlEtatDecl*)etat);

    /* Applique format/orientation/marges sur le doc PDF. */
    apply_etat_properties(d, etat);

    /*  : état suivant d'un enchaînement -> page neuve APRÈS avoir posé
     * la mise en page (le newPage fige la taille de la page qu'il ouvre). */
    if (g_ench_break_before) {
        owl_pdf_new_page(d);
        g_ench_break_before = 0;
    }

    /*  — fond image pre-imprime : empile l'image plein-page SOUS le
     * corps, avant tout rendu de bloc. No-op si ImageFondImprimee != Vrai ou
     * ImageFond vide ; erreur propre si le fichier est introuvable/non-image. */
    composite_etat_background(d, etat);

    /* Pose l'Etat courant pour iImprimeBloc(). Restoré a la fin (idiome
     * scope-guard manuel — la VM est mono-thread donc OK). */
    const OwlEtatDecl* prev_current = g_current_etat;
    g_current_etat = etat;

    /*  — table des ruptures de CE cycle d'impression. Sauvee/restauree
     * par prudence (pas de nesting d'etats dans ces flux). Liberee au teardown. */
    OwlRuptureRT* prev_ruptures = g_ruptures;
    int           prev_rupture_count = g_rupture_count;
    etat_ruptures_build(etat);

    /*  — accumulateurs des champs calcules de CE cycle. Sauvegarde de
     * l'eventuel contexte englobant (par prudence, pas de nesting d'etats). */
    OwlCalcAccum* prev_calc_accums = g_calc_accums;
    int           prev_calc_count = g_calc_count;
    int           prev_calc_cap = g_calc_cap;
    long          prev_calc_corps_total = g_calc_corps_total;
    long*         prev_calc_corps_rupt = g_calc_corps_rupt;
    int           prev_calc_cur_rupture = g_calc_cur_rupture_idx;
    etat_calc_build();

    /*  lot D — materialisation de l'Etat vivant. Cree une
     * ObjEtatInstance + une ObjUiControlInstance par sous-champ de chaque
     * bloc, seede les props declaratives dans le headless_store de chaque
     * sous-champ (modele exact  cote champ de fenetre). Push sur
     * vm.etat_stack : resolve_ui_ref consultera ce stack en repli quand
     * un proxy ObjUiControlRef d'un sous-champ d'Etat est dispatche.
     *
     * Ordre obligatoire : push AVANT Ouverture + top-levels. Pop AVANT
     * return (succes ou erreur). owl_etat_prepare_props ci-dessus a deja
     * resolu les eval dynamiques + fusionne les cascades homonymes : on
     * peut seeder direct depuis decl->properties[]. */
    ObjEtatInstance* etat_inst = obj_new_etat_instance((void*)etat);
    vm_push(OBJ_VAL(etat_inst));  /* GC root pendant la construction */
    for (int bi = 0; bi < etat->block_count; bi++) {
        const OwlEtatBlockDecl* blk = &etat->blocks[bi];
        for (int ci = 0; ci < blk->control_count; ci++) {
            OwlControlDecl* c = blk->controls[ci];
            if (!c) continue;
            ObjUiControlInstance* uici = obj_new_ui_control_instance(c, NULL);
            obj_etat_instance_add_control(etat_inst, uici);
            /* Seed des props declaratives dans le store. Les cascades
             * homonymes sont regroupees au compile-time ; le
             * filtre "premiere occurrence" reste defensif pour les
             * doublons litteraux (Titre = "A" ; Titre = "B"). */
            for (int pi = 0; pi < c->property_count; pi++) {
                OwlPropertyInit* p = &c->properties[pi];
                if (!p->is_constant) continue;
                bool seen = false;
                for (int k = 0; k < pi; k++) {
                    if (strcasecmp(c->properties[k].name, p->name) == 0) {
                        seen = true; break;
                    }
                }
                if (seen) continue;
                vm_push(p->const_value);  /* GC root pendant le set */
                obj_ui_control_instance_headless_set(uici, p->name,
                                                      p->const_value);
                vm_pop();
            }
        }
    }
    vm_etat_stack_push(etat_inst);

    /*  — sender de l'Etat pour MoiMême dans le top-level Etat,
     * Lecture/Filtre/Fermeture, et toute proc Etat sans contexte champ.
     * Symetrique a `winSender` dans open_window_instance. La Value pushee
     * est l'ObjEtatInstance lui-meme : OP_MOIMEME push cette Value telle
     * quelle, le programme peut donc constater MoiMême != Nul (le test
     * d'ErreurDetectee passe). Les acces MoiMême..Prop sur un Etat seront
     * traites par le code generique de struct_get (V2.x : surface props
     * Etat exposees). Pour les top-levels sous-champs, run_etat_controls_
     * top_level remplace ce sender par le sous-champ courant. */
    Value etatSender = OBJ_VAL(etat_inst);

    /*  — liaison des PROCEDURE de l'Etat (user_procs) AVANT toute
     * execution. Modele plat : toute PROCEDURE declaree dans l'Etat (top-level
     * OU dans un bloc/widget) est une globale de l'Etat, appelable depuis
     * n'importe ou DANS l'Etat. La resolution compile-time d'un appel bare
     * `Calcule(...)` dans une section/widget/proc passe par l'alias DSL
     * `<etat>_Calcule` (scope a l'Etat) ; il faut donc lier cette globale
     * qualifiee a la vraie fn ici, avant le top-level et les sections.
     * Parite stricte avec build_window (stdlib_ui.c). La fermeture externe
     * tient : l'alias est scope a l'Etat, le nom qualifie n'est jamais
     * reformable depuis un script/fenetre. */
    for (int i = 0; i < etat->user_proc_count; i++) {
        char qname[256];
        snprintf(qname, sizeof(qname), "%s_%s", etat->name,
                 etat->user_procs[i].name);
        obj_globals_set(qname, OBJ_VAL(etat->user_procs[i].impl));
    }

    /* 1. Ouverture (top-level code de l'Etat = init implicite, ).
     *  — l'Etat est endormi jusqu'a la 1re impression : son top-level
     * (stocke sur le decl par etat_declaration au lieu d'un auto-call eager au
     * boot) tourne ICI, mais UNE seule fois pour toute la vie du process. Le
     * flag top_level_done garantit l'init UNIQUE meme sur impressions multiples
     * (contrat dev : un Etat reimprime ne se reinitialise pas — pas de re-fire
     * par iImprimeEtat). Cast const-off comme owl_etat_prepare_props plus haut :
     * l'IR Etat est stocke const dans vm.etats mais le cycle de vie le mute.
     *
     * NB : aucun event "Ouverture" n'est enregistre cote etat_declaration (le
     * code top-level vit dans decl->top_level, pas dans events[]). Le lookup ci
     * dessous reste defensif pour une eventuelle source future. */
    vm_event_sender_push(etatSender);
    /*  /  — events auto-cumulatifs : le code d'ouverture
     * (top-level) des modeles parents s'execute AVANT celui de l'etat, en ordre
     * d'inclusion (principal d'abord) et transitivement (grand-parent avant
     * parent). Une seule fois pour la vie du process (top_level_done). */
    for (int pi = 0; pi < etat->parent_count; pi++) {
        run_etat_parent_top_levels(etat->parents[pi]);
    }
    if (etat->top_level && !etat->top_level_done) {
        ((OwlEtatDecl*)etat)->top_level_done = true;
        call_etat_block_fn(etat->top_level);
    }
    const OwlEventBlock* ev = owl_etat_decl_find_event(etat, "Ouverture");
    if (ev && ev->impl) call_etat_block_fn(ev->impl);
    vm_event_sender_pop();

    /*  — resout les props dynamiques des sous-champs MAINTENANT, apres
     * le top-level Etat (owl_etat_prepare_props plus haut n'a resolu que l'Etat
     * + les blocs). Une prop `Image = imgLogo` referencant une globale top-level
     * Etat (ETAT_X$imgLogo) n'est resoluble qu'a ce point ; la resolution eager
     * avant le top-level echouait sur "Variable inconnue" (parite ). */
    owl_etat_resolve_control_props((OwlEtatDecl*)etat);

    /*  — re-seede dans le casier des instances les props CONTROLE a
     * evaluateur (chaine multilingue `{langueXxx: "..."}`, couleur inline,
     * expression dynamique) qui viennent seulement d'etre resolues.
     * La materialisation ci-dessus tourne AVANT le top-level (le casier doit
     * exister pour resolve_ui_ref), or  a differe la resolution des
     * props de sous-champs a APRES le top-level : la boucle de seed ne voyait
     * donc que les litteraux purs (is_constant des le compile), laissant le
     * slot multilingue vide et une lecture `LIB..Libellé` sur le default
     * (chaine vide). Une fois const_value resolu, on l'injecte dans le store
     * (parite stricte avec le seed post-resolution du chemin Fenetre). */
    for (int i = 0; i < etat_inst->control_count; i++) {
        ObjUiControlInstance* uici = etat_inst->controls[i];
        if (!uici || !uici->decl) continue;
        OwlControlDecl* c = uici->decl;
        for (int pi = 0; pi < c->property_count; pi++) {
            OwlPropertyInit* p = &c->properties[pi];
            if (!p->eval) continue;        /* litteraux purs deja seedes */
            if (!p->is_constant) continue; /* non resolu (erreur eval) : skip */
            bool seen = false;
            for (int k = 0; k < pi; k++) {
                if (strcasecmp(c->properties[k].name, p->name) == 0) {
                    seen = true; break;
                }
            }
            if (seen) continue;  /* premiere occurrence gagne (parite seed) */
            vm_push(p->const_value);  /* GC root pendant le set */
            obj_ui_control_instance_headless_set(uici, p->name,
                                                 p->const_value);
            vm_pop();
        }
    }

    /* 1.b Top-level de chaque sous-champ : 1x a l'ouverture, apres
     * l'Ouverture de l'Etat, avant le 1er rendu de bloc, ordre d'ecriture. */
    run_etat_controls_top_level(etat, etat_inst);

    /* 2. EnTeteDocument + HautDePage (1ere page). */
    const OwlEtatBlockDecl* b;
    b = owl_etat_decl_find_canon_block(etat, OWL_ETAT_BLOCK_ENTETEDOC);
    if (b) run_etat_block(d, b);
    b = owl_etat_decl_find_canon_block(etat, OWL_ETAT_BLOCK_HAUTPAGE);
    if (b) run_etat_block(d, b);

    /* 3. PROCEDURE Lecture (slot canon, 1x). Si le dev veut repeter
     *    le Corps, il appelle iImprimeBloc("nomCorps") depuis Lecture.
     *     — push etatSender pour que MoiMême resolve a l'Etat. */
    ev = owl_etat_decl_find_event(etat, "Lecture");
    if (!ev) ev = owl_etat_decl_find_event(etat, "Read");
    if (ev && ev->impl) {
        vm_event_sender_push(etatSender);
        call_etat_block_fn(ev->impl);
        vm_event_sender_pop();
    }

    /* 4. PROCEDURE Filtre (slot, 1x). Pas d'effet builtin sur le Corps —
     *    si le dev veut filtrer, il fait son SI dans Lecture/Filtre et
     *    appelle iImprimeBloc conditionnellement.
     *     — push etatSender (idem Lecture). */
    ev = owl_etat_decl_find_event(etat, "Filtre");
    if (!ev) ev = owl_etat_decl_find_event(etat, "Filter");
    if (ev && ev->impl) {
        vm_event_sender_push(etatSender);
        call_etat_block_fn(ev->impl);
        vm_event_sender_pop();
    }

    /* 5. Corps (auto, 1x). Saute si Lecture/Filtre l'a deja imprime
     *    manuellement via iImprimeBloc — V2 MVP : pas de tracking, le
     *    Corps auto s'imprime quand meme. Le dev qui veut full control
     *    peut declarer un bloc Iteration nomme et l'appeler explicitement
     *    depuis Lecture, sans declarer de bloc Corps. */
    b = owl_etat_decl_find_canon_block(etat, OWL_ETAT_BLOCK_CORPS);
    if (b) run_etat_block(d, b);

    /*  — fin du flux Corps : vide les groupes de rupture encore
     * ouverts (bandes Fin), de l'interne vers l'externe, avant FinDeDocument. */
    etat_ruptures_flush(d);

    /* 6. FinDeDocument (canon : a la fin du flux Corps, position courante). */
    b = owl_etat_decl_find_canon_block(etat, OWL_ETAT_BLOCK_FINDOC);
    if (b) run_etat_block(d, b);

    /* 7. BasDePage : colle au bas de la page (canon :
     *    "Par défaut, le bloc Pied de page est imprimé au bas de chaque
     *    page"). On positionne le curseur juste avant la marge basse,
     *    moins la hauteur du bloc, pour qu'il s'imprime contre le pied.
     *    Si le curseur est deja au-dela (cas pathologique : Corps tres
     *    long), on ne remonte pas — le BasDePage s'imprime juste apres. */
    b = owl_etat_decl_find_canon_block(etat, OWL_ETAT_BLOCK_BASPAGE);
    if (b) {
        double bloc_h = block_prop_num(b, "Hauteur", 25);
        double page_h = owl_pdf_page_height_mm(d);
        double y_target = page_h - bloc_h;
        double y_now = owl_pdf_get_cursor_y(d);
        if (y_target > y_now) owl_pdf_set_cursor_y(d, y_target);
        run_etat_block(d, b);
    }

    /* 7. PROCEDURE Fermeture.  — push etatSender (idem Lecture).
     *  — teardown en ordre INVERSE de l'ouverture : la Fermeture de
     * l'etat s'execute AVANT celle du modele parent (etat puis modele). */
    ev = owl_etat_decl_find_event(etat, "Fermeture");
    if (!ev) ev = owl_etat_decl_find_event(etat, "Closing");
    if (ev && ev->impl) {
        vm_event_sender_push(etatSender);
        call_etat_block_fn(ev->impl);
        vm_event_sender_pop();
    }
    /*  — Fermeture des modeles parents en ordre d'inclusion INVERSE
     * (etat deja ferme ci-dessus ; puis dernier modele -> premier modele, et
     * descendants avant ascendants). */
    for (int pi = etat->parent_count - 1; pi >= 0; pi--) {
        run_etat_parent_closings(etat->parents[pi], etatSender);
    }

    /*  lot D — pop de l'instance d'Etat. APRES Fermeture (le code
     * utilisateur peut encore acceder aux sous-champs par nom). vm_pop
     * supprime le root sur la pile VM ; le GC collecte l'instance et ses
     * sous-champs au prochain cycle, sauf si referencees ailleurs. */
    if (vm_etat_stack_top() == etat_inst) vm_etat_stack_pop();
    vm_pop();

    /*  — libere les accumulateurs de champs calcules de ce cycle,
     * restaure l'eventuel contexte englobant. AVANT la restauration de
     * g_rupture_count (etat_calc_free lit les tailles via g_calc_count, pas
     * g_rupture_count, donc l'ordre est sans risque). */
    etat_calc_free();
    g_calc_accums = prev_calc_accums;
    g_calc_count = prev_calc_count;
    g_calc_cap = prev_calc_cap;
    g_calc_corps_total = prev_calc_corps_total;
    g_calc_corps_rupt = prev_calc_corps_rupt;
    g_calc_cur_rupture_idx = prev_calc_cur_rupture;

    /*  — libere la table des ruptures de ce cycle, restaure l'eventuel
     * contexte englobant. */
    free(g_ruptures);
    g_ruptures = prev_ruptures;
    g_rupture_count = prev_rupture_count;

    g_current_etat = prev_current;
    /*  : auto-finalisation (écrit/spoole, ferme le doc). Sautée pendant
     * un enchaînement : tous les états partagent un seul doc, que
     * iEnchaînementImprime finalise à la fin. */
    if (!g_in_enchainement) finalize_print();
    /*  — erreur de fond image differee (ImageFond introuvable / non
     * reconnu). Levee ICI, apres tout rendu : les natives du corps auraient RAZ
     * le flag soft-error si on l'avait posee dans composite_etat_background. */
    if (g_etat_fond_err_path) {
        owl_emit_native_error(E_NATIVE_IMAGE_LOAD_FAILURE, "iImprimeEtat",
                              "native", "iImprimeEtat",
                              "path", g_etat_fond_err_path,
                              "detail", "fichier introuvable ou format image non reconnu",
                              NULL);
        g_etat_fond_err_path = NULL;
        return BOOL_VAL(false);
    }
    return BOOL_VAL(true);
}

/*  — vide la file d'enchaînement : dé-racine l'array OWL (le GC la
 * collecte) et libère le tableau C de config parallèle. */
static void ench_queue_clear(void) {
    g_ench_queue = NULL;
    obj_globals_set("$enchainement", NIL_VAL);
    free(g_ench_cfg);
    g_ench_cfg = NULL;
    g_ench_cfg_count = 0;
    g_ench_cfg_cap = 0;
}

/*  — égalité stricte de deux snapshots de config physique. */
static int ench_cfg_equal(const OwlEnchJobCfg* a, const OwlEnchJobCfg* b) {
    return a->duplex == b->duplex && a->color == b->color &&
           a->paperSource == b->paperSource;
}

/* iEnchainementAjoute(<Etat> [, <params…>]) — . Mémorise un état et
 * ses paramètres métier dans la file lazy (exécution différée au
 * iEnchainementImprime). L'état n'est PAS exécuté ici : seuls son nom, ses
 * params et un snapshot de la config physique courante sont
 * stockés. */
static Value fn_i_enchainement_ajoute(int argCount, Value* args) {
    if (argCount < 1 || !IS_STRING(args[0])) {
        fprintf(stderr, "[iEnchainementAjoute] nom d'etat (chaine) attendu en 1er argument.\n");
        return BOOL_VAL(false);
    }
    /* File racinée dans vm.globals pour survivre au GC (le mark-and-sweep ne
     * déplace pas l'objet, g_ench_queue reste donc valide). */
    if (!g_ench_queue) {
        g_ench_queue = obj_new_array();
        obj_globals_set("$enchainement", OBJ_VAL(g_ench_queue));
    }
    /* Entrée = [nomEtat, param1, …]. Array fraîche rootée AVANT les push
     * (obj_array_push peut grow -> GC ; cf. gc-root-obj-fresh). */
    ObjArray* entry = obj_new_array();
    vm_push(OBJ_VAL(entry));
    for (int i = 0; i < argCount; i++) {
        obj_array_push(entry, args[i]);
    }
    obj_array_push(g_ench_queue, OBJ_VAL(entry));
    vm_pop();   /* entry désormais rootée par g_ench_queue */

    /*  — snapshot de la config physique courante pour CET état (tableau
     * C parallèle, en lockstep avec la file). */
    if (g_ench_cfg_count >= g_ench_cfg_cap) {
        int ncap = g_ench_cfg_cap ? g_ench_cfg_cap * 2 : 8;
        OwlEnchJobCfg* grown = (OwlEnchJobCfg*)realloc(g_ench_cfg, (size_t)ncap * sizeof(OwlEnchJobCfg));
        if (!grown) return BOOL_VAL(false);
        g_ench_cfg = grown;
        g_ench_cfg_cap = ncap;
    }
    g_ench_cfg[g_ench_cfg_count].duplex      = owl_printer_get_duplex();
    g_ench_cfg[g_ench_cfg_count].color       = owl_printer_get_color();
    g_ench_cfg[g_ench_cfg_count].paperSource = owl_printer_get_paper_source();
    g_ench_cfg_count++;
    return BOOL_VAL(true);
}

/* iEnchainementImprime() —  + .
 *
 * Destination non physique (PDF, image mémoire) : toute la file rend dans UN
 * seul document (la config physique duplex/couleur/bac est sans objet), finalisé
 * une fois.
 *
 * Imprimante : segmentation automatique. Des états consécutifs à
 * config physique identique forment un segment = un seul job de spool ; un
 * changement de config ouvre un nouveau job (Qt fige duplex/couleur/bac au
 * niveau job). Côté application rien ne trahit la coupure : une seule fenêtre de
 * progression et une numérotation de page continue couvrent toute la séquence.
 * Le spouleur OS reçoit N jobs seulement quand un réglage change réellement. */
static Value fn_i_enchainement_imprime(int argCount, Value* args) {
    (void)argCount; (void)args;
    if (!g_ench_queue || g_ench_queue->elements.count == 0) {
        fprintf(stderr, "[iEnchainementImprime] file d'enchainement vide (aucun iEnchainementAjoute).\n");
        return BOOL_VAL(false);
    }
    int n = g_ench_queue->elements.count;

    /* --- Destinations non physiques : un seul document pour toute la file. --- */
    if (g_cfg_dest != OWL_IDEST_IMPRIMANTE) {
        OwlPdfDoc* d = ensure_etat_doc();
        if (!d) {
            fprintf(stderr, "[iEnchainementImprime] aucune destination d'impression disponible.\n");
            return BOOL_VAL(false);
        }
        g_in_enchainement = 1;
        for (int i = 0; i < n; i++) {
            Value ev = g_ench_queue->elements.values[i];
            if (!IS_ARRAY(ev)) continue;
            ObjArray* entry = AS_ARRAY(ev);
            g_ench_break_before = (i > 0) ? 1 : 0;
            fn_i_imprime_etat(entry->elements.count, entry->elements.values);
        }
        g_in_enchainement = 0;
        finalize_print();
        ench_queue_clear();
        return BOOL_VAL(true);
    }

    /* --- Imprimante : segmentation automatique sur changement de config. --- */
    g_in_enchainement = 1;
    int pageBase = 0;        /* dernier numéro de page du segment précédent */
    int progressStarted = 0;
    int ok = 1;
    int i = 0;
    while (i < n) {
        /* Borne du segment : états consécutifs à config physique identique. */
        int segEnd = i + 1;
        while (segEnd < n && segEnd < g_ench_cfg_count &&
               ench_cfg_equal(&g_ench_cfg[segEnd], &g_ench_cfg[i])) {
            segEnd++;
        }
        /* 1er segment : réutilise le doc pré-ouvert par iDestination (garde le
         * nom de fichier nu en mode test) ; sinon ouvre un job neuf sur
         * l'imprimante persistante. */
        OwlPdfDoc* d = (i == 0 && g_doc) ? g_doc : open_dest();
        if (!d) {
            fprintf(stderr, "[iEnchainementImprime] echec ouverture d'un job d'impression.\n");
            ok = 0;
            break;
        }
        /* Applique la config physique du segment (imprimante inactive ici : un
         * job vient d'être ouvert / fermé, QPrinter accepte le changement). */
        if (g_ench_cfg && i < g_ench_cfg_count) {
            owl_printer_set_duplex(g_ench_cfg[i].duplex);
            owl_printer_set_color(g_ench_cfg[i].color);
            owl_printer_set_paper_source(g_ench_cfg[i].paperSource);
        }
        /* Fenêtre de progression : démarrée une seule fois, après la 1ère
         * ouverture (g_currentPrinter existe). Réutilise celle qu'iDestination a
         * pu poser. Continue ensuite sur tous les segments. */
        if (!progressStarted) {
            if (g_abort_show && !owl_printer_progress_active()) {
                const char *t, *x;
                abort_resolve_strings(&t, &x);
                owl_printer_progress_begin(t, x);
            }
            progressStarted = 1;
        }
        /* Numérotation de page continue à travers les segments (canon). */
        if (pageBase > 0) {
            owl_pdf_set_page_number(d, pageBase + 1);
            owl_printer_progress_page(pageBase + 1);
        }
        /* Rend les états du segment (saut de page entre eux, dans le même job). */
        for (int k = i; k < segEnd; k++) {
            Value ev = g_ench_queue->elements.values[k];
            if (!IS_ARRAY(ev)) continue;
            ObjArray* entry = AS_ARRAY(ev);
            g_ench_break_before = (k > i) ? 1 : 0;
            fn_i_imprime_etat(entry->elements.count, entry->elements.values);
        }
        pageBase = owl_pdf_page_number(d);
        /* Spoule le job (painter->end). La fenêtre de progression reste ouverte. */
        owl_pdf_close(d);
        g_doc = NULL;
        i = segEnd;
    }
    g_in_enchainement = 0;
    owl_printer_progress_end();
    /* Remet l'état du doc courant à zéro (une fois pour la séquence). */
    g_doc_path[0] = '\0';
    g_doc_dest = OWL_IDEST_IMPRIMANTE;
    g_doc_img_target = NULL;
    pdf_params_reset();
    ench_queue_clear();
    return ok ? BOOL_VAL(true) : BOOL_VAL(false);
}

/* iImprimeBloc(<NomBloc>) — canon.
 *
 * Imprime manuellement un bloc nomme de l'Etat courant. Utilise typiquement
 * dans PROCEDURE Lecture pour repeter le Corps sur N enregistrements, ou
 * dans Ouverture pour declencher un bloc Iteration libre.
 *
 * Retourne Vrai si le bloc a ete trouve et imprime, Faux sinon. */
static Value fn_i_imprime_bloc(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iImprimeBloc");
    if (!d) return BOOL_VAL(false);
    OWL_REQUIRE_ARG("iImprimeBloc", "1", 0, IS_STRING(args[0]),
                    "chaîne", BOOL_VAL(false));
    if (!g_current_etat) {
        owl_emit_native_error(E_NATIVE_PDF_NOT_IN_ETAT, "iImprimeBloc",
                              "native", "iImprimeBloc",
                              NULL);
        return BOOL_VAL(false);
    }
    const char* blocName = AS_CSTRING(args[0]);
    const OwlEtatBlockDecl* b = owl_etat_decl_find_block_by_name(g_current_etat, blocName);
    if (!b) {
        /*  — fallback commodite : "Corps"/"Body"/"EnTêteDocument"...
         * resolvent la bande canon de ce genre meme si elle porte un autre nom
         * utilisateur. Le match exact par nom reste prioritaire (teste avant).
         * Exclus : Iteration et les 2 bandes de rupture — pas de bande "canon
         * unique" de ces genres (plusieurs coexistent, identifiees par nom). */
        int k = owl_etat_block_kind_from_name(blocName);
        if (k >= 0 && k != OWL_ETAT_BLOCK_ITERATION
            && k != OWL_ETAT_BLOCK_DEBUT_RUPTURE && k != OWL_ETAT_BLOCK_FIN_RUPTURE) {
            b = owl_etat_decl_find_canon_block(g_current_etat, (OwlEtatBlockKind)k);
        }
    }
    if (!b) {
        owl_emit_native_error(E_NATIVE_PDF_BLOC_NOT_FOUND, "iImprimeBloc",
                              "native", "iImprimeBloc",
                              "bloc", blocName,
                              "etat", g_current_etat->name,
                              NULL);
        return BOOL_VAL(false);
    }
    run_etat_block(d, b);
    return BOOL_VAL(true);
}

/* iCalcul(<type> est un etatCalcul [, <champ>]) — .
 *
 * Renvoie l'agregat courant d'un champ calcule d'Etat. args[0] = constante
 * etatCalcul (operation + portee). args[1] optionnel = reference d'un sous-champ
 * du Corps (requis pour Somme/Moyenne, omis pour les Compteurs). Les valeurs
 * sont accumulees par etat_calc_accumulate_corps a chaque impression de Corps ;
 * ici on se contente de LIRE l'accumulateur courant (portee Rupture = celle de
 * la bande d'ou l'appel est fait, via g_calc_cur_rupture_idx ; Totale = cumul
 * document). */
static Value fn_i_calcul(int argCount, Value* args) {
    if (!IS_INTEGER(args[0])) return REAL_VAL(0);
    long op = (long)AS_INTEGER(args[0]);

    /* Portee : les membres d'indice pair (depuis la base) sont Rupture. */
    bool isRupture = (((op - OWL_ETAT_CALCUL_BASE) % 2) == 0);
    int  ri = g_calc_cur_rupture_idx;  /* rupture courante (bande Debut/Fin) */

    /* Compteur de Corps imprimes (par rupture ou total), sans champ. */
    if (op == OWL_ETAT_CALCUL_COMPTEUR_RUPTURE || op == OWL_ETAT_CALCUL_COMPTEUR_TOTAL) {
        long n;
        if (op == OWL_ETAT_CALCUL_COMPTEUR_TOTAL) {
            n = g_calc_corps_total;
        } else {
            n = (ri >= 0 && ri < g_rupture_count && g_calc_corps_rupt)
                ? g_calc_corps_rupt[ri] : 0;
        }
        return INTEGER_VAL(n);
    }

    /* Somme / Moyenne : requierent un champ (args[1]). */
    double sum = 0;
    if (argCount >= 2 && IS_UI_CONTROL_REF(args[1])) {
        ObjUiControlInstance* uici = resolve_ui_ref(AS_UI_CONTROL_REF(args[1]));
        OwlCalcAccum* a = uici ? etat_calc_find(uici) : NULL;
        if (a) {
            if (isRupture)
                sum = (ri >= 0 && ri < g_rupture_count && a->rupt_sum) ? a->rupt_sum[ri] : 0;
            else
                sum = a->total_sum;
        }
    } else if (argCount >= 2 && IS_UI_CONTROL_INSTANCE(args[1])) {
        OwlCalcAccum* a = etat_calc_find(AS_UI_CONTROL_INSTANCE(args[1]));
        if (a) {
            if (isRupture)
                sum = (ri >= 0 && ri < g_rupture_count && a->rupt_sum) ? a->rupt_sum[ri] : 0;
            else
                sum = a->total_sum;
        }
    }

    if (op == OWL_ETAT_CALCUL_MOYENNE_RUPTURE || op == OWL_ETAT_CALCUL_MOYENNE_TOTALE) {
        long n;
        if (op == OWL_ETAT_CALCUL_MOYENNE_TOTALE) n = g_calc_corps_total;
        else n = (ri >= 0 && ri < g_rupture_count && g_calc_corps_rupt)
                 ? g_calc_corps_rupt[ri] : 0;
        return REAL_VAL(n > 0 ? sum / (double)n : 0);
    }

    /* Somme (Rupture ou Totale). */
    return REAL_VAL(sum);
}

/* iEtatFondRect(<Etat>) — . Hook moteur de verification du calage.
 * Renvoie un tableau de reels [X, Y, Largeur, Hauteur] en mm (origine coin
 * haut-gauche de la page) du fond image REELLEMENT composite au dernier
 * iImprimeEtat. Tableau vide (Taille=0) si aucun fond n'a ete emis
 * (ImageFondImprimee=Faux, ImageFond vide, ou fichier introuvable). Le nom de
 * l'Etat documente l'intention ; l'etat composite est global (le PDF peut deja
 * etre finalise). */
static Value fn_i_etat_fond_rect(int argCount, Value* args) {
    OWL_REQUIRE_ARG("iEtatFondRect", "1", 0, IS_STRING(args[0]),
                    "chaîne", NIL_VAL);
    ObjArray* arr = obj_new_array();
    vm_push(OBJ_VAL(arr));  /* GC root : obj_array_push peut grow -> GC */
    if (g_etat_fond_present) {
        for (int i = 0; i < 4; i++) {
            obj_array_push(arr, REAL_VAL(g_etat_fond_rect[i]));
        }
    }
    vm_pop();
    return OBJ_VAL(arr);
}

/* ============================================================
 * Mise en page
 * ============================================================ */

static Value fn_i_marge(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iMarge");
    if (!d || argCount < 4) {
        if (d) fprintf(stderr, "[iMarge] (haut, bas, gauche, droite) en mm attendu.\n");
        return NIL_VAL;
    }
    owl_pdf_set_margins(d,
        arg_num(args[0], 0), arg_num(args[1], 0),
        arg_num(args[2], 0), arg_num(args[3], 0));
    return NIL_VAL;
}

static Value fn_i_saute_page(int argCount, Value* args) {
    (void)argCount; (void)args;
    OwlPdfDoc* d = require_doc("iSautePage");
    if (d) etat_page_break_with_hook(d);
    return NIL_VAL;
}

static Value fn_i_saute_ligne(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iSauteLigne");
    if (!d) return NIL_VAL;
    int n = 1;
    if (argCount >= 1 && IS_INTEGER(args[0])) n = (int)AS_INTEGER(args[0]);
    if (n < 1) n = 1;
    for (int i = 0; i < n; i++) owl_pdf_newline(d);
    return NIL_VAL;
}

/* iNumPage([<n>]) — canon.
 *   Sans args : renvoie le numero de page logique courant.
 *   Avec arg  : initialise le compteur logique. N'affecte pas le PDF
 *               physique — seulement le compteur. Le prochain iSautePage
 *               fera n+1. */
static Value fn_i_num_page(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iNumPage");
    if (!d) return INTEGER_VAL(0);
    if (argCount >= 1 && IS_INTEGER(args[0])) {
        int n = (int)AS_INTEGER(args[0]);
        if (n < 0) {
            /* Erreur metier (pas syntaxique) : valeur semantiquement invalide. */
            owl_emit_native_error(E_NATIVE_ARG_OUT_OF_RANGE, "iNumPage",
                                  "native", "iNumPage",
                                  "arg", "1",
                                  NULL);
            return INTEGER_VAL(owl_pdf_page_number(d));
        }
        owl_pdf_set_page_number(d, n);
    }
    return INTEGER_VAL(owl_pdf_page_number(d));
}
static Value fn_i_largeur_page(int argCount, Value* args) {
    (void)argCount; (void)args;
    OwlPdfDoc* d = require_doc("iLargeurPage");
    return REAL_VAL(d ? owl_pdf_page_width_mm(d) : 0);
}
static Value fn_i_hauteur_page(int argCount, Value* args) {
    (void)argCount; (void)args;
    OwlPdfDoc* d = require_doc("iHauteurPage");
    return REAL_VAL(d ? owl_pdf_page_height_mm(d) : 0);
}
static Value fn_i_hauteur_restante_page(int argCount, Value* args) {
    (void)argCount; (void)args;
    OwlPdfDoc* d = require_doc("iHauteurRestantePage");
    return REAL_VAL(d ? owl_pdf_remaining_height_mm(d) : 0);
}

/* ============================================================
 * Polices : iCreePolice / iPolice / iPosX / iPosY / iLargeurTexte
 * ============================================================ */

/* Mappe une famille constante vers un nom de famille Qt-friendly.
 * - Familles canon (iSwiss/iRoman/iCourier) -> noms classiques que le
 *   backend Qt remappera vers Liberation via map_legacy_family.
 * - Constantes OWL extension (iLiberationSans/Serif/Mono/iDejaVuSans)
 *   pointent directement vers les noms canoniques des fontes embarquees. */
static const char* family_name_from_int(int v) {
    switch (v) {
        case OWL_IPOL_ROMAN:            return "Times New Roman";
        case OWL_IPOL_SWISS:            return "Arial";
        case OWL_IPOL_COURIER:          return "Courier New";
        case OWL_IPOL_DEFAUT:           return "";  /* default Qt */
        case OWL_IPOL_LIBERATION_SANS:  return "Liberation Sans";
        case OWL_IPOL_LIBERATION_SERIF: return "Liberation Serif";
        case OWL_IPOL_LIBERATION_MONO:  return "Liberation Mono";
        case OWL_IPOL_DEJAVU_SANS:      return "DejaVu Sans";
        /* Aliases Microsoft : on retourne le nom Microsoft. map_legacy_family
         * cote Qt redirige vers la fonte Liberation/DejaVu embarquee si la
         * fonte Microsoft n'est pas installee (Linux, build static). */
        case OWL_IPOL_ARIAL:            return "Arial";
        case OWL_IPOL_TIMES_NEW_ROMAN:  return "Times New Roman";
        case OWL_IPOL_COURIER_NEW:      return "Courier New";
        case OWL_IPOL_VERDANA:          return "Verdana";
        case OWL_IPOL_TAHOMA:           return "Tahoma";
        case OWL_IPOL_CALIBRI:          return "Calibri";
        case OWL_IPOL_COMIC_SANS_MS:    return "Comic Sans MS";
        case OWL_IPOL_GEORGIA:          return "Georgia";
        case OWL_IPOL_TREBUCHET_MS:     return "Trebuchet MS";
        case OWL_IPOL_HELVETICA:        return "Helvetica";
        default: return NULL;
    }
}

/* iCreePolice(<id>, <taille_pt>, <style>, <nom_ou_famille>). */
static Value fn_i_cree_police(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iCreePolice");
    if (!d || argCount < 4) {
        if (d) fprintf(stderr, "[iCreePolice] (id, taille, style, nom/famille) attendu.\n");
        return NIL_VAL;
    }
    int id = IS_INTEGER(args[0]) ? (int)AS_INTEGER(args[0]) : 0;
    double sz = arg_num(args[1], 10);
    /* Si iPoliceDidot a active l'unite didot : conversion didot -> pica.
     * 1 didot = 0.376 mm, 1 pica = 0.353 mm -> facteur = 0.376/0.353 ≈ 1.066.
     * Qt::QFont accepte une taille en points pica de toute facon. */
    if (g_use_didot_units) sz *= (0.376 / 0.353);
    /* Style : combinable bitwise. iNormal = OWL_IPOL_BASE + 0, iGras = +1, etc.
     * On extrait les flags bas (low byte) en soustrayant la base. Si l'utilisateur
     * combine (iGras + iItalique) -> base + 3. */
    int style_in = IS_INTEGER(args[2]) ? (int)AS_INTEGER(args[2]) : 0;
    int style_flags = 0;
    /* iNormal seul : style_in == OWL_IPOL_BASE. Sinon decode le low byte. */
    if (style_in >= OWL_IPOL_BASE && style_in < OWL_IPOL_BASE + 16) {
        style_flags = style_in - OWL_IPOL_BASE;
    }

    /* Famille : soit string ("Arial"), soit constante (iSwiss/iRoman/...). */
    const char* family = NULL;
    if (IS_STRING(args[3])) {
        family = AS_CSTRING(args[3]);
    } else if (IS_INTEGER(args[3])) {
        family = family_name_from_int((int)AS_INTEGER(args[3]));
        if (!family) family = "";
    }
    if (!family) family = "";
    owl_pdf_font_create(d, id, sz, style_flags, family);
    return NIL_VAL;
}

/* iPolice(<id>) — retourne une chaine de controle "\x1FP<id>\x1E"
 * concatenable a un texte iImprime. Le change est applique au moment de
 * l'impression (mode toujours différé equivalent au canon `iPolice(<id>, Faux)`).
 *
 * Divergence canon (cf VISION §5bis) : l'arg <Calcul Immediat> de canon
 * n'est pas exposé — OWL est toujours en mode différé via control string.
 * Le compilateur rejette tout appel a 2 args. */
static Value fn_i_police(int argCount, Value* args) {
    if (argCount < 1 || !IS_INTEGER(args[0])) {
        return OBJ_VAL(obj_copy_string("", 0));
    }
    int id = (int)AS_INTEGER(args[0]);
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "\x1FP%d\x1E", id);
    return OBJ_VAL(obj_copy_string(buf, n));
}

/* iPosX([<x_mm>]) — canon.
 *   0 args : retourne la position X courante du curseur (réel, mm).
 *   1 arg  : retourne une chaîne de contrôle "\x1FX<x>\x1E" concatenable
 *            a iImprime/iImprimeMot. */
static Value fn_i_pos_x(int argCount, Value* args) {
    OwlPdfDoc* d = owl_pdf_get_current();
    if (argCount == 0) {
        return REAL_VAL(d ? owl_pdf_get_cursor_x(d) : 0);
    }
    double x = arg_num(args[0], 0);
    char buf[48];
    int n = snprintf(buf, sizeof(buf), "\x1FX%g\x1E", x);
    return OBJ_VAL(obj_copy_string(buf, n));
}
/* iPosY([<y_mm>]) — canon. Idem pour Y. */
static Value fn_i_pos_y(int argCount, Value* args) {
    OwlPdfDoc* d = owl_pdf_get_current();
    if (argCount == 0) {
        return REAL_VAL(d ? owl_pdf_get_cursor_y(d) : 0);
    }
    double y = arg_num(args[0], 0);
    char buf[48];
    int n = snprintf(buf, sizeof(buf), "\x1FY%g\x1E", y);
    return OBJ_VAL(obj_copy_string(buf, n));
}

/* iPosH([<x_mm>]) — canon. Synonyme historique d'iPosX
 * sans le 2e arg <Calcul Immédiat> (qui n'existe pas dans la doc iPosH). */
static Value fn_i_pos_h(int argCount, Value* args) {
    return fn_i_pos_x(argCount, args);
}

/* iPosV([<y_mm>]) — canon. Synonyme historique d'iPosY. */
static Value fn_i_pos_v(int argCount, Value* args) {
    return fn_i_pos_y(argCount, args);
}

/* iLargeurTexte(<texte>) — largeur du texte en mm avec la police courante.
 * Les tokens de controle iPolice/iPosX/iPosY embarques dans la string sont
 * appliques avant la mesure (font_use, set cursor) puis stripes. La mesure
 * porte uniquement sur le texte resultant, en police courante apres
 * application des changes. */
/* Helper interne : applique les tokens de contrôle d'une string (font_use,
 * set cursor) et écrit le texte stripé dans `dst`. Utilisé par
 * iLargeurTexte et iHauteurTexte. */
static int apply_controls_and_strip(OwlPdfDoc* d, const char* raw, char* dst, int dstSize) {
    int len = 0;
    while (*raw && len < dstSize - 1) {
        if (*raw == '\x1F') {
            char type = raw[1];
            if (!type) break;
            const char* p = raw + 2;
            const char* end = p;
            while (*end && *end != '\x1E') end++;
            if (*end != '\x1E') break;
            char ctrl[32];
            int n = (int)(end - p);
            if (n >= (int)sizeof(ctrl)) n = sizeof(ctrl) - 1;
            memcpy(ctrl, p, n);
            ctrl[n] = 0;
            apply_control_token(d, type, ctrl);
            raw = end + 1;
            continue;
        }
        dst[len++] = *raw++;
    }
    dst[len] = 0;
    return len;
}

static Value fn_i_largeur_texte(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iLargeurTexte");
    if (!d || argCount < 1) return REAL_VAL(0);
    char buf[4096];
    apply_controls_and_strip(d, arg_str(args[0], ""), buf, sizeof(buf));
    return REAL_VAL(owl_pdf_text_width_mm(d, buf));
}

/* iHauteurTexte([<id_police> +] <texte>) — canon.
 * Retourne la hauteur de la police courante (en mm). Le texte est ignoré
 * pour le calcul (la hauteur dépend de la police, pas du contenu) — mais
 * les tokens de contrôle iPolice embarqués sont appliqués. */
static Value fn_i_hauteur_texte(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iHauteurTexte");
    if (!d || argCount < 1) return REAL_VAL(0);
    char buf[4096];
    apply_controls_and_strip(d, arg_str(args[0], ""), buf, sizeof(buf));
    return REAL_VAL(owl_pdf_text_height_mm(d));
}

/* iLargeurImage(<chemin>) — canon.
 * Retourne la largeur en mm a la resolution courante du document. */
static Value fn_i_largeur_image(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iLargeurImage");
    if (!d || argCount < 1) return REAL_VAL(0);
    const char* path = arg_str(args[0], "");
    double w = 0, h = 0;
    owl_pdf_image_size_mm(d, path, &w, &h);
    return REAL_VAL(w);
}

/* iHauteurImage(<chemin>) — canon. */
static Value fn_i_hauteur_image(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iHauteurImage");
    if (!d || argCount < 1) return REAL_VAL(0);
    const char* path = arg_str(args[0], "");
    double w = 0, h = 0;
    owl_pdf_image_size_mm(d, path, &w, &h);
    return REAL_VAL(h);
}

/* iMMVersPica(<MM> [, <Sens>]) — canon.
 * 1 pica = 0.353 mm. Le param <Sens> (Vrai=horizontal, Faux=vertical) est
 * ignoré V1 — le PDF a un dpi unique, pas de différence H/V. */
static Value fn_i_mm_vers_pica(int argCount, Value* args) {
    if (argCount < 1) return REAL_VAL(0);
    double mm = arg_num(args[0], 0);
    /* sens en args[1] ignoré V1. */
    return REAL_VAL(mm / 0.353);
}

/* iPicaVersMM(<Pica> [, <Sens>]) — canon. */
static Value fn_i_pica_vers_mm(int argCount, Value* args) {
    if (argCount < 1) return REAL_VAL(0);
    double pica = arg_num(args[0], 0);
    return REAL_VAL(pica * 0.353);
}

/* iPoliceDidot([<Actif>]) — canon.
 *   Sans args : toggle l'unite didot/pica.
 *   Avec arg booleen : pose Vrai = didot, Faux = pica.
 * Affecte les iCreePolice futurs (le facteur taille). */
static Value fn_i_police_didot(int argCount, Value* args) {
    if (argCount == 0) {
        g_use_didot_units = !g_use_didot_units;
    } else if (IS_BOOL(args[0])) {
        g_use_didot_units = AS_BOOL(args[0]);
    }
    return BOOL_VAL(g_use_didot_units);
}

/* iMagentaTransparent([<Actif>]) — canon.
 *   Sans args : toggle.
 *   Avec arg booleen : pose. */
static Value fn_i_magenta_transparent(int argCount, Value* args) {
    int current = owl_pdf_get_magenta_transparent();
    if (argCount == 0) {
        owl_pdf_set_magenta_transparent(!current);
    } else if (IS_BOOL(args[0])) {
        owl_pdf_set_magenta_transparent(AS_BOOL(args[0]) ? 1 : 0);
    }
    return BOOL_VAL(owl_pdf_get_magenta_transparent() != 0);
}

/* iListeImprimante() — canon.
 * Retourne la liste des imprimantes systeme separees par LF ('\n'). */
static Value fn_i_liste_imprimante(int argCount, Value* args) {
    (void)argCount; (void)args;
    const char* list = owl_printer_list_names();
    return OBJ_VAL(obj_copy_string(list, (int)strlen(list)));
}

/* iInfoImprimante([<ImprimanteEnCours> [, <TypeInfo>]]) — canon.
 * 1er arg booleen : Vrai (defaut) = imprimante courante set via iConfigure,
 *                   Faux = imprimante par defaut OS.
 * 2e arg constante : iNomImprimante (defaut), iNomDriver, iNomPort. */
static Value fn_i_info_imprimante(int argCount, Value* args) {
    bool use_current = true;
    if (argCount >= 1 && IS_BOOL(args[0])) use_current = AS_BOOL(args[0]);
    int info_type = 0;  /* iNomImprimante par defaut */
    if (argCount >= 2 && IS_INTEGER(args[1])) {
        int s = (int)AS_INTEGER(args[1]);
        int idx = s - OWL_IINFOIMPR_BASE;
        if (idx >= 0 && idx <= 2) info_type = idx;
    }
    const char* info = owl_printer_info(use_current ? 1 : 0, info_type);
    return OBJ_VAL(obj_copy_string(info, (int)strlen(info)));
}

/* iNationImpression(<Nation> [, ...]) — canon.
 *
 * Modifie la langue de la prochaine impression (mois/jours formates en
 * langue locale dans les Etats graphiques). Pour V1 PDF/Etat libre, cette
 * fonction est sans effet : il n'y a pas de format natif locale-aware
 * dans les natives iImprime (le user formate les strings lui-meme via
 * DateVersChaine etc.).
 *
 * Divergence OWL V1 (cf VISION §5bis) : stub no-op accepte les args pour
 * conformite mais ne fait rien. A reimplementer V2 quand on aura les
 * Etats graphiques avec formats date/nombre locale-aware. */
static Value fn_i_nation_impression(int argCount, Value* args) {
    (void)argCount; (void)args;
    return NIL_VAL;
}

/* iSelectPolice(<num> [, options [, police_pre [, hauteur_pre]]] [, style] [, couleur])
 * — canon. Ouvre le QFontDialog systeme.
 *
 * Divergence OWL V1 (cf VISION §5bis) : on ne supporte que la signature de
 * base `iSelectPolice(<num>)`. Les params <Options>, <Police pré-sélectionnée>,
 * <Hauteur pré-sélectionnée>, <Style>, <Couleur> sont acceptes pour conformité
 * mais ignorés — le dialog Qt utilise ses defauts. */
static Value fn_i_select_police(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iSelectPolice");
    if (!d || argCount < 1 || !IS_INTEGER(args[0])) return BOOL_VAL(false);
    int font_id = (int)AS_INTEGER(args[0]);
    return BOOL_VAL(owl_pdf_select_font_dialog(d, font_id) != 0);
}

/* ============================================================
 * Texte
 * ============================================================ */

/* iImprime(<texte>) — canon.
 *
 * Le texte peut contenir des tokens de controle multiples produits par
 * iPolice/iPosX/iPosY, intercales avec les chunks a imprimer. Caract(10)
 * agit comme saut de ligne explicite. Saut de ligne final automatique.
 *
 * Divergence canon (cf VISION §5bis) : le 2e arg <Chaîne sur page suivante>
 * de la doc canon n'est PAS exposé — la pagination auto intra-string
 * n'est pas implémentée V1. Le compilateur rejette tout appel à 2 args.
 * L'utilisateur gère les sauts de page via iSautePage. */
static Value fn_i_imprime(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iImprime");
    if (!d) return BOOL_VAL(false);
    if (argCount == 0) {
        owl_pdf_newline(d);
        return BOOL_VAL(true);
    }
    const char* raw = NULL;
    ObjString* tmp = NULL;
    if (IS_STRING(args[0])) {
        raw = AS_CSTRING(args[0]);
    } else {
        tmp = value_to_string(args[0]);
        raw = tmp ? tmp->chars : "";
    }
    print_with_controls(d, raw, /*end_with_newline=*/true);
    return BOOL_VAL(true);
}

/* iImprimeMot(<texte>) — comme iImprime mais sans saut de ligne final.
 * Le curseur reste apres le dernier caractere imprime. */
static Value fn_i_imprime_mot(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iImprimeMot");
    if (!d || argCount < 1) return BOOL_VAL(false);
    const char* raw = NULL;
    ObjString* tmp = NULL;
    if (IS_STRING(args[0])) {
        raw = AS_CSTRING(args[0]);
    } else {
        tmp = value_to_string(args[0]);
        raw = tmp ? tmp->chars : "";
    }
    print_with_controls(d, raw, /*end_with_newline=*/false);
    return BOOL_VAL(true);
}

/* iImprimeZone — canon.
 * Retourne le nombre de caracteres imprimes (Length du sous-texte). */
static Value fn_i_imprime_zone(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iImprimeZone");
    if (!d || argCount < 5) {
        if (d) fprintf(stderr, "[iImprimeZone] (texte, X1, Y1, X2, Y2 [, alignement [, debut [, fin]]]) attendu.\n");
        return INTEGER_VAL(0);
    }
    const char* raw = arg_str(args[0], "");
    /* Strip les controls (Qt fait le wrap dans le rect). */
    char stripped[4096];
    strip_controls(raw, stripped, sizeof(stripped));
    int total = (int)strlen(stripped);

    /* Substring optionnel <Debut> et <Fin> (1-based). */
    int start = 1;
    int end   = total;
    if (argCount >= 7 && IS_INTEGER(args[6])) start = (int)AS_INTEGER(args[6]);
    if (argCount >= 8 && IS_INTEGER(args[7])) end   = (int)AS_INTEGER(args[7]);
    if (start < 1) start = 1;
    if (end > total) end = total;
    if (end < start) return INTEGER_VAL(0);
    int subLen = end - start + 1;

    char sub[4096];
    if (subLen >= (int)sizeof(sub)) subLen = sizeof(sub) - 1;
    memcpy(sub, stripped + (start - 1), subLen);
    sub[subLen] = 0;

    double x1 = arg_num(args[1], 0), y1 = arg_num(args[2], 0);
    double x2 = arg_num(args[3], 0), y2 = arg_num(args[4], 0);
    /* Alignement : bitmask iAlign combinable. Defaut canon = iHaut + iGauche = 0x11. */
    int align = (argCount >= 6 && IS_INTEGER(args[5])) ? (int)AS_INTEGER(args[5]) : 0x11;
    owl_pdf_print_zone(d, sub, x1, y1, x2, y2, align);
    return INTEGER_VAL(subLen);
}

/* ============================================================
 * Geometrie
 *
 * Conversions canon :
 *   - Epaisseur en points pica : 1 pica = 0.353 mm. Defaut canon = 1 pica.
 *     Epaisseur 0 = 1 pixel a la resolution courante (300 dpi -> ~0.085 mm).
 *   - Style (iContinu/iTiret/iPointille/iMixte) : sentinel - OWL_ITRAIT_BASE.
 *   - Brosse (iPleine/iHorizontale/...) : sentinel - OWL_IBROSSE_BASE.
 *   - Bord (iBordTous/iBordHaut/...) : mapping vers bitmask 4 bits.
 *   - Remplissage 1-200 (canon) : gradient luminosite par mix lineaire
 *     de la couleur avec blanc (1-99) ou noir (101-200). 100 = pur.
 * ============================================================ */

/* Pica → mm. Defaut canon = 1 pica. Cas special "0" = 1 pixel a 300 dpi. */
static double pica_to_mm(double pica) {
    if (pica < 0) return 0.353;          /* defaut canon */
    if (pica == 0) return 25.4 / 300.0;  /* 1 pixel a 300 dpi */
    return pica * 0.353;
}

/* Decode constante iTrait (sentinel) en index 0..3 (defaut iContinu). */
static int trait_from_sentinel(Value v) {
    if (!IS_INTEGER(v)) return 0;
    int s = (int)AS_INTEGER(v);
    int idx = s - OWL_ITRAIT_BASE;
    return (idx >= 0 && idx <= 3) ? idx : 0;
}

/* Decode constante iBrosse en index 0..6 (defaut iPleine). */
static int brosse_from_sentinel(Value v) {
    if (!IS_INTEGER(v)) return 0;
    int s = (int)AS_INTEGER(v);
    int idx = s - OWL_IBROSSE_BASE;
    return (idx >= 0 && idx <= 6) ? idx : 0;
}

/* Decode constante iBord en bitmask haut(1) bas(2) gauche(4) droit(8).
 * iBordTous -> 0x0F, iBordAucun -> 0, defaut = 0x0F (tous bords). */
static int bord_mask_from_sentinel(Value v) {
    if (!IS_INTEGER(v)) return 0x0F;
    int s = (int)AS_INTEGER(v);
    if (s == OWL_IBORD_TOUS)   return 0x0F;
    if (s == OWL_IBORD_AUCUN)  return 0x00;
    if (s == OWL_IBORD_HAUT)   return 0x01;
    if (s == OWL_IBORD_BAS)    return 0x02;
    if (s == OWL_IBORD_GAUCHE) return 0x04;
    if (s == OWL_IBORD_DROIT)  return 0x08;
    return 0x0F;
}

/* Applique le gradient luminosite sur une couleur BGR (canon Remplissage
 * 1-200). Retourne la couleur ajustee. fill_pct = 0 -> caller doit traiter
 * comme "pas de remplissage" et passer -1 au backend. */
static int apply_luminosity_gradient(int color_bgr, int fill_pct) {
    if (fill_pct <= 0) return -1;
    if (fill_pct > 200) fill_pct = 200;
    if (color_bgr < 0) color_bgr = 0;  /* noir par defaut */
    int r = color_bgr & 0xFF;
    int g = (color_bgr >> 8) & 0xFF;
    int b = (color_bgr >> 16) & 0xFF;
    if (fill_pct < 100) {
        /* Mix avec blanc : couleur clarifiee. t=0 -> blanc, t=1 -> couleur. */
        double t = (double)fill_pct / 100.0;
        r = (int)(255 + (r - 255) * t);
        g = (int)(255 + (g - 255) * t);
        b = (int)(255 + (b - 255) * t);
    } else if (fill_pct > 100) {
        /* Mix avec noir : couleur assombrie. t=0 -> couleur, t=1 -> noir. */
        double t = (double)(fill_pct - 100) / 100.0;
        r = (int)(r * (1.0 - t));
        g = (int)(g * (1.0 - t));
        b = (int)(b * (1.0 - t));
    }
    return (r & 0xFF) | ((g & 0xFF) << 8) | ((b & 0xFF) << 16);
}

/* iLigne — canon. Bout arrondi (RoundCap).
 * (X1, Y1, X2, Y2 [, Style [, Epaisseur [, Couleur]]]) */
static Value fn_i_ligne(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iLigne");
    if (!d || argCount < 4) {
        if (d) fprintf(stderr, "[iLigne] (X1,Y1,X2,Y2 [,Style,Epaisseur,Couleur]) attendu.\n");
        return BOOL_VAL(false);
    }
    int trait = (argCount >= 5) ? trait_from_sentinel(args[4]) : 0;
    double thick_pica = (argCount >= 6) ? arg_num(args[5], 1.0) : 1.0;
    double thick_mm   = pica_to_mm(thick_pica);
    int color = (argCount >= 7 && IS_INTEGER(args[6])) ? (int)AS_INTEGER(args[6]) : -1;
    owl_pdf_line(d, arg_num(args[0],0), arg_num(args[1],0),
                     arg_num(args[2],0), arg_num(args[3],0),
                     thick_mm, color, trait, /*cap_style=*/0);
    return BOOL_VAL(true);
}

/* iTrait — canon. Bout carré (FlatCap), différent d'iLigne.
 * Attention : ordre des params optionnels diverge d'iLigne :
 *   iLigne : Style, Épaisseur, Couleur
 *   iTrait : Épaisseur, Couleur, Style
 * (X1, Y1, X2, Y2 [, Épaisseur [, Couleur [, Style]]]) */
static Value fn_i_trait(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iTrait");
    if (!d || argCount < 4) {
        if (d) fprintf(stderr, "[iTrait] (X1,Y1,X2,Y2 [,Epaisseur,Couleur,Style]) attendu.\n");
        return BOOL_VAL(false);
    }
    double thick_pica = (argCount >= 5) ? arg_num(args[4], 1.0) : 1.0;
    double thick_mm   = pica_to_mm(thick_pica);
    int color = (argCount >= 6 && IS_INTEGER(args[5])) ? (int)AS_INTEGER(args[5]) : -1;
    int trait = (argCount >= 7) ? trait_from_sentinel(args[6]) : 0;
    owl_pdf_line(d, arg_num(args[0],0), arg_num(args[1],0),
                     arg_num(args[2],0), arg_num(args[3],0),
                     thick_mm, color, trait, /*cap_style=*/1);
    return BOOL_VAL(true);
}

/* iTraitH — canon. Trait horizontal entre X1 et X2 a la
 * position Y du curseur courant. Bout carré.
 * (X1, X2 [, Épaisseur [, Couleur [, Style]]]) */
static Value fn_i_trait_h(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iTraitH");
    if (!d || argCount < 2) {
        if (d) fprintf(stderr, "[iTraitH] (X1, X2 [,Epaisseur,Couleur,Style]) attendu.\n");
        return BOOL_VAL(false);
    }
    double y = owl_pdf_get_cursor_y(d);
    double thick_pica = (argCount >= 3) ? arg_num(args[2], 1.0) : 1.0;
    double thick_mm   = pica_to_mm(thick_pica);
    int color = (argCount >= 4 && IS_INTEGER(args[3])) ? (int)AS_INTEGER(args[3]) : -1;
    int trait = (argCount >= 5) ? trait_from_sentinel(args[4]) : 0;
    owl_pdf_line(d, arg_num(args[0],0), y, arg_num(args[1],0), y,
                     thick_mm, color, trait, /*cap_style=*/1);
    return BOOL_VAL(true);
}

/* iTraitV — canon. Trait vertical entre Y1 et Y2 a la
 * position X du curseur courant. Bout carré.
 * (Y1, Y2 [, Épaisseur [, Couleur [, Style]]]) */
static Value fn_i_trait_v(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iTraitV");
    if (!d || argCount < 2) {
        if (d) fprintf(stderr, "[iTraitV] (Y1, Y2 [,Epaisseur,Couleur,Style]) attendu.\n");
        return BOOL_VAL(false);
    }
    double x = owl_pdf_get_cursor_x(d);
    double thick_pica = (argCount >= 3) ? arg_num(args[2], 1.0) : 1.0;
    double thick_mm   = pica_to_mm(thick_pica);
    int color = (argCount >= 4 && IS_INTEGER(args[3])) ? (int)AS_INTEGER(args[3]) : -1;
    int trait = (argCount >= 5) ? trait_from_sentinel(args[4]) : 0;
    owl_pdf_line(d, x, arg_num(args[0],0), x, arg_num(args[1],0),
                     thick_mm, color, trait, /*cap_style=*/1);
    return BOOL_VAL(true);
}

/* iCadre — canon.
 * (X1, Y1, X2, Y2 [, Epaisseur [, Remplissage [, Couleur [, Trait [, Brosse [, Bord]]]]]]) */
static Value fn_i_cadre(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iCadre");
    if (!d || argCount < 4) {
        if (d) fprintf(stderr, "[iCadre] (X1,Y1,X2,Y2 [,Epaisseur,Remplissage,Couleur,Trait,Brosse,Bord]) attendu.\n");
        return NIL_VAL;
    }
    double thick_pica = (argCount >= 5) ? arg_num(args[4], 1.0) : 1.0;
    double thick_mm   = pica_to_mm(thick_pica);
    int fill_pct = (argCount >= 6 && IS_INTEGER(args[5])) ? (int)AS_INTEGER(args[5]) : 0;
    int color    = (argCount >= 7 && IS_INTEGER(args[6])) ? (int)AS_INTEGER(args[6]) : -1;
    int fill_col = apply_luminosity_gradient(color, fill_pct);
    int trait    = (argCount >= 8) ? trait_from_sentinel(args[7]) : 0;
    int brosse   = (argCount >= 9) ? brosse_from_sentinel(args[8]) : 0;
    int bord     = (argCount >= 10) ? bord_mask_from_sentinel(args[9]) : 0x0F;
    owl_pdf_rect(d, arg_num(args[0],0), arg_num(args[1],0),
                     arg_num(args[2],0), arg_num(args[3],0),
                     thick_mm, color, fill_col, trait, brosse, bord);
    return NIL_VAL;
}

/* iCadreArrondi — canon.
 * (X1, Y1, X2, Y2, LargBords, HautBords [, Epaisseur [, Remplissage [, Couleur [, Trait [, Brosse]]]]]) */
static Value fn_i_cadre_arrondi(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iCadreArrondi");
    if (!d || argCount < 6) {
        if (d) fprintf(stderr, "[iCadreArrondi] (X1,Y1,X2,Y2,LargBords,HautBords [,Epaisseur,Remplissage,Couleur,Trait,Brosse]) attendu.\n");
        return NIL_VAL;
    }
    double thick_pica = (argCount >= 7) ? arg_num(args[6], 1.0) : 1.0;
    double thick_mm   = pica_to_mm(thick_pica);
    int fill_pct = (argCount >= 8 && IS_INTEGER(args[7])) ? (int)AS_INTEGER(args[7]) : 0;
    int color    = (argCount >= 9 && IS_INTEGER(args[8])) ? (int)AS_INTEGER(args[8]) : -1;
    int fill_col = apply_luminosity_gradient(color, fill_pct);
    int trait    = (argCount >= 10) ? trait_from_sentinel(args[9]) : 0;
    int brosse   = (argCount >= 11) ? brosse_from_sentinel(args[10]) : 0;
    owl_pdf_rounded_rect(d, arg_num(args[0],0), arg_num(args[1],0),
                              arg_num(args[2],0), arg_num(args[3],0),
                              arg_num(args[4],0), arg_num(args[5],0),
                              thick_mm, color, fill_col, trait, brosse);
    return NIL_VAL;
}

/* iEllipse — canon.
 * (X1, Y1, X2, Y2 [, Epaisseur [, Luminosite [, Couleur [, Trait [, Brosse]]]]]) */
static Value fn_i_ellipse(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iEllipse");
    if (!d || argCount < 4) {
        if (d) fprintf(stderr, "[iEllipse] (X1,Y1,X2,Y2 [,Epaisseur,Luminosite,Couleur,Trait,Brosse]) attendu.\n");
        return NIL_VAL;
    }
    double thick_pica = (argCount >= 5) ? arg_num(args[4], 1.0) : 1.0;
    double thick_mm   = pica_to_mm(thick_pica);
    int fill_pct = (argCount >= 6 && IS_INTEGER(args[5])) ? (int)AS_INTEGER(args[5]) : 0;
    int color    = (argCount >= 7 && IS_INTEGER(args[6])) ? (int)AS_INTEGER(args[6]) : -1;
    int fill_col = apply_luminosity_gradient(color, fill_pct);
    int trait    = (argCount >= 8) ? trait_from_sentinel(args[7]) : 0;
    int brosse   = (argCount >= 9) ? brosse_from_sentinel(args[8]) : 0;
    owl_pdf_ellipse(d, arg_num(args[0],0), arg_num(args[1],0),
                         arg_num(args[2],0), arg_num(args[3],0),
                         thick_mm, color, fill_col, trait, brosse);
    return NIL_VAL;
}

/* ============================================================
 * Image
 * ============================================================ */

/* Decode une constante iEchelle (sentinel) en mode 0/1/2.
 * Si la valeur n'est pas une constante iAffichage* mais un entier en
 * dehors de la plage sentinel, on traite comme zoom% (canon syntaxe 2). */
static int echelle_mode_from_sentinel(Value v, double* out_zoom_pct) {
    *out_zoom_pct = 100.0;
    if (!IS_INTEGER(v)) return 0;
    int s = (int)AS_INTEGER(v);
    int idx = s - OWL_IECHELLE_BASE;
    if (idx >= 0 && idx <= 2) return idx;
    /* Pas une constante iEchelle -> traite comme zoom% (canon syntaxe 2). */
    if (s >= 0 && s <= 999) {
        *out_zoom_pct = (double)s;
        return 0;  /* mode normal pour le zoom% */
    }
    return 0;
}

/* iImprimeImage — canon. 3 syntaxes :
 *   S1 : (image, X1, Y1, X2, Y2 [, Echelle])           -> 5 ou 6 args
 *   S2 : (image, X1, Y1 [, Echelle])                   -> 3 ou 4 args
 *   S3 : (image, X1,Y1,X2,Y2, X3,Y3,X4,Y4 [, Echelle]) -> 9 ou 10 args
 * Le compilateur via signatures strictes rejette les autres arities. */
static Value fn_i_imprime_image(int argCount, Value* args) {
    OwlPdfDoc* d = require_doc("iImprimeImage");
    if (!d) return BOOL_VAL(false);

    /*  — le 1er argument accepte desormais une Image en memoire
     * (dCreeImage + d* -> PDF sans aller-retour disque) EN PLUS du chemin de
     * fichier historique. Dispatch sur le type : Image -> buffer RGBA interne
     * draine directement vers le backend PDF ; sinon chemin fichier (non
     * regresse). Les 3 syntaxes canon (position / zone / decoupe) routent la
     * forme memoire de maniere uniforme. */
    const char* path = NULL;
    const unsigned char* rgba = NULL;
    int imgW = 0, imgH = 0;
    bool isMem = stdlib_image_is_instance(args[0]);
    if (isMem) {
        rgba = stdlib_image_get_rgba(args[0], &imgW, &imgH);
        if (!rgba) return BOOL_VAL(false);  /* Image invalide/vide */
    } else {
        path = arg_str(args[0], "");
    }

    if (argCount == 3 || argCount == 4) {
        /* S2 : position seule + zoom optionnel */
        double x1 = arg_num(args[1], 0), y1 = arg_num(args[2], 0);
        double zoom_pct = 100.0;
        int mode = 0;
        if (argCount == 4) {
            mode = echelle_mode_from_sentinel(args[3], &zoom_pct);
        }
        /* On signale via x2<=x1 que c'est S2 (taille native + zoom). */
        if (isMem) owl_pdf_image_mem(d, rgba, imgW, imgH, x1, y1, x1, y1, mode, zoom_pct);
        else       owl_pdf_image(d, path, x1, y1, x1, y1, mode, zoom_pct);
        return BOOL_VAL(true);
    }
    if (argCount == 5 || argCount == 6) {
        /* S1 : zone delimitee + echelle optionnelle */
        double x1 = arg_num(args[1], 0), y1 = arg_num(args[2], 0);
        double x2 = arg_num(args[3], 0), y2 = arg_num(args[4], 0);
        double zoom_pct = 100.0;
        int mode = 0;
        if (argCount == 6) {
            mode = echelle_mode_from_sentinel(args[5], &zoom_pct);
        }
        if (isMem) owl_pdf_image_mem(d, rgba, imgW, imgH, x1, y1, x2, y2, mode, zoom_pct);
        else       owl_pdf_image(d, path, x1, y1, x2, y2, mode, zoom_pct);
        return BOOL_VAL(true);
    }
    if (argCount == 9 || argCount == 10) {
        /* S3 : partie d'image */
        double x1 = arg_num(args[1], 0), y1 = arg_num(args[2], 0);
        double x2 = arg_num(args[3], 0), y2 = arg_num(args[4], 0);
        double sx1 = arg_num(args[5], 0), sy1 = arg_num(args[6], 0);
        double sx2 = arg_num(args[7], 0), sy2 = arg_num(args[8], 0);
        double zoom_pct = 100.0;
        int mode = 0;
        if (argCount == 10) {
            mode = echelle_mode_from_sentinel(args[9], &zoom_pct);
        }
        if (isMem) owl_pdf_image_part_mem(d, rgba, imgW, imgH, x1, y1, x2, y2,
                                          sx1, sy1, sx2, sy2, mode);
        else       owl_pdf_image_part(d, path, x1, y1, x2, y2, sx1, sy1, sx2, sy2, mode);
        return BOOL_VAL(true);
    }
    /* Arity non couverte par la signature catalog : ne devrait pas arriver. */
    fprintf(stderr, "[iImprimeImage] arity %d non supportee.\n", argCount);
    return BOOL_VAL(false);
}

/* ============================================================
 *  — Manipulation de PDF externes (fichier a fichier) via qpdf.
 * ============================================================ */

/* PDFNombreDePages(<fichier> [, <motDePasse>]) -> entier.
 * Ouvre le PDF en lecture via qpdf et renvoie son nombre de pages. En cas
 * d'echec (fichier absent, PDF corrompu, mot de passe incorrect), pose une
 * soft-error (ErreurDetectee = Vrai) et renvoie 0 sans planter. */
static Value fn_pdf_nombre_de_pages(int argCount, Value* args) {
    const char* path = (argCount >= 1) ? arg_str(args[0], NULL) : NULL;
    if (!path || !*path) {
        owl_emit_native_error(E_NATIVE_ARG_TYPE_MISMATCH, "PDFNombreDePages",
                              "arg", "1",
                              "expected", "chaine",
                              "actual", "autre",
                              NULL);
        return INTEGER_VAL(0);
    }
    const char* password = (argCount >= 2 && IS_STRING(args[1]))
                               ? AS_CSTRING(args[1]) : NULL;
#ifdef OWL_HAS_QPDF
    qpdf_data q = qpdf_init();
    qpdf_set_suppress_warnings(q, QPDF_TRUE);
    QPDF_ERROR_CODE rc = qpdf_read(q, path, password);
    if (rc & QPDF_ERRORS) {
        owl_emit_native_error(E_NATIVE_IO_OPEN_FAILURE, "PDFNombreDePages",
                              "path", path,
                              "detail", "PDF illisible, absent ou mot de passe incorrect",
                              NULL);
        qpdf_cleanup(&q);
        return INTEGER_VAL(0);
    }
    int n = qpdf_get_num_pages(q);
    if (n < 0) {
        owl_emit_native_error(E_NATIVE_IO_OPEN_FAILURE, "PDFNombreDePages",
                              "path", path,
                              "detail", "nombre de pages indeterminable",
                              NULL);
        qpdf_cleanup(&q);
        return INTEGER_VAL(0);
    }
    qpdf_cleanup(&q);
    return INTEGER_VAL(n);
#else
    owl_emit_native_error(E_NATIVE_IO_OPEN_FAILURE, "PDFNombreDePages",
                          "path", path,
                          "detail", "support PDF non disponible dans ce build",
                          NULL);
    return INTEGER_VAL(0);
#endif
}

#ifdef OWL_HAS_QPDF
/* Un chemin est "absolu" si qpdf (et l'OS) le resout sans l'ancrer au cwd :
 * POSIX "/...", lecteur Windows "X:...", ou UNC "\\serveur...". Tout le reste
 * est relatif. */
static bool pdf_chemin_est_absolu(const char* c) {
    if (c[0] == '/') return true;                                 /* POSIX */
    if (c[0] == '\\' && c[1] == '\\') return true;               /* UNC \\serveur */
    if (((c[0] >= 'A' && c[0] <= 'Z') || (c[0] >= 'a' && c[0] <= 'z'))
        && c[1] == ':') return true;                             /* lecteur X: */
    return false;
}

/* Neutralise un chemin avant insertion dans l'argv de qpdf (CWE-88).
 * qpdf balaie TOUT l'argv (y compris apres "--") et reinterprete "@fichier"
 * comme une directive argument-file (lecture d'arguments depuis un fichier
 * controle) et "-xxx" comme une option. Un chemin derive d'entree non fiable
 * commencant par '@' ou '-' serait donc detourne. Parade : prefixer "./" tout
 * chemin RELATIF, ce qui le force a etre lu comme un nom de fichier sans en
 * changer la cible ("@foo" -> "./@foo", "-foo" -> "./-foo"). Les chemins
 * absolus et la chaine vide sont laisses intacts. Retour alloue (malloc), a
 * liberer par l'appelant ; NULL si OOM. */
static char* pdf_neutralise_chemin_argv(const char* chemin) {
    size_t len = strlen(chemin);
    if (len == 0 || pdf_chemin_est_absolu(chemin)) {
        char* r = (char*)malloc(len + 1);
        if (r) memcpy(r, chemin, len + 1);
        return r;
    }
    char* r = (char*)malloc(len + 3);
    if (r) { r[0] = '.'; r[1] = '/'; memcpy(r + 2, chemin, len + 1); }
    return r;
}
#endif

/* PDFFusionne(<fichier resultat>, <fichier 1>, <fichier 2> [, ...]) -> booleen.
 * Concatene N fichiers PDF (>= 2) dans l'ordre des arguments vers le fichier
 * resultat. Plancher runtime : au moins un resultat + 2 sources. En cas
 * d'echec (source absente/corrompue, sortie non ecrivable), pose une
 * soft-error (ErreurDetectee = Vrai) et renvoie Faux sans planter. */
static Value fn_pdf_fusionne(int argCount, Value* args) {
    /* Plancher d'arite au runtime : resultat + >= 2 sources (ADR : l'arite
     * minimale d'une variadique n'est pas exprimee au niveau signature). */
    if (argCount < 3) {
        owl_emit_native_error(E_NATIVE_ARG_MISSING, "PDFFusionne",
                              "arg", "au moins un fichier resultat et deux fichiers a fusionner",
                              NULL);
        return BOOL_VAL(false);
    }
    for (int i = 0; i < argCount; i++) {
        if (!IS_STRING(args[i])) {
            owl_emit_native_error(E_NATIVE_ARG_TYPE_MISMATCH, "PDFFusionne",
                                  "arg", (i == 0) ? "1" : "source",
                                  "expected", "chaine",
                                  "actual", "autre",
                                  NULL);
            return BOOL_VAL(false);
        }
    }
    const char* out = AS_CSTRING(args[0]);
#ifdef OWL_HAS_QPDF
    /* argv : qpdf --empty --pages src1 src2 ... -- sortie
     * Taille = 4 fixes (qpdf, --empty, --pages, --) + 1 sortie + N sources + NULL. */
    int nSources = argCount - 1;
    int nArgv = 5 + nSources + 1;
    const char** argv = (const char**)malloc(sizeof(char*) * (size_t)nArgv);
    if (!argv) {
        owl_emit_native_error(E_NATIVE_OUT_OF_MEMORY, "PDFFusionne", NULL);
        return BOOL_VAL(false);
    }
    /* Chemins neutralises (prefixe "./" si relatif) : tableau parallele aux
     * slots de argv portant un chemin, pour pouvoir les free apres le run.
     * N sources + 1 sortie. */
    char** neutres = (char**)malloc(sizeof(char*) * (size_t)(nSources + 1));
    if (!neutres) {
        free(argv);
        owl_emit_native_error(E_NATIVE_OUT_OF_MEMORY, "PDFFusionne", NULL);
        return BOOL_VAL(false);
    }
    int nNeutres = 0;
    int k = 0;
    argv[k++] = "qpdf";
    argv[k++] = "--empty";
    argv[k++] = "--pages";
    bool oom = false;
    for (int i = 1; i < argCount; i++) {
        char* n = pdf_neutralise_chemin_argv(AS_CSTRING(args[i]));
        if (!n) { oom = true; break; }
        neutres[nNeutres++] = n;
        argv[k++] = n;
    }
    if (!oom) {
        argv[k++] = "--";
        char* nOut = pdf_neutralise_chemin_argv(out);
        if (!nOut) oom = true;
        else { neutres[nNeutres++] = nOut; argv[k++] = nOut; argv[k++] = NULL; }
    }
    if (oom) {
        for (int j = 0; j < nNeutres; j++) free(neutres[j]);
        free(neutres);
        free(argv);
        owl_emit_native_error(E_NATIVE_OUT_OF_MEMORY, "PDFFusionne", NULL);
        return BOOL_VAL(false);
    }

    int rc = qpdfjob_run_from_argv(argv);
    for (int j = 0; j < nNeutres; j++) free(neutres[j]);
    free(neutres);
    free(argv);

    /* 0 = succes, 3 = succes avec avertissements, 2 = erreur. */
    bool ok = (rc != qpdf_exit_error);
    if (!ok) {
        owl_emit_native_error(E_NATIVE_IO_OPEN_FAILURE, "PDFFusionne",
                              "path", out,
                              "detail", "fusion impossible : source absente/corrompue ou sortie non ecrivable",
                              NULL);
        return BOOL_VAL(false);
    }
    return BOOL_VAL(true);
#else
    owl_emit_native_error(E_NATIVE_IO_OPEN_FAILURE, "PDFFusionne",
                          "path", out,
                          "detail", "support PDF non disponible dans ce build",
                          NULL);
    return BOOL_VAL(false);
#endif
}

/* ============================================================
 * Registry — wiring des implementations
 *
 * Les donnees de registre (array DEFS, signatures, enums refs) vivent dans
 * stdlib_pdf_defs.c (Qt-free, compile aussi en console). Ici (build GUI
 * uniquement) on injecte les implementations C reelles dans DEFS, AVANT que
 * owl_stdlib.c n'appelle stdlib_pdf_defs_register() : register_module voit
 * alors des .impl non-NULL et prend le chemin d'enregistrement normal
 * (registre byte-identique a l'historique pre-split).
 * ============================================================ */
void stdlib_pdf_impls_wire(void) {
    /* Lifecycle */
    stdlib_pdf_defs_set_impl("iConfigure",           fn_i_configure);
    stdlib_pdf_defs_set_impl("iFenetreAbandon",      fn_i_fenetre_abandon);
    stdlib_pdf_defs_set_impl("iDestination",         fn_i_destination);
    stdlib_pdf_defs_set_impl("iFinImprime",          fn_i_fin_imprime);
    stdlib_pdf_defs_set_impl("iParametrePDF",        fn_i_parametre_pdf);
    stdlib_pdf_defs_set_impl("iParametre",           fn_i_parametre);
    stdlib_pdf_defs_set_impl("iImprimeEtat",         fn_i_imprime_etat);
    stdlib_pdf_defs_set_impl("iImprimeBloc",         fn_i_imprime_bloc);
    stdlib_pdf_defs_set_impl("iCalcul",              fn_i_calcul);
    stdlib_pdf_defs_set_impl("iEtatFondRect",        fn_i_etat_fond_rect);
    stdlib_pdf_defs_set_impl("iEnchainementAjoute",  fn_i_enchainement_ajoute);
    stdlib_pdf_defs_set_impl("iEnchainementImprime", fn_i_enchainement_imprime);
    /* Mise en page */
    stdlib_pdf_defs_set_impl("iMarge",               fn_i_marge);
    stdlib_pdf_defs_set_impl("iSautePage",           fn_i_saute_page);
    stdlib_pdf_defs_set_impl("iSauteLigne",          fn_i_saute_ligne);
    stdlib_pdf_defs_set_impl("iNumPage",             fn_i_num_page);
    stdlib_pdf_defs_set_impl("iLargeurPage",         fn_i_largeur_page);
    stdlib_pdf_defs_set_impl("iHauteurPage",         fn_i_hauteur_page);
    stdlib_pdf_defs_set_impl("iHauteurRestantePage", fn_i_hauteur_restante_page);
    /* Polices + curseur */
    stdlib_pdf_defs_set_impl("iCreePolice",          fn_i_cree_police);
    stdlib_pdf_defs_set_impl("iPolice",              fn_i_police);
    stdlib_pdf_defs_set_impl("iPosX",                fn_i_pos_x);
    stdlib_pdf_defs_set_impl("iPosY",                fn_i_pos_y);
    stdlib_pdf_defs_set_impl("iPosH",                fn_i_pos_h);
    stdlib_pdf_defs_set_impl("iPosV",                fn_i_pos_v);
    stdlib_pdf_defs_set_impl("iLargeurTexte",        fn_i_largeur_texte);
    stdlib_pdf_defs_set_impl("iHauteurTexte",        fn_i_hauteur_texte);
    /* Mesure / conversion */
    stdlib_pdf_defs_set_impl("iLargeurImage",        fn_i_largeur_image);
    stdlib_pdf_defs_set_impl("iHauteurImage",        fn_i_hauteur_image);
    stdlib_pdf_defs_set_impl("iMMVersPica",          fn_i_mm_vers_pica);
    stdlib_pdf_defs_set_impl("iPicaVersMM",          fn_i_pica_vers_mm);
    stdlib_pdf_defs_set_impl("iPoliceDidot",         fn_i_police_didot);
    stdlib_pdf_defs_set_impl("iMagentaTransparent",  fn_i_magenta_transparent);
    stdlib_pdf_defs_set_impl("iSelectPolice",        fn_i_select_police);
    /* Peripheriques */
    stdlib_pdf_defs_set_impl("iListeImprimante",     fn_i_liste_imprimante);
    stdlib_pdf_defs_set_impl("iInfoImprimante",      fn_i_info_imprimante);
    stdlib_pdf_defs_set_impl("iNationImpression",    fn_i_nation_impression);
    /* Texte */
    stdlib_pdf_defs_set_impl("iImprime",             fn_i_imprime);
    stdlib_pdf_defs_set_impl("iImprimeMot",          fn_i_imprime_mot);
    stdlib_pdf_defs_set_impl("iImprimeZone",         fn_i_imprime_zone);
    /* Geometrie */
    stdlib_pdf_defs_set_impl("iLigne",               fn_i_ligne);
    stdlib_pdf_defs_set_impl("iTrait",               fn_i_trait);
    stdlib_pdf_defs_set_impl("iTraitH",              fn_i_trait_h);
    stdlib_pdf_defs_set_impl("iTraitV",              fn_i_trait_v);
    stdlib_pdf_defs_set_impl("iCadre",               fn_i_cadre);
    stdlib_pdf_defs_set_impl("iCadreArrondi",        fn_i_cadre_arrondi);
    stdlib_pdf_defs_set_impl("iEllipse",             fn_i_ellipse);
    /* Image */
    stdlib_pdf_defs_set_impl("iImprimeImage",        fn_i_imprime_image);
    /* Manipulation de PDF externes */
    stdlib_pdf_defs_set_impl("PDFNombreDePages",     fn_pdf_nombre_de_pages);
    stdlib_pdf_defs_set_impl("PDFFusionne",          fn_pdf_fusionne);
    /*  — native cachee pour `Ancetre()` nu dans un champ d'etat
     * surcharge (heritage de modele). Hors registre (nom interne `__`). */
    owl_define_native("__etat_ancetre_champ", fn_etat_ancetre_champ, 0);
}
