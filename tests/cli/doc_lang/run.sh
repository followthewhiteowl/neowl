#!/usr/bin/env bash
# Harnesses boite noire sur le rendu CLI doc (owl explain / list / examples).
# Compile chaque scanner a la volee (gcc) et le lance contre owl.exe :
#   - leak_scan.c           : anti-fuite linguistique FR en --lang en
#   - internal_native_scan.c : anti native-interne dans les voisins
#   - keyword_en_scan.c     : forme EN des fiches keyword du doc HTML
#   - projet_prop_scan.c    : proprietes du bloc Projet dans DSLPROPS (F1)
#   - projet_prop_descen_scan.c : descEN des proprietes Projet (anti-franglais aide EN)
#   - enum_dup_scan.c       : anti-doublon FR+EN valeurs d'enum (owl explain)
#   - enum_accent_dup_scan.c : anti-doublon SANS-ACCENT couleur (owl explain)
#   - date_returntype_scan.c : returnType precis des natives systeme de date
#   - explain_json_lang_scan.c : export JSON de `explain` honore --lang (category/return_type/return_desc)
#   - type_field_nav_scan.c  : champs de types composites navigables F1
#   - collision_crossref_scan.c : renvoi "aussi propriete" sur collision de nom
#   - widget_prop_regression_scan.c : non-regression proprietes widgets (Largeur)
#   - doc_fiches_baseline_stable_scan.c : baseline Nouveautes non polluee
#   - list_scroll_reset_scan.c : reset ascenseur #list au changement de recherche/filtre
#   - widget_style_descen_scan.c : descEN des props Style des widgets (anti-franglais aide EN)
#   - table_seealso_scan.c  : see-also natives Table sur owl explain Table, FR+EN, exclut Tableau*
#   - crossref_pin_scan.c   : lien declaratif fiche->guide epingle (RegexRemplace -> 05_operateurs), CLI texte+JSON
#   - crossref_heuristic_regression_scan.c : non-regression heuristique occurrences (owl explain Projet)
#   - crossref_viewer_parity_scan.c : parite viewer JSON (DATA[] porte le lien fiche->guide)
#   - search_doc_first_scan.c : ranking documentation-first sans filtre (owl search naming/sql)
#   - crossref_pin_st3_sql_scan.c : pin declaratif famille SQL (SQLConnexionOuvre -> 14_sql_connecteurs)
#   - crossref_dslprop_scan.c : extension cross-ref aux fiches propriete DSL (Projet.ActiveAvertissementConventionDeNommage -> 12_prefixes_de_nommage, viewer DSLPROPS)
#   - projet_naming_backlink_scan.c : back-link guide->fiche (12_prefixes_de_nommage -> owl explain Projet)
#   - projet_example_scan.c : exemple commente Projet (FenetreDemarrage + ActiveAvertissementConventionDeNommage) dans 24_projet.md
#   - widget_member_sort_lang_scan.c : tri language-aware des proprietes/evenements de la fiche d'un controle (ordre EN coherent)
#   - category_filter_lang_scan.c : libelles de categorie language-aware (catEN du dump + rendu filtres/tag/groupes, volet #265)
#   - guide_lang_scan.c     : guides bilingues (GUIDES titleEN/mdEN par stem + anti-doublon .en + bandeau de repli EN, volet #300)
#   - cli_learn_lang_scan.c : cablage EN du CLI documentaire (owl learn/primer servent EMBEDDED_PUBLIC_DOCS_EN sous --lang en, FR inchange, compte de fiches stable )
#   - guide_nav_en_scan.c   : entree de navigation d'un guide cherchable par son titre EN (champ "en" absent aujourd'hui, support #389 regression post-1.5.0)
#   - category_filter_lang_scan.c etendu : paires catEN manquantes pour categories de constantes/enums (Affichage, Clavier, Apprentissage automatique, Primitifs, Reference, FormatNombre/Numerique/Monetaire, Temporel, Constantes diverses)
#   - examples_en_translate_scan.c : code des exemples traduit en EN canon via owl_translate (symboles EN presents/FR absents, commentaires ET libelles d'assertion FR retires, litteraux-valeur conserves), TEXTE+JSON sur 2 natives, non-regression FR stricte. SUPERSEDE examples_json_lang_scan.c (, retire) :  servait scenarios:[]+note sous --lang en,  sert desormais le code traduit -- contrat inverse, l'ancien scanner etait devenu faux.
#   - displaymask_saisie_desc_scan.c : la desc de ..MasqueAffichage du champ Saisie couvre les trois types temporels (Date/Heure/Duree) avec un exemple par type et oriente vers FormatNombre/FormatMonetaire pour le numerique/monetaire (plus de "que des dates", support #380)
#   - search_exact_match_rank_scan.c : panel de non-regression du ranking (symboles exacts deja en tete, FR) + cas a corriger (owl search colonne -> champ Colonne hors top-3) + symetrie FR/EN (colonne vs column), residuel / (support #308)
#   - table_html_colonne_scan.c : aide HTML du champ Table (DATA[]) porte le see-also vers la fiche Colonne + un exemple de declaration de colonne ; plus de propriete bidon CouleurTexte ; sync CLI owl explain Table (PoliceCouleur) (support #308)
#   - novelties_property_plan_scan.c (, re-scope ) : la propriete de widget ..Plan/..Plane reste enumeree + navigable bilingue dans DSLPROPS de l'aide HTML (assertion "nouveaute" retiree : Plan desormais dans la baseline 1.10.0, cf.  ; support #439)
#   - owl_doc_html_script_safe_scan.c : l'aide HTML generee ne contient qu'UN `</script` (region injectee script-safe, '<'-><) ; empeche qu'une chaine du registry (ex. exemple HTMLVersTexte) ferme le <script> inline et vide la liste de symboles
#   - canevas_surrendu_event_scan.c : l'evenement surRendu/onRender du Champ Canevas est present dans la section events_widget de --vscode-data (kind Canevas itere par l'export, completion/coloration plugin)
#   - dslprop_explain_resolvable_scan.c : les 7 kinds DSL EXTRA (ServiceREST/OperationHTTP/CelluleTable/blocEtat/LibelleEtat/ImageEtat/CodeBarresEtat) resolvent par `owl explain` (cle ASCII) avec fiche utile, affichent leur forme canon accentuee dans la sortie, et portent une entree ancree dans DATA[] (index F1), pas seulement de la prose DSLPROPS (support #453 ; couverture argument accentue via cmd.exe hors scope, cf. )
#   - rename_verbeux_repertoire_scan.c (, ) : verrou RED->GREEN du rename verbeux famille repertoire — les 15 formes FR/EN cibles (fRepertoire*/fXxxDirectory*, fDeplaceFichier/fMoveFile) resolvent par `owl explain` avec leur forme canon accentuee, et les 15 anciennes formes courtes (fRep*/fXxxDir*, fDeplace/fMove) ont disparu
#   - learn_crossref_cli_scan.c : `owl learn <fiche>` reecrit les cross-refs fiche->fiche (`24_projet.md`, `[texte](NN_slug.md)`) vers la commande tapable `owl learn <alias>` — plus de renvoi vers un fichier .md introuvable sur disque (CLI-only, sources .md inchangees ; support #461)
#   - type_methods_explain_scan.c : `owl explain <Type composé>` liste les METHODES du type (methodes pures via owl_register_method, invisibles de print_methods_for_type) en plus des proprietes — section « Methodes » + formes .Ouvre/.Cherche/.Lit/.Ferme en texte, cle "methods" en --json (FichierDisque)
#
# Usage:
#   ./run.sh                 # utilise ./build/owl.exe (racine repo)
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si tous les scanners passent, 1 sinon.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL — lance 'make' d'abord"
    exit 2
