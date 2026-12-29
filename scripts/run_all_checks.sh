#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
# Batterie de controles de la cible `all` du Makefile.
#
# Deux modes :
#   (defaut)      arret au premier echec, exit != 0. Comportement historique,
#                 celui sur lequel s'appuient les hooks et la boucle de dev.
#   --keep-going  execute TOUS les controles independants et rend un
#                 recapitulatif final. Exit != 0 s'il reste un rouge.
#                 Equivalent : OWL_KEEP_GOING=1 dans l'environnement.
#
# Options :
#   --only=id1,id2  ne joue que ces controles ; les autres sont rapportes
#                   FILTRE (non mesures), jamais verts. Sert a rejouer un
#                   rouge seul avant de conclure : un build concurrent
#                   produit regulierement de faux rouges.
#   --skip=id1,id2  filtre inverse : joue tout SAUF ces controles. Sert a la
#                   boucle de dev (`make quick`), qui ecarte les deux
#                   controles longs. Inverse volontaire d'--only : un
#                   controle ajoute demain entre d'office dans la boucle
#                   rapide, au lieu d'y etre oublie en silence.
#   --list          liste les identifiants de controle et leur besoin.
#
# Pourquoi : en fail-fast, un rouge en cache 21 autres. Un rouge
# etranger a un chantier suffisait a rendre toute campagne de mesure
# ininterpretable, sans que rien ne l'indique — on a clos des tickets a tort
# sur cette base.
#
# Dependances entre controles : une seule est reelle, le build. Tout le reste
# est read-only (soit sur les sources, soit sur le binaire fraichement
# construit) et n'ecrit que dans build/. Les controles source-only tournent
# donc MEME si le build echoue ; les autres sont rapportes NON EXECUTE —
# jamais verts. C'est la difference entre un rapport et un piege.

set -u

BUILDDIR="${OWL_BUILDDIR:-build}"
CMAKE_BIN="${OWL_CMAKE:-cmake}"
LOGDIR="$BUILDDIR/logs"

# Suffixe executable : .exe sur Windows (MSYS/MinGW), vide sur Linux/macOS.
#  : la batterie tourne aussi sur WSL2 Linux (echappe la taxe antivirus
# Windows ~8 s/spawn, ). Un SEUL run_all_checks pour les deux plateformes.
# Sur Windows, uname renvoie MINGW*/MSYS* -> EXE=.exe -> comportement inchange.
case "$(uname -s 2>/dev/null)" in
    MINGW*|MSYS*|CYGWIN*|*NT*) EXE=".exe" ;;
    *)                        EXE="" ;;
esac
OWL="./$BUILDDIR/owl$EXE"

# Timeout dur par controle. Un test cli-serve/dev qui attend un
# serveur mort attendait a l'infini -> batterie BLOQUEE (~1 h perdue, serveurs
# orphelins). Chaque controle tourne desormais sous `timeout` : depassement =
# controle tue (SIGTERM puis SIGKILL apres --kill-after), marque TIMEOUT, la
# batterie CONTINUE.
#
# Budget MESURE (build/checks_history.tsv, ~3300 passes). Controle legitime le
# plus long jamais observe : ~1674 s (compiler-tests sous forte charge), ~1650 s
# (cli-serve-debug-dap / cli-webservice-demarrage qui attendent de vrais timers
# SSE/debug). Les vrais hangs (serveur mort) montent a 19000-82000 s. 3000 s
# laisse ~1,8x de marge au-dessus du plus long legitime et tue tout hang bien
# avant qu'il ne coute une heure. Surchargeable globalement (OWL_CHECK_TIMEOUT)
# et par-controle (8e champ de reg()).
CHECK_TIMEOUT="${OWL_CHECK_TIMEOUT:-3000}"
CHECK_KILL_AFTER="${OWL_CHECK_KILL_AFTER:-10}"

# Les commandes des controles tournent sous `timeout ... bash -c`, donc dans un
# SOUS-SHELL qui n'herite QUE des variables EXPORTEES. Elles referencent
# $OWL/$BUILDDIR/$CMAKE_BIN (et $PWD, auto-pose par bash). check_snapshot est une
# FONCTION du script -> export -f plus bas, apres sa definition.
export OWL BUILDDIR CMAKE_BIN EXE

# PARALLEL=1 (defaut) : ordonnanceur parallele borne, semantique keep-going
# (tous les rouges + recapitulatif final, exit != 0 s'il reste un rouge).
# --fail-fast : repli SERIE historique (arret au premier rouge), toujours
# fonctionnel pour qui veut le stop-net. Le contrat sur lequel s'appuient hooks
# et boucle de dev est « exit != 0 des qu'un controle casse » — tenu dans les
# deux modes.
PARALLEL=1
ONLY=""
SKIP=""
[ "${OWL_KEEP_GOING:-1}" = "0" ] && PARALLEL=0
for arg in "$@"; do
    case "$arg" in
        --keep-going|-k) PARALLEL=1 ;;
        --fail-fast)     PARALLEL=0 ;;
        --only=*)        ONLY=",${arg#--only=}," ;;
        --skip=*)        SKIP=",${arg#--skip=}," ;;
        --list)          ONLY="__list__" ;;
        *) echo "usage: $0 [--keep-going|--fail-fast] [--only=id1,id2] [--skip=id1,id2] [--list]" >&2; exit 2 ;;
    esac
done
#  : l'ordonnanceur parallele utilise `wait -n -p` (bash >= 5.1). Sur un
# bash plus ancien (ex. macOS ship 3.2 ; ce depot est exporte public cross-platform)
# on retombe en SERIE plutot que d'echouer sur une option inconnue. On garde la
# semantique keep-going (un rouge ne doit pas en cacher d'autres, ) : seul
# le parallelisme est perdu, pas la completude du rapport.
SERIAL_KEEP_GOING=0
if [ "$PARALLEL" = "1" ] && \
   { [ "${BASH_VERSINFO[0]:-0}" -lt 5 ] || \
     { [ "${BASH_VERSINFO[0]:-0}" -eq 5 ] && [ "${BASH_VERSINFO[1]:-0}" -lt 1 ]; }; }; then
    echo "[run_all_checks] bash ${BASH_VERSINFO[0]:-?}.${BASH_VERSINFO[1]:-?} < 5.1 : ordonnanceur parallele indisponible (wait -n -p), repli serie keep-going." >&2
    PARALLEL=0
    SERIAL_KEEP_GOING=1
fi
# keep-going est implicite en parallele ; en serie --fail-fast on s'arrete net,
# sauf le repli bash-ancien ci-dessus qui conserve keep-going.
if [ "$PARALLEL" = "1" ]; then KEEP_GOING=1; else KEEP_GOING=$SERIAL_KEEP_GOING; fi
# Bornes de l'ordonnanceur, surchargeables pour le diagnostic / la CI.
JOBS="${OWL_SCHED_JOBS:-6}"
PORT_BASE="${OWL_SCHED_PORT_BASE:-20480}"
PORT_STRIDE="${OWL_SCHED_PORT_STRIDE:-20}"

# ----------------------------------------------------------
# Table des controles.
#
# reg <id> <besoin> <soft> <log> <banniere> <indice> <commande>
#
#   besoin : none = source-only (survit a un build casse)
#            bin  = requiert build/owl.exe
#            lsp  = requiert build/owl-lsp-test$EXE (optionnel -> SKIP)
#            dap  = requiert build/owl-dap-test$EXE (optionnel -> SKIP)
#   soft   : 1 = avertissement non bloquant (n'empeche pas le vert global)
# ----------------------------------------------------------
# Comparaison INSENSIBLE aux fins de ligne ET aux 4 metriques de rendu font-
# dependantes. Le golden est versionne en LF ; `owl --vscode-data`
# sort en CRLF sur Windows (stdout mode texte) et en LF sur musl/Linux. Un `cmp`
# binaire rendait le verdict dependant de l'OS qui a genere le golden (latent,
# contraire au determinisme OWL). De plus, minWidth/minHeight/floorFontPt/
# optionSpacing sont des mesures de layout qui dependent des polices systeme
# (ex. minWidth 50 sur Windows vs 49 sur musl sans police) : non reproductibles
# cross-platform. On neutralise le CR ET ces 4 valeurs (sentinelle 0) des DEUX
# cotes avant comparaison, comme le harnais catalog (run_compiler_tests.sh).
snapshot_norm() {
    tr -d '\r' | sed \
        -e 's/"minWidth":[^,}]*/"minWidth":0/g' \
        -e 's/"minHeight":[^,}]*/"minHeight":0/g' \
        -e 's/"floorFontPt":[^,}]*/"floorFontPt":0/g' \
        -e 's/"optionSpacing":[^,}]*/"optionSpacing":0/g'
}
export -f snapshot_norm
check_snapshot() {
    local tmp="$BUILDDIR/registry_snapshot.tmp.json" rc=0
    "$OWL" --vscode-data > "$tmp.raw" 2>/dev/null || rc=1
    snapshot_norm < "$tmp.raw" > "$tmp"
    snapshot_norm < tools/registry_snapshot.json | cmp -s - "$tmp" || rc=1
    rm -f "$tmp" "$tmp.raw"
    return $rc
}
export -f check_snapshot   # appelee via `bash -c` (sous timeout) -> sous-shell

# Sweep des serveurs orphelins (, volet 2).
#
# `timeout` tue le process BASH du controle, mais son enfant `owl.exe serve`/`dev`
# est un process Windows NATIF : les groupes de process msys ne propagent pas
# proprement le signal, et le `trap cleanup` du harnais ne se declenche pas sur
# SIGKILL. Resultat : serveur orphelin qui survit et VERROUILLE les builds
# suivants ("Permission denied" de lld-link). On balaie donc les owl.exe dont
# l'IMAGE vit dans build/ (jamais filtre sur le seul nom : une copie hors build/
# ne tient aucun lock et ne doit pas tomber). Meme logique que
# .claude/hooks/stop_owl_before_make.sh. Name 'owl' EXACT : owl-lsp/owl-dap
# (demons, binaires distincts) ne sont pas touches.
sweep_owl_servers() {
    command -v powershell >/dev/null 2>&1 || return 0
    local win=""
    command -v cygpath >/dev/null 2>&1 && win=$(cygpath -w "$PWD/$BUILDDIR" 2>/dev/null)
    [ -z "$win" ] && return 0
    powershell -NoProfile -Command "\$racine='${win%\\}\\'; Get-Process -Name 'owl' -ErrorAction SilentlyContinue | Where-Object { \$img=\$null; try { \$img=\$_.Path } catch {}; \$img -and \$img.StartsWith(\$racine, [System.StringComparison]::OrdinalIgnoreCase) } | Stop-Process -Force -ErrorAction SilentlyContinue" >/dev/null 2>&1
}

# Lance la commande d'un controle sous timeout dur, sortie -> $2.
# Retour : 0 succes ; 124 TIMEOUT (tue apres budget) ; autre = echec commande.
# Sur TIMEOUT, sweep des owl.exe orphelins de build/ (le process bash est mort
# mais un owl.exe serve/dev natif peut avoir orphane).
run_check_cmd() {   # $1=idx  $2=logpath
    local idx="$1" log="$2" budget="${CHK_BUDGET[$1]:-$CHECK_TIMEOUT}" rc=0
    timeout --kill-after="${CHECK_KILL_AFTER}s" "${budget}s" \
        bash -c "${CHK_CMD[$idx]}" > "$log" 2>&1 || rc=$?
    # 124 = tue par SIGTERM au budget ; 137 = 128+9, tue par SIGKILL (--kill-after)
    # quand le SIGTERM a ete ignore. Les deux = hang -> on normalise en 124.
    if [ "$rc" = "124" ] || [ "$rc" = "137" ]; then
        printf '\n[run_all_checks] controle %s TUE apres %s s (timeout dur = hang probable : serveur non-repondant ?).\n' \
            "${CHK_ID[$idx]}" "$budget" >> "$log"
        sweep_owl_servers
        return 124
    fi
    return "$rc"
}

CHK_ID=(); CHK_NEED=(); CHK_SOFT=(); CHK_LOG=(); CHK_BAN=(); CHK_HINT=(); CHK_CMD=(); CHK_BUDGET=()
reg() {
    CHK_ID+=("$1"); CHK_NEED+=("$2"); CHK_SOFT+=("$3"); CHK_LOG+=("$4")
    CHK_BAN+=("$5"); CHK_HINT+=("$6"); CHK_CMD+=("$7")
    # 8e champ optionnel : budget timeout par-controle (s). Absent -> defaut global.
    CHK_BUDGET+=("${8:-$CHECK_TIMEOUT}")
}

# EN TETE, et source-only, pour deux raisons.
#
# 1. Un hook casse ne casse pas un test : il casse tous les agents a la fois,
#    avec des symptomes qui ne pointent jamais vers lui ( : un defaut
#    de hook chasse des semaines comme un segfault reseau). Son verdict ne doit
#    donc pas etre gate sur un build vert — d'ou `none`.
# 2. Le dernier cas du fichier n'est pas un dry-run : il lance de vrais process
#    owl* depuis build/ et verifie que le hook tue ceux de build/ SEULEMENT.
#    Ici c'est inoffensif : la batterie est lancee par un make, donc le hook a
#    deja tue ces process une seconde plus tot — le cas ne fait que repeter un
#    geste deja pose. Place plus loin, il tuerait le owl-lsp.exe que VSCode a
#    respawn pendant les minutes de build. Les controles sont sequentiels : il
#    ne peut jamais tuer un binaire qu'un autre controle utilise.
reg hook-tests none 0 hook-tests.log \
    "TESTS DES HOOKS echec :" \
    "Un hook de .claude/hooks/ a derive de son contrat (declenchement sur une commande de build, non-declenchement sur un 'make' anodin, attente sur build concurrent, ou cible du kill limitee a build/ de ce depot). Corriger le hook, pas le test : un faux positif de hook fait desarmer le hook, et on repart pour des semaines de faux diagnostics. Le dernier cas manipule de vrais process — s'il est le seul rouge, le rejouer seul avant de conclure." \
    'bash .claude/hooks/tests/stop_owl_before_make_cases.sh'

# Les six autres hooks. Un `reg` par fichier de cas plutot qu'un
# seul bloc : l'indice de remediation n'a rien de commun d'un hook a l'autre, et
# ca donne une cible `--only` par famille. Meme raison que ci-dessus pour
# `none` + cette position : le verdict d'un hook ne doit pas dependre d'un build
# vert. Aucun de ces fichiers ne tue de process ni ne touche ce depot : ils
# n'alimentent les hooks qu'en payloads, et les trois hooks qui interrogent git
# le font depuis un depot jetable monte par le fichier de cas.
INDICE_HOOK="Corriger le hook, pas le test. Les DEUX cotes comptent : un hook qui bloque une commande legitime paralyse tous les agents et finit desarme, ce qui nous ramene pire qu'avant. Sonde de mutation pour verifier qu'un cas mord encore : casser le hook a la main, relancer le fichier de cas, restaurer, verifier avec cmp que le hook est bien revenu a l'identique."

reg hook-tests-add none 0 hook-tests-add.log \
    "TESTS DU HOOK check_git_add echec :" \
    "Le garde contre le stage global a derive. C'est lui qui empeche un \`git add -A\` d'embarquer le travail non commite d'un agent voisin — une perte muette, decouverte bien plus tard, sans lien apparent avec la commande fautive. $INDICE_HOOK" \
    'bash .claude/hooks/tests/check_git_add_cases.sh'

reg hook-tests-destructive none 0 hook-tests-destructive.log \
    "TESTS DU HOOK check_destructive_git echec :" \
    "Le garde contre stash / checkout / restore / reset --hard / clean -f a derive. Meme enjeu que le precedent, en pire : ces commandes effacent le travail non commite des autres agents sans laisser de trace. Verifier aussi la voie d'echappement OWL_ALLOW_DESTRUCTIVE=1 : personne ne s'en sert au quotidien, donc personne ne remarque qu'elle a cesse de fonctionner. $INDICE_HOOK" \
    'bash .claude/hooks/tests/check_destructive_git_cases.sh'

reg hook-tests-diff none 0 hook-tests-diff.log \
    "TESTS DU HOOK check_bare_diff echec :" \
    "Le garde contre le \`diff\` nu a derive. Il n'y a que la forme SANS drapeau a bloquer : un drapeau suffit a rendre l'outil fiable, et le mot 'diff' est partout ailleurs (git diff, --diff, un chemin, un message de commit). $INDICE_HOOK" \
    'bash .claude/hooks/tests/check_bare_diff_cases.sh'

reg hook-tests-commit none 0 hook-tests-commit.log \
    "TESTS DES HOOKS DE COMMIT echec :" \
    "Un des trois controles joues avant \`git commit\` a derive (perimetre de commit, collision de numero de ticket, sentinelles stress-GC). Attention aux deux echappatoires de check_stressgc_sentinels : \`--no-verify\`, et build/owl.exe absent qui doit rester un WARN NON bloquant — une inversion la rend tout commit sur src/ impossible juste apres un \`make clean\`. $INDICE_HOOK" \
    'bash .claude/hooks/tests/check_commit_hooks_cases.sh'

reg hook-tests-adr none 0 hook-tests-adr.log \
    "TESTS DU HOOK check_adr_unique echec :" \
    "Le garde contre la collision de numero d'ADR a derive. Ce qu'il protege est une reference STABLE : « cf. ADR_0140 » doit designer un seul document pour toujours, et une collision ne se voit pas — elle a dormi 12 jours avant d'etre reperee en lisant le README. Verifier les deux versants, surtout celui qui laisse passer : un garde qui bloque une renumerotation ou un ADR au bon numero sera desarme dans l'heure. $INDICE_HOOK" \
    'bash .claude/hooks/tests/check_adr_unique_cases.sh'

reg hook-tests-ticket-unique none 0 hook-tests-ticket-unique.log \
    "TESTS DU HOOK check_ticket_unique echec :" \
    "Le garde contre la collision de numero de ticket a derive. Piege propre a ce garde (fix/1622) : feat/fix/refactor/chore/docs PARTAGENT une sequence de numeros — la detection doit se faire ACROSS types, sinon feat_1616 et fix_1616 coexistent (angle mort de la version par-type). Le prefixe test_ (scenarios batch) garde en revanche son espace separe. Verifier surtout le cas cross-type et le cas test_ separe. $INDICE_HOOK" \
    'bash .claude/hooks/tests/check_ticket_unique_cases.sh'

reg hook-tests-dispatch none 0 hook-tests-dispatch.log \
    "TESTS DU DISPATCHER pretooluse_bash echec :" \
    "Une branche de routage du dispatcher a derive. Risque propre a ce fichier : une branche perdue DESARME SILENCIEUSEMENT le controle qu'elle dessert — rien ne casse, rien ne parle, le garde ne repond plus. Chaque cas verifie une branche par le verdict du controle en aval. $INDICE_HOOK" \
    'bash .claude/hooks/tests/pretooluse_bash_cases.sh'

