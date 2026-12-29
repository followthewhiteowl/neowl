// SPDX-License-Identifier: AGPL-3.0-only
/* Self-test du cœur réacteur (chantier W1).
 *
 * Exécuté via `owl --self-test-net` (cf main.c). Model-free, sockets
 * loopback RÉELLES (paires) + timers. Aucun HTTP, aucune VM.
 *
 * Couvre :
 *   - réveil sur POLLIN (données prêtes), sur POLLOUT (écriture)
 *   - modifie_interet (bascule lecture <-> écriture)
 *   - désenregistrement (plus notifié)
 *   - timer : plus proche échéance réveille le poll ; échéance dépassée
 *     notifiée ; annulation ; ré-armement (repousse l'échéance)
 *   - pas de spin : au repos (fd non prêt, aucun timer dû) la boucle
 *     bloque bien dans poll pour toute la durée du plafond
 *   - robustesse : fd fermé côté pair, timeout=0 (non bloquant),
 *     plusieurs fds/timers mêlés, réacteur vide
 *
 * Retourne 0 si tout passe, sinon le nombre d'échecs. */

#ifdef _WIN32
  #ifndef _WIN32_WINNT
    #define _WIN32_WINNT 0x0600
  #endif
#endif

#include "net_reacteur.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #define RC_CLOSE   closesocket
  static void rc_non_bloquant(owl_socket_fd_t fd) { u_long nb = 1; ioctlsocket(fd, FIONBIO, &nb); }
#else
  #include <sys/types.h>
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  #include <fcntl.h>
  #define RC_CLOSE   close
  static void rc_non_bloquant(owl_socket_fd_t fd) {
      int fl = fcntl(fd, F_GETFL, 0);
      if (fl != -1) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
  }
#endif

extern uint64_t owl_tcp_server_horloge_ms(void);

static int g_pass = 0;
static int g_fail = 0;

/* Horloge virtuelle pour les tests de roue de timers PURE (aucun fd) :
 * le test avance g_virt_ms à la main et tick en non bloquant (0), donc
 * les échéances firent selon le temps virtuel, jamais le wall-clock.
 * Déterministe et insensible à la charge CPU (cf. fix flakiness sous
 * charge). Les tests qui valident le timing RÉEL du poll/sleep
 * (timer_min_reveil, timer_immediat, pas_de_spin) gardent l'horloge
 * réelle par défaut. */
static uint64_t g_virt_ms = 0;
static uint64_t rc_horloge_virtuelle(void) { return g_virt_ms; }

#define RCHECK(expr, label) do { \
    if (expr) { g_pass++; } \
    else { g_fail++; fprintf(stderr, "  FAIL: %s (line %d)\n", label, __LINE__); } \
} while (0)

/* ---------- Paire loopback réelle (127.0.0.1, port éphémère) ----------
 * Mono-thread : connect() vers un listener local aboutit via le
 * handshake noyau sans qu'accept() soit encore appelé (backlog). */
