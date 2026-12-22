#!/usr/bin/env bash
# Harnais boite noire pour `owl dev` -- garde de robustesse : reload (swap
# d'executeur) pendant que des flux SSE sont EN VOL.
#
# Ce test NE verrouille PAS la famine (cf. tests/cli/dev_famine_sse/run.sh,
# c'est LE critere) -- il verrouille que le mecanisme de reload d'owl dev
# (recompilation -> swap d'executeur, src/owl_dev.c::reload_recompile) ne
# CRASHE PAS et continue de servir quand des requetes de flux sont encore
# ouvertes au moment du swap. C'est exactement la zone que H2 (retention du
# jeton par le reacteur a travers un reload -- UAF si l'ancien executeur est
# libere trop tot) et H3 (data-race sur g_routes pendant le reload) de la
# Decision AFFINEE visent a fermer.
#
# NB : ce scenario PASSE DEJA AUJOURD'HUI (owl dev couvre un chemin
# synchrone sur -- `attend` -- avant le fix de couche 2 ; le reload
# synchrone ne touche a aucun executeur async). Il ne devient un verrou
# reellement mordant qu'apres l'activation de l'async en owl dev (fix
# implementer) -- c'est une garde de non-regression posee EN AMONT du
# changement risque, pas un rouge attendu. Si la toolchain le permet,
# lancer ce meme harnais sous un binaire ASan est la verification la plus
# mordante contre un UAF silencieux ; en smoke (sans ASan), kill -0 + reponse
# post-reload + event SSE constatent deja l'absence de crash observable.
#
# Fixture : reutilise tests/internal_fixtures/cli_dev_famine/ (meme route
# flux qui boucle AVANT son 1er FluxÉcrit -- le worker reste tenu en vol
# pendant toute la fenetre de mutation/reload). Copiee dans un repertoire
# temporaire jetable : on ne mute jamais un fichier commite (meme discipline
# que tests/cli/dev_resilience_compile_error/run.sh).
#
# Sequence :
#   1. owl dev monte, 2. N flux SSE ouverts de fond (restent en vol),
#   3. mutation du .owl surveille PENDANT que les flux tournent encore,
#   4. attente du cycle watch+recompile, 5. verifications :
#      - le process survit (kill -0)
#      - un GET sur le montage statique repond 200 APRES le reload
#      - /__owl_dev/reload a bien pousse `event: reload` pendant la fenetre
#
# Usage:
#   ./run.sh
#   OWL_BIN=/path/to/owl.exe ./run.sh
#
# Exit code : 0 si la garde tient (vert), 1 si rouge (crash ou divergence),
# 2 si owl.exe/fixture introuvable.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OWL_ROOT="$(cd "$ROOT/../../.." && pwd)"

# shellcheck source=tests/cli/serve/_lib.sh
. "$ROOT/../serve/_lib.sh"

OWL="${OWL_BIN:-$OWL_ROOT/build/owl.exe}"
if [ ! -f "$OWL" ]; then
    echo "owl.exe introuvable: $OWL -- lance 'make' d'abord"
    exit 2
fi

FIXT_SRC_DIR="$OWL_ROOT/tests/internal_fixtures/cli_dev_famine"
if [ ! -d "$FIXT_SRC_DIR" ]; then
    echo "fixture introuvable: $FIXT_SRC_DIR"
    exit 2
fi

NB_FLUX=4
PORT="${OWL_DEV_TEST_PORT:-19827}"

WORKDIR="$(mktemp -d)"
cp -r "$FIXT_SRC_DIR"/. "$WORKDIR/"
FICHIER="service_famine_dev.owl"

RC_GLOBAL=1
SERVEUR_PID=""
SSE_PIDS=()
RELOAD_PID=""
OUT="$(mktemp)"
RELOAD_OUT="$(mktemp)"

teardown() {
    for p in "${SSE_PIDS[@]:-}"; do
        [ -n "$p" ] && kill -9 "$p" 2>/dev/null
    done
    [ -n "$RELOAD_PID" ] && kill -9 "$RELOAD_PID" 2>/dev/null
    if [ -n "$SERVEUR_PID" ] && kill -0 "$SERVEUR_PID" 2>/dev/null; then
        kill -9 "$SERVEUR_PID" 2>/dev/null
    fi
    wait 2>/dev/null
    rm -f "$OUT" "$RELOAD_OUT"
    rm -rf "$WORKDIR"
}
trap teardown EXIT

(cd "$WORKDIR" && OWL_VM_THREADS=4 "$OWL" dev "$FICHIER" --port "$PORT") > "$OUT" 2>&1 &
SERVEUR_PID=$!

serve_wait_mount "$OUT" "" "$SERVEUR_PID"
case $? in
    0) STATE="monte"   ;;
    1) STATE="sorti"   ;;
    *) STATE="timeout" ;;
esac

if [ "$STATE" != "monte" ]; then
    CONTENU="$(cat "$OUT")"
    if echo "$CONTENU" | grep -qi "Usage : owl <commande>"; then
        echo "dev_reload_sous_flux: RED (BONNE raison -- 'owl dev' commande inconnue, pas encore implementee)"
    else
        echo "dev_reload_sous_flux: RED (serveur non monte, etat=$STATE)"
    fi
    echo "--- sortie 'owl dev' ---"
    echo "$CONTENU"
    exit 1
fi

BASE="http://127.0.0.1:$PORT"