reg hook-tests-notes-builder none 0 hook-tests-notes-builder.log \
    "TESTS DU HOOK check_notes_builder echec :" \
    "Le garde qui refuse de clore un ticket 'mode: large' aux Notes builder vides a derive. Ce qu'il protege est la memoire d'un chantier au moment ou le reviewer en a besoin (constat feat_1789 + feat_1792). Verifier surtout le versant qui LAISSE PASSER : un garde qui bloque une cloture legitime (ticket rapide, Notes deja remplies, commande qui n'est pas un git mv vers 99_done) sera desarme dans l'heure. $INDICE_HOOK" \
    'bash .claude/hooks/tests/check_notes_builder_cases.sh'

reg build build 0 build.log \
    "BUILD echec" \
    "Compilation cassee — rien d'aval n'est interpretable." \
    '"$CMAKE_BIN" --build "$BUILDDIR"'

reg build-freshness bin 0 build-freshness.log \
    "BINAIRE STALE apres build : le relink n'a pas eu lieu" \
    "Un binaire plus vieux que la source = relink rate ou skippe. Cause classique : un owl.exe zombie (campagne de tests hung) tient build/owl.exe -> lld-link 'Permission denied' silencieux, ninja laisse le binaire d'AVANT le fix. Les checks d'aval testent alors un binaire perime et rendent des faux rouges (le piege multi-agents qui a coute 3 jours, fix_2607). Remede : taskkill //F //IM owl.exe (ou ps/kill sous Linux) puis relancer. NE PAS interpreter les rouges d'aval tant que celui-ci est rouge : ils mesurent le mauvais binaire. Voir scripts/check_build_freshness.sh." \
    'bash scripts/check_build_freshness.sh'

reg registry bin 0 registry-test.log \
    "REGISTRY SELF-TEST violations detectees apres ce build :" \
    "Build OK mais le registre est inconsistant — corriger avant commit." \
    '"$OWL" --self-test-registry'

reg llama-smoke bin 0 llama-smoke.log \
    "LLAMA/GGML SMOKE echec apres ce build :" \
    "Le vendoring llama.cpp/ggml est casse au RUNTIME. Cas principal : le backend CPU ggml n'est plus enregistre (ggml_backend_dev_count()==0) — --whole-archive sur libggml-cpu.a n'a pas survecu a --gc-sections (piege #8166). Verifier le bloc owl_llama de CMakeLists.txt et scripts/build_llama_zig_native.sh. Sans GGUF fourni (OWL_LLAMA_TEST_GGUF), l'inference complete est SKIP — seul l'enregistrement backend + le loader GGUF sont exerces." \
    './"$BUILDDIR"/llamacpp_smoketest$EXE'

reg aws-sigv4-smoke bin 0 aws-sigv4-smoke.log \
    "AWS SIGV4 SMOKE echec apres ce build :" \
    "Le coeur de signature AWS Signature V4 (src/stdlib_aws.c) diverge du vecteur officiel AWS. Le smoke test rejoue l'exemple canonique documente par AWS (GET iam / us-east-1) et compare AU BYTE : hash de la canonical request, signature finale, header Authorization complet. Un rouge = soit la construction de la canonical request / du string-to-sign a derive, soit la cascade de derivation de cle HMAC binaire (kDate->kRegion->kService->kSigning) ne se fait plus en binaire. Verifier stdlib_aws.c avant tout." \
    './"$BUILDDIR"/aws_sigv4_smoketest$EXE'

reg libxls-smoke bin 0 libxls-smoke.log \
    "LIBXLS SMOKE echec apres ce build :" \
    "Le vendoring libxls 1.6.3 (lecture .xls binaire BIFF8/OLE2) est casse au RUNTIME. Le smoke test lit deux .xls reels (vendor/libxls/testdata/) : une cellule texte + une numerique (mtcars), et surtout les octets UTF-8 EXACTS d'une chaine UTF-16 a diacritiques (vietnamien). Un rouge sur le vietnamien = la conversion UTF-16 -> UTF-8 SANS iconv a derive (locale UTF-8 forcee de vendor/libxls/src/locale.c : _create_locale('.65001') Windows / newlocale 'C.UTF-8' Linux). NE PAS 'reparer' en ajoutant iconv (dependance externe non vendoree, cascade refusee). Verifier vendor/libxls/src/config.h (HAVE_ICONV NON defini) et le bloc owl_libxls de CMakeLists.txt." \
    './"$BUILDDIR"/libxls_smoketest$EXE'

reg libssh2-smoke bin 0 libssh2-smoke.log \
    "LIBSSH2 SMOKE echec apres ce build :" \
    "Le vendoring libssh2 (client SSH-2/SFTP, backend mbedTLS, enabler du Lot D FTP sftp://) est casse au RUNTIME. Le smoke test amorce le socle SSH : libssh2_init + session, garde-fou de version (jamais < 1.11.1, le dernier tag VULNERABLE : le pin doit rester un commit master post-1.11.1 patche CVE-2026-55200/55199/CVE-2025-15661), et surtout la preuve que le backend mbedTLS a ENREGISTRE des algos (listes KEX/HOSTKEY non vides, curve25519/ecdh + ecdsa/rsa-sha2). Un rouge sur les listes vides = le backend crypto ne s'accroche plus (verifier LIBSSH2_MBEDTLS dans le bloc owl_libssh2 de CMakeLists.txt et que owl_mbedtls_config.h garde ECDH_C/ECDSA_C/SECP256-384-521/CTR_DRBG_C, sinon mbedtls.h leve un #error). NE PAS 'reparer' en bumpant vers un tag : aucun tag ne contient encore les fixes CVE." \
    './"$BUILDDIR"/libssh2_smoketest$EXE'

reg encoding bin 0 encoding-test.log \
    "ENCODAGE SOURCES violations detectees apres ce build :" \
    "Un fichier source viole l'encodage (UTF-8 invalide / BOM / mojibake C3 83) — corriger avant commit." \
    '"$OWL" --self-test-encoding'

reg lsp-tests lsp 0 lsp-test.log \
    "LSP TESTS violations detectees apres ce build :" \
    "Build OK mais l'autocomplete LSP est casse — corriger avant commit." \
    'OWL_EXE="$PWD/$BUILDDIR/owl$EXE" ./"$BUILDDIR"/owl-lsp-test$EXE'

reg dap-tests dap 0 dap-test.log \
    "DAP TESTS echec apres ce build :" \
    "Build OK mais le Debug Adapter (debug VSCode) est casse — corriger avant commit." \
    'OWL_DAP_EXE=./"$BUILDDIR"/owl-dap$EXE OWL_EXE="$OWL" ./"$BUILDDIR"/owl-dap-test$EXE'

reg compile-error bin 0 compile-error.log \
    "COMPILE-ERROR SNAPSHOT FIXTURES echec apres ce build :" \
    "Build OK mais un message d'erreur compile-time a derive de son snapshot — verifier et mettre a jour tests/compile-error/*.expected.json." \
    '"$OWL" --self-test-compile-error'

reg doc-phantom-lint bin 0 doc-phantom-lint.log \
    "DOC PHANTOM LINT (calibration) echec apres ce build :" \
    "Le lint anti-natives-fantomes diverge de son oracle. Le detecteur partage (Regle 63 du registry self-test = surface production) est calibre sur tests/doc-lint-fixtures/ (oracle EXPECTED.json). Un rouge = soit le detecteur flag un token legitime des fixtures ignore/ (faux positif : propriete .., type, SQL, config, id demo, bloc de code fence, native reelle), soit il rate un fantome des fixtures catch/. Les 3 heuristiques et la matrice de calibrage sont dans tests/doc-lint-fixtures/CALIBRATION.md. La Regle 63 sur le corpus reel docs/public_documentation/ est verifiee par --self-test-registry (surface production, meme detecteur)." \
    '"$OWL" --self-test-doc-phantom-lint'

reg ce-workdir-isolation bin 0 ce-workdir-isolation.log \
    "CONVENTION DU POINT : un harnais redevient visible pour le walk du depot." \
    "Ce controle garde la regle qui empeche les harnais de se detruire mutuellement : tout dossier ou fichier de travail pose sous build/ (ou a la racine) pendant qu'un harnais tourne porte un nom commencant par un POINT, donc invisible pour les walkers du depot. Sans elle, une campagne \`owl test\` concurrente charge ces fichiers comme compagnons et abandonne quand leur producteur les remplace — un abort transitoire qui ne pointe jamais vers sa cause. Un rouge sur A/A2/A3 nomme le producteur fautif : lui rendre son point initial, JAMAIS ajouter une exclusion walker par walker (c'est la dette que fix/1317 a soldee). Les noms attendus sont LUS dans la source du producteur : « base de travail introuvable » veut dire que l'extraction ne reconnait plus la variable, pas que la convention tient. Un rouge sur un CONTROLE (temoin sans point non decouvert) dit l'inverse : le walk ne descend plus dans build/, la sonde est devenue muette et c'est elle qu'il faut revoir. Un rouge sur B touche la retention des workdirs \`_KEPT\` (src/internal_tests/compile_error_test.c) : ce sont les traces post-mortem d'un self-test compile-error en echec, les perdre coute le diagnostic. Un rouge sur C seul est une course : le rejouer seul avant de conclure. ~30 s." \
    'bash scripts/test_ce_workdir_isolation.sh'

reg error-centralization none 0 error-centralization.log \
    "CENTRALISATION ERREURS violee : message d'erreur ad-hoc detecte." \
    "Utilise owl_emit_*_error (cf ADR_0020). Build refuse." \
    'bash scripts/check_error_centralization.sh src'

reg error-template-args none 0 error-template-args.log \
    "MARQUEUR DE GABARIT BRUT : un message d'erreur sortirait avec un '{marqueur}' litteral." \
    "Un gabarit d'owl_errors.def qui reclame {arg}, {expected}, {actual}, {path}... n'efface PAS le marqueur quand le site d'emission ne l'alimente pas : il le rend tel quel a l'utilisateur (\`HeureVersChaine: argument '{arg}' attendu ...\`). Le log donne fichier:ligne + les marqueurs orphelins. La correction est TOUJOURS au site d'emission (ajouter la paire \"cle\", valeur) — retirer le marqueur du gabarit ferait taire le symptome en appauvrissant un diagnostic correct. Le marqueur {native} n'est pas controle : il est lie d'office au parametre positionnel de owl_emit_native_error." \
    'bash scripts/check_error_template_args.sh src'

reg capacity-saturation none 0 capacity-saturation.log \
    "GARDE DE SATURATION MUET : une limite annoncee peut etre atteinte sans le dire." \
    "Un site qui sature doit passer par error_capacity_exceeded() — le seul chemin qui nomme la limite, donne sa valeur et renvoie vers 'owl explain'. Un \`return\` muet ne fait pas que taire le refus : il ETEINT le controle qui s'appuyait sur la table (une classe qui n'implementait que 512 des 513 methodes de son interface compilait au vert). Le log nomme le fichier et la ligne. Ce controle ne voit PAS les murs empruntes : c'est le role de limits-probe." \
    'bash scripts/check_capacity_saturation.sh src'

# Apres le build : la sonde compile de vrais sources avec le binaire courant.
reg limits-probe bin 0 limits-probe.log \
    "LIMITES ANNONCEES : le mur annonce n'est pas le mur reel." \
    "Pour chaque limite sondee, N-1 doit compiler et N+1 doit echouer en nommant CETTE limite. Un N-1 refuse signale un mur emprunte : une autre limite, ou une table dimensionnee sur le nom d'une autre, frappe avant — c'est le cas que le controle statique ne peut pas voir. Un N+1 accepte signale une saturation muette. ~40 s. Les sondes ecartees et leur raison sont listees en tete de tests/limits/run.sh." \
    'OWL_BIN="$OWL" bash tests/limits/run.sh'

# Volet dedie : la table de prescan classMethods[] n'est pas exposee par
# `owl list limits`, donc limits-probe (sondeur generique) ne peut pas la couvrir.
reg prescan-classmethods bin 0 prescan-classmethods.log \
    "TRONCATURE PRESCAN : la table classMethods[] abandonne une signature de methode en silence." \
    "La table de prescan classMethods[] (src/prescan.h, dimensionnee sur PRESCAN_MAX_CLASS_METHODS, KEEP IN SYNC avec MAX_DECLARED_METHODS) n'est PAS exposee par \`owl list limits\` : limits-probe ne la voit pas. Au-dela de son plafond, une entree abandonnee en silence fait faux-positiver le check de redefinition de methode abstraite — \`owl --check\` accuse a tort une classe concrete de ne pas redefinir une methode abstraite heritee, alors que l'execution resout correctement. Ce probe compile au-dela de l'ancien plafond (512) et exige un --check sain + une execution correcte. Corriger src/prescan.c (garde au plafond via error_capacity_exceeded, jamais de skip muet) avant commit." \
    'OWL_BIN="$OWL" bash tests/limits/prescan_classmethods_truncation.sh'

# Volet soeur : la table classMethodVis[] (visibilite des methodes de classe,
# ) n'est pas exposee par `owl list limits` non plus.
reg prescan-classmethodvis bin 0 prescan-classmethodvis.log \
    "TRONCATURE PRESCAN : la table classMethodVis[] abandonne une visibilite de methode en silence." \
    "La table de prescan classMethodVis[] (src/prescan.h, dimensionnee sur PRESCAN_MAX_CLASS_METHODS, KEEP IN SYNC avec MAX_DECLARED_METHODS) hydrate la visibilite PUBLIC/PRIVE/PROTEGE des methodes de classe pour les checks cross-fichier en \`owl --check --project\` (chemin LSP save, fix/2105). Au-dela de son plafond, une entree abandonnee en silence laisse passer un acces PRIVE illegal cross-fichier (faux negatif de securite : \`o.Secret()\` accepte a tort, alors que l'execution refuse). Ce probe compile au-dela de l'ancien plafond (512) et exige un --check qui refuse l'acces illegal. Corriger src/prescan.c (garde au plafond via error_capacity_exceeded, jamais de skip muet) avant commit." \
    'OWL_BIN="$OWL" bash tests/limits/prescan_classmethodvis_truncation.sh'

# `bin` : le cfg n'existe qu'apres le build d'owl (POST_BUILD). Gate sur le
# build evite le faux rouge "cfg absent" (exit 2) en contexte sans binaire :
# build casse -> check rapporte NON EXECUTE, jamais rouge.
reg cfg-relocatable bin 0 cfg-relocatable.log \
    "CFG NON RELOCALISABLE : un chemin machine absolu subsiste dans owl_link_gui.cfg." \
    "Une lib externe vendoree reference par chemin d'arbre de build (_local/ ou prefixe absolu) dans LIBS_ABS/OBJECTS casse owl-build sur poste tiers et fuite le chemin machine. Brancher la lib sur @XXX_ROOT@ (extract_link_spec.cmake + project_run.c + package_dist.sh), NE PAS editer le cfg." \
    'bash tests/packaging/check_link_cfg_relocatable.sh'

reg lint-gc none 0 lint-gc.log \
    "LINT GC CANON violee : table_set direct hors canon." \
    "Utilise inst_field_set_* / obj_globals_set (cf ADR_0057+0058+0059). Build refuse." \
    'bash scripts/lint_gc_canon.sh'

# lint-color pointe tools/lint_color_reads.sh, outil interne NON publie
# (hors TOOLS_INCLUDE de l'export). Sur un clone public le script est absent :
# on saute l'enregistrement du check plutot que de casser la batterie. Repo
# prive = script present = check inchange.
if [ -f tools/lint_color_reads.sh ]; then
reg lint-color none 0 lint-color.log \
    "LINT COULEUR violee : lecture couleur alpha-aveugle (instance_get_int)." \
    "Utilise instance_get_color (bgr+alpha) ou marque /* color-int-ok */ (cf fix/1085). Build refuse." \
    'bash tools/lint_color_reads.sh'
fi

reg lint-enum none 0 lint-enum.log \
    "LINT ENUM violee : enum defini mais absent de son tableau de registration." \
    "Invisible pour --self-test-registry (qui itere le registre, pas le source) — corriger avant commit." \
    'bash scripts/lint_enum_registration.sh'

reg lint-narrow-io none 0 lint-narrow-io.log \
    "LINT NARROW I/O violee : appel systeme narrow (ANSI) reintroduit dans un module migre." \
    "Garde a cliquet (ADR_0283) : un chemin/une donnee UTF-8 passe a fopen/opendir/Reg...A/GetModuleFileNameA/_fullpath/_getcwd/getenv narrow est relu via la code page ANSI (dossier accentue introuvable, registre « cafe » en mojibake ; bug silencieux, invisible sur chemin ASCII). Route par owl_os (owl_fopen/owl_opendir/owl_getenv/owl_module_path/owl_fullpath, Reg...W via owl_utf8_to_wide), annote /* narrow-ok */ une branche POSIX, ou ajoute le module a l'ALLOWLIST de dette de scripts/lint_narrow_io.sh (cf. fix/2336, feat/2692)." \
    'bash scripts/lint_narrow_io.sh'

reg lint-narrow-io-selftest none 0 lint-narrow-io-selftest.log \
    "LINT NARROW I/O SELFTEST violee : la garde a cliquet a derive." \
    "Le self-test verifie les trois proprietes de scripts/lint_narrow_io.sh : zero faux positif sur l'arbre reel, detection d'une violation narrow (fopen/getenv/Reg...A), et acceptation des wrappers owl_* + lignes /* narrow-ok */. Un rouge pointe la garde elle-meme (pattern trop large/trop etroit, allowlist derivee) -- corriger avant commit (feat/2692)." \
    'bash scripts/tests/lint_narrow_io_selftest.sh'

reg accented-source-path bin 0 accented-source-path.log \
    "SOURCE ACCENTUEE : le loader n'ouvre plus un .owl au nom accentue." \
    "La couche loader (src/project.c::read_file, derriere --check / run / test) doit ouvrir un fichier source dont le nom contient des accents UTF-8. Un fopen narrow relit le chemin via la code page ANSI : fichier introuvable (\`Cannot read file\`), bug silencieux invisible sur nom ASCII (cf. fix/2436, meme classe que fix/2336). Le fichier accentue est cree a la volee (pas committe). Un rouge = read_file a reperdu son ouverture wide (_wfopen)." \
    'OWL="$OWL" bash scripts/test_accented_source_path.sh'