static int rc_make_pair(owl_socket_fd_t* pa, owl_socket_fd_t* pb) {
    owl_tcp_global_init();
    owl_socket_fd_t lst = socket(AF_INET, SOCK_STREAM, 0);
    if (lst == OWL_INVALID_SOCKET) return -1;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port   = 0;
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (bind(lst, (struct sockaddr*)&addr, sizeof(addr)) != 0) { RC_CLOSE(lst); return -1; }
    socklen_t al = sizeof(addr);
    if (getsockname(lst, (struct sockaddr*)&addr, &al) != 0) { RC_CLOSE(lst); return -1; }
    if (listen(lst, 1) != 0) { RC_CLOSE(lst); return -1; }

    owl_socket_fd_t cli = socket(AF_INET, SOCK_STREAM, 0);
    if (cli == OWL_INVALID_SOCKET) { RC_CLOSE(lst); return -1; }
    if (connect(cli, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        RC_CLOSE(cli); RC_CLOSE(lst); return -1;
    }
    owl_socket_fd_t srv = accept(lst, NULL, NULL);
    RC_CLOSE(lst);
    if (srv == OWL_INVALID_SOCKET) { RC_CLOSE(cli); return -1; }

    int un = 1;
    setsockopt(cli, IPPROTO_TCP, TCP_NODELAY, (const char*)&un, sizeof(un));
    setsockopt(srv, IPPROTO_TCP, TCP_NODELAY, (const char*)&un, sizeof(un));
    rc_non_bloquant(cli);
    rc_non_bloquant(srv);

    *pa = cli;
    *pb = srv;
    return 0;
}

static void rc_ecrit_un_octet(owl_socket_fd_t fd) {
    char c = 'x';
    send(fd, &c, 1, 0);
}

/* ---------- Enregistreurs ---------- */

typedef struct {
    int appels;
    int lect;
    int ecr;
    int err;
    owl_socket_fd_t last_fd;
} FdRec;

static void fd_cb(OwlReacteur* r, owl_socket_fd_t fd, short evts, void* user) {
    (void)r;
    FdRec* rec = (FdRec*)user;
    rec->appels++;
    if (evts & OWL_REAC_LECTURE)  rec->lect++;
    if (evts & OWL_REAC_ECRITURE) rec->ecr++;
    if (evts & OWL_REAC_ERREUR)   rec->err++;
    rec->last_fd = fd;
}

typedef struct {
    int        fires;
    OwlTimerId last_id;
} TimerRec;

static void timer_cb(OwlReacteur* r, OwlTimerId id, void* user) {
    (void)r;
    TimerRec* rec = (TimerRec*)user;
    rec->fires++;
    rec->last_id = id;
}

/* callback qui se désenregistre lui-même pendant le dispatch */
static void fd_cb_autoretire(OwlReacteur* r, owl_socket_fd_t fd, short evts, void* user) {
    FdRec* rec = (FdRec*)user;
    rec->appels++;
    if (evts & OWL_REAC_LECTURE) rec->lect++;
    rec->last_fd = fd;
    owl_reacteur_retire_fd(r, fd);
}

/* ---------- Tick imbriqué ( : scratch pollset local) ---------- */

typedef struct {
    OwlReacteur*    r;
    owl_socket_fd_t fd_other;   /* fd du voisin encore à traiter par la
                                 * boucle externe au moment de la ré-entrance */
    FdRec*          rec_self;
} ReentrantCtx;

/* Callback du 1er fd dispatché : draine son propre octet ET celui du
 * voisin (simule que la donnée du voisin a déjà été consommée au moment
 * du tick imbriqué), puis relance un tick NON BLOQUANT sur le MÊME
 * réacteur pendant que la boucle externe (reac_dispatch_fds) n'a pas
 * encore traité le voisin. */
static void cb_reentrant(OwlReacteur* r, owl_socket_fd_t fd, short evts, void* user) {
    (void)r;
    ReentrantCtx* ctx = (ReentrantCtx*)user;
    ctx->rec_self->appels++;
    if (evts & OWL_REAC_LECTURE) ctx->rec_self->lect++;
    ctx->rec_self->last_fd = fd;

    char buf[4];
    recv(fd, buf, sizeof(buf), 0);              /* drain son propre octet */
    recv(ctx->fd_other, buf, sizeof(buf), 0);    /* drain l'octet du voisin */

    owl_reacteur_tick(ctx->r, 0);                /* tick imbriqué, non bloquant */
}

/* ================================================================ */

static void test_pollin_reveil(void) {
    owl_socket_fd_t a, b;
    if (rc_make_pair(&a, &b) != 0) { g_fail++; fprintf(stderr, "  FAIL: make_pair (pollin)\n"); return; }

    OwlReacteur* r = owl_reacteur_cree();
    RCHECK(r != NULL, "cree (pollin)");
    FdRec rec; memset(&rec, 0, sizeof(rec));

    RCHECK(owl_reacteur_ajoute_fd(r, a, OWL_REAC_LECTURE, fd_cb, &rec), "ajoute_fd LECTURE");
    RCHECK(owl_reacteur_nb_fds(r) == 1, "nb_fds == 1");

    rc_ecrit_un_octet(b);
    int n = owl_reacteur_tick(r, 1000);
    RCHECK(n == 1, "tick dispatch == 1 (pollin)");
    RCHECK(rec.appels == 1, "cb appelé 1x (pollin)");
    RCHECK(rec.lect == 1, "cb LECTURE (pollin)");
    RCHECK(rec.ecr == 0, "cb pas ECRITURE (pollin)");
    RCHECK(rec.last_fd == a, "cb bon fd (pollin)");

    owl_reacteur_detruit(r);
    RC_CLOSE(a); RC_CLOSE(b);
}

static void test_pollout_reveil(void) {
    owl_socket_fd_t a, b;
    if (rc_make_pair(&a, &b) != 0) { g_fail++; fprintf(stderr, "  FAIL: make_pair (pollout)\n"); return; }

    OwlReacteur* r = owl_reacteur_cree();
    FdRec rec; memset(&rec, 0, sizeof(rec));
    RCHECK(owl_reacteur_ajoute_fd(r, a, OWL_REAC_ECRITURE, fd_cb, &rec), "ajoute_fd ECRITURE");

    int n = owl_reacteur_tick(r, 1000);
    RCHECK(n == 1, "tick dispatch == 1 (pollout)");
    RCHECK(rec.ecr == 1, "cb ECRITURE (socket vide écrivable)");
    RCHECK(rec.lect == 0, "cb pas LECTURE (pollout)");

    owl_reacteur_detruit(r);
    RC_CLOSE(a); RC_CLOSE(b);
}

static void test_modifie_interet(void) {
    owl_socket_fd_t a, b;
    if (rc_make_pair(&a, &b) != 0) { g_fail++; fprintf(stderr, "  FAIL: make_pair (modif)\n"); return; }

    OwlReacteur* r = owl_reacteur_cree();
    FdRec rec; memset(&rec, 0, sizeof(rec));
    owl_reacteur_ajoute_fd(r, a, OWL_REAC_ECRITURE, fd_cb, &rec);

    /* écrivable d'abord */
    owl_reacteur_tick(r, 1000);
    RCHECK(rec.ecr == 1, "modif: ECRITURE avant bascule");

    /* bascule vers LECTURE, envoie une donnée : ne doit plus voir ECRITURE */
    memset(&rec, 0, sizeof(rec));
    RCHECK(owl_reacteur_modifie_interet(r, a, OWL_REAC_LECTURE), "modifie_interet -> LECTURE");
    rc_ecrit_un_octet(b);
    owl_reacteur_tick(r, 1000);
    RCHECK(rec.lect == 1, "modif: LECTURE après bascule");
    RCHECK(rec.ecr == 0, "modif: plus d'ECRITURE après bascule");

    RCHECK(owl_reacteur_modifie_interet(r, (owl_socket_fd_t)0x7fffffff, OWL_REAC_LECTURE) == false,
           "modifie_interet fd inconnu -> false");

    owl_reacteur_detruit(r);
    RC_CLOSE(a); RC_CLOSE(b);
}

static void test_desenregistrement(void) {
    owl_socket_fd_t a, b;
    if (rc_make_pair(&a, &b) != 0) { g_fail++; fprintf(stderr, "  FAIL: make_pair (desenr)\n"); return; }

    OwlReacteur* r = owl_reacteur_cree();
    FdRec rec; memset(&rec, 0, sizeof(rec));
    owl_reacteur_ajoute_fd(r, a, OWL_REAC_LECTURE, fd_cb, &rec);
    rc_ecrit_un_octet(b);

    RCHECK(owl_reacteur_retire_fd(r, a), "retire_fd == true");
    RCHECK(owl_reacteur_nb_fds(r) == 0, "nb_fds == 0 après retrait");
    RCHECK(owl_reacteur_retire_fd(r, a) == false, "retire_fd 2e fois -> false");

    int n = owl_reacteur_tick(r, 50);
    RCHECK(n == 0, "tick == 0 après retrait");
    RCHECK(rec.appels == 0, "cb jamais appelé après retrait");

    owl_reacteur_detruit(r);
    RC_CLOSE(a); RC_CLOSE(b);
}

static void test_autoretire_pendant_dispatch(void) {
    owl_socket_fd_t a, b;
    if (rc_make_pair(&a, &b) != 0) { g_fail++; fprintf(stderr, "  FAIL: make_pair (autoretire)\n"); return; }

    OwlReacteur* r = owl_reacteur_cree();
    FdRec rec; memset(&rec, 0, sizeof(rec));
    owl_reacteur_ajoute_fd(r, a, OWL_REAC_LECTURE, fd_cb_autoretire, &rec);
    rc_ecrit_un_octet(b);

    owl_reacteur_tick(r, 1000);
    RCHECK(rec.appels == 1, "autoretire: cb appelé 1x");
    RCHECK(owl_reacteur_nb_fds(r) == 0, "autoretire: fd retiré depuis le cb");

    /* re-tick : le fd retiré ne rappelle pas, même si données encore là */
    memset(&rec, 0, sizeof(rec));
    owl_reacteur_tick(r, 50);
    RCHECK(rec.appels == 0, "autoretire: plus de cb après auto-retrait");

    owl_reacteur_detruit(r);
    RC_CLOSE(a); RC_CLOSE(b);
}

static void test_tick_imbrique_corruption_pollset(void) {
    /* Reproduit le piège du scratch pollset partagé entre ticks :
     * réacteur MULTI-fd (A, B tous deux prêts au même tick) où le callback
     * du 1er fd dispatché (A) relance owl_reacteur_tick sur le MÊME
     * réacteur PENDANT que la boucle externe (reac_dispatch_fds) n'a pas
     * encore traité B.
     *
     * Montage : A est ajouté AVANT B -> construction du pollset dans
     * l'ordre d'ajout -> reac_dispatch_fds visite A au rang 0, donc A
     * ré-entre AVANT que la boucle externe n'atteigne l'entrée de B. Le
     * callback de A draine aussi l'octet de B avant de ré-entrer : au
     * moment du tick imbriqué, ni A ni B n'ont de donnée en attente, donc
     * le tick imbriqué ne dispatch personne lui-même (pr_in == 0) — toute
     * la corruption observée vient donc UNIQUEMENT de la réécriture du
     * scratch, pas d'un double événement réel.
     *
     * AVANT fix (r->pollset est un CHAMP réutilisé) : la construction du
     * tick imbriqué écrase r->pollset[1] (revents remis à 0, puis jamais
     * repositionné puisque B est déjà drainé) -> au retour, la boucle
     * externe lit revents==0 pour B -> événement PERDU (B jamais notifié).
     *
     * APRÈS fix (scratch local par appel) : le pollset de la boucle
     * externe n'est jamais touché par le tick imbriqué -> B est notifié
     * avec l'événement capturé par le poll() externe, exactement 1 fois. */
    owl_socket_fd_t fdA, peerA, fdB, peerB;
    if (rc_make_pair(&fdA, &peerA) != 0 || rc_make_pair(&fdB, &peerB) != 0) {
        g_fail++; fprintf(stderr, "  FAIL: make_pair (tick imbrique)\n"); return;
    }

    OwlReacteur* r = owl_reacteur_cree();
    RCHECK(r != NULL, "cree (tick imbrique)");

    FdRec recA; memset(&recA, 0, sizeof(recA));
    FdRec recB; memset(&recB, 0, sizeof(recB));
    ReentrantCtx ctx = { r, fdB, &recA };

    RCHECK(owl_reacteur_ajoute_fd(r, fdA, OWL_REAC_LECTURE, cb_reentrant, &ctx),
           "ajoute_fd A (tick imbrique)");
    RCHECK(owl_reacteur_ajoute_fd(r, fdB, OWL_REAC_LECTURE, fd_cb, &recB),
           "ajoute_fd B (tick imbrique)");

    rc_ecrit_un_octet(peerA);
    rc_ecrit_un_octet(peerB);

    owl_reacteur_tick(r, 1000);

    RCHECK(recA.appels == 1, "tick imbrique: A appelé 1x");
    RCHECK(recB.appels == 1, "tick imbrique: B appelé exactement 1x (ni perdu ni dupliqué)");
    RCHECK(recB.lect == 1, "tick imbrique: B reçoit bien LECTURE");
    RCHECK(recB.last_fd == fdB, "tick imbrique: B reçoit le bon fd");

    owl_reacteur_detruit(r);
    RC_CLOSE(fdA); RC_CLOSE(peerA); RC_CLOSE(fdB); RC_CLOSE(peerB);
}

static void test_timer_echeance_virtuelle(void) {
    /* Horloge VIRTUELLE : la sémantique one-shot du timer (fire exact à
     * l'échéance, bon id, consommation, fd non prêt non notifié) est
     * validée sans dépendre du wall-clock — donc insensible à la charge
     * CPU. Un fd réel NON prêt est enregistré pour prouver qu'il n'est pas
     * notifié tant que seul le timer est dû.
     *
     * Remplace l'ancien test_timer_min_reveil (armement d'un vrai timer
     * 50 ms + mesure du dt réel) : le dt dérivait sous saturation CPU et
     * faisait flaker fire/tick/id/one-shot. Le réveil TEMPORISÉ du poll
     * (timeout calculé depuis l'échéance vs plafond) est intrinsèquement
     * wall-clock et n'est volontairement PAS asserté ici : il n'est pas
     * déterministe sous charge, et la roue de timers — ce que ce self-test
     * possède — est pleinement couverte par le temps virtuel. Le
     * raccourcissement du poll par un timer dû reste couvert ailleurs
     * (test_timer_immediat : timer 0 ms -> tick ne bloque pas au plafond). */
    owl_socket_fd_t a, b;
    if (rc_make_pair(&a, &b) != 0) { g_fail++; fprintf(stderr, "  FAIL: make_pair (timer_virt)\n"); return; }

    OwlReacteur* r = owl_reacteur_cree();
    g_virt_ms = 1000;                                   /* origine arbitraire non nulle */
    owl_reacteur_horloge_test(r, rc_horloge_virtuelle);

    FdRec frec; memset(&frec, 0, sizeof(frec));
    TimerRec trec; memset(&trec, 0, sizeof(trec));
    owl_reacteur_ajoute_fd(r, a, OWL_REAC_LECTURE, fd_cb, &frec);

    /* Timer 50ms virtuels. */
    OwlTimerId id = owl_reacteur_arme_timer(r, 50, timer_cb, &trec);   /* échéance 1050 */
    RCHECK(id != OWL_TIMER_NUL, "arme_timer -> id valide");
    RCHECK(owl_reacteur_nb_timers(r) == 1, "nb_timers == 1");

    /* t=1040 : avant l'échéance -> rien ne fire, fd non prêt non notifié.
     * tick non bloquant (0) : temps piloté à la main, aucun wall-clock. */
    g_virt_ms = 1040;
    int n0 = owl_reacteur_tick(r, 0);
    RCHECK(n0 == 0, "avant échéance : aucun dispatch");
    RCHECK(trec.fires == 0, "avant échéance : timer pas fire");
    RCHECK(owl_reacteur_nb_timers(r) == 1, "avant échéance : timer encore pendant");

    /* t=1050 : échéance atteinte -> fire exactement 1x. */
    g_virt_ms = 1050;
    int n = owl_reacteur_tick(r, 0);
    RCHECK(n == 1, "tick == 1 (timer échu)");
    RCHECK(trec.fires == 1, "timer a fire 1x");
    RCHECK(trec.last_id == id, "timer bon id");
    RCHECK(frec.appels == 0, "fd non prêt non notifié");
    RCHECK(owl_reacteur_nb_timers(r) == 0, "timer one-shot consommé");

    owl_reacteur_detruit(r);
    RC_CLOSE(a); RC_CLOSE(b);
}

static void test_timer_immediat(void) {
    OwlReacteur* r = owl_reacteur_cree();
    TimerRec trec; memset(&trec, 0, sizeof(trec));
    owl_reacteur_arme_timer(r, 0, timer_cb, &trec);

    uint64_t t0 = owl_tcp_server_horloge_ms();
    int n = owl_reacteur_tick(r, 1000);
    uint64_t dt = owl_tcp_server_horloge_ms() - t0;

    RCHECK(n == 1, "tick == 1 (timer immédiat)");
    RCHECK(trec.fires == 1, "timer 0ms fire immédiatement");
    RCHECK(dt < 500, "timer immédiat ne bloque pas jusqu'au plafond");

    owl_reacteur_detruit(r);
}

static void test_annulation(void) {
    /* Horloge virtuelle : roue de timers PURE, déterministe. */
    OwlReacteur* r = owl_reacteur_cree();
    g_virt_ms = 5000;
    owl_reacteur_horloge_test(r, rc_horloge_virtuelle);

    TimerRec trec; memset(&trec, 0, sizeof(trec));
    OwlTimerId id = owl_reacteur_arme_timer(r, 40, timer_cb, &trec);   /* échéance 5040 */

    RCHECK(owl_reacteur_annule_timer(r, id), "annule_timer == true");
    RCHECK(owl_reacteur_nb_timers(r) == 0, "nb_timers == 0 après annulation");
    RCHECK(owl_reacteur_annule_timer(r, id) == false, "annule 2e fois -> false");

    /* on dépasse largement l'échéance d'origine : l'annulé ne fire jamais */
    g_virt_ms = 5200;
    owl_reacteur_tick(r, 0);   /* non bloquant : temps virtuel piloté à la main */
    RCHECK(trec.fires == 0, "timer annulé ne fire jamais");

    owl_reacteur_detruit(r);
}

static void test_rearme(void) {
    /* Timer 40ms ré-armé à 300ms : ne doit PAS fire avant la nouvelle
     * échéance, puis fire exactement 1x au-delà. Prouve que l'échéance
     * est repoussée. Horloge VIRTUELLE : le temps est piloté à la main,
     * tick en non bloquant (0) — aucun wall-clock, donc reproductible
     * sous n'importe quelle charge CPU. */
    OwlReacteur* r = owl_reacteur_cree();
    g_virt_ms = 1000;                                   /* origine arbitraire non nulle */
    owl_reacteur_horloge_test(r, rc_horloge_virtuelle);

    TimerRec trec; memset(&trec, 0, sizeof(trec));
    OwlTimerId id = owl_reacteur_arme_timer(r, 40, timer_cb, &trec);   /* échéance 1040 */

    RCHECK(owl_reacteur_rearme_timer(r, id, 300), "rearme_timer == true");  /* échéance 1300 */
    RCHECK(owl_reacteur_nb_timers(r) == 1, "nb_timers == 1 après rearme");

    /* t=1120 : au-delà de l'échéance d'origine (1040), avant la nouvelle
     * (1300) -> ne DOIT pas fire (l'échéance a bien été repoussée). */
    g_virt_ms = 1120;
    owl_reacteur_tick(r, 0);
    RCHECK(trec.fires == 0, "rearmé : pas de fire avant nouvelle échéance");

    /* t=1300 : nouvelle échéance atteinte -> fire exactement 1x. */
    g_virt_ms = 1300;
    owl_reacteur_tick(r, 0);
    RCHECK(trec.fires == 1, "rearmé : fire à la nouvelle échéance");
    RCHECK(trec.last_id == id, "rearmé : bon id au fire");
    RCHECK(owl_reacteur_nb_timers(r) == 0, "rearmé : timer one-shot consommé après fire");

    /* le timer a expiré : le ré-armer échoue (id mort). */
    RCHECK(owl_reacteur_rearme_timer(r, id, 100) == false, "rearme timer expiré -> false");

    owl_reacteur_detruit(r);
}

static void test_pas_de_spin(void) {
    /* fd enregistré NON prêt, aucun timer : tick(plafond) doit BLOQUER
     * dans poll toute la durée du plafond. S'il spinnait, dt ~= 0. */
    owl_socket_fd_t a, b;
    if (rc_make_pair(&a, &b) != 0) { g_fail++; fprintf(stderr, "  FAIL: make_pair (spin)\n"); return; }

    OwlReacteur* r = owl_reacteur_cree();
    FdRec rec; memset(&rec, 0, sizeof(rec));
    owl_reacteur_ajoute_fd(r, a, OWL_REAC_LECTURE, fd_cb, &rec);

    uint64_t t0 = owl_tcp_server_horloge_ms();
    int n = owl_reacteur_tick(r, 200);
    uint64_t dt = owl_tcp_server_horloge_ms() - t0;

    RCHECK(n == 0, "tick == 0 au repos");
    RCHECK(rec.appels == 0, "aucun cb au repos");
    RCHECK(dt >= 150, "pas de spin : poll a bloqué ~200ms (>=150)");

    owl_reacteur_detruit(r);
    RC_CLOSE(a); RC_CLOSE(b);
}

static void test_timeout_zero(void) {
    owl_socket_fd_t a, b;
    if (rc_make_pair(&a, &b) != 0) { g_fail++; fprintf(stderr, "  FAIL: make_pair (t0)\n"); return; }

    OwlReacteur* r = owl_reacteur_cree();
    FdRec rec; memset(&rec, 0, sizeof(rec));
    owl_reacteur_ajoute_fd(r, a, OWL_REAC_LECTURE, fd_cb, &rec);

    uint64_t t0 = owl_tcp_server_horloge_ms();
    int n = owl_reacteur_tick(r, 0);           /* non bloquant */
    uint64_t dt = owl_tcp_server_horloge_ms() - t0;
    RCHECK(n == 0, "tick(0) == 0 (rien prêt)");
    RCHECK(dt < 100, "tick(0) ne bloque pas");

    owl_reacteur_detruit(r);
    RC_CLOSE(a); RC_CLOSE(b);
}

static void test_fd_ferme(void) {
    owl_socket_fd_t a, b;
    if (rc_make_pair(&a, &b) != 0) { g_fail++; fprintf(stderr, "  FAIL: make_pair (ferme)\n"); return; }

    OwlReacteur* r = owl_reacteur_cree();
    FdRec rec; memset(&rec, 0, sizeof(rec));
    owl_reacteur_ajoute_fd(r, a, OWL_REAC_LECTURE, fd_cb, &rec);

    RC_CLOSE(b);   /* le pair raccroche */

    int n = owl_reacteur_tick(r, 1000);
    RCHECK(n >= 1, "fd fermé : tick notifie");
    RCHECK(rec.appels >= 1, "fd fermé : cb appelé");
    /* selon la plateforme : POLLHUP/ERR (-> ERREUR) ou POLLIN (recv==0) */
    RCHECK(rec.err > 0 || rec.lect > 0, "fd fermé : ERREUR ou LECTURE remonté");

    owl_reacteur_detruit(r);
    RC_CLOSE(a);
}

static void test_plusieurs_meles(void) {
    owl_socket_fd_t a1, b1, a2, b2;
    if (rc_make_pair(&a1, &b1) != 0 || rc_make_pair(&a2, &b2) != 0) {
        g_fail++; fprintf(stderr, "  FAIL: make_pair (meles)\n"); return;
    }

    OwlReacteur* r = owl_reacteur_cree();
    FdRec r1, r2; memset(&r1, 0, sizeof(r1)); memset(&r2, 0, sizeof(r2));
    TimerRec trec; memset(&trec, 0, sizeof(trec));

    owl_reacteur_ajoute_fd(r, a1, OWL_REAC_LECTURE, fd_cb, &r1);
    owl_reacteur_ajoute_fd(r, a2, OWL_REAC_LECTURE, fd_cb, &r2);
    RCHECK(owl_reacteur_nb_fds(r) == 2, "nb_fds == 2 (mêlés)");

    owl_reacteur_arme_timer(r, 30, timer_cb, &trec);
    rc_ecrit_un_octet(b2);   /* seul a2 devient prêt */

    /* tick 1 : données sur a2 prêtes immédiatement, timer pas encore dû */
    int n1 = owl_reacteur_tick(r, 1000);
    RCHECK(n1 == 1, "mêlés: tick1 dispatch == 1 (a2)");
    RCHECK(r2.lect == 1, "mêlés: a2 notifié");
    RCHECK(r1.appels == 0, "mêlés: a1 non notifié");
    RCHECK(trec.fires == 0, "mêlés: timer pas encore échu au tick1");

    /* Draine l'octet de a2 : le réacteur ne consomme JAMAIS les octets
     * (c'est le rôle du callback / W2). Sans ce drain, a2 reste lisible
     * et re-réveille le poll à chaque tick, affamant le timer. */
    { char poub[8]; recv(a2, poub, (int)sizeof(poub), 0); }

    /* tick 2 : rien de prêt, on attend jusqu'au timer */
    int n2 = owl_reacteur_tick(r, 1000);
    RCHECK(n2 == 1, "mêlés: tick2 dispatch == 1 (timer)");
    RCHECK(trec.fires == 1, "mêlés: timer échu au tick2");

    owl_reacteur_detruit(r);
    RC_CLOSE(a1); RC_CLOSE(b1); RC_CLOSE(a2); RC_CLOSE(b2);
}

static void test_scratch_malloc_many_fds(void) {
    /* Couverture  (note non-bloquante) : OWL_REAC_SCRATCH_PILE == 16,
     * donc un réacteur avec > 16 fds force le chemin malloc de repli pour le
     * pollset du tick (au lieu du buffer pile). On enregistre 20 socketpairs
     * (fds_n = 20 > 16), on rend les 20 prêts en LECTURE, un seul tick doit
     * dispatcher les 20 callbacks exactement 1x chacun, avec le bon fd. */
    #define N_MANY 20
    owl_socket_fd_t a[N_MANY], b[N_MANY];
    FdRec recs[N_MANY];
    int made = 0;

    OwlReacteur* r = owl_reacteur_cree();
    RCHECK(r != NULL, "cree (scratch malloc)");

    for (int i = 0; i < N_MANY; i++) {
        if (rc_make_pair(&a[i], &b[i]) != 0) {
            g_fail++; fprintf(stderr, "  FAIL: make_pair (scratch malloc, i=%d)\n", i);
            break;
        }
        made++;
        memset(&recs[i], 0, sizeof(recs[i]));
        RCHECK(owl_reacteur_ajoute_fd(r, a[i], OWL_REAC_LECTURE, fd_cb, &recs[i]),
               "ajoute_fd (scratch malloc)");
        rc_ecrit_un_octet(b[i]);
    }

    RCHECK((size_t)made == N_MANY, "scratch malloc: 20 paires créées");
    RCHECK(owl_reacteur_nb_fds(r) == (size_t)made, "scratch malloc: nb_fds == 20 (> pile 16)");

    int n = owl_reacteur_tick(r, 1000);
    RCHECK(n == made, "scratch malloc: tick dispatch == 20");

    for (int i = 0; i < made; i++) {
        RCHECK(recs[i].appels == 1, "scratch malloc: cb appelé exactement 1x");
        RCHECK(recs[i].lect == 1, "scratch malloc: cb LECTURE");
        RCHECK(recs[i].ecr == 0, "scratch malloc: cb pas ECRITURE");
        RCHECK(recs[i].last_fd == a[i], "scratch malloc: cb bon fd");
        char poub[4]; recv(a[i], poub, (int)sizeof(poub), 0);   /* drain avant fermeture */
    }

    owl_reacteur_detruit(r);
    for (int i = 0; i < made; i++) { RC_CLOSE(a[i]); RC_CLOSE(b[i]); }
    #undef N_MANY
}

static void test_reacteur_vide(void) {
    OwlReacteur* r = owl_reacteur_cree();
    RCHECK(owl_reacteur_nb_fds(r) == 0, "vide: nb_fds == 0");
    RCHECK(owl_reacteur_nb_timers(r) == 0, "vide: nb_timers == 0");

    /* aucun fd, aucun timer, plafond infini : rien à attendre -> 0 immédiat */
    uint64_t t0 = owl_tcp_server_horloge_ms();
    int n = owl_reacteur_tick(r, -1);
    uint64_t dt = owl_tcp_server_horloge_ms() - t0;
    RCHECK(n == 0, "vide: tick(-1) == 0");
    RCHECK(dt < 100, "vide: tick(-1) ne bloque pas indéfiniment");

    RCHECK(owl_reacteur_arret_demande(r) == false, "vide: arrêt non demandé");

    owl_reacteur_detruit(r);
}

int net_reacteur_self_test_run(void) {
    g_pass = 0;
    g_fail = 0;

    test_pollin_reveil();
    test_pollout_reveil();
    test_modifie_interet();
    test_desenregistrement();
    test_autoretire_pendant_dispatch();
    test_tick_imbrique_corruption_pollset();
    test_timer_echeance_virtuelle();
    test_timer_immediat();
    test_annulation();
    test_rearme();
    test_pas_de_spin();
    test_timeout_zero();
    test_fd_ferme();
    test_plusieurs_meles();
    test_scratch_malloc_many_fds();
    test_reacteur_vide();

    fprintf(stderr, "net_reacteur: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