# N flux SSE de fond : la route boucle AVANT son 1er FluxÉcrit, le worker
# reste tenu EN VOL pendant toute la fenetre de mutation/reload ci-dessous.
# --max-time genereux (60 s) : les clients doivent rester connectes pendant
# TOUT le drain (cf. dimensionnement du poll reload plus bas).
for i in $(seq 1 "$NB_FLUX"); do
    curl -s -N --max-time 60 "$BASE/api/flux" > /dev/null 2>&1 &
    SSE_PIDS+=("$!")
done

# Connexion SSE de fond vers le canal de reload, capturee pour verifier que
# `event: reload` est bien pousse pendant la fenetre de mutation. --max-time
# doit OUTLIVRE l'evenement : le drain avant reload est GIL-serialise sur les
# NB_FLUX boucles de la fixture famine (~2,5 s chacune, cf. dev_famine_sse) +
# la recompile, soit ~15-21 s mesures en isolation, davantage sous la charge
# pleine de la batterie (-j6 sature les coeurs). 60 s laisse une marge franche.
curl -s -N --max-time 60 "$BASE/__owl_dev/reload" > "$RELOAD_OUT" 2>&1 &
RELOAD_PID=$!

# Laisse les flux et le canal de reload s'etablir avant de muter.
sleep 0.5

# Mutation du fichier surveille PENDANT que les flux SSE sont encore en vol
# (worker tenu) -- declenche recompile + swap d'executeur.
cat >> "$WORKDIR/$FICHIER" <<'EOF'
// mutation de test (fix/2585) : ajout inerte, declenche un reload valide
EOF

# Horodatage de la mutation : les deux deadlines ci-dessous sont ANCREES ici,
# pas sur la fin du poll statique. Raison (mesure ) : le statique
# repond 200 TOT -- avant meme que le thread de watch ne prenne exec_mx, l'ancien
# executeur sert encore. Ancrer le poll reload sur ce 200 precoce ouvrait une
# fenetre qui se fermait AVANT la poussee reelle de l'evenement (~15-21 s apres
# mutation). On mesure donc tout depuis la mutation.
MUT_TS=$SECONDS

# Laisse le temps au polling mtime (~250 ms annonce) de detecter + recompiler
# + pousser `event: reload`, PENDANT que les flux SSE sont toujours ouverts.
# Le drain du pool avant reload est GIL-serialise sur les NB_FLUX boucles de la
# fixture (~2,5 s chacune) + recompile : ~15-21 s en isolation, plus sous charge.
# Deadline large (50 s depuis la mutation) plutot qu'un essai unique.
OK_SURVIT=0
OK_STATIQUE=0
CODE_STATIQUE="000"
DEADLINE=$((MUT_TS + 50))
while [ $SECONDS -lt $DEADLINE ]; do
    if ! kill -0 "$SERVEUR_PID" 2>/dev/null; then
        break
    fi
    CODE_STATIQUE="$(curl -s -o /dev/null --max-time 2 -w '%{http_code}' "$BASE/api/static/rain.js" 2>/dev/null)"
    if [ "$CODE_STATIQUE" = "200" ]; then
        OK_STATIQUE=1
        break
    fi
    sleep 0.5
done

kill -0 "$SERVEUR_PID" 2>/dev/null && OK_SURVIT=1

# L'evenement de reload est DECOUPLE du poll statique ci-dessus : le design
# swap-safe attend la quiescence des emprunts des flux en vol (rendus au 1er
# FluxÉcrit de chaque requete) avant de pousser `event: reload`, alors que le
# statique (hors pool de flux) peut deja repondre 200 bien avant (ancien
# executeur, avant prise d'exec_mx par le watch). Sur la fixture de famine
# (boucle 40M iterations AVANT son 1er ecrit, GIL-serialisee sur NB_FLUX flux),
# l'emprunt reste tenu ~15-21 s -- poll ANCRE SUR LA MUTATION, borne large
# (50 s), plutot qu'un essai unique juste apres le poll statique.
OK_RELOAD_EVENT=0
RELOAD_DEADLINE=$((MUT_TS + 50))
while [ $SECONDS -lt $RELOAD_DEADLINE ]; do
    if grep -q "event: reload" "$RELOAD_OUT" 2>/dev/null; then
        OK_RELOAD_EVENT=1
        break
    fi
    sleep 0.5
done

if [ "$OK_SURVIT" = "1" ] && [ "$OK_STATIQUE" = "1" ] && [ "$OK_RELOAD_EVENT" = "1" ]; then
    RC_GLOBAL=0
    RAISON="VERT -- le process survit au reload pendant flux en vol, le statique repond 200 apres, event: reload pousse (code_statique=$CODE_STATIQUE)"
else
    RAISON="ROUGE -- survit=$OK_SURVIT statique_200=$OK_STATIQUE (code=$CODE_STATIQUE) reload_event=$OK_RELOAD_EVENT"
fi

for p in "${SSE_PIDS[@]}"; do
    kill -9 "$p" 2>/dev/null
done
SSE_PIDS=()
[ -n "$RELOAD_PID" ] && kill -9 "$RELOAD_PID" 2>/dev/null
RELOAD_PID=""

echo "--- sortie 'owl dev' ---"
cat "$OUT"

echo "dev_reload_sous_flux: RESULT: $([ "$RC_GLOBAL" = "0" ] && echo GREEN || echo RED) ($RAISON)"
exit $RC_GLOBAL