reg doc-type-fields bin 0 doc-type-fields.log \
    "DOC <-> TEMPLATE : la table de champs publiee ne decrit plus le type reel." \
    "Un champ documente mais absent du template est une promesse que le compilateur refuse (\`cnx..TimeoutCnx = 30\` -> « Membre inexistant ») ; un champ present mais non documente est indecouvrable. Les deux dorment des mois : le self-test registry itere le registre, pas la doc, et la suite n'ecrit jamais un champ qu'elle ignore. La source de verite est le template C, pas la doc — corriger la doc, sauf si c'est bien le champ qui manque. Portee DERIVEE (fix/1592) : toute table \`| Field FR | Field EN |\` de docs/public_documentation/ sous sa section \`### \`<type>\`\` est couverte d'office — aucune liste a tenir. Un message « aucune ligne de table trouvee » ou « table sans section englobante » dit que la sonde est devenue muette, pas qu'elle passe." \
    'OWL_BIN="$OWL" bash scripts/check_doc_type_fields.sh'

reg tests-layout none 0 tests-layout.log \
    "TAXONOMIE tests/ violee : un dossier top-level inattendu est apparu sous tests/." \
    "Les familles cli_/formatter_/translate_ sont regroupees sous tests/cli, tests/formatter, tests/translate ; les buckets top-level autorises sont figes dans une allowlist. Un nouveau dossier tests/<truc>/ (feature qui se cree son propre repertoire au lieu de se ranger) fait rougir ce verrou : le ranger sous un bucket existant, ou — si c'est un bucket legitime — l'ajouter a ALLOW dans scripts/check_tests_layout.sh avec justification (fix/2221)." \
    'bash scripts/check_tests_layout.sh'

reg cli-doc-lang bin 0 cli-doc-lang.log \
    "DIGUE LANGUE CLI DOC violee : fuite FR dans owl explain/list/examples --lang en." \
    "Tout label/header/desc FR non gate sur --lang en doit passer par dl()/type_to_lang (cf fix/1128). Build refuse." \
    'OWL_BIN="$OWL" bash tests/cli/doc_lang/run.sh'

reg cli-projet-polices bin 0 cli-projet-polices.log \
    "DSL POLICES PROJET violee : le champ Polices/Fonts du bloc 'est un Projet' n'est pas reconnu ou ne charge pas au demarrage." \
    "Le bloc \`est un Projet\` accepte un champ \`Polices\` (bilingue \`Fonts\`) = tableau de chemins relatifs a la frontiere projet, charges AVANT le top-level via \`owl_ui_police_charge\`. 3 cas : FR + EN compilent propres ; chemin absent => fail-loud pointant le chemin. Rouge => parse projet (src/compiler.c), catalogue (src/stdlib_builtin_types.c) ou boot (src/project_run.c, owl_boot_project_fonts) (feat/2494)." \
    'OWL_BIN="$OWL" bash tests/cli/projet_polices_dsl/run.sh'

reg cli-openapi bin 0 cli-openapi.log \
    "GENERATION OPENAPI violee : owl openapi ne produit pas un document OpenAPI 3 conforme au DSL." \
    "Le document OpenAPI 3 est DERIVE de l'AST ServiceREST/OperationHTTP (jamais une 2e source) : chemins UrlBase+Chemin (params -> {id}), methodes, parametres path/query (required derive de la presence d'un defaut sur le param), requestBody (multipart inclus), responses (Reponses + Problem Details application/problem+json + 500 implicite), securityScheme derive de Authentification. Expose via owl openapi <service> ET la route GET /openapi.json. Un rouge ici pointe le generateur src/http_openapi.{c,h} ou son cablage CLI/route, pas le compilateur (feat/1840)." \
    'OWL_BIN="$OWL" bash tests/cli/openapi/run.sh'

reg cli-serve bin 0 cli-serve.log \
    "OWL SERVE FRONTIERE PROJET violee : owl serve ne compile qu'un fichier isole au lieu de la frontiere projet." \
    "\`owl serve api.owl\` doit resoudre la frontiere projet (meme moteur que \`owl <fichier>\` / \`owl .\`) et compiler TOUS les fichiers voisins (compagnons defs+corps AVANT l'entree), pour qu'un ServiceREST reference un ETAT_X ou une procedure declaree dans un fichier voisin. Le harnais monte \`owl serve api.owl\` sur un projet {projet.owl, etat_facture.owl, api.owl} : avant le fix, la compilation echoue sur 'ETAT_Facture inconnue'. Un rouge ici pointe handle_serve_command (src/main.c), owl_serve_prepare_projet (src/owl_serve.c) ou la voie projet de l'executeur (src/http_exec.c / project_run_sources_no_teardown), pas le compilateur (fix/1982)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve/run.sh'

reg cli-projet-imbrique-serve bin 0 cli-projet-imbrique-serve.log \
    "FRONTIERE PROJET IMBRIQUEE violee (serve) : owl serve avale une frontiere projet imbriquee sous un sous-dossier." \
    "Un projet (projet.owl) qui contient dans un sous-dossier un AUTRE projet (sub/projet.owl) doit etre une ile isolee : scan_directory (src/project.c ~L516-545) ne doit JAMAIS avaler les fichiers d'une frontiere imbriquee lors de l'execution. Le harnais monte 'owl serve host.owl' depuis parent/ (avec sub/projet.owl + sub/site.owl exposant chacun GET /) : avant le fix, les deux ServiceREST collisionnent. Un rouge ici pointe scan_directory / dir_has_projet_boundary (fix/2728)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/projet_imbrique_serve/run.sh'

reg cli-projet-imbrique-openapi bin 0 cli-projet-imbrique-openapi.log \
    "FRONTIERE PROJET IMBRIQUEE violee (check/openapi) : owl --check / owl openapi avalent une frontiere projet imbriquee sous un sous-dossier." \
    "Meme scan partage par owl serve (fix/2728) : owl --check et owl openapi compilent la frontiere resolue via serve_resout_frontiere, qui repose sur le meme scan_directory recursif. Le harnais compile host.owl (projet parent, reference Ping() d'un voisin du parent) alors que sub/ (sa propre frontiere imbriquee) declare un Ping homonyme : avant le fix, les deux fuient dans le meme espace de noms -> 'Symbole ambigu'. Un rouge ici pointe scan_directory (src/project.c), pas le compilateur (fix/2728)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/projet_imbrique_openapi/run.sh'

reg cli-projet-imbrique-test-isolation bin 0 cli-projet-imbrique-test-isolation.log \
    "FRONTIERE PROJET IMBRIQUEE violee (owl test) : un test du projet parent resout a tort un compagnon d'une frontiere imbriquee, OU la decouverte de test sous cette frontiere a regresse." \
    "Facette runner de test (distincte de serve/openapi/check) : collect_companions (src/testing.c ~L819-863) scope les compagnons d'un test par simple appartenance au sous-arbre du projet (path_under_root), sans verifier que le compagnon candidat a sa PROPRE frontiere plus proche. Le harnais verrouille DEUX proprietes : (1) un test du parent ne doit jamais resoudre un compagnon de sub/ (isolation) ; (2) owl test depuis parent/ doit TOUJOURS trouver et executer un test sous sub/, dans le contexte de SA frontiere (non-regression — digue test-first explicite du ticket). Un rouge sur (1) pointe collect_companions ; un rouge sur (2) est une regression introduite par un fix trop large (fix/2728)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/projet_imbrique_test_isolation/run.sh'

reg cli-webservice-demarrage-dsl bin 0 cli-webservice-demarrage-dsl.log \
    "DSL WEBSERVICEDEMARRAGE PROJET violee : le champ WebserviceDemarrage/StartupWebservice du bloc 'est un Projet' n'est pas reconnu ou ses gardes compile-time ont regresse." \
    "Le bloc \`est un Projet\` accepte un champ \`WebserviceDemarrage\` (bilingue \`StartupWebservice\`) = reference typee (sans guillemets) vers une instance \`est un ServiceREST\` d'un compagnon, miroir exact de \`FenetreDemarrage\`. 5 cas : FR + EN compilent propres ; FenetreDemarrage + WebserviceDemarrage ensemble => rejet nommant les deux champs (pas le message generique champ inconnu) ; reference vers une instance absente => rejet nommant l'identifiant ; reference vers un type non-ServiceREST => rejet nommant le type. Rouge => parse projet (src/compiler.c) ou catalogue (src/stdlib_builtin_types.c) (feat/2622)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/webservice_demarrage_dsl/run.sh'

reg cli-webservice-demarrage-run bin 0 cli-webservice-demarrage-run.log \
    "F9 SUR PROJET WEB violee : 'owl .' / 'owl <dossier>' sur un projet dont WebserviceDemarrage est renseigne ne demarre pas le service (sort en 0 au lieu de servir)." \
    "LE COEUR de feat/2622 : contrairement a tests/cli/serve/run.sh qui lance explicitement 'owl serve', ce harnais lance 'owl .' (ce que F9 declenche depuis l'editeur sur un fichier projet.owl) et attend que le service REST designe par WebserviceDemarrage se mette en ecoute sur 127.0.0.1:8080 (meme defaut que owl serve), reponde 200 sur une vraie requete GET, puis soit tue proprement. Rouge => la resolution du point d'entree web au run projet (src/project_run.c) ou le cablage serve-au-run (src/main.c), pas le compilateur." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/webservice_demarrage_run/run.sh'

reg cli-projet-hint-demarrage bin 0 cli-projet-hint-demarrage.log \
    "HINT POINT DE DEMARRAGE violee : 'owl <projet>' sort en 0 muet quand une instance demarrable (Fenetre/ServiceREST) existe mais qu'aucune propriete de demarrage n'est declaree, au lieu de guider l'utilisateur." \
    "feat/2715 (support #451) : quand un lancement projet se termine sans rien lancer (ni FenetreDemarrage ni WebserviceDemarrage cables) ALORS qu'une instance demarrable existe, owl emet sur stderr un hint nommant l'instance candidate + la propriete a ajouter dans projet.owl. 4 cas : ServiceREST sans demarrage -> hint WebserviceDemarrage ; Fenetre sans demarrage -> hint FenetreDemarrage ; script legitime sans instance -> aucun hint ; FenetreDemarrage cablee -> aucun hint. Rouge => chemin de lancement projet (src/main.c run_project_scoped / projet_hint_point_demarrage)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/projet_hint_demarrage/run.sh'

reg cli-session-isolation bin 0 cli-session-isolation.log \
    "SESSION PAR VISITEUR violee : deux clients distincts partagent le meme etat de session, ou le cookie de session n'est pas pose automatiquement." \
    "Un ServiceREST declarant \`SessionStructure = sSession\` (mode memoire) doit donner a CHAQUE visiteur (identifie par son cookie \`owlsession\`) sa propre instance typee, persistante entre SES requetes et isolee des autres. Le harnais monte \`owl serve\`, entrelace deux jars de cookies : A doit voir 1,2,3 et B 1,2 (compteurs separes), et la 1re reponse de A doit porter un Set-Cookie (le framework le pose, le handler jamais). Le store memoire est src/session_store.{c,h} ; le lifecycle load/seed/save + Set-Cookie est dans execute_service_job (src/http_exec.c). Un rouge ici pointe l'une de ces deux couches (feat/2540 Lot B)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/session_isolation_visiteurs/run.sh'

reg cli-session-defauts bin 0 cli-session-defauts.log \
    "DEFAUTS DE SESSION violes : au 1er appel (aucun cookie), les champs de session ne valent pas leurs defauts deterministes." \
    "Au 1er contact d'un visiteur, l'instance de session fraiche doit valoir les defauts declares de la Structure liee (entier 0, chaine \"\", booleen Faux) -- jamais de null surprise. Le harnais monte \`owl serve\` sur une route qui relit les 3 champs sans les muter et doit obtenir exactement \"0||0\". L'instance fraiche est un clone du template de Structure (owl_clone_global_template) seme sur MoiMême..Session dans execute_service_job (src/http_exec.c). Un rouge ici pointe la materialisation des defauts (feat/2540 Lot B)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/session_defauts_premier_appel/run.sh'

reg cli-session-modes bin 0 cli-session-modes.log \
    "BACKENDS DE SESSION violes : un des 3 modes (memoire/fichier/cookie) ne se comporte pas comme attendu a travers un redemarrage du serveur." \
    "Le MEME handler (seul \`SessionParametres..Mode\` change) doit survivre differemment a un redemarrage de \`owl serve\` : memoire -> compteur reparti a 1 (etat RAM perdu), fichier -> continue a 3 (JSON par id dans .owl_sessions/, stateful disque), cookie -> continue a 3 (donnee signee HMAC DANS le cookie, stateless). Le harnais entrelace 2 requetes, tue le process, le remonte sur le meme port/jar et verifie la 3e. Config persistee (Mode/Cle) : src/compiler.c + src/service_decl ; dispatch de mode (seed/save, backend fichier, backend cookie) : src/http_exec.c + src/session_store.{c,h}. Un rouge ici pointe l'une de ces couches (feat/2540 Lot C)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/session_modes_backend/run.sh'

reg cli-session-securite bin 0 cli-session-securite.log \
    "SECURITE SESSION COOKIE violee : un cookie de session trafique n'est pas rejete, ou un depassement de taille (~4 Ko) n'est pas signale par un code d'erreur." \
    "Mode \`sessionCookie\` (donnee signee HMAC-SHA256 DANS le cookie) : un cookie dont la signature est cassee (octet modifie) DOIT etre rejete -> session FRAICHE (compteur reparti a 1), jamais la donnee trafiquee ; une session qui depasse ~4 Ko une fois serialisee DOIT renvoyer un code d'erreur (>=400, impl = 500), jamais une troncature muette. Verif/signature cookie : src/session_store.{c,h} ; garde 4 Ko : src/http_exec.c. Un rouge ici pointe le canal de signature ou la garde de taille (feat/2540 Lot C)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/session_securite_cookie/run.sh'

reg cli-serve-sse bin 0 cli-serve-sse.log \
    "FRAMING SSE NOMME viole : la famille FluxEvenement/FluxIdentifiant/FluxCommentaire n'encadre pas les octets comme attendu par un client SSE (HTMX sse-ext)." \
    "Un service \`Flux = fluxSSE\` dont le handler appelle FluxEvenement(\"log\",\"ligne1\"), FluxIdentifiant(\"42\") puis FluxCommentaire(\"heartbeat\") doit produire, corps de-chunke, EXACTEMENT 'event: log\\ndata: ligne1\\n\\nid: 42\\n: heartbeat\\n'. Le harnais monte \`owl serve\` sur la fixture et compare octet pour octet. Un rouge ici pointe flux_courant_emit / la famille Flux* (src/stdlib_http_service.c), pas le transport (feat/2475)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve_sse_evenements/run.sh'

reg cli-serve-formulaire bin 0 cli-serve-formulaire.log \
    "BINDING FORMULAIRE URLENCODE viole : la propriete \`Formulaire\` d'une OperationHTTP ne lie pas les champs d'un corps application/x-www-form-urlencoded aux parametres homonymes de surRequete, ou l'arbitrage Content-Type ne rejette pas un corps du mauvais type." \
    "Un service dont une OperationHTTP POST declare \`Formulaire = [nom, email, age]\` doit, sur un POST \`application/x-www-form-urlencoded\` (\`nom=jean&email=a%40b.c&age=30\`), lier chaque champ par nom au parametre homonyme et le coercer vers son type (age entier -> corps \"jean|a@b.c|31\", 200). Un corps JSON pose sur la meme route -> 415 (Unsupported Media Type) sans invoquer surRequete. Le parse de \`Formulaire\` est dans src/compiler.c, le binding + l'arbitrage Content-Type dans src/http_exec.c, les gardes de coherence dans src/http_route.c. Un rouge ici pointe l'une de ces couches (feat/2485)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve_formulaire_urlencoded/run.sh'

reg cli-serve-statiques bin 0 cli-serve-statiques.log \
    "MONTAGE STATIQUE viole : un ServiceREST \`Statique = {Prefixe, Dossier}\` ne sert pas les fichiers du dossier avec le bon Content-Type." \
    "Un service declarant \`Statique = {Prefixe: [\"static\"], Dossier: \"assets\"}\` sous \`UrlBase = [\"api\"]\` doit servir les fichiers de ./assets sous /api/static/, octet pour octet, avec le Content-Type derive de l'extension (css -> text/css, js -> text/javascript, svg -> image/svg+xml, html -> text/html), et renvoyer 404 sur un fichier absent. La propriete est parsee dans service_parse_static_mount (src/compiler.c), le montage publie au registre durable (src/http_service_runtime.c) et servi au branchement OWL_SVC_RESOLVE_NONE (src/http_exec.c). Un rouge ici pointe l'une de ces trois couches, pas le transport (feat/2477)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve_fichiers_statiques/run.sh'

reg cli-serve-statiques-traversee bin 0 cli-serve-statiques-traversee.log \
    "GARDE ANTI-TRAVERSEE violee : un montage statique laisse remonter hors de son dossier (fuite d'un fichier voisin)." \
    "La garde anti-traversee du montage statique (src/http_exec.c) normalise LEXICALEMENT le suffixe d'URL : URL-decodage UNE passe (le double-encodage \`%252e\` reste litteral), rejet de l'octet nul, split sur / ET backslash, compteur de profondeur (\`..\` remontant au-dessus de la racine = rejet). Les 6 vecteurs (\`../\`, \`%2e%2e/\`, \`%2e%2e%2f\`, \`%252e...\`, \`%5c\`, \`../../../\`) doivent TOUS etre rejetes (code != 200), sans jamais servir secret.txt (fichier voisin hors dossier monte). Tout rejet renvoie un 404 UNIFORME (jamais 403, ne pas reveler la structure FS). Un rouge ici est une vulnerabilite, pas un detail (feat/2477)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve_fichiers_statiques_traversee/run.sh'

reg cli-serve-statiques-multi bin 0 cli-serve-statiques-multi.log \
    "MONTAGE STATIQUE MULTIPLE viole : deux \`FichiersStatiques\` a prefixes disjoints sur le meme ServiceREST ne coexistent pas (un montage masque l'autre, ou l'etancheite croisee fuit)." \
    "Un service declarant deux montages sous \`UrlBase = [\"api\"]\` (\`PrefixeUrl: [\"static\"]\` -> assets_static/, \`PrefixeUrl: [\"media\"]\` -> assets_media/) doit servir chaque fichier octet pour octet sous SON prefixe avec le bon Content-Type (app.css -> text/css sous /api/static/, photo.txt -> text/plain sous /api/media/) ET etancher les prefixes entre eux (un fichier d'un montage renvoie 404 sous le prefixe de l'autre). Un rouge ici pointe la publication multi-montage au registre durable (src/http_service_runtime.c) ou la resolution par prefixe (src/http_exec.c), pas le transport (feat/2489)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve_fichiers_statiques_multi/run.sh'

