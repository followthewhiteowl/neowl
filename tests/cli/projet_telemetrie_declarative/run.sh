#!/usr/bin/env bash
# Harnais boite noire : activation DECLARATIVE de la telemetrie dans le
# bloc PROPRIETES de projet.owl (, follow-up  surface
# langage par code : TelemetrieConfigure/TelemetrieActive).
#
# Syntaxe verrouillee : forme GROUPEE par litteral composite inline,
# miroir strict de FormatNombre/FormatMonetaire (/) :
#   Télémétrie = { Serveur = "...", Service = "...", Activée = Vrai, ... }
#
# Feature livree (implementer) : le champ Télémétrie est au catalogue
# Projet, l'auto-configure/auto-active au lancement et l'auto-flush au
# teardown fonctionnent. Ce harnais verrouille desormais le comportement
# VERT comme garde anti-regression (pas un rouge TDD pre-impl).
#
# Trois cas :
#   - case_active            : config + Activée = Vrai -> active la
#                               télémétrie au lancement SANS appel natif,
#                               expose la config en cascade
#                               (MonApp..Télémétrie..Serveur), et atteint le
#                               teardown sans incident. GREEN attendu.
#   - case_defaut             : aucun bloc Télémétrie déclaré -> le défaut
#                               OFF (TélémétrieEstActive() = Faux) reste
#                               préservé. GREEN attendu (déjà vrai depuis
#                               , documente la non-régression).
#   - case_coherence_native   : config + Activée = Vrai, puis bascule
#                               manuelle Désactive()/Active() après le
#                               démarrage déclaratif -> ne doit pas casser
#                               l'état (pas de double-init cassant).
#                               GREEN attendu.
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si les 3 cas sont verts avec les PASS attendus, 1 sinon
# (garde anti-régression réelle : toute cassure future de l'activation
# déclarative, du défaut OFF ou de la cohérence native fait rougir ce
# harnais).

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

OWL_BIN="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"

if [ ! -x "$OWL_BIN" ] && [ ! -f "$OWL_BIN" ]; then
    echo "projet_telemetrie_declarative: ERROR owl.exe introuvable: $OWL_BIN" >&2
    exit 1
fi

FAIL=0

# --- case_active : activation déclarative, config en cascade, teardown OK ---
out_active="$("$OWL_BIN" "$ROOT/case_active" 2>&1)"
rc_active=$?
if [ "$rc_active" = "0" ] \
    && ! printf '%s' "$out_active" | grep -q "FAIL:" \
    && printf '%s' "$out_active" | grep -q "PASS: Activée = Vrai au lancement du projet active la télémétrie sans appel natif" \
    && printf '%s' "$out_active" | grep -q "PASS: la configuration déclarée est lisible en cascade" \
    && printf '%s' "$out_active" | grep -q "PASS: teardown atteint sans incident avec la télémétrie active"; then
    echo "projet_telemetrie_declarative_active: RESULT: GREEN (activation déclarative + cascade + teardown OK)"
else
    echo "projet_telemetrie_declarative_active: RESULT: RED (rc=$rc_active, attendu=0 avec les 3 PASS)"
    echo "  --- sortie ---"
    printf '%s\n' "$out_active" | sed 's/^/  /'
    FAIL=1
fi

# --- case_defaut : défaut OFF déjà vrai aujourd'hui -> GREEN ---
out_defaut="$("$OWL_BIN" "$ROOT/case_defaut" 2>&1)"
rc_defaut=$?
if [ "$rc_defaut" = "0" ] \
    && ! printf '%s' "$out_defaut" | grep -q "FAIL:" \
    && printf '%s' "$out_defaut" | grep -q "PASS: sans bloc Télémétrie déclaré"; then
    echo "projet_telemetrie_declarative_defaut: RESULT: GREEN (défaut OFF toujours préservé)"
else
    echo "projet_telemetrie_declarative_defaut: RESULT: RED (rc=$rc_defaut, attendu=0 avec PASS)"
    echo "  --- sortie ---"
    printf '%s\n' "$out_defaut" | sed 's/^/  /'
    FAIL=1
fi

# --- case_coherence_native : bascule manuelle apres activation declarative ---
out_coherence="$("$OWL_BIN" "$ROOT/case_coherence_native" 2>&1)"
rc_coherence=$?
if [ "$rc_coherence" = "0" ] \
    && ! printf '%s' "$out_coherence" | grep -q "FAIL:" \
    && printf '%s' "$out_coherence" | grep -q "PASS: activation déclarative initiale observable" \
    && printf '%s' "$out_coherence" | grep -q "PASS: Désactive() après activation déclarative coupe bien l'état" \
    && printf '%s' "$out_coherence" | grep -q "PASS: Active() réarme la télémétrie après désactivation manuelle, sans casser l'état déclaratif"; then
    echo "projet_telemetrie_declarative_coherence_native: RESULT: GREEN (coexistence déclaratif + natives runtime OK)"
else
    echo "projet_telemetrie_declarative_coherence_native: RESULT: RED (rc=$rc_coherence, attendu=0 avec les 3 PASS)"
    echo "  --- sortie ---"
    printf '%s\n' "$out_coherence" | sed 's/^/  /'
    FAIL=1
fi

exit $FAIL