fi

SCANS="leak_scan internal_native_scan keyword_en_scan projet_prop_scan projet_prop_descen_scan enum_dup_scan enum_accent_dup_scan date_returntype_scan explain_json_lang_scan type_field_nav_scan collision_crossref_scan widget_prop_regression_scan doc_fiches_baseline_stable_scan list_scroll_reset_scan widget_style_descen_scan table_seealso_scan crossref_pin_scan crossref_heuristic_regression_scan crossref_viewer_parity_scan search_doc_first_scan crossref_pin_st3_sql_scan crossref_dslprop_scan projet_naming_backlink_scan projet_example_scan widget_member_sort_lang_scan category_filter_lang_scan guide_lang_scan cli_learn_lang_scan guide_nav_en_scan examples_en_translate_scan displaymask_saisie_desc_scan search_exact_match_rank_scan table_html_colonne_scan novelties_property_plan_scan owl_doc_html_script_safe_scan canevas_surrendu_event_scan dslprop_explain_resolvable_scan rename_verbeux_repertoire_scan type_methods_explain_scan learn_crossref_cli_scan"

TMPD="$(mktemp -d "${TMPDIR:-/tmp}/owl_doclang.XXXXXX")"
trap 'rm -rf "$TMPD"' EXIT

# --- Cache du rendu --dump-doc-html -----------------------------------------
# 18 des 37 scanners reclament `owl --dump-doc-html <template>` sur le MEME
# template, chacun reconstruisant un output identique (~7 Mo deterministes dont
# la traduction EN de tous les exemples, le poste dominant du rendu). On le
# genere UNE fois ici et on le sert via un shim compile (owl_doc_cache_wrap) :
# un .exe, pas un script, pour que le _popen des scanners le lance aussi bien
# sous cmd.exe que sous sh. Le shim relaie toute autre commande au vrai owl.
# NB : on ne parallelise PAS les scanners — la batterie (run_all_checks) tourne
# deja ses checks en -j6 ; un second etage de parallelisme ici oversouscrirait
# coeurs et memoire (N owl concurrents) et ferait flaker les voisins sensibles
# au timing (OOM). Le gain vient de la suppression des rendus redondants.
SCANOWL="$OWL"
export OWL_DOC_CACHE_REAL="$OWL"
if gcc -O0 -o "$TMPD/owlwrap.exe" "$ROOT/owl_doc_cache_wrap.c" 2>/dev/null \
   && "$OWL" --dump-doc-html "$OWL_ROOT/docs/reference/_owl-doc-template.html" \
        > "$TMPD/doc.cache" 2>/dev/null \
   && [ -s "$TMPD/doc.cache" ]; then
    export OWL_DOC_CACHE_FILE="$TMPD/doc.cache"
    SCANOWL="$TMPD/owlwrap.exe"
fi
# Repli transparent : si compilation du shim ou generation du cache echoue,
# SCANOWL reste le vrai owl (sans OWL_DOC_CACHE_FILE -> aucun rendu economise,
# mais le check reste correct).

rc=0
for scan in $SCANS; do
    BIN="$ROOT/$scan.exe"
    gcc -O0 -Wall -o "$BIN" "$ROOT/$scan.c" || {
        echo "cli_doc_lang: echec compilation $scan.c"
        exit 2
    }
    "$BIN" "$SCANOWL" || rc=1
    rm -f "$BIN"
done

exit $rc