reg cli-serve-statiques-jonction bin 0 cli-serve-statiques-jonction.log \
    "CONFINEMENT POST-RESOLUTION viole : une jonction (Windows) ou un lien symbolique (POSIX) pose DANS le dossier monte et pointant HORS de ce dossier laisse fuiter un fichier voisin (l'URL ne contient aucun \`..\`, la garde lexicale est aveugle)." \
    "Vecteur distinct de la traversee d'URL : le harnais cree au setup une jonction/lien \`assets/escape -> ../secret_hors_montage\` (supprimee au teardown, jamais commitee) et verifie que GET /api/static/escape/secret_hors.txt repond 404 -- la resolution canonique du chemin final (realpath / GetFinalPathNameByHandle) doit detecter la sortie du dossier monte apres resolution du lien. Si la plateforme interdit de creer la jonction/lien, le harnais SKIP (exit 2, traite comme echec par la batterie : la cible est un poste capable de creer la jonction). Un rouge ici pointe le controle de confinement post-resolution du montage statique (src/http_exec.c) ; une fuite est une vulnerabilite (feat/2477)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve_fichiers_statiques_jonction/run.sh'

reg cli-serve-corps-brut bin 0 cli-serve-corps-brut.log \
    "LECTURE CORPS BRUT REQUETE violee : MoiMême..Requête..Corps ne restitue pas le corps entrant octet pour octet." \
    "En contexte service, \`MoiMême..Requête..Corps\` (miroir lecture de \`..Réponse..Corps\`) doit rendre le corps BRUT de la requete recue, sans aucun parse (ni JSON ni urlencoded). La sous-propriete Corps/Body est reconnue par service_ctx_request_sub_canon (src/compiler.c) et semee byte-exact sur la sous-instance Requête depuis j->corps/corps_len (src/http_exec.c). Le harnais monte \`owl serve\` sur une route POST /api/echo qui renvoie \`MoiMême..Requête..Corps\`, POST un corps arbitraire (ponctuation + newline final) et compare octet pour octet (cmp). Un rouge ici pointe la sous-propriete compiler ou le seed http_exec, pas le transport (feat/2476)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve_requete_corps_brut/run.sh'

reg cli-serve-html-implicite bin 0 cli-serve-html-implicite.log \
    "RENDU IMPLICITE HtmlNœud EN CORPS viole : un HtmlNœud pose en \`MoiMême..Réponse..Corps\` n'est pas rendu/servi en text/html." \
    "Un handler qui pose un HtmlNœud en \`..Réponse..Corps\` doit servir l'arbre rendu (HtmlNœudVersChaîne implicite), Content-Type text/html par defaut, echappement des enfants texte preserve ; une chaine/Buffer pose en Corps reste servi tel quel (non-reg). Le harnais monte \`owl serve\` sur 3 routes (/liste HtmlNœud rendu, /dangereux echappement, /texte string non-reg). Un rouge pointe le branchement HtmlNœud du chemin Corps dans service_rep_depuis_moimeme / execute_service_job (src/http_exec.c) ou owl_html_render_to_cstr (src/stdlib_html.c) (feat/2493 Lot B)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve_html_implicite/run.sh'

reg cli-serve-html-renvoyer bin 0 cli-serve-html-renvoyer.log \
    "RENDU IMPLICITE HtmlNœud EN RETOUR viole : un \`RENVOYER <HtmlNœud>\` / \`RENVOYER <tableau de HtmlNœud>\` n'est pas rendu/servi en text/html." \
    "Un handler qui fait \`RENVOYER <HtmlNœud>\` (ou un fragment \`RENVOYER [nA, nB]\` = tableau non vide 100% HtmlNœud) doit servir l'arbre rendu en text/html par defaut, AVANT le fallback JSON ; un \`RENVOYER <structure>\` reste JSON, un \`RENVOYER <chaine>\` reste texte (non-reg). Le harnais monte \`owl serve\` sur 4 routes (/noeud, /fragment, /texte, /json). Un rouge pointe le branch retVal de execute_service_job (src/http_exec.c) ou owl_html_value_est_fragment / owl_html_render_fragment_to_cstr (src/stdlib_html.c) (feat/2514)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve_html_renvoyer/run.sh'

reg cli-serve-html-corps-litteral bin 0 cli-serve-html-corps-litteral.log \
    "INFERENCE TYPE CIBLE HtmlNœud EN CORPS violee : un littéral \`{...}\` NU affecté à \`MoiMême..Réponse..Corps\` ne compile pas (ou n'est pas servi en text/html)." \
    "Un handler qui fait \`MoiMême..Réponse..Corps = {Balise = h1, Enfants = [\"...\"]}\` (littéral NU, sans variable typée intermédiaire) doit compiler (inférence de type cible HtmlNœud sur l'affectation à Corps/Body, write-side) ET servir l'arbre rendu en text/html. Le harnais monte \`owl serve\` sur une route /page. Un rouge pointe l'armement de g_inline_target_type au site d'affectation ..Réponse..Corps (src/compiler.c, service_ctx_response_sub_canon) (feat/2517 Lot B)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve_html_corps_litteral/run.sh'

reg cli-serve-charset-utf8 bin 0 cli-serve-charset-utf8.log \
    "CHARSET UTF-8 SUR Content-Type DÉDUIT viole : une réponse texte déduite (text/html d'un HtmlNœud, text/plain d'une chaine) ne déclare pas \`; charset=utf-8\`." \
    "OWL stocke tout en UTF-8 : un Content-Type text/* DÉDUIT doit sortir en \`text/html; charset=utf-8\` / \`text/plain; charset=utf-8\`, sinon le navigateur devine Latin-1 -> mojibake sur les accents. \`application/json\` (UTF-8 par spec) et un \`..TypeContenu\` posé explicitement par l'utilisateur restent INCHANGÉS (pas de charset ajouté). Le harnais monte \`owl serve\` sur 4 routes (/html HtmlNœud, /texte chaine, /json structure, /type-explicite TypeContenu posé). Un rouge pointe la déduction type_deduit de execute_service_job / service_rep_depuis_moimeme (src/http_exec.c) (fix/2547)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve_charset_utf8/run.sh'

reg cli-serve-famine-sse bin 0 cli-serve-famine-sse.log \
    "FAMINE DU STATIQUE SOUS FLUX SSE violee : un montage statique (100% C, zero VM) reste coince derriere des flux SSE qui occupent tout le pool de threads de drain." \
    "Sous N=4 flux SSE ouverts concurremment (OWL_VM_THREADS=4), un GET sur un montage FichiersStatiques doit repondre en MOINS de 100 ms de temps HTTP reel (mesure \`curl -w %{time_total}\`, hors cout de spawn du process curl), avec keep-alive et une 2e requete reutilisant la connexion. Contraste de non-trivialite : la MEME fixture expose une route VM triviale (/api/ping) qui, elle, passe par la FIFO d'execution et doit rester affamee sous les memes flux (pas de 200 dans un budget court) -- prouve que c'est le statique qui a ete desengorge, pas un bypass generique. Ce contraste est aussi verrouille deterministe par http_service_flux_test.c::famille_5_anti_famine (F6). Un rouge sur CIBLE pointe execute_service_job / la voie de service statique (src/http_exec.c) ; un rouge sur CONTRASTE signale que le decouplage ne tient plus (fix/2570)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve_famine_sse/run.sh'

reg cli-serve-keepalive-nonfamine bin 0 cli-serve-keepalive-nonfamine.log \
    "FAMINE DE WORKER PAR CONNEXIONS KEEP-ALIVE IDLE violee (fix/2588) : entre deux requetes d'une connexion keep-alive, un worker reste colle a la connexion idle jusqu'au timeout d'inactivite au lieu d'etre libere, si bien que N>=nb_workers connexions idle (un navigateur en ouvre 6) affament une requete fraiche." \
    "Sous NB_IDLE=8 connexions HTTP/1.1 keep-alive tenues OUVERTES-IDLE (une requete statique servie puis plus rien envoye), un GET statique FRAIS doit repondre en MOINS de 100 ms de temps HTTP reel (mesure \`curl -w %{time_total}\`, hors cout de spawn curl). Sans le park/resume event-driven (ADR_0274), les 4 workers sont colles aux connexions idle et la fraiche attend ~5 s (timeout_inactivite_ms). Sanity prealable : la MEME requete SANS connexions idle doit deja etre rapide (assertion non triviale). Ce comportement est aussi verrouille deterministe par http_reacteur_keepalive_test.c (f0 discriminant de famine). Un rouge pointe la boucle keep-alive de http_server.c (conn_ka_avance / le park) ou le garage reacteur de net_tcp_server.c (owl_tcp_pool_reac_gare / reac_on_gare)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve_keepalive_nonfamine/run.sh'

reg cli-serve-control-plane-slowloris bin 0 cli-serve-control-plane-slowloris.log \
    "SLOWLORIS PLAN DE CONTROLE violee (fix/2806, finding F4) : une requete plan de controle (/health, /sante, /v1/models) servie INLINE sur le thread reacteur mono-thread bloque sa lecture d'en-tetes jusqu'au timeout d'en-tetes (5000 ms), si bien qu'un pair qui envoie la ligne de requete puis trickle gele accept/dispatch de TOUTES les autres connexions." \
    "Une connexion vers /health envoie SEULEMENT la ligne de requete puis NE RIEN envoyer pendant 3 s (trickle) : pendant ce temps, un GET statique FRAIS sur une AUTRE connexion doit repondre en MOINS de 800 ms de temps HTTP reel (mesure \`curl -w %{time_total}\`, hors cout de spawn curl). Sans le budget de lecture DUR du service control inline (ADR_0274/fix_2806), le thread reacteur reste bloque sur son read control -> la fraiche attend ~3 s (le trickle). Sanity prealable : la MEME requete SANS connexion control en trickle doit deja etre rapide (assertion non triviale). Un rouge pointe le service control inline de http_server.c (pool_sert_http_controle / le cap echeance_dure dans conn_ka_avance) ou la fermeture non drainante de net_tcp_server.c (owl_tcp_conn_ferme_immediat)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve_control_plane_slowloris/run.sh'

reg cli-sys-env bin 0 cli-sys-env.log \
    "LECTURE VARIABLE D'ENVIRONNEMENT violee : SysVariableEnvironnement ne lit pas une variable OS reellement posee, ou ne fait pas de correspondance EXACTE." \
    "SysVariableEnvironnement(<nom> [, <defaut>]) lit une variable d'environnement du systeme : correspondance EXACTE sur le nom (pas le match prefixe du canon legacy SysEnvironnement), renvoie la VALEUR seule (pas la paire NOM=VALEUR), <defaut> si absente sinon \"\". Le harnais pose OWL_TEST_MYVAR=hello et OWL_TEST_NOM_LONG=x (OWL_TEST_NOM non posee) dans l'environnement du processus owl.exe, cas impossible a exercer depuis un scenario auto-decouvert. S'appuie sur owl_getenv (src/stdlib_file.c). Un rouge pointe fn_sys_env_var (src/stdlib_file.c) (feat/2554)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/sys_variable_environnement/run.sh'

reg cli-openapi-projet bin 0 cli-openapi-projet.log \
    "OWL OPENAPI FRONTIERE PROJET violee : owl openapi ne compile qu'un fichier isole au lieu de la frontiere projet." \
    "\`owl openapi api.owl\` doit resoudre la frontiere projet (meme moteur que \`owl serve\`) et compiler les fichiers voisins (compagnons defs+corps AVANT l'entree), pour qu'un ServiceREST reference un ETAT_X declare dans un voisin ; le document OpenAPI genere reste ENTRY-SPECIFIC (le service declare dans le fichier cible). Le harnais monte \`owl openapi api.owl\` sur {projet.owl, etat_facture.owl, api.owl} : avant le fix, la compilation echoue sur 'ETAT_Facture inconnue'. Un rouge ici pointe handle_openapi_command (src/main.c) ou owl_serve_compile_projet (src/owl_serve.c), pas le compilateur (fix/1990)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/openapi_projet/run.sh'

reg cli-openapi-double-exec bin 0 cli-openapi-double-exec.log \
    "OWL OPENAPI DOUBLE-EXECUTION violee : owl openapi rejoue le top-level du projet (projet.owl) et salit le JSON stdout." \
    "\`owl openapi <entree>\` dans un projet doit executer le top-level de la frontiere (compagnons + entree) EXACTEMENT une fois, et n'emettre QUE le document OpenAPI sur stdout. Avant le fix, une pre-passe \`compagnons_service_count\` (src/owl_serve.c) EXECUTAIT le top-level des compagnons juste pour compter leurs services (situer le suffixe de l'entree), puis la vraie compilation le rejouait -> double-execution ; le \`Trace\` du top-level partait de surcroit sur stdout, polluant le JSON. Le fix passe la pre-passe en compile-only (project_compile_sources_only, src/project_run.c : les ServiceREST sont enregistres a la compilation, pas besoin d'executer) et redirige la sortie user vers stderr pendant le run (src/main.c, handle_openapi_command). Le harnais monte {projet.owl (Trace marqueur), bonjour.owl (ServiceREST)} : le marqueur doit apparaitre 1 seule fois AU TOTAL, absent de stdout, present sur stderr, et stdout reste un document OpenAPI valide. Un rouge ici pointe compagnons_service_count (src/owl_serve.c), project_compile_sources_only (src/project_run.c) ou la redirection (src/main.c), pas le compilateur (fix/2379)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/openapi_double_exec/run.sh'

reg cli-prescan-servicerest bin 0 cli-prescan-servicerest.log \
    "PARTICIPATION PRESCAN SERVICEREST violee : un fichier ServiceREST-only n'est pas reconnu comme compagnon en mode projet." \
    "\`prescan_after_est_is_dsl_block\` (src/prescan.c:477-491) doit reconnaitre \`ServiceREST\` au meme titre que Classe/Fenetre/Etat/Projet/Theme/CollectionDeProcedures : sinon \`project_companion_in_compile_scope\` (src/project_run.c) exclut de la compilation tout fichier qui ne declare RIEN d'autre qu'un ServiceREST sous un \`projet.owl\` (mode projet) -- une operation HTTP dupliquee dans ce service (erreur normalement fatale) reste alors muette sous \`owl .\`. Le harnais compare aussi deux non-regressions (ServiceREST-only valide, projet sans ServiceREST) qui doivent rester propres avant ET apres le fix. Un rouge sur le 1er cas pointe la whitelist de prescan.c, pas le compilateur (fix/1986)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/prescan_servicerest/run.sh'

reg cli-serve-projet-i18n bin 0 cli-serve-projet-i18n.log \
    "OWL SERVE MODE PROJET FIDELE violee : owl serve ne boote pas l'i18n de projet.owl (contournement ADR_0203)." \
    "\`handle_serve_command\` (src/main.c) force \`projet.mode_projet = 0\` (mode script), donc \`project_run_ex\` (src/project_run.c) ne boote jamais l'i18n depuis \`projet.owl\` (\`owl_boot_project_i18n\` gate sur \`isProjectMode\`). Le harnais monte un ServiceREST (fichier ET dossier) sous un \`projet.owl\` declarant \`Langues = [langueAnglais]\` et interroge une route qui renvoie \`LangueSource()\` : attendu 'en-US' apres fix/1986 (vrai mode projet, ADR_0203 amende), 'fr-FR' (repli par defaut) aujourd'hui. Un rouge ici pointe handle_serve_command/owl_serve.c/http_exec.c, pas le compilateur (fix/1986)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve_projet_i18n/run.sh'

reg cli-projet-sousdossier-accentue bin 0 cli-projet-sousdossier-accentue.log \
    "SCAN SOUS-DOSSIER ACCENTUE violee : un compagnon de projet dans un sous-dossier au nom accentue n'est pas trouve (Windows)." \
    "Le scan recursif des compagnons de projet (project.c) passe encore par une API narrow (opendir/FindFirstFileA) : un sous-dossier au nom UTF-8 multi-byte (ex. 'sousdossier_été') est rate, son compagnon n'est jamais compile, et un appel a une procedure qui y est declaree echoue en 'fonction/procedure inconnue'. Windows-only -- sur Linux le scan est deja UTF-8 natif, ce harnais y est vert des aujourd'hui. Un rouge ici pointe la migration project.c vers owl_os (fix/2701, vague 1 frontiere OS)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/projet_sousdossier_accentue/run.sh'

reg cli-projet-script-dossier-accentue bin 0 cli-projet-script-dossier-accentue.log \
    "LANCEMENT SCRIPT DOSSIER ACCENTUE violee : 'owl script.owl' depuis un dossier accentue contenant projet.owl echoue a l'ouverture (Windows)." \
    "La resolution de frontiere projet (recherche marqueur + normalisation _fullpath, project.c) reste narrow sur Windows : un segment de chemin accentue est tronque/mal decode et l'ouverture du dossier echoue ('cannot open directory ... code 65') avant meme de compiler le script. Windows-only -- sur Linux la resolution est deja UTF-8 native, ce harnais y est vert des aujourd'hui. Un rouge ici pointe la migration project.c vers owl_os (fix/2701, vague 1 frontiere OS)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/projet_script_dossier_accentue/run.sh'

reg cli-serve-multi-service bin 0 cli-serve-multi-service.log \
    "OWL SERVE COLLISION DE ROUTES violee : deux ServiceREST voisins declarant la meme route servent en silence (premier-gagne), et le message de demarrage ne nomme que le 1er service." \
    "\`owl_serve_prepare_projet\` (src/owl_serve.c) doit detecter, a travers TOUS les ServiceREST de la frontiere projet, deux OperationHTTP declarant le meme couple (methode, chemin resolu) et refuser de demarrer avec un message nommant le conflit (fail-loud, jamais de premier-declare-gagne silencieux) ; le message de demarrage doit aussi nommer TOUS les services servis (ou un compte), pas seulement \`owl_service_registry_at(0)\`. Le harnais monte 3 fixtures (collision/, union_distinctes/, mono/) : collision doit refuser de demarrer (aujourd'hui il demarre quand meme -> rouge), union_distinctes doit servir les 2 routes ET nommer les 2 services dans le message (aujourd'hui seul le 1er est nomme -> rouge sur le message), mono est une non-regression (vert). Recouvrement wildcard hors scope (fix/1971 parque), se limiter a la collision exacte. Un rouge ici pointe owl_serve_prepare_projet/compagnons_service_count (src/owl_serve.c), pas le compilateur (feat/1911)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/serve_multi_service/run.sh'

reg cli-dev-injection bin 0 cli-dev-injection.log \
    "INJECTION DEV-ONLY violee : le client de reload \`owl dev\` n'est pas injecte dans les pages text/html (ou fuit en mode \`owl serve\` prod, ou s'injecte hors text/html)." \
    "Une page text/html servie par \`owl dev\` doit contenir le script pointant /__owl_dev/reload, injecte avant </body> ; la MEME page sous \`owl serve\` ne doit RIEN contenir ; une reponse non-HTML (/texte) jamais injectee, dans aucun mode. L'injection vit dans src/owl_dev.c (wrapper handler_rep sur corps bufferise text/html). Un rouge ici pointe le wrapper d'injection (feat/2539)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/dev_injection/run.sh'

reg cli-dev-reload-endpoint bin 0 cli-dev-reload-endpoint.log \
    "ENDPOINT RELOAD violee : GET /__owl_dev/reload ne sert pas de flux SSE sous \`owl dev\` (ou l'endpoint existe en mode \`owl serve\` prod)." \
    "Sous \`owl dev\`, GET /__owl_dev/reload doit repondre Content-Type: text/event-stream (flux tenu par le wrapper dev, hors executeur VM, pour survivre au swap) ; sous \`owl serve\` l'endpoint n'existe pas (404). Vit dans src/owl_dev.c (wrapper handler_rep). Un rouge ici pointe le canal SSE de reload (feat/2539)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/dev_reload_endpoint/run.sh'

reg cli-dev-resilience bin 0 cli-dev-resilience.log \
    "RESILIENCE RELOAD violee : une erreur de compilation en cours de run abat le serveur owl dev au lieu de conserver l'ancien service." \
    "Pendant qu'\`owl dev\` tourne, une mutation rendant le .owl surveille invalide doit : recompiler (watch mtime ~250 ms), ECHOUER proprement, afficher l'erreur au terminal, et RESTAURER le dernier etat vert (l'ancien contenu reste servi, 200). Le serveur ne tombe jamais. La sequence arret/redemarrage sequentiel + restauration du dernier etat vert vit dans src/owl_dev.c (reload_recompile). Un rouge ici pointe la boucle de reload, pas le compilateur (feat/2539)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/dev_resilience_compile_error/run.sh'

reg cli-dev-reload-sous-flux bin 0 cli-dev-reload-sous-flux.log \
    "ROBUSTESSE RELOAD SOUS FLUX violee : un reload (recompilation -> swap d'executeur) PENDANT que des flux SSE sont en vol fait tomber owl dev ou laisse le canal de reload muet." \
    "Pendant qu'\`owl dev\` sert N flux SSE dont la route boucle AVANT son 1er FluxÉcrit (worker tenu), une mutation du .owl surveille declenchee PENDANT cette fenetre (recompile -> swap) ne doit JAMAIS faire tomber le process (kill -0), doit laisser un GET statique repondre 200 APRES le reload, et /__owl_dev/reload doit pousser \`event: reload\`. Garde de non-regression posee EN AMONT de l'activation de l'async en owl dev (fix_2585, cf. hasards H2/H3 de l'ADR_0273 amende) -- passe deja aujourd'hui via le chemin synchrone, mordra vraiment une fois l'async cable. Vit dans src/owl_dev.c (reload_recompile). Un rouge ici pointe un crash ou une regression du canal de reload, pas le compilateur (fix/2585)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/dev_reload_sous_flux/run.sh'

reg cli-dev-famine-sse bin 0 cli-dev-famine-sse.log \
    "FAMINE DU STATIQUE SOUS FLUX SSE (owl dev) violee : un montage statique (100% C, zero VM) reste coince derriere des flux SSE qui occupent tout le pool de threads de drain, sous \`owl dev\`." \
    "Sous N=4 flux SSE ouverts concurremment (OWL_VM_THREADS=4) sous \`owl dev\`, un GET sur un montage FichiersStatiques doit repondre en MOINS de 100 ms de temps HTTP reel (mesure \`curl -w %{time_total}\`, hors cout de spawn du process curl), avec keep-alive et une 2e requete reutilisant la connexion. Verrou e2e de la couche 2 swap-safe (handoff async des routes flux, fix/2570) portee sur \`owl dev\` (src/owl_dev.c), qui montait son pool SANS cette couche. Un rouge pointe le montage statique de execute_service_job cote owl dev (fix/2585)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/dev_famine_sse/run.sh'

reg cli-dev-prefixe-message bin 0 cli-dev-prefixe-message.log \
    "PREFIXE MESSAGE COMMANDE violee : la resolution de frontiere partagee (serve_resout_frontiere) prefixe ses erreurs avec un nom de commande code en dur au lieu de la commande reellement appelee." \
    "Dans un dossier sans projet.owl et sans argument, \`owl dev\` doit emettre un message prefixe 'owl dev : …' (jamais 'owl serve : …') ; \`owl serve\` dans la meme situation doit toujours emettre 'owl serve : …'. Le prefixe est parametre par serve_resout_frontiere(cmd, …) dans src/main.c. Un rouge ici pointe le passage du nom de commande (fix/2548)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/dev_prefixe_message/run.sh'

reg cli-pdf-console-parity bin 0 cli-pdf-console-parity.log \
    "PARITE PDF CONSOLE/GUI violee : owl-cli --check (registre console, sans Qt) et owl.exe --check rendent des verdicts differents sur les natives PDF." \
    "owl-build compile le C dans un process CONSOLE (owl_runtime_console, sans OWL_HAS_GUI) : son registre doit annoncer les signatures des 42 natives Etats/PDF pour que le portail de compile recale/accepte un projet PDF EXACTEMENT comme l'exe GUI qu'il produit (parite du verdict). Les donnees de registre vivent dans src/stdlib_pdf_defs.c (Qt-free), enregistrees inconditionnellement par owl_stdlib.c ; les impls Qt (stdlib_pdf.c) sont injectees en GUI seulement via stdlib_pdf_impls_wire(). Le harnais compare owl.exe --check vs owl-cli.exe --check sur 4 fixtures (valid_fr, valid_en, arity, enum) : un rouge pointe le split stdlib_pdf_defs.c, le guard-relax impl=NULL d'owl_registry_register_module, ou l'ordre d'init owl_stdlib.c (fix/2224), pas le compilateur. SKIP gracieux si owl-cli.exe absent (build sans OWL_DEV_TOOLS)." \
    'if [ -x "$PWD/$BUILDDIR/owl-cli.exe" ]; then OWL_BIN="$PWD/$BUILDDIR/owl$EXE" OWL_CLI_BIN="$PWD/$BUILDDIR/owl-cli.exe" bash tests/cli/pdf_console_parity/run.sh; else echo "owl-cli.exe absent -> SKIP (build OWL_DEV_TOOLS=ON pour exercer la parite)"; fi'

reg cli-print-to-printer bin 0 cli-print-to-printer.log \
    "DESTINATION IMPRIMANTE violee : iDestination(iImprimante) ne peint pas sur le QPrinter (retombee en stub)." \
    "feat/0902 Lot 0 : iDestination(iImprimante) doit ouvrir un doc d'impression peignant sur le QPrinter courant (owl_pdf_open_printer, src/pdf_qt.cpp, 3e mode de OwlPdfDoc a cote de QPdfWriter/QImage) et iFinImprime declencher le spool (painter->end). En CI headless (pas d'imprimante physique) le hook OWL_PRINTER_OUTPUT_FILE derive le QPrinter vers un PDF fichier, ce qui exerce le chemin de rendu reel ; le harnais verifie que iDestination(iImprimante)+iImprime+iFinImprime produisent un flux non vide a signature %PDF. Un rouge ici pointe owl_pdf_open_printer (pdf_qt.cpp) ou la branche iImprimante de fn_i_destination (src/stdlib_pdf.c), pas le compilateur." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/print_to_printer/run.sh'

reg cli-ui-console-parity bin 0 cli-ui-console-parity.log \
    "PARITE UI CONSOLE/GUI violee : owl-cli --check (registre console, sans Qt) et owl.exe --check rendent des verdicts differents sur les natives UI." \
    "owl-build compile le C dans un process CONSOLE (owl_runtime_console, sans OWL_HAS_GUI) : son registre doit annoncer les signatures des 108 natives UI (+ leurs enums touche/fsel/modeTaille/recherche) pour que le portail de compile recale/accepte un projet UI EXACTEMENT comme l'exe GUI qu'il produit (parite du verdict). Les donnees de registre vivent dans src/stdlib_ui_defs.c (Qt-free), enregistrees inconditionnellement par owl_stdlib.c ; les impls Qt (stdlib_ui.c) sont injectees en GUI seulement via stdlib_ui_impls_wire(). Le harnais compare owl.exe --check vs owl-cli.exe --check sur 4 fixtures (valid_fr, valid_en, arity, enum) : un rouge pointe le split stdlib_ui_defs.c, la migration des enums UI en inconditionnel, ou l'ordre d'init owl_stdlib.c (fix/2226), pas le compilateur. SKIP gracieux si owl-cli.exe absent (build sans OWL_DEV_TOOLS)." \
    'if [ -x "$PWD/$BUILDDIR/owl-cli.exe" ]; then OWL_BIN="$PWD/$BUILDDIR/owl$EXE" OWL_CLI_BIN="$PWD/$BUILDDIR/owl-cli.exe" bash tests/cli/ui_console_parity/run.sh; else echo "owl-cli.exe absent -> SKIP (build OWL_DEV_TOOLS=ON pour exercer la parite)"; fi'

reg cli-terminaison-allouer-ternaire bin 0 cli-terminaison-allouer-ternaire.log \
    "TERMINAISON DU PARSEUR violee : owl --check boucle a l'infini (runaway RAM/CPU) sur un groupe ( laisse ouvert contenant un closer de recuperation." \
    "Un groupe \`(\` laisse ouvert ET contenant un closer de recuperation (\`sinon\`/\`faire\`/\`enfin\`) a l'interieur fait boucler le parseur : parse_precedence (refuseBoundary, bracketDepth>0) ET synchronize() rendent tous deux la main SANS consommer ce token, et la boucle de declarations re-entre a l'infini. Declencheur reel emis par un convertisseur tiers : \`allouer un cX(1 ? \"a\" sinon \"\")\`. La garde de progression (compile_impl / compile_in_project / _split, src/compiler.c) force une avance quand une iteration n'a consomme aucun token. Le harnais passe chaque cas par un sous-process borne par timeout : rouge = TIMEOUT (non-terminaison), vert = terminaison rapide + erreur de compilation propre. Un rouge ici pointe la garde de progression des boucles de declarations top-level, pas les token-sets de recuperation (fix/2425)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/check_terminaison_allouer_ternaire/run.sh'

reg cli-lang-flag-precommande bin 0 cli-lang-flag-precommande.log \
    "RACCOURCI DE LANGUE PRE-COMMANDE non reconnu : owl --en/--fr <commande> imprime l'usage au lieu d'executer la commande." \
    "Les raccourcis de langue \`--en\`/\`--fr\` doivent etre reconnus en position pre-commande, au meme titre que \`--lang en\`/\`--lang fr\`. parse_session_flags (src/main.c) les stripe d'argv et bascule le rendu des diagnostics (owl_error_render_set_lang_en). Un rouge ici = \`--en\`/\`--fr\` laisse dans argv et pris pour la commande par le dispatch -> banniere d'usage au lieu du diagnostic (fix/2462). Le harnais exerce \`owl --en --check\` (attend un diagnostic ANGLAIS), \`owl --fr --check\` (FRANCAIS), et les formes longues \`--lang en/fr\` comme temoins de non-regression." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/lang_flag_precommande/run.sh'

reg cli-generique-fragments-bilingue bin 0 cli-generique-fragments-bilingue.log \
    "INVARIANT BILINGUE violé : les fragments substitués des messages d'erreur génériques restent en français sous --lang en." \
    "Les templates EN des erreurs génériques (owl_errors.def) sont corrects, mais les valeurs substituées {container} (\`cX de Y\`) et {clause} (\`T implemente iIface\`) étaient construites par le compilateur (src/compiler.c) avec les mots-clés FR \`de\`/\`implemente\` même en mode anglais -> message mi-FR mi-EN. Le fix sélectionne \`of\`/\`implements\` via owl_error_render_lang_is_en() à la construction des fragments. Un rouge ici = soit un fragment FR (\` de \`/\`implemente\`) fuit en sortie EN, soit la forme FR a dérivé (témoin de non-régression). Le harnais exerce \`owl --lang en/fr --check\` sur un générique mal contraint (fix/2710)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/generique_fragments_bilingue/run.sh'

reg cli-build-redirect bin 0 cli-build-redirect.log \
    "REDIRECT PACKAGING violé : owl build ne renvoie plus vers l'outil owl-build / la fiche packaging." \
    "owl.exe est runtime-only (la commande build vit dans le binaire dédié owl-build). \`owl build\` doit être intercepté dans le dispatch (src/main.c) AVANT le fallback « lance le dossier/fichier », pour imprimer sur stderr un message actionnable qui renvoie vers \`owl-build\` et \`owl learn packaging\`, avec EXIT 64 (usage-error CLI). Un rouge ici = soit le redirect a disparu (retour au fallback trompeur « aucun point d'entrée … dans 'build' » EXIT 0), soit le code de sortie a dérivé. La découvrabilité de la création d'exécutable passe aussi par l'aide (owl aide cite \`owl learn packaging\`), couverte par --self-test-cli (fix/2645, support #458)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/build_redirect/run.sh'

reg cli-renvoyer-exit-code bin 0 cli-renvoyer-exit-code.log \
    "CODE DE SORTIE PROCESS violé : un RENVOYER <entier> au top-level ne pilote pas \$?/%ERRORLEVEL%." \
    "Un \`RENVOYER <entier>\` au TOP-LEVEL du programme (top-level du script lancé, ou top-level de projet.owl en mode projet — ADR_0120) pilote le code de sortie du process : 7->7, 255->255, 3.9->3 (tronqué), \"abc\"->0 (non-entier), absent->0. Un RENVOYER dans une PROCEDURE appelée n'affecte PAS le code (retour à l'appelant). En mode projet, le top-level de projet.owl gagne ; Fermeture() (teardown) est ignorée pour le code de sortie. FinProgramme(<codeFermeture>) : le booléen exécute (Vrai) ou saute (Faux) le code de fermeture du projet, et sort toujours 0. Le harnais joue chaque cas en SOUS-PROCESS ($? non observable in-process). Un rouge ici pointe la capture OP_RETURN top-level (vm.exit_code, src/vm.c), sa fenêtre (vm.capture_exit_code posé par src/project_run.c), le wiring main.c, ou fn_fin_programme (src/stdlib_ui.c) — fix/2491." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/renvoyer_exit_code/run.sh'

reg cli-f9-fenetre-mono-ouverture bin 0 cli-f9-fenetre-mono-ouverture.log \
    "DOUBLE OUVERTURE F9 : \`owl <FEN>\` ouvre la fenêtre deux fois quand un projet.owl voisin la désigne comme FenêtreDémarrage." \
    "F9 dans l'éditeur lance \`owl <FEN>\` en mode FICHIER : un fichier-fenêtre pur s'auto-ouvre via le GO-mode (src/main.c, go_local_postrun). Quand le dossier contient un projet.owl avec \`FenêtreDémarrage = <cette FEN>\`, le lancement est résolu en mode projet (projet.owl ancêtre) et project_run ouvrait EN PLUS la fenêtre de démarrage -> double ouverture (ouvre #1, l'utilisateur ferme, ouvre #2). L'ouverture de la FenêtreDémarrage doit être réservée au lancement PROJET réel (entrée = projet.owl, \`owl <dossier>\` / Ctrl+F9) : gate \`projetIdx == entry\` dans src/project_run.c. Un rouge ici = soit la FenêtreDémarrage tire de nouveau en mode fichier (régression du gate), soit le GO-mode a cessé d'ouvrir (le cas sans projet.owl tomberait à 0). Le harnais compte les ouvertures via un marqueur tracé depuis FinInitialisation, en sous-process GUI offscreen (fix/2787)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/f9_fenetre_demarrage_mono_ouverture/run.sh'

reg cli-projet-telemetrie-declarative bin 0 cli-projet-telemetrie-declarative.log \
    "ACTIVATION DECLARATIVE TELEMETRIE CASSEE : le champ Télémétrie de projet.owl n'auto-active/auto-configure plus, ou casse la cohérence avec les natives runtime." \
    "\`Télémétrie = { Serveur = ..., Activée = Vrai, ... }\` dans le bloc PROPRIETES de \`projet.owl\` doit auto-configurer et auto-activer la télémétrie au lancement SANS appel natif dans le code métier, exposer la config en cascade (\`MonApp..Télémétrie..Serveur\`), atteindre le teardown (\`Fermeture\`) sans incident, cohabiter sans casse avec les natives runtime (\`TélémétrieDésactive\`/\`TélémétrieActive\`), et laisser le défaut OFF intact quand le bloc est absent (feat/2824, follow-up feat/2800). Le harnais joue 3 projets réels (\`case_active\`, \`case_defaut\`, \`case_coherence_native\`) et vérifie les PASS internes + exit 0 + absence de FAIL. Un rouge ici pointe soit le parsing du champ \`Télémétrie\` dans \`src/compiler.c\`, soit l'auto-configure/auto-active/auto-flush dans \`src/owl_telemetrie.{c,h}\`/\`src/stdlib_telemetrie.c\`." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/projet_telemetrie_declarative/run.sh'

reg cli-projet-cascade-proprietes-composites bin 0 cli-projet-cascade-proprietes-composites.log \
    "CASCADE PROPRIETE COMPOSITE PROJET CASSEE : le bloc PROPRIETES de projet.owl n'accepte plus la forme cascade \`Prop..champ = valeur\` sur une propriété composite, ou sa sémantique de mélange avec le littéral groupé a dérivé." \
    "Le bloc PROPRIETES de \`projet.owl\` accepte, pour une propriété COMPOSITE (FormatNombre, FormatMonétaire, Télémétrie), la forme cascade \`Prop..champ = valeur\` en plus du littéral groupé \`Prop = { ... }\`, à l'identique de la cascade widget. Sémantique de mélange sur une même racine : une cascade MUTE l'instance en place (les champs non touchés survivent), un littéral RECLONE une instance fraîche (efface tout, y compris les champs non redéclarés). Le harnais joue 3 projets réels (\`case_cascade_simple\`, \`case_melange_litteral_puis_cascade\`, \`case_melange_cascade_puis_litteral\`) et vérifie les PASS internes + exit 0 + absence de FAIL. Un rouge ici pointe le routage de la cascade \`..\` dans le bloc PROPRIETES Projet (src/compiler.c, projet_emit_cascade_property). Le refus du point SIMPLE \`Prop.champ\` est verrouillé à part dans tests/compile-error/projet_propriete_composite_point_simple (self-test compile-error)." \
    'OWL_BIN="$PWD/$BUILDDIR/owl$EXE" bash tests/cli/projet_cascade_proprietes_composites/run.sh'

reg real-to-str-locale none 0 real-to-str-locale.log \
    "LOCALE VIOLEE : owl_real_to_str fuit le separateur decimal de LC_NUMERIC." \
    "owl_real_to_str (src/value.c) doit toujours serialiser un reel avec un point decimal, quel que soit le LC_NUMERIC actif du processus — c'est la fonction canon utilisee par TOUTE serialisation reelle (JSON, OOXML, console...). Le harnais force une locale a separateur virgule (fr_FR/de_DE) DANS SON PROPRE PROCESSUS puis appelle la fonction extraite EN DIRECT depuis src/value.c (pas de copie). Si aucune locale virgule n'est disponible sur la machine, le check est un SKIP explicite (exit 0 logge), jamais un vert silencieux qui ne prouve rien (cf fix/1805)." \
    'bash tests/runtime_c/real_to_str_locale/run.sh'

reg sentinel-offset-dup none 0 sentinel-offset-dup.log \
    "DETECTION DE COLLISION D'OFFSET SENTINELLE cassee : owl_sentinel_scan_duplicates ne rapporte plus les doublons." \
    "La regle no_duplicate_sentinel_offset (registry self-test, Regle 68) attrape deux bases '#define OWL_X_BASE OWL_SENTINEL_OFFSET(n)' au meme n, qui produisent des valeurs int32 identiques (OWL_SENTINEL_OFFSET est une fonction pure de n) — collision bit-a-bit entre familles de constantes, invisible pour --self-test-registry qui itere le registre et non la source (classe du bug feat_2359 : OWL_CONTINENT_BASE vs OWL_LOG_BASE a l'offset 108). Le harnais extrait owl_sentinel_scan_duplicates EN DIRECT depuis src/registry_self_test.c (pas de copie) et la nourrit de buffers synthetiques : collision cross-famille, anti-faux-positif (ligne de definition de la macro + commentaire), offsets distincts, redefinition de meme nom, doublons multiples. Un rouge ici pointe la fonction de detection, pas le registre (cf fix/2369)." \
    'bash tests/runtime_c/sentinel_offset_dup/run.sh'

reg payload-cache-secure none 0 payload-cache-secure.log \
    "CACHE D'EXTRACTION NON DURCI : secure_cache_dir adopte un repertoire de cache hostile (symlink / dossier d'autrui / world-writable)." \
    "Le cache single-file <TEMP>/owl-build-<size_hex> (owl-build/mega) a un nom PREVISIBLE (cle = taille du payload). Sur un /tmp POSIX partage, un attaquant local pre-cree ce dossier + une toolchain malveillante ; sans garde owl-build l'adopte et l'execute (RCE). secure_cache_dir (src/payload_extract.c) cree le dossier en EXCLUSIVITE (mkdir 0700 : echec si deja present) OU, s'il pre-existe, n'y fait confiance que si c'est un vrai dossier (pas un symlink), possede par l'uid courant, non accessible en ecriture par group/other. Le harnais extrait la fonction EN DIRECT depuis le source (pas de copie) et la nourrit de fixtures de systeme de fichiers synthetiques : creation fraiche, reutilisation saine, symlink, fichier, dossier 0777. Un rouge ici pointe la fonction de durcissement, pas le packager. POSIX only (SKIP sur Windows : %TEMP% per-user, menace neutralisee) — cf fix/2813." \
    'bash tests/runtime_c/payload_cache_secure/run.sh'

reg translate-iteration bin 0 translate-iteration.log \
    "TRADUCTION DU MOT D'ITERATION violee : owl translate laisse du francais dans une sortie EN (ou l'inverse)." \
    "Les sept formes d'iteration (TOUT/TOUTE/TOUS/CHAQUE, EACH/EVERY/ALL) forment un groupe de synonymes a UN canon par langue : TOUT en FR, EACH en EN (fix/1531, ADR_0101 amende). Toutes restent acceptees en entree — le harnais le verifie aussi — mais la sortie de translate doit etre monolingue et canonique. Le collapse ne se declenche qu'au changement de langue (une cible egale a la langue du fichier laisse la forme ecrite, pour ne pas casser l'accord grammatical FR). Le pairing vit dans fmt_keywords[] (colonne partner, formatter.c) : un rouge ici pointe cette table ou fmt_kw_emit_form(), pas le compilateur." \
    'OWL_BIN="$OWL" bash tests/translate/iteration/run.sh'

reg translate-property-families bin 0 translate-property-families.log \
    "FAMILLES DE TRADUCTION violees : owl translate laisse du francais dans une sortie EN (ou l'inverse) sur une des familles surveillees." \
    "Quatre familles echappent au chemin mot-cle/native standard et se traduisent silencieusement de travers : cles DSL du bloc \`est un Projet\` (Langues<->Languages, FenetreDemarrage<->StartupWindow), acces propriete en cascade \`..Prop\` (..Valeur<->..Value, ..Libelle<->..Caption), methodes fluentes accentuees du Tenseur (.Retropropage<->.Backpropagate, .EntropieCroisee<->.CrossEntropy, .DescenteGradient<->.GradientDescent) et l'elision \`d'\` devant voyelle (\`tableau d'entiers\`<->\`array of integer\`). Le harnais verrouille chaque face separement (sens casse ET sens deja correct comme garde de non-regression), plus un round-trip composite. L'elision EN->FR est translate-only : le formatter n'est PAS touche (il tolere toujours \`de entiers\`). Un rouge ici pointe le moteur translate (owl_translate) et fmt_keywords[]/fmt_coll_elem_fr_starts_vowel dans formatter.c, pas le compilateur." \
    'OWL_BIN="$OWL" bash tests/translate/property_families/run.sh'

reg translate-font-police-cascade bin 0 translate-font-police-cascade.log \
    "CASCADE POLICE/FONT violee : owl translate laisse une sous-propriete de Police/Font non traduite derriere un receveur indexe." \
    "La cascade en ligne \`..Font..<sousprop>\` / \`..Police..<sousprop>\` (support #455) echappe au marcheur de cascade standard quand le receveur est indexe/non resolu (\`Cellule[1,1]\`, \`CAL[date]\`) : seul le top segment (Police<->Font) est traduit, la sous-propriete (Nom/Taille/...) reste verbatim. Reprise maison du correctif invite, cible UNIQUEMENT Police/Font (le mecanisme racine sur Cadre/Bordure n'est pas corrige, decision coordinator fix/2644). Le harnais verrouille les deux sens, un second receveur/sous-propriete, et une garde homonyme-safety (champ utilisateur Police dans une Structure, accede par \`.\`, jamais \`..\` — doit rester vert avant et apres le fix). Un rouge sur A/B/B' pointe le marcheur de cascade inline (afterDoubleDot, formatter.c) ; un rouge sur C est une regression du perimetre." \
    'OWL_BIN="$OWL" bash tests/translate/font_police_cascade/run.sh'

reg formatter-accented-keywords bin 0 formatter-accented-keywords.log \
    "MOTS-CLES ACCENTUES DU FORMATTER violes : À / _À_ / ÉLÉMENT / SÉPARÉE ne sont plus canonises, ou le PAR d'iteration fuit." \
    "Ces quatre formes ont une entree dans fmt_keywords[] (formatter.c) qui restaure accent + casse ; sans elle, la forme survit par absence de traitement (le meme angle mort que fix/1349 sur État). Le PAR d'iteration (POUR TOUT ... SÉPARÉE PAR) passe en MAJUSCULE par un cas special seenPourTout symetrique du DE (fix/0660), tandis que le par de dimensions/tri reste minuscule. Un rouge ici pointe fmt_keywords[] ou le cas special PAR, pas le compilateur." \
    'OWL_BIN="$OWL" bash tests/formatter/accented_keywords/run.sh'

reg formatter-string-prefix bin 0 formatter-string-prefix.log \
    "PREFIXE CHAINE INTERPOLEE : owl fmt corrompt la forme prefixe-pourcent-guillemet en inserant un espace parasite (pourcent colle au guillemet -> pourcent espace guillemet)." \
    "Le prefixe pourcent colle au guillemet ouvre une chaine interpolee (scanner scan_string_interp : au pourcent, si le caractere suivant est un guillemet, c'est une chaine, pas l'operateur modulo). Un espace injecte entre le pourcent et le guillemet fait redevenir le pourcent l'operateur modulo -> code valide corrompu au save (violation invariant 4, le formatter est gatekeeper canonique). Le harnais verrouille le round-trip byte-identique de la chaine prefixee et de sa variante interpolee, plus la non-regression de l'operateur modulo a pourcent b et des 3 autres formes de chaine. Un rouge ici pointe l'emission du token pourcent dans formatter.c, pas le compilateur." \
    'OWL_BIN="$OWL" bash tests/formatter/string_prefix/run.sh'

reg formatter-type-name-en-passthrough bin 0 formatter-type-name-en-passthrough.log \
    "PASSTHROUGH NOM DE TYPE EN : owl fmt FR-ifie le nom d'un type compose ecrit en forme EN (ou inversement) au lieu de le laisser verbatim." \
    "Le chemin type du formatter (formatter.c) ne matche que l'ASCII -> canon FR ; il n'a aucun chemin de preservation EN pour les types purs, donc un token de type en forme EN est laisse verbatim (passthrough). Depuis que la resolution de type reconnait nameEN (fix/2253), une declaration 'x est un <TypeEN>' compile : le formatter ne doit surtout pas la reecrire vers la forme FR au save (violation invariant 3 bilingue + invariant 4 gatekeeper : un code EN se ferait FR-ifier sous l'utilisateur). Le harnais verrouille le passthrough EN (resolue ou non), la non-regression de la forme FR canon, et l'idempotence. Un rouge ici pointe le chemin type de formatter.c, pas le compilateur." \
    'OWL_BIN="$OWL" bash tests/formatter/type_name_en_passthrough/run.sh'

reg ui-min-floors bin 0 ui-min-floors.log \
    "PLANCHERS DE TAILLE : ce qui est publie a l'editeur n'est plus ce que le moteur applique." \
    "La section 'ui_min_floors' de owl --vscode-data donne, par famille de champ, la taille en dessous de laquelle un layout ne descend jamais. L'apercu du designer s'en sert pour dessiner la taille REELLE d'une fenetre — celle qui s'ouvrira, pas celle qui est ecrite. Un plancher publie qui diverge de celui applique redonne exactement le defaut que ce chantier ferme : un nombre qui ment sans que rien ne le dise. Le log nomme la famille et l'axe fautifs." \
    'OWL_BIN="$OWL" bash tests/ui_min_floors/run.sh'

reg compiler-tests bin 0 compiler-tests.log \
    "COMPILER SNAPSHOT TESTS echec apres ce build :" \
    "catalog / fmt-context-aware ont derive — verifier tests/compiler/*/*.expected.*" \
    'bash scripts/run_compiler_tests.sh "$OWL"' \
    6000
# ^ budget 8e champ : compiler-tests boucle sur des centaines de fixtures, chacune
# un spawn owl.exe. Sous un antivirus qui taxe chaque spawn (~8 s au lieu de ~0,1 s,
# cf ), le total legitime passe de ~1674 s a ~3600 s et depassait le defaut
# 3000 s -> faux TIMEOUT. 6000 s absorbe la taxe, un vrai hang (19000 s+) reste tue.

reg segfault-unwind bin 0 segfault-unwind-test.log \
    "SEGFAULT UNWIND NON-REGRESSION echec apres ce build :" \
    "fix/0236 regression — erreur runtime levee depuis native re-entrante segfault au teardown." \
    'bash scripts/run_segfault_unwind_test.sh "$OWL"'

reg opinvoke-unwind bin 0 opinvoke-unwind-test.log \
    "OP_INVOKE UNWIND NON-REGRESSION echec apres ce build :" \
    "fix_2355 regression — erreur runtime levee depuis un formateur re-entrant via la forme methode (OP_INVOKE) segfault au teardown (jumeau OP_INVOKE de fix/0236)." \
    'bash scripts/run_opinvoke_unwind_test.sh "$OWL"'

reg stdout-survives-crash bin 0 stdout-survives-crash-test.log \
    "SORTIE PERDUE SUR ARRET BRUTAL echec apres ce build :" \
    "fix/1444 regression — stdout redirige ne survit plus a un crash (retour au line-buffering, alias du full-buffering hors terminal) : le dernier test affiche avant le plantage devient invisible. Ou fix/1467 regression — le dump de pile (owl_crash.txt dans %TEMP%) n'a plus d'en-tete ou plus une seule frame : fichier rouvert en mode texte, retamponne, ou symbolisation dbghelp repassee avant le deroulement brut." \
    'bash scripts/run_stdout_survives_crash_test.sh "$OWL"'

reg reentrant-terminal-diag bin 0 reentrant-terminal-diag-test.log \
    "DOUBLE DIAGNOSTIC / RATTRAPAGE INCOMPLET (cas TERMINAL reentrant) echec apres ce build :" \
    "fix/1716 regression — une erreur runtime USER levee dans un callback reentrant (comparateur TableauTrie ttFonction) SANS aucun QUAND EXCEPTION doit imprimer le diagnostic « Erreur d'execution » EXACTEMENT 1x (pas 2x : frontiere reentrante + top-level) et arreter la native au 1er echec (le comparateur ne doit etre rappele qu'1x, pas relance apres avoir deja plante). L'exit code non-nul doit rester preserve : ce n'est pas un rattrapage silencieux, juste un diagnostic qui ne doit pas fuir en double. Amendement d'ADR_0175 (pendant « cas terminal » du contrat pose par fix/1655, qui ne couvrait que le cas AVEC handler ancetre)." \
    'bash scripts/run_reentrant_terminal_diag_test.sh "$OWL"'

reg fmt-stability bin 0 fmt-stability-test.log \
    "FMT-STABILITY SELF-TESTS echec apres ce build :" \
    "Le formatter veut modifier un .expected.owl — regression indent/casse, verifier tests/compiler/fmt-stability/." \
    '"$OWL" --self-test-fmt-stability'

reg fmt-stability-catalog lsp 0 fmt-stability-catalog.log \
    "FMT-STABILITY PARITE CATALOGUE echec : owl-lsp formate differemment d'owl.exe !" \
    "Le backend catalogue (owl-lsp) diverge du backend registry (owl.exe) — verifier dump_lsp_catalog / formatter_canon_catalog.c." \
    './"$BUILDDIR"/owl-lsp-test$EXE --self-test-fmt-stability'

reg fmt-contract bin 0 fmt-contract-test.log \
    "FMT-CONTRACT echec : le formatter ne tient plus son contrat !" \
    "Soit il n'est plus idempotent (le fichier derive a chaque sauvegarde), soit il CASSE LA COMPILATION d'un fichier qui compilait avant formatage. Le formatter tourne au save dans l'editeur : le second cas detruit le fichier de l'utilisateur pendant qu'il travaille. Le log nomme le fichier fautif." \
    '"$OWL" --self-test-fmt-contract'

reg fmt-canon bin 0 fmt-canon-test.log \
    "FMT-CANON echec : le formatter et la doc n'ont pas le meme canon !" \
    "Un mot est affiche par 'owl explain'/le hover sous une forme que 'owl fmt' reecrit autrement (accents ou casse). Source de verite : fmt_keywords[] (formatter.c) — c'est elle qui decide de ce qui atterrit dans le fichier. Corriger token_type_name (scanner.c) / canon_display (owl_keyword_catalog.c) / CONTROL_KINDS, sauf si c'est le formatter qui a tort." \
    '"$OWL" --self-test-fmt-canon'

reg errors bin 0 errors-test.log \
    "REGISTRY ERREURS SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais le registre d'erreurs (codes, alias numerique EnnnnN, rendu bilingue des templates, helpers compile/runtime/native-aware) a derive — corriger src/owl_errors.* avant commit." \
    '"$OWL" --self-test-errors'

reg signature bin 0 signature-test.log \
    "SIGNATURE SNAPSHOT FIXTURES echec apres ce build :" \
    "Un diagnostic de signature/arite a derive de son snapshot — verifier tests/compiler/signature/*.expected.json." \
    '"$OWL" --self-test-signature'

reg net bin 0 net-test.log \
    "INTERNAL NET/SQL TESTS echecs detectes apres ce build :" \
    "Build OK mais les briques reseau/SQL internes sont cassees — corriger avant commit." \
    '"$OWL" --self-test-net'

reg http-dsl-service bin 0 http-dsl-service-test.log \
    "DSL SERVICE (bout-en-bout) echecs detectes apres ce build :" \
    "Build OK mais le runtime du DSL de service (compilation surRequete + registre + invocation) est casse — corriger avant commit." \
    '"$OWL" --self-test-http-dsl-service'

reg http-service-flux bin 0 http-service-flux-test.log \
    "DSL SERVICE FLUX (3e mode d'execution, streaming E2E) echecs detectes apres ce build :" \
    "Build OK mais le 3e mode d'execution flux du DSL de service (execute_service_job : ouverture paresseuse au 1er FluxEcrit, statut fige, anti-croisement, anti-famine) est casse — corriger avant commit." \
    '"$OWL" --self-test-http-service-flux'

reg http-serve bin 0 http-serve-test.log \
    "OWL SERVE (montage compile->executeur->listener->boucle) echecs detectes apres ce build :" \
    "Rouge attendu tant que src/owl_serve.{c,h} n'existe pas et que src/internal_tests/http_serve_test.c n'est pas cable dans CMakeLists.txt + le dispatch --self-test-http-serve de main.c (feat/1900). Une fois cable : port reel binde + vrai client socket doivent servir GET /ping (200) et GET /inconnu (404), respecter le defaut 127.0.0.1, et refuser proprement un fichier sans ServiceREST ou un port deja pris." \
    '"$OWL" --self-test-http-serve'

reg cli bin 0 cli-test.log \
    "CLI DOC SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais les sous-commandes doc CLI sont cassees — corriger avant commit." \
    '"$OWL" --self-test-cli'

reg cli-ops bin 0 cli-ops-test.log \
    "CLI OPS SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais le dispatch des commandes CLI ops (fmt/check/list) est casse — corriger avant commit." \
    '"$OWL" --self-test-cli-ops'

reg translate bin 0 translate-test.log \
    "TRANSLATE SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais le moteur de traduction FR<->EN (owl translate) est casse — corriger avant commit." \
    '"$OWL" --self-test-translate'

reg similarity bin 0 similarity-test.log \
    "SIMILARITE TEXTE SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais la famille SimilariteTexte est cassee — corriger avant commit." \
    '"$OWL" --self-test-similarity'

reg temporal-parity bin 0 temporal-parity-test.log \
    "TEMPORAL PARITY SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais l'invariant single-parser temporal (Date/Heure/DateHeure/Duree) a derive — corriger src/stdlib_date_parsers.c avant commit." \
    '"$OWL" --self-test-temporal-parity'

reg mcp bin 0 mcp-test.log \
    "MCP SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais le serveur MCP est casse — corriger avant commit." \
    '"$OWL" --self-test-mcp'

reg multi-instance bin 0 multi-instance-test.log \
    "MULTI-INSTANCE SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais les structures multi-instance (ObjWindowInstance/stack VM/GC) sont cassees — corriger avant commit." \
    '"$OWL" --self-test-multi-instance'

reg vm-dispatch bin 0 vm-dispatch-test.log \
    "VM DISPATCH SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais le dispatch VM / l'appel reentrant (fix/0658) a derive — corriger src/vm.c avant commit." \
    '"$OWL" --self-test-vm-dispatch'

reg compile-split bin 0 compile-split-test.log \
    "COMPILE SPLIT SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais le decoupage deux phases (compile_in_project_split, fix/0941/ADR_0122) a derive — corriger src/compiler.c avant commit." \
    '"$OWL" --self-test-compile-split'

reg format-projet-leak bin 0 format-projet-leak-test.log \
    "FORMAT PROJET LEAK SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais l'etat format projet compile-time (FormatDate/Heure/Duree/Nombre/Monetaire) fuit entre projets d'un meme process : soit compiler_projet_boot_langue_reset() n'est plus exhaustif, soit une frontiere projet (test runner src/testing.c, serveur check LSP src/main.c) ne l'appelle plus (fix/2157). Corriger avant commit." \
    '"$OWL" --self-test-format-projet-leak'

reg const-index bin 0 const-index-test.log \
    "CONST INDEX SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais l'encodage 16 bits de l'index de constante (fix/1504) a derive — la table chunk_opcode_shape et les sites d'emission ne s'accordent plus. Corriger src/chunk.c / src/compiler.c avant commit." \
    '"$OWL" --self-test-const-index'

reg telemetrie-hook bin 0 telemetrie-hook-test.log \
    "TELEMETRIE HOOK SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais l'auto-capture de telemetrie dans la VM (feat/2796) a derive : le hook call()/OP_RETURN doit compter EXACTEMENT les procedures OWL utilisateur (recursion comprise, top-level exclu), runtime_error() doit compter les anomalies, et hooks eteints le coût doit rester nul. Corriger src/vm.c avant commit." \
    '"$OWL" --self-test-telemetrie-hook'

reg telemetrie-e2e bin 0 telemetrie-e2e-test.log \
    "TELEMETRIE E2E SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais la chaine complete de telemetrie (fix/2841) a derive : un programme OWL execute avec la telemetrie activee doit faire arriver dans l'export OTLP les metriques auto-captees de l'execution reelle (noms de procedures, compteurs d'appels coherents dont la recursive = N, durees > 0, attributs ressource). Verifier le branchement hook VM -> moteur -> export avant commit." \
    '"$OWL" --self-test-telemetrie-e2e'

reg go-local bin 0 go-local-test.log \
    "GO LOCAL SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais la detection fichier-fenetre pur (feat/0488) a derive — corriger src/main.c avant commit." \
    '"$OWL" --self-test-go-local'

reg process bin 0 process-test.log \
    "PROCESS DETACHE SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais le lancement detache fire-and-forget (ExecuteCommande ..Detache, feat/2730) a derive : le double-fork+setsid POSIX / DETACHED_PROCESS Windows doit rendre la main avant la fin du child avec un PID reel, et echouer proprement (launched=0) sur programme introuvable. Corriger src/owl_process.c avant commit." \
    '"$OWL" --self-test-process'

reg temp-file-cree bin 0 temp-file-cree-test.log \
    "TEMP FILE SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais le helper temp securise owl_os (fix/2886 + fix/2889, CWE-377) a derive : owl_fichier_temp_cree (nom imprevisible + creation atomique exclusive) et owl_fichier_temp_nom (nom imprevisible SANS creation, contrat fFichierTemp) doivent produire des chemins tous distincts, sans pid ni time previsible, et ne jamais ecraser/creer a tort. Corriger src/owl_os.c avant commit." \
    '"$OWL" --self-test-temp-file-cree'

reg multipart-temp bin 0 multipart-temp-test.log \
    "MULTIPART TEMP SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais le temp d'upload securise (fix/2889, CWE-377) a derive : owl_multipart_write_temp (src/http_multipart.c) doit deposer la donnee client via owl_fichier_temp_cree (nom imprevisible + creation exclusive), pas via un nom pid-previsible. Le chemin ne doit pas contenir le pid nu, N uploads doivent produire N fichiers distincts, le contenu doit etre relu intact et le temp efface sans fuite. Corriger src/http_multipart.c avant commit." \
    '"$OWL" --self-test-multipart-temp'

reg repl-completion bin 0 repl-completion-test.log \
    "REPL COMPLETION SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais la complétion Tab du REPL (fix/1785) a derive : elle doit refleter le registre vivant (natives/types/consts/enums, formes FR+ASCII+EN, natives internes masquees) et non une liste figee — corriger repl_completion_enumerate dans src/main.c avant commit." \
    '"$OWL" --self-test-repl-completion'

reg prescan-depth bin 0 prescan-depth-test.log \
    "PRESCAN DEPTH SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais le depth tracker prescan (fix/0492 Lot C) a derive — corriger src/prescan.c avant commit." \
    '"$OWL" --self-test-prescan-depth'

reg block-openers bin 0 block-openers-test.log \
    "BLOCK OPENER GUARD echecs detectes apres ce build :" \
    "Build OK mais le discriminant « ce mot-cle ouvre-t-il un bloc ferme par FIN ? » a derive entre la regle partagee (prescan_depth_delta) et ses consommateurs (pre-passe d'element, detecteur GO) : une construction sans FIN comptee comme ouvrante fait sortir du niveau attendu tout ce qui la suit (fonction inconnue sur un source legal, refus d'auto-ouverture). Corriger le site fautif avant commit — cf. fix/1441." \
    '"$OWL" --self-test-block-openers'

reg collection-prescan-guard bin 0 collection-prescan-guard-test.log \
    "COLLECTION PRESCAN GUARD SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais le garde de coherence pre-scan/parse des membres de collection (fix/1406) a derive : soit il ne detecte plus un membre invisible des autres fichiers, soit il accuse du code legitime — corriger src/compiler.c avant commit." \
    '"$OWL" --self-test-collection-prescan-guard'

reg catalog-bilingual bin 0 catalog-bilingual-test.log \
    "CATALOGUE BILINGUE violations detectees apres ce build :" \
    "Un catalogue genere (--vscode-data ou le dump LSP) exporte un symbole sans sa forme EN alors que le registre en porte une (invariant bilingue n°3, cf. fix/1289+1341+1342) : le symbole ne sera colore/complete qu'en francais — emettre le nameEN dans l'export fautif (src/main.c) avant commit." \
    '"$OWL" --self-test-catalog-bilingual'

reg ui-bindings bin 0 ui-bindings-test.log \
    "UI BINDINGS SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais le contrat de la table de bindings GUI sous Ouvre imbrique (fix/0522) a derive — corriger src/stdlib_ui.c avant commit." \
    '"$OWL" --self-test-ui-bindings'

reg ui-position bin 0 ui-position-test.log \
    "UI POSITION SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais le centrage + clamp de position de fenetre (fix/2160) a derive : une fenetre centree plus grande que l'ecran doit rester clampee au coin de la zone disponible (barre de titre visible), le centrage d'une fenetre normale doit rester inchange. Corriger src/ui_position.c avant commit." \
    '"$OWL" --self-test-ui-position'

reg presentation bin 0 presentation-test.log \
    "PRESENTATION SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais la couche 2 (intention de presentation designer, feat/0801) a derive : une prop Saisie designer-exposee n'a pas d'entree couche 2, ou une entree pointe une prop inexistante — corriger src/ui_presentation.c avant commit." \
    '"$OWL" --self-test-presentation'

reg debug-locals bin 0 debug-locals-test.log \
    "DEBUG LOCALS SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais la resolution des locales par nom dans le debogueur (feat/0523) a derive — corriger src/debug_api.c / table localNames d'ObjFunction avant commit." \
    '"$OWL" --self-test-debug-locals'

reg multilingue-print bin 0 multilingue-print-test.log \
    "MULTILINGUE PRINT SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais l'affichage d'une chaineMultilingue (object_print case OBJ_MULTILINGUE) ne resout plus la langue courante (fix/0640) — corriger src/object.c avant commit." \
    '"$OWL" --self-test-multilingue-print'

reg case-accent bin 0 case-accent-test.log \
    "CASE/ACCENT SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais la resolution casse-insensible/accent-insensible des identifiants au runtime (invariant 1) a derive sur un des chemins native/procedure/locale/globale/mot-cle/double type-native — corriger scanner.c/compiler.c/vm.c avant commit." \
    '"$OWL" --self-test-case-accent'

reg xls-styles bin 0 xls-styles-test.log \
    "XLS STYLES SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais la generation OOXML des styles de cellule (feat/1795 : styles.xml, attributs s=, cols/rows, ordre couleur BGR->ARGB) a derive — corriger src/stdlib_xls.c avant commit." \
    '"$OWL" --self-test-xls-styles'

reg xls-preservation bin 0 xls-preservation-test.log \
    "XLS PRESERVATION SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais la preservation ZIP-level des parts non modelisees d'un classeur ouvert (feat/1792 : macros/graphiques/medias reinjectes verbatim a xlsSauve) a derive — corriger src/stdlib_xls.c avant commit." \
    '"$OWL" --self-test-xls-preservation'

reg xls-table-export bin 0 xls-table-export-test.log \
    "XLS TABLE EXPORT SELF-TESTS echecs detectes apres ce build :" \
    "Build OK mais l'export « table -> .xlsx » du menu contextuel de table (feat/2146 : owl_ui_table_export_xlsx) a derive — corriger src/stdlib_ui.c avant commit." \
    '"$OWL" --self-test-xls-table-export'

# Non bloquant : le snapshot versionne peut legitimement etre en retard d'un
# commit. `make snapshot-check` reste dur pour la CI.
reg snapshot-registry bin 1 snapshot-registry.log \
    "snapshot registry obsolete — lancer 'make snapshot' et committer le diff." \
    "(avertissement non-bloquant ; 'make snapshot-check' reste dur pour la CI)" \
    'check_snapshot'

NB=${#CHK_ID[@]}

if [ "$ONLY" = "__list__" ]; then
    for ((i = 0; i < NB; i++)); do
        printf '%2d  %-24s %s\n' "$((i + 1))" "${CHK_ID[$i]}" "${CHK_NEED[$i]}"
    done
    exit 0
fi

# ----------------------------------------------------------
# Auto-heal : un .ninja_log tronque (build concurrent dans le meme
# build/ ou tue par un lock owl.exe/owl-lsp) fait croire a ninja que tout est
# a refaire -> rebuild complet a CHAQUE invocation, et le log ne se repare
# jamais seul (ninja appende a un fichier casse). On le detecte par un dry-run
# et on purge le log : ninja en recree un sain au build qui suit.
# ----------------------------------------------------------
if "$CMAKE_BIN" --build "$BUILDDIR" -- -n 2>&1 | grep -q "premature end of file"; then
    echo "[auto-heal] $BUILDDIR/.ninja_log corrompu detecte -> purge"
    rm -f "$BUILDDIR/.ninja_log"
fi
mkdir -p "$LOGDIR"

# Identite de la passe, pour l'historique cumulatif (cf. la ligne d'ecriture
# dans la boucle). Le mode se deduit des filtres : c'est lui qui rend les
# durees comparables entre elles — un `quick` et un `all` ne mesurent pas la
# meme chose. HISTFILE vit dans $BUILDDIR, donc gitignore.
RUN_TS=$(date -u +%Y-%m-%dT%H:%M:%SZ)
RUN_ID="$$"
if   [ -n "$ONLY" ]; then RUN_MODE="only"
elif [ -n "$SKIP" ]; then RUN_MODE="quick"
else                      RUN_MODE="all"; fi
CHK_HIST="$BUILDDIR/checks_history.tsv"

# ----------------------------------------------------------
# Execution
# ----------------------------------------------------------
# Temps mural de la batterie, mesure PAR le script (SECONDS) et non par la duree
# de l'appel outil : un build concurrent d'un autre agent pollue la seconde, pas
# la premiere.
WALL_START=$SECONDS

STATUS=(); ELAPSED=()
build_ok=1
n_fail=0; n_warn=0; n_skip=0; n_noexec=0; n_ok=0

# ==========================================================================
# REPLI SERIE (--fail-fast / OWL_KEEP_GOING=0) : boucle historique, inchangee.
# Le defaut est l'ordonnanceur parallele, plus bas.
# ==========================================================================
if [ "$PARALLEL" = "0" ]; then

for ((i = 0; i < NB; i++)); do
    id="${CHK_ID[$i]}"; need="${CHK_NEED[$i]}"; log="$LOGDIR/${CHK_LOG[$i]}"
    st=""; t0=$SECONDS

    # --only : les controles hors filtre sont IGNORE, jamais verts. Sert a
    # rejouer un seul controle seul (diagnostic de course entre deux builds
    # concurrents, qui produit de faux rouges).
    if [ -n "$ONLY" ] && [ "${ONLY#*,$id,}" = "$ONLY" ]; then
        st="FILTRE"
    fi
    # --skip : filtre inverse, meme statut FILTRE (donc jamais vert non plus).
    if [ -n "$SKIP" ] && [ "${SKIP#*,$id,}" != "$SKIP" ]; then
        st="FILTRE"
    fi

    case "$need" in
        bin) [ -z "$st" ] && { [ "$build_ok" = "1" ] || st="NOEXEC"; } ;;
        lsp) if [ -n "$st" ]; then :
             elif [ "$build_ok" != "1" ]; then st="NOEXEC"
             elif [ ! -x "./$BUILDDIR/owl-lsp-test$EXE" ]; then st="SKIP"; fi ;;
        dap) if [ -n "$st" ]; then :
             elif [ "$build_ok" != "1" ]; then st="NOEXEC"
             elif [ ! -x "./$BUILDDIR/owl-dap-test$EXE" ]; then st="SKIP"; fi ;;
    esac

    # Portabilite : l'arbre public n'embarque pas .claude/ (systeme d'agents
    # interne). Les hook-tests gardent des hooks de ce depot prive -> SKIP (pas
    # FAIL) quand .claude/hooks est absent. En depot prive, .claude/hooks est
    # toujours la : comportement inchange.
    if [ -z "$st" ] && [ "${id#hook-tests}" != "$id" ] && [ ! -d ".claude/hooks" ]; then
        st="SKIP"
    fi

    if [ -z "$st" ]; then
        run_check_cmd "$i" "$log"; rc=$?
        if [ "$rc" = "0" ]; then st="OK"
        elif [ "$rc" = "124" ]; then st="TIMEOUT"
        else st=$([ "${CHK_SOFT[$i]}" = "1" ] && echo "WARN" || echo "FAIL"); fi
    fi

    STATUS+=("$st"); ELAPSED+=($((SECONDS - t0)))
    # Historique cumulatif : $LOGDIR est ECRASE a chaque passe, donc l'etat des
    # passes precedentes est perdu et on ne peut pas voir une derive s'installer.
    # Une ligne par controle et par passe, ecrite au fil de l'eau (survit au
    # fail-fast, qui coupe la boucle avant tout recapitulatif final).
    printf '%s\t%s\t%s\t%s\t%s\t%s\n' \
        "$RUN_TS" "$RUN_ID" "$RUN_MODE" "$id" "$st" "$((SECONDS - t0))" >> "$CHK_HIST"
    case "$st" in
        OK)     n_ok=$((n_ok + 1)) ;;
        WARN)   n_warn=$((n_warn + 1)) ;;
        SKIP|FILTRE) n_skip=$((n_skip + 1)) ;;
        NOEXEC) n_noexec=$((n_noexec + 1)) ;;
        FAIL|TIMEOUT) n_fail=$((n_fail + 1)); [ "$id" = "build" ] && build_ok=0 ;;
    esac

    if { [ "$st" = "FAIL" ] || [ "$st" = "TIMEOUT" ]; } && [ "$KEEP_GOING" = "0" ]; then
        echo ""
        echo "/!\\  ${CHK_BAN[$i]}"
        cat "$log"
        echo "/!\\  ${CHK_HINT[$i]}"
        exit 1
    fi
    if [ "$st" = "WARN" ] && [ "$KEEP_GOING" = "0" ]; then
        echo ""
        echo "/!\\  ${CHK_BAN[$i]}"
        echo "    ${CHK_HINT[$i]}"
    fi

    if [ "$KEEP_GOING" = "1" ]; then
        printf '[%2d/%2d] %-24s %-6s %3ds\n' "$((i + 1))" "$NB" "$id" "$st" "${ELAPSED[$i]}"
    fi
done

# Pre-chauffe antivirus : owl.exe et owl-dap$EXE sont deja exerces
# par les self-tests ci-dessus (donc scannes par Defender pendant le build),
# mais build/owl-lsp.exe n'est jamais relance — les tests LSP tournent sur
# owl-lsp-test$EXE, un binaire distinct. Resultat : le 1er spawn du LSP par
# VSCode apres un build encaissait le scan Defender (~1,5 s). On le front-load
# ici. Non bloquant (EOF stdin => sortie propre ; timeout de secours).
if [ "$build_ok" = "1" ] && [ -x "./$BUILDDIR/owl-lsp.exe" ]; then
    timeout 30 "./$BUILDDIR/owl-lsp.exe" < /dev/null > /dev/null 2>&1 || true
fi

if [ "$KEEP_GOING" = "0" ]; then
    # Bilan une-ligne du mode fail-fast (make all). On n'arrive ici QUE si
    # aucun controle n'a FAIL (le chemin FAIL a deja exit 1 dans la boucle) :
    # le silence d'un succes complet se lisait comme un echec. Meme
    # vocabulaire que le recapitulatif check-all (OK / AVERTISSEMENT / IGNORE)
    # pour etre reconnaissable, prefixe distinct pour lever l'ambiguite de mode.
    echo ""
    printf ' Batterie make all : %d OK / %d AVERTISSEMENT / %d IGNORE\n' \
        "$n_ok" "$n_warn" "$n_skip"
    exit 0
fi

# ----------------------------------------------------------
# Recapitulatif
# ----------------------------------------------------------
echo ""
echo "================================================================================"
echo " RECAPITULATIF — $NB controles (make check-all)"
echo "================================================================================"
reds=""
for ((i = 0; i < NB; i++)); do
    st="${STATUS[$i]}"
    case "$st" in
        OK)     mark="  OK    " ; note="" ;;
        WARN)   mark="  WARN  " ; note="${CHK_HINT[$i]}" ;;
        SKIP)   mark="  SKIP  " ; note="binaire optionnel absent" ;;
        FILTRE) mark=" FILTRE " ; note="hors filtre --only : non mesure" ;;
        NOEXEC) mark=" NOEXEC " ; note="non interpretable : le build amont a echoue" ;;
        FAIL)   mark=" ECHEC  " ; note="$LOGDIR/${CHK_LOG[$i]}"; reds="$reds ${CHK_ID[$i]}" ;;
        TIMEOUT) mark="TIMEOUT " ; note="tue apres ${CHK_BUDGET[$i]}s (hang) — $LOGDIR/${CHK_LOG[$i]}"; reds="$reds ${CHK_ID[$i]}" ;;
    esac
    printf ' %2d %s %-24s %4ds  %s\n' "$((i + 1))" "$mark" "${CHK_ID[$i]}" "${ELAPSED[$i]}" "$note"
done
echo "--------------------------------------------------------------------------------"
printf ' %d OK / %d ECHEC / %d NON EXECUTE / %d IGNORE / %d AVERTISSEMENT\n' \
    "$n_ok" "$n_fail" "$n_noexec" "$n_skip" "$n_warn"
if [ "$n_fail" -gt 0 ]; then
    echo " Rouges :$reds"
fi
if [ "$n_noexec" -gt 0 ]; then
    echo " NON EXECUTE = non mesure. Ne pas lire comme un vert."
fi
echo "================================================================================"

exit "$([ "$n_fail" -eq 0 ] && echo 0 || echo 1)"

fi
# fin du repli serie --fail-fast

# ==========================================================================
# ORDONNANCEUR PARALLELE (defaut). cf. .
#
# Un seul pool borne a -jN (defaut 6 : point optimal mesure, ). Balayage
# en environnement calme (full-battery, serie 1434 s de reference) : -j3 893 s,
# -j4 833 s, -j6 ~800 s (4/4 verts = 1,8x), -j8 728 s mais FLAKY sur les controles
# de timing (cli-serve-famine-sse, stdout-survives-crash). -j6 = meilleur temps
# encore stable. Sous forte charge multi-agents, abaisser via OWL_SCHED_JOBS si un
# controle de timing flake. Les deux geants compiler-tests/net occupent 2 slots ~200 s.
# Priorite par position dans la liste de travail : on depile le premier controle
# executable rencontre.
#
#   Phase 0  build seul (prend un slot).
#   Phase A  controles `none` (source-only) : chevauchent le build, slots libres
#            (tout ce qui requiert le binaire reste bloque tant qu'il n'est pas la).
#   Phase P  le reste (bin/lsp/dap) une fois le build vert ; compiler-tests et
#            net EN TETE pour demarrer des la fin du build et se recouvrir.
#   Phase H  hook-tests : barriere (pool draine, aucun job en vol) -> serie.
#            Le dernier cas tue les owl* de build/ : il ne doit jamais tourner
#            pendant qu'un controle spawn owl.exe.
#
# Isolation concurrente :
#   - Ports : base disjointe par slot (PORT_BASE + slot*PORT_STRIDE), toutes les
#     vars OWL_*_PORT connues exportees. Les defauts cables en dur dans les
#     harnais collisionnent (19313 x3, 19312 x2, 19103 x2) : invisible en serie,
#     mortel en parallele. La base par slot garantit l'absence de collision
#     entre deux controles concurrents sans toucher aux harnais.
#   - Mutex "workdir" : compile-error et ce-workdir-isolation jamais co-actifs
#     (memes workdirs compile-error sous build/).
#   - Lane "timing" basse-contention : les 3 controles F-timing (famine SSE,
#     keepalive) + ce-workdir ne tournent jamais a deux (mesures HTTP <100 ms
#     sensibles a la charge). flock absent ici -> mutex par mkdir atomique.
# ==========================================================================

SCHED="$BUILDDIR/.sched"
LOCKDIR="$SCHED/locks"
rm -rf "$SCHED" 2>/dev/null
mkdir -p "$LOCKDIR"

# Plafond de serveurs concurrents (semaphore "serve"). Demarrer ~6 `owl serve`
# a la fois = 6 binaires de ~124 Mo charges simultanement -> l'I/O disque et le
# scan antivirus temps-reel se battent, le montage s'etire au-dela du budget et
# le check rougit par faux timeout (sortie serveur vide). Mesure : 2 serveurs
# concurrents montent proprement, 6 s'etranglent. Cap 2 par defaut, surchargeable.
SERVE_CAP="${OWL_SERVE_CAP:-2}"

# Verrous requis par controle. Ordre d'acquisition FIXE (workdir < timing < serve)
# -> pas d'interblocage. "serve" est un SEMAPHORE a SERVE_CAP jetons (serve.0..),
# les autres sont des mutex. ce-workdir detient workdir+timing ; les checks timing
# qui montent aussi un serveur detiennent timing+serve.
declare -A CHK_LOCKS=(
    [compile-error]="workdir"
    [ce-workdir-isolation]="workdir timing"
    [cli-serve-famine-sse]="timing serve"
    [cli-serve-keepalive-nonfamine]="timing serve"
    [cli-serve-control-plane-slowloris]="timing serve"
    [cli-dev-famine-sse]="timing serve"
    [cli-serve]="serve"
    [cli-serve-sse]="serve"
    [cli-serve-formulaire]="serve"
    [cli-serve-statiques]="serve"
    [cli-serve-statiques-traversee]="serve"
    [cli-serve-statiques-multi]="serve"
    [cli-serve-statiques-jonction]="serve"
    [cli-serve-corps-brut]="serve"
    [cli-serve-html-implicite]="serve"
    [cli-serve-html-renvoyer]="serve"
    [cli-serve-html-corps-litteral]="serve"
    [cli-serve-charset-utf8]="serve"
    [cli-serve-projet-i18n]="serve"
    [cli-serve-multi-service]="serve"
    [cli-webservice-demarrage-run]="serve"
    [cli-dev-injection]="serve"
    [cli-dev-reload-endpoint]="serve"
    [cli-dev-resilience]="serve"
    [cli-dev-reload-sous-flux]="serve"
    [cli-dev-prefixe-message]="serve"
)

is_filtered() {   # $1 = id -> 0 (vrai) si hors filtre --only/--skip
    local id="$1"
    if [ -n "$ONLY" ] && [ "${ONLY#*,$id,}" = "$ONLY" ]; then return 0; fi
    if [ -n "$SKIP" ] && [ "${SKIP#*,$id,}" != "$SKIP" ]; then return 0; fi
    return 1
}

declare -A LOCKS_HELD=()
try_acquire() {   # $1 = idx -> 0 si tous les verrous obtenus (ou aucun requis)
    local names="${CHK_LOCKS[${CHK_ID[$1]}]:-}" got=() n g tok k
    [ -z "$names" ] && return 0
    for n in $names; do
        tok=""
        if [ "$n" = "serve" ]; then
            # Semaphore : saisir l'un des SERVE_CAP jetons serve.0..serve.N-1.
            for ((k = 0; k < SERVE_CAP; k++)); do
                if mkdir "$LOCKDIR/serve.$k" 2>/dev/null; then tok="serve.$k"; break; fi
            done
        elif mkdir "$LOCKDIR/$n" 2>/dev/null; then
            tok="$n"
        fi
        if [ -n "$tok" ]; then
            got+=("$tok")
        else
            for g in "${got[@]}"; do rmdir "$LOCKDIR/$g" 2>/dev/null; done
            return 1
        fi
    done
    # On stocke les JETONS concrets acquis (serve.K, pas "serve") pour que
    # release_locks rmdir le bon repertoire.
    LOCKS_HELD[$1]="${got[*]}"
    return 0
}
release_locks() {   # $1 = idx
    local n
    for n in ${LOCKS_HELD[$1]:-}; do rmdir "$LOCKDIR/$n" 2>/dev/null; done
    unset 'LOCKS_HELD[$1]'
}

record() {   # $1=idx $2=status $3=elapsed(s)
    STATUS[$1]="$2"; ELAPSED[$1]="$3"
    case "$2" in
        OK)           n_ok=$((n_ok + 1)) ;;
        WARN)         n_warn=$((n_warn + 1)) ;;
        SKIP|FILTRE)  n_skip=$((n_skip + 1)) ;;
        NOEXEC)       n_noexec=$((n_noexec + 1)) ;;
        FAIL|TIMEOUT) n_fail=$((n_fail + 1)) ;;
    esac
    printf '[%2d/%2d] %-26s %-6s %3ds\n' "$(( $1 + 1 ))" "$NB" "${CHK_ID[$1]}" "$2" "$3"
}

run_one() {   # $1=idx $2=slot  -> lance le controle en arriere-plan
    local idx="$1" slot="$2" b=$(( PORT_BASE + $2 * PORT_STRIDE ))
    (
        export OWL_SERVE_TEST_PORT=$(( b + 0 ))
        export OWL_DEV_TEST_PORT=$(( b + 1 ))
        export OWL_SERVE_TEST_PORT_DIR=$(( b + 2 ))
        export OWL_SERVE_TEST_PORT_COLLISION=$(( b + 3 ))
        export OWL_SERVE_TEST_PORT_UNION=$(( b + 4 ))
        export OWL_SERVE_TEST_PORT_MONO=$(( b + 5 ))
        export OWL_SERVE_TEST_PORT_DISJOINT=$(( b + 6 ))
        run_check_cmd "$idx" "$LOGDIR/${CHK_LOG[$idx]}"; rc=$?
        if [ "$rc" = "0" ]; then echo 0 > "$SCHED/${CHK_ID[$idx]}.rc"
        elif [ "$rc" = "124" ]; then echo T > "$SCHED/${CHK_ID[$idx]}.rc"
        else echo 1 > "$SCHED/${CHK_ID[$idx]}.rc"; fi
    ) &
    JOB_PID[$idx]=$!
    PID2IDX[$!]=$idx
    DISPATCH_T[$idx]=$SECONDS
}

# Liste de travail (hors hook-tests). L'ordre donne la priorite : build, geants,
# autres bin/lsp/dap, puis `none`. Les `none` en queue sont neanmoins depiles
# pendant le build (tout ce qui les precede requiert le binaire).
WORK=(); HOOKS=()
build_idx=-1; giants=(); other_bin=(); nones=()
for ((i = 0; i < NB; i++)); do
    id="${CHK_ID[$i]}"; need="${CHK_NEED[$i]}"
    if [ "${id#hook-tests}" != "$id" ]; then HOOKS+=("$i"); continue; fi
    if [ "$need" = "build" ]; then build_idx=$i; continue; fi
    if [ "$id" = "compiler-tests" ] || [ "$id" = "net" ]; then giants+=("$i"); continue; fi
    if [ "$need" = "none" ]; then nones+=("$i"); else other_bin+=("$i"); fi
done
[ "$build_idx" -ge 0 ] && WORK+=("$build_idx")
[ "${#giants[@]}"    -gt 0 ] && WORK+=("${giants[@]}")
[ "${#other_bin[@]}" -gt 0 ] && WORK+=("${other_bin[@]}")
[ "${#nones[@]}"     -gt 0 ] && WORK+=("${nones[@]}")

declare -A JOB_PID=() PID2IDX=() DISPATCH_T=() RUNNING=() DONE=() SLOT_OF=()
build_done=0; build_ok=1
# Alignement sur le mode serie : si le build n'est pas programme (absent, ou
# filtre par --only/--skip), on suppose le binaire pre-existant present et on
# laisse les controles bin tourner contre lui sans attendre un build fantome.
if [ "$build_idx" -lt 0 ] || is_filtered "build"; then build_done=1; build_ok=1; fi
SLOT_FREE=()
for ((s = 0; s < JOBS; s++)); do SLOT_FREE+=("$s"); done

reap_one() {   # bloque jusqu'a la fin d'un job, l'enregistre, libere son slot
    local fpid idx rc st
    wait -n -p fpid
    idx="${PID2IDX[$fpid]}"
    rc=$(cat "$SCHED/${CHK_ID[$idx]}.rc" 2>/dev/null || echo 1)
    if [ "$rc" = "0" ]; then st="OK"
    elif [ "$rc" = "T" ]; then st="TIMEOUT"
    else st=$([ "${CHK_SOFT[$idx]}" = "1" ] && echo "WARN" || echo "FAIL"); fi
    if [ "${CHK_ID[$idx]}" = "build" ]; then
        build_done=1
        [ "$rc" = "0" ] && build_ok=1 || build_ok=0
    fi
    record "$idx" "$st" "$(( SECONDS - DISPATCH_T[idx] ))"
    unset 'RUNNING[$idx]'; DONE[$idx]=1
    release_locks "$idx"
    SLOT_FREE+=("${SLOT_OF[$idx]}"); unset 'SLOT_OF[$idx]'
}

# Boucle d'ordonnancement.
while :; do
    for idx in "${WORK[@]}"; do
        [ -n "${DONE[$idx]:-}" ] && continue
        [ -n "${RUNNING[$idx]:-}" ] && continue
        id="${CHK_ID[$idx]}"; need="${CHK_NEED[$idx]}"
        if is_filtered "$id"; then record "$idx" "FILTRE" 0; DONE[$idx]=1; continue; fi
        case "$need" in
            build|none) ;;
            bin)
                [ "$build_done" = "0" ] && continue
                [ "$build_ok" = "0" ] && { record "$idx" "NOEXEC" 0; DONE[$idx]=1; continue; } ;;
            lsp)
                [ "$build_done" = "0" ] && continue
                [ "$build_ok" = "0" ] && { record "$idx" "NOEXEC" 0; DONE[$idx]=1; continue; }
                [ ! -x "./$BUILDDIR/owl-lsp-test$EXE" ] && { record "$idx" "SKIP" 0; DONE[$idx]=1; continue; } ;;
            dap)
                [ "$build_done" = "0" ] && continue
                [ "$build_ok" = "0" ] && { record "$idx" "NOEXEC" 0; DONE[$idx]=1; continue; }
                [ ! -x "./$BUILDDIR/owl-dap-test$EXE" ] && { record "$idx" "SKIP" 0; DONE[$idx]=1; continue; } ;;
        esac
        [ "${#SLOT_FREE[@]}" -eq 0 ] && break
        try_acquire "$idx" || continue
        slot="${SLOT_FREE[0]}"; SLOT_FREE=("${SLOT_FREE[@]:1}")
        SLOT_OF[$idx]="$slot"
        run_one "$idx" "$slot"
        RUNNING[$idx]=1
    done

    remaining=0
    for idx in "${WORK[@]}"; do [ -z "${DONE[$idx]:-}" ] && { remaining=1; break; }; done
    [ "$remaining" = "0" ] && break

    if [ "${#SLOT_FREE[@]}" -lt "$JOBS" ]; then
        reap_one
    else
        # Aucun job en vol mais du travail reste : ne peut arriver que par
        # construction pathologique. Garde-fou anti-boucle.
        break
    fi
done

# ----------------------------------------------------------
# Phase H : barriere (boucle drainee, aucun job en vol) puis hook-tests en SERIE.
# ----------------------------------------------------------
for idx in "${HOOKS[@]}"; do
    id="${CHK_ID[$idx]}"
    if is_filtered "$id"; then record "$idx" "FILTRE" 0; continue; fi
    if [ ! -d ".claude/hooks" ]; then record "$idx" "SKIP" 0; continue; fi
    t0=$SECONDS
    run_check_cmd "$idx" "$LOGDIR/${CHK_LOG[$idx]}"; rc=$?
    if [ "$rc" = "0" ]; then st="OK"
    elif [ "$rc" = "124" ]; then st="TIMEOUT"
    else st=$([ "${CHK_SOFT[$idx]}" = "1" ] && echo "WARN" || echo "FAIL"); fi
    record "$idx" "$st" "$(( SECONDS - t0 ))"
done

# Pre-chauffe antivirus : front-load du 1er spawn LSP par VSCode.
if [ "$build_ok" = "1" ] && [ -x "./$BUILDDIR/owl-lsp.exe" ]; then
    timeout 30 "./$BUILDDIR/owl-lsp.exe" < /dev/null > /dev/null 2>&1 || true
fi

# Historique cumulatif : ecrit par le parent, en ordre de registre, APRES la
# jonction de tous les jobs -> jamais d'append concurrent depuis un sous-shell.
for ((i = 0; i < NB; i++)); do
    printf '%s\t%s\t%s\t%s\t%s\t%s\n' \
        "$RUN_TS" "$RUN_ID" "$RUN_MODE" "${CHK_ID[$i]}" "${STATUS[$i]:-?}" "${ELAPSED[$i]:-0}" >> "$CHK_HIST"
done

rm -rf "$SCHED" 2>/dev/null

# ----------------------------------------------------------
# Recapitulatif (vocabulaire et exit code identiques au mode serie keep-going).
# ----------------------------------------------------------
WALL=$(( SECONDS - WALL_START ))
echo ""
echo "================================================================================"
echo " RECAPITULATIF — $NB controles (make check-all)"
echo "================================================================================"
reds=""
for ((i = 0; i < NB; i++)); do
    st="${STATUS[$i]:-?}"
    case "$st" in
        OK)     mark="  OK    " ; note="" ;;
        WARN)   mark="  WARN  " ; note="${CHK_HINT[$i]}" ;;
        SKIP)   mark="  SKIP  " ; note="binaire optionnel absent" ;;
        FILTRE) mark=" FILTRE " ; note="hors filtre --only : non mesure" ;;
        NOEXEC) mark=" NOEXEC " ; note="non interpretable : le build amont a echoue" ;;
        FAIL)   mark=" ECHEC  " ; note="$LOGDIR/${CHK_LOG[$i]}"; reds="$reds ${CHK_ID[$i]}" ;;
        TIMEOUT) mark="TIMEOUT " ; note="tue apres ${CHK_BUDGET[$i]}s (hang) — $LOGDIR/${CHK_LOG[$i]}"; reds="$reds ${CHK_ID[$i]}" ;;
        *)      mark="  ????  " ; note="statut non renseigne" ;;
    esac
    printf ' %2d %s %-24s %4ds  %s\n' "$((i + 1))" "$mark" "${CHK_ID[$i]}" "${ELAPSED[$i]:-0}" "$note"
done
echo "--------------------------------------------------------------------------------"
printf ' %d OK / %d ECHEC / %d NON EXECUTE / %d IGNORE / %d AVERTISSEMENT\n' \
    "$n_ok" "$n_fail" "$n_noexec" "$n_skip" "$n_warn"
if [ "$n_fail" -gt 0 ]; then
    echo " Rouges :$reds"
fi
if [ "$n_noexec" -gt 0 ]; then
    echo " NON EXECUTE = non mesure. Ne pas lire comme un vert."
fi
printf ' Temps mural batterie : %d s (ordonnanceur -j%d)\n' "$WALL" "$JOBS"
echo "================================================================================"

[ "$n_fail" -eq 0 ]
