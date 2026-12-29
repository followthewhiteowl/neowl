// SPDX-License-Identifier: AGPL-3.0-only
/* amqp_securite_test.c — bornes anti-DoS de l'attente synchrone AMQP.
 *
 * Finding F5 (CWE-400, atteignable PRE-AUTHENTIFICATION) : amqp_expect boucle
 * en attendant une method precise (ici Connection.Start, des le 2e pas du
 * handshake, AVANT l'envoi des credentials). Chaque trame asynchrone non
 * matchante (heartbeat, content-header/body, Basic.Deliver) est re-injectee
 * dans `rx` et la boucle continue, SANS borne. Un serveur hostile qui streame
 * ces trames a l'infini -> boucle CPU + croissance non bornee de `rx` (OOM),
 * sans authentification. amqp_await_confirm (post-auth, flood de confirms) a le
 * meme defaut.
 *
 * Mock serveur = pair generique net_mock_peer (comme mqtt_connexion_test) : il
 * lit l'en-tete protocole du client puis emet un bloc d'octets AMQP recode
 * maison (spec OASIS AMQP 0-9-1 ; le wire n'est pas dans la doc).
 *
 * ETAT ATTENDU AVANT FIX (bornes absentes) : amqp_expect / amqp_await_confirm
 * consomment TOUTES les trames du flood (le compteur de trames re-injectees
 * atteint la taille du flood ; `rx` grossit d'autant) avant un EOF -> les
 * assertions « borne non depassee » sont ROUGES.
 * ETAT ATTENDU APRES FIX : la boucle abandonne (AMQPConnecte / AMQPPublie
 * renvoient Faux) apres AU PLUS la borne de trames (ou d'octets), sans
 * consommer tout le flood -> VERT. Temoin : un handshake legitime complet
 * (Start/Tune/Open-Ok/Channel.Open-Ok) aboutit, 0 regression.
 *
 * Execute via `owl --self-test-net`. Gere son propre vm_init/vm_free.
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>

#include "../net_mock_peer.h"
#include "../stdlib_amqp.h"
#include "../vm.h"
#include "../object.h"
#include "../table.h"

static int g_pass = 0;
static int g_fail = 0;

static void compte(int ok, const char* label, int ligne) {
    if (ok) g_pass++;
    else { g_fail++; fprintf(stderr, "  FAIL AMQP-SEC [%s] (ligne %d)\n", label, ligne); }
}
#define CHECK(expr, label) compte((expr) ? 1 : 0, (label), __LINE__)

static bool lit_globale(const char* nom, Value* out) {
    ObjString* k = obj_copy_string(nom, (int)strlen(nom));
    vm_push(OBJ_VAL(k));
    bool ok = table_get(&vm.globals, k, out);
    vm_pop();
    return ok;
}
static bool lit_globale_bool(const char* nom) {
    Value v;
    if (!lit_globale(nom, &v) || !IS_BOOL(v)) return false;
    return AS_BOOL(v);
}

/* ================================================================
 * Trames serveur AMQP 0-9-1 (spec OASIS). En-tete 7 octets :
 *   [type u8][channel u16 BE][size u32 BE] puis payload + frame-end 0xCE.
 * Les methods du handshake sont reduites a class(2)+method(2) : amqp_expect
 * ne compare que classe/methode (il ne parse pas les args de Start/Open-Ok).
 * ================================================================ */

/* Heartbeat (type 8, channel 0, size 0) : la trame async la plus compacte. */
static const unsigned char HEARTBEAT[8] = {
    0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xCE
};

/* Handshake serveur minimal, dans l'ordre du fil :
 *   Connection.Start (10/10), Connection.Tune (10/30 ; channel-max=1,
 *   frame-max=131072, heartbeat=0), Connection.Open-Ok (10/41),
 *   Channel.Open-Ok (20/11, channel 1). */
static const unsigned char HANDSHAKE[] = {
    0x01, 0x00,0x00, 0x00,0x00,0x00,0x04, 0x00,0x0A, 0x00,0x0A, 0xCE,          /* Start */
    0x01, 0x00,0x00, 0x00,0x00,0x00,0x0C, 0x00,0x0A, 0x00,0x1E,
          0x00,0x01, 0x00,0x02,0x00,0x00, 0x00,0x00, 0xCE,                     /* Tune */
    0x01, 0x00,0x00, 0x00,0x00,0x00,0x04, 0x00,0x0A, 0x00,0x29, 0xCE,          /* Open-Ok */
    0x01, 0x00,0x01, 0x00,0x00,0x00,0x04, 0x00,0x14, 0x00,0x0B, 0xCE           /* Channel.Open-Ok */
};

/* Connection.Close-Ok (10/51) : clot proprement AMQPDéconnecte du temoin. */
static const unsigned char CLOSE_OK[] = {
    0x01, 0x00,0x00, 0x00,0x00,0x00,0x04, 0x00,0x0A, 0x00,0x33, 0xCE
};

/* Confirm.Select-Ok (85/11, channel 1) : reponse a AMQPConfirmations. */
static const unsigned char CONFIRM_SELECT_OK[] = {
    0x01, 0x00,0x01, 0x00,0x00,0x00,0x04, 0x00,0x55, 0x00,0x0B, 0xCE
};

/* --- Trames de livraison (Basic.Deliver multi-frame), famille body.
 * Consumer-tag "ct" : amqp_consumer_lookup doit retrouver le handler abonne. --- */

/* Basic.Consume-Ok (60/21, channel 1) : consumer-tag "ct". */
static const unsigned char CONSUME_OK[] = {
    0x01, 0x00,0x01, 0x00,0x00,0x00,0x07, 0x00,0x3C, 0x00,0x15, 0x02,'c','t', 0xCE
};

/* Basic.Deliver (60/60, channel 1) : consumer-tag "ct", delivery-tag 1,
 * redelivered 0, exchange "", routing-key "rk". Ouvre une livraison en cours. */
static const unsigned char DELIVER[] = {
    0x01, 0x00,0x01, 0x00,0x00,0x00,0x14,
    0x00,0x3C, 0x00,0x3C,                        /* class 60 / method 60 */
    0x02,'c','t',                                /* consumer-tag */
    0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x01,    /* delivery-tag u64 BE */
    0x00,                                        /* redelivered (bit) */
    0x00,                                        /* exchange "" */
    0x02,'r','k',                                /* routing-key */
    0xCE
};

/* Content-header HOSTILE (type 2, channel 1) : class 60, weight 0, body_size =
 * 256 Mio (0x10000000) — au-dela du plafond message. Pas de property-flags
 * (payload 12 octets : amqp_deliv_header ne lit les flags qu'a partir de 14). */
static const unsigned char HEADER_BIG[] = {
    0x02, 0x00,0x01, 0x00,0x00,0x00,0x0C,
    0x00,0x3C, 0x00,0x00,                        /* class 60, weight 0 */
    0x00,0x00,0x00,0x00, 0x10,0x00,0x00,0x00,    /* body-size u64 = 256 Mio */
    0xCE
};

/* Content-header LEGITIME : body_size = 20 (le corps temoin, scinde en 2 body). */
static const unsigned char HEADER_SMALL[] = {
    0x02, 0x00,0x01, 0x00,0x00,0x00,0x0C,
    0x00,0x3C, 0x00,0x00,
    0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x14,    /* body-size u64 = 20 */
    0xCE
};

/* Body-frames du temoin (type 3, channel 1) : "bonjour-amqp" (12) + "-complet"
 * (8) = 20 octets, le corps complet attendu par le handler. */
static const unsigned char BODY_A[] = {
    0x03, 0x00,0x01, 0x00,0x00,0x00,0x0C,
    'b','o','n','j','o','u','r','-','a','m','q','p', 0xCE
};
static const unsigned char BODY_B[] = {
    0x03, 0x00,0x01, 0x00,0x00,0x00,0x08,
    '-','c','o','m','p','l','e','t', 0xCE
};

/* Body-frames hostiles : 2 trames de 4096 octets de charge. Avant fix elles
 * s'accumulent (body_size annonce de 256 Mio jamais atteint -> pas de flush) ;
 * apres fix le content-header a deja rejete la livraison (active=false) donc
 * elles sont ignorees. Modestes pour ne pas tronquer a la fermeture du mock. */
#define HOSTILE_BODY_PAYLOAD 4096u
#define HOSTILE_BODY_WIRE    (7u + HOSTILE_BODY_PAYLOAD + 1u)
#define HOSTILE_BODY_FRAMES  2

/* En-tete protocole client : "AMQP" 0 0 9 1 (8 octets lus par le mock avant
 * d'emettre son bloc). */
#define PROTO_HDR_LEN 8

/* Flood de trames : plus que la borne de trames, pour prouver que la boucle
 * s'arrete AVANT de tout consommer. */
#define FLOOD_FRAMES 6000

/* ================================================================
 * Famille 1 — amqp_expect PRE-AUTH : flood de heartbeats sans Connection.Start.
 * ================================================================ */
static void famille_flood_preauth(void) {
    /* Flood = uniquement des heartbeats, jamais de Connection.Start : la
     * boucle d'attente du handshake re-injecte chaque trame. */
    size_t flood_len = (size_t)FLOOD_FRAMES * sizeof(HEARTBEAT);
    unsigned char* flood = (unsigned char*)malloc(flood_len);
    CHECK(flood != NULL, "preauth_flood_alloue");
    if (flood == NULL) return;
    for (int i = 0; i < FLOOD_FRAMES; i++)
        memcpy(flood + (size_t)i * sizeof(HEARTBEAT), HEARTBEAT, sizeof(HEARTBEAT));

    vm_init();

    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = (const char*)flood;
    mc.octets_len            = flood_len;
    mc.decoupe               = OWL_MOCK_DECOUPE_BLOC;
    mc.octets_min_lecture    = PROTO_HDR_LEN;  /* lit l'en-tete protocole puis flood */
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 1000;
    mc.fermer_apres_ecriture = 1;

    OwlMockPeer* srv = owl_mock_peer_demarre(&mc);
    CHECK(srv != NULL, "preauth_mock_demarre");
    if (srv == NULL) { vm_free(); free(flood); return; }
    int port = owl_mock_peer_port(srv);
    CHECK(port > 0, "preauth_port_ephemere");

    char src[400];
    snprintf(src, sizeof(src),
        "gConn est un amqpConnection\n"
        "gConn..Adresse = \"127.0.0.1\"\n"
        "gConn..Port = %d\n"
        "gRes est un booleen = AMQPConnecte(gConn)\n",
        port);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "preauth_harnais_execute");
    owl_mock_peer_joint(srv);

    /* AMQPConnecte abandonne proprement (Faux dans les deux etats). */
    CHECK(!lit_globale_bool("gRes"), "preauth_connecte_faux");

    /* Coeur F5 : la boucle n'a PAS consomme tout le flood. AVANT fix, le
     * compteur atteint FLOOD_FRAMES ; APRES fix, il est plafonne a la borne. */
    size_t frames = owl_amqp_derniere_attente_trames_async();
    CHECK(frames < (size_t)FLOOD_FRAMES, "preauth_boucle_bornee_pas_tout_consomme");
    CHECK(frames <= 4097, "preauth_borne_trames_respectee");

    owl_mock_peer_libere(srv);
    vm_free();
    free(flood);
}

/* ================================================================
 * Famille 2 — amqp_await_confirm POST-AUTH : flood de heartbeats au lieu de
 * l'accuse publisher-confirm. Handshake legitime + Confirm.Select-Ok, puis
 * AMQPPublie attend l'accuse qui n'arrive jamais.
 * ================================================================ */
static void famille_flood_confirm(void) {
    size_t prefix = sizeof(HANDSHAKE) + sizeof(CONFIRM_SELECT_OK);
    size_t flood_len = (size_t)FLOOD_FRAMES * sizeof(HEARTBEAT);
    size_t total = prefix + flood_len;
    unsigned char* buf = (unsigned char*)malloc(total);
    CHECK(buf != NULL, "confirm_flood_alloue");
    if (buf == NULL) return;
    size_t off = 0;
    memcpy(buf + off, HANDSHAKE, sizeof(HANDSHAKE)); off += sizeof(HANDSHAKE);
    memcpy(buf + off, CONFIRM_SELECT_OK, sizeof(CONFIRM_SELECT_OK)); off += sizeof(CONFIRM_SELECT_OK);
    for (int i = 0; i < FLOOD_FRAMES; i++) {
        memcpy(buf + off, HEARTBEAT, sizeof(HEARTBEAT));
        off += sizeof(HEARTBEAT);
    }

    vm_init();

    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = (const char*)buf;
    mc.octets_len            = total;
    mc.decoupe               = OWL_MOCK_DECOUPE_BLOC;
    mc.octets_min_lecture    = PROTO_HDR_LEN;
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 1000;
    mc.fermer_apres_ecriture = 1;

    OwlMockPeer* srv = owl_mock_peer_demarre(&mc);
    CHECK(srv != NULL, "confirm_mock_demarre");
    if (srv == NULL) { vm_free(); free(buf); return; }
    int port = owl_mock_peer_port(srv);

    char src[600];
    snprintf(src, sizeof(src),
        "gConn est un amqpConnection\n"
        "gConn..Adresse = \"127.0.0.1\"\n"
        "gConn..Port = %d\n"
        "gRes est un booleen = AMQPConnecte(gConn)\n"
        "gConf est un booleen = Faux\n"
        "gPub est un booleen = Vrai\n"
        "SI gRes ALORS\n"
        "    gConf = AMQPConfirmations(gConn, Vrai)\n"
        "    gMsg est un amqpMessage\n"
        "    gMsg..Corps = \"coucou\"\n"
        "    gPub = AMQPPublie(gConn, \"\", \"rk\", gMsg)\n"
        "FIN\n",
        port);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "confirm_harnais_execute");

    /* Handshake + Confirm.Select-Ok legitimes -> connecte + confirms actifs. */
    CHECK(lit_globale_bool("gRes"), "confirm_connecte_reussit");
    CHECK(lit_globale_bool("gConf"), "confirm_mode_actif");

    /* Coeur : AMQPPublie attend l'accuse, floode, abandonne -> Faux, borne. */
    CHECK(!lit_globale_bool("gPub"), "confirm_publie_abandonne");
    size_t frames = owl_amqp_derniere_attente_trames_async();
    CHECK(frames < (size_t)FLOOD_FRAMES, "confirm_boucle_bornee_pas_tout_consomme");
    CHECK(frames <= 4097, "confirm_borne_trames_respectee");

    /* Teardown : la connexion reste vivante apres l'echec de publication. */
    Value session;
    if (lit_globale("gConn", &session)) owl_amqp_ferme(session);
    owl_mock_peer_joint(srv);
    owl_mock_peer_libere(srv);
    vm_free();
    free(buf);
}

/* ================================================================
 * Famille 3 — amqp_expect PRE-AUTH : flood de GROSSES trames (content-header)
 * pour exercer la borne d'OCTETS re-injectes (et non la borne de trames).
 * ================================================================ */
#define BIG_FRAME_PAYLOAD 32760u                 /* taille payload (hors 0xCE) */
#define BIG_FRAME_WIRE    (7u + BIG_FRAME_PAYLOAD + 1u)
#define BIG_FRAME_COUNT   40                      /* ~1,25 Mio > borne 1 Mio */

static void famille_flood_octets(void) {
    size_t flood_len = (size_t)BIG_FRAME_COUNT * BIG_FRAME_WIRE;
    unsigned char* flood = (unsigned char*)calloc(1, flood_len);
    CHECK(flood != NULL, "octets_flood_alloue");
    if (flood == NULL) return;
    for (int i = 0; i < BIG_FRAME_COUNT; i++) {
        unsigned char* f = flood + (size_t)i * BIG_FRAME_WIRE;
        f[0] = 0x02;                 /* type content-header (async, non-method) */
        f[1] = 0x00; f[2] = 0x01;    /* channel 1 */
        f[3] = (unsigned char)(BIG_FRAME_PAYLOAD >> 24);
        f[4] = (unsigned char)(BIG_FRAME_PAYLOAD >> 16);
        f[5] = (unsigned char)(BIG_FRAME_PAYLOAD >> 8);
        f[6] = (unsigned char)(BIG_FRAME_PAYLOAD & 0xFF);
        /* payload laisse a zero (non parse pendant l'attente) */
        f[BIG_FRAME_WIRE - 1] = 0xCE;
    }

    vm_init();

    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = (const char*)flood;
    mc.octets_len            = flood_len;
    mc.decoupe               = OWL_MOCK_DECOUPE_BLOC;
    mc.octets_min_lecture    = PROTO_HDR_LEN;
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 1500;
    mc.fermer_apres_ecriture = 1;

    OwlMockPeer* srv = owl_mock_peer_demarre(&mc);
    CHECK(srv != NULL, "octets_mock_demarre");
    if (srv == NULL) { vm_free(); free(flood); return; }
    int port = owl_mock_peer_port(srv);

    char src[400];
    snprintf(src, sizeof(src),
        "gConn est un amqpConnection\n"
        "gConn..Adresse = \"127.0.0.1\"\n"
        "gConn..Port = %d\n"
        "gRes est un booleen = AMQPConnecte(gConn)\n",
        port);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "octets_harnais_execute");
    owl_mock_peer_joint(srv);

    CHECK(!lit_globale_bool("gRes"), "octets_connecte_faux");

    /* Coeur : la boucle s'arrete sur la borne d'octets AVANT d'avoir re-injecte
     * les BIG_FRAME_COUNT trames. AVANT fix : toutes consommees (frames ==
     * BIG_FRAME_COUNT, ~1,25 Mio). */
    size_t frames = owl_amqp_derniere_attente_trames_async();
    size_t octets = owl_amqp_derniere_attente_octets_reinjectes();
    CHECK(frames < (size_t)BIG_FRAME_COUNT, "octets_boucle_bornee_pas_tout_consomme");
    CHECK(octets <= (1u * 1024u * 1024u) + BIG_FRAME_WIRE, "octets_borne_memoire_respectee");

    owl_mock_peer_libere(srv);
    vm_free();
    free(flood);
}

/* ================================================================
 * Famille 4 — TEMOIN : handshake legitime complet aboutit, 0 regression.
 * ================================================================ */
static void famille_temoin_legitime(void) {
    size_t total = sizeof(HANDSHAKE) + sizeof(CLOSE_OK);
    unsigned char* buf = (unsigned char*)malloc(total);
    CHECK(buf != NULL, "temoin_bundle_alloue");
    if (buf == NULL) return;
    memcpy(buf, HANDSHAKE, sizeof(HANDSHAKE));
    memcpy(buf + sizeof(HANDSHAKE), CLOSE_OK, sizeof(CLOSE_OK));

    vm_init();

    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = (const char*)buf;
    mc.octets_len            = total;
    mc.decoupe               = OWL_MOCK_DECOUPE_BLOC;
    mc.octets_min_lecture    = PROTO_HDR_LEN;
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 1000;
    mc.fermer_apres_ecriture = 1;

    OwlMockPeer* srv = owl_mock_peer_demarre(&mc);
    CHECK(srv != NULL, "temoin_mock_demarre");
    if (srv == NULL) { vm_free(); free(buf); return; }
    int port = owl_mock_peer_port(srv);

    char src[400];
    snprintf(src, sizeof(src),
        "gConn est un amqpConnection\n"
        "gConn..Adresse = \"127.0.0.1\"\n"
        "gConn..Port = %d\n"
        "gRes est un booleen = AMQPConnecte(gConn)\n"
        "SI gRes ALORS\n"
        "    AMQPDeconnecte(gConn)\n"
        "FIN\n",
        port);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "temoin_harnais_execute");
    owl_mock_peer_joint(srv);

    /* Handshake legitime complet -> connexion etablie (borne non genante). */
    CHECK(lit_globale_bool("gRes"), "temoin_connecte_reussit");

    owl_mock_peer_libere(srv);
    vm_free();
    free(buf);
}

/* ================================================================
 * Famille 5 — LIVRAISON HOSTILE : content-header annonce un body_size au-dela
 * du plafond message (256 Mio), puis stream de body-frames. AVANT fix : le corps
 * s'accumule sans borne (body_cap croit, livraison jamais rejetee) ; APRES fix :
 * la livraison est rejetee au content-header, zero accumulation.
 *
 * NB overflow size_t : une body-frame individuelle est bornee a AMQP_READ_CAP
 * (16 Mio) par le parseur de trames, donc inatteignable par le fil ; la garde
 * `body_len + size` est couverte structurellement (body_len <= plafond << SIZE_MAX)
 * et par l'assertion « body_cap borne » ci-dessous.
 * ================================================================ */
static void famille_livraison_hostile(void) {
    size_t prefix = sizeof(CONSUME_OK) + sizeof(DELIVER) + sizeof(HEADER_BIG);
    size_t body_len = (size_t)HOSTILE_BODY_FRAMES * HOSTILE_BODY_WIRE;
    size_t total = sizeof(HANDSHAKE) + prefix + body_len;
    unsigned char* buf = (unsigned char*)calloc(1, total);
    CHECK(buf != NULL, "hostile_bundle_alloue");
    if (buf == NULL) return;
    size_t off = 0;
    memcpy(buf + off, HANDSHAKE, sizeof(HANDSHAKE)); off += sizeof(HANDSHAKE);
    memcpy(buf + off, CONSUME_OK, sizeof(CONSUME_OK)); off += sizeof(CONSUME_OK);
    memcpy(buf + off, DELIVER, sizeof(DELIVER)); off += sizeof(DELIVER);
    memcpy(buf + off, HEADER_BIG, sizeof(HEADER_BIG)); off += sizeof(HEADER_BIG);
    for (int i = 0; i < HOSTILE_BODY_FRAMES; i++) {
        unsigned char* f = buf + off;
        f[0] = 0x03;                 /* type content-body */
        f[1] = 0x00; f[2] = 0x01;    /* channel 1 */
        f[3] = (unsigned char)(HOSTILE_BODY_PAYLOAD >> 24);
        f[4] = (unsigned char)(HOSTILE_BODY_PAYLOAD >> 16);
        f[5] = (unsigned char)(HOSTILE_BODY_PAYLOAD >> 8);
        f[6] = (unsigned char)(HOSTILE_BODY_PAYLOAD & 0xFF);
        f[HOSTILE_BODY_WIRE - 1] = 0xCE;
        off += HOSTILE_BODY_WIRE;
    }

    vm_init();
    owl_amqp_livraison_seams_raz();

    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = (const char*)buf;
    mc.octets_len            = total;
    mc.decoupe               = OWL_MOCK_DECOUPE_BLOC;
    mc.octets_min_lecture    = PROTO_HDR_LEN;
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 1500;
    mc.fermer_apres_ecriture = 1;

    OwlMockPeer* srv = owl_mock_peer_demarre(&mc);
    CHECK(srv != NULL, "hostile_mock_demarre");
    if (srv == NULL) { vm_free(); free(buf); return; }
    int port = owl_mock_peer_port(srv);

    char src[900];
    snprintf(src, sizeof(src),
        "gAppels est un entier = 0\n"
        "gRecuCorps est une chaine = \"\"\n"
        "PROCEDURE surLivraison(_cnx est un amqpConnection, msg est un amqpMessage)\n"
        "    gAppels = gAppels + 1\n"
        "    gRecuCorps = \"\" + msg..Corps\n"
        "FIN\n"
        "gConn est un amqpConnection\n"
        "gConn..Adresse = \"127.0.0.1\"\n"
        "gConn..Port = %d\n"
        "gRes est un booleen = AMQPConnecte(gConn)\n"
        "gConso est un booleen = Faux\n"
        "SI gRes ALORS\n"
        "    gConso = AMQPConsomme(gConn, \"q\", surLivraison)\n"
        "    SI gConso ALORS\n"
        "        AMQPAttend(gConn, 1500)\n"
        "    FIN\n"
        "FIN\n",
        port);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "hostile_harnais_execute");
    owl_mock_peer_joint(srv);

    CHECK(lit_globale_bool("gRes"), "hostile_connecte_reussit");
    CHECK(lit_globale_bool("gConso"), "hostile_consomme_reussit");

    /* Corps incomplet (body_size jamais atteint) -> handler jamais appele, dans
     * les deux etats : invariant de surete, pas un discriminant. */
    Value appels;
    CHECK(lit_globale("gAppels", &appels) && IS_NUMBER(appels) && AS_NUMBER(appels) == 0,
          "hostile_handler_jamais_appele");

    /* Coeur F3/F16 : la livraison surdimensionnee est rejetee, et le tampon de
     * corps n'accumule RIEN. AVANT fix : rejets == 0 et body_cap_pic >= charge
     * injectee -> ROUGE. APRES fix : rejets == 1 et body_cap_pic == 0 -> VERT. */
    CHECK(owl_amqp_livraison_rejets() == 1, "hostile_livraison_rejetee_une_fois");
    CHECK(owl_amqp_livraison_body_cap_pic() == 0, "hostile_tampon_corps_jamais_alloue");

    Value session;
    if (lit_globale("gConn", &session)) owl_amqp_ferme(session);
    owl_mock_peer_libere(srv);
    vm_free();
    free(buf);
}

/* ================================================================
 * Famille 6 — TEMOIN LIVRAISON LEGITIME : corps de 20 octets scinde en 2
 * body-frames, sous le plafond. Le handler doit recevoir le corps INTEGRAL,
 * 0 regression, 0 rejet.
 * ================================================================ */
static void famille_livraison_temoin(void) {
    size_t total = sizeof(HANDSHAKE) + sizeof(CONSUME_OK) + sizeof(DELIVER) +
                   sizeof(HEADER_SMALL) + sizeof(BODY_A) + sizeof(BODY_B);
    unsigned char* buf = (unsigned char*)malloc(total);
    CHECK(buf != NULL, "temoin_liv_bundle_alloue");
    if (buf == NULL) return;
    size_t off = 0;
    memcpy(buf + off, HANDSHAKE, sizeof(HANDSHAKE)); off += sizeof(HANDSHAKE);
    memcpy(buf + off, CONSUME_OK, sizeof(CONSUME_OK)); off += sizeof(CONSUME_OK);
    memcpy(buf + off, DELIVER, sizeof(DELIVER)); off += sizeof(DELIVER);
    memcpy(buf + off, HEADER_SMALL, sizeof(HEADER_SMALL)); off += sizeof(HEADER_SMALL);
    memcpy(buf + off, BODY_A, sizeof(BODY_A)); off += sizeof(BODY_A);
    memcpy(buf + off, BODY_B, sizeof(BODY_B)); off += sizeof(BODY_B);

    vm_init();
    owl_amqp_livraison_seams_raz();

    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = (const char*)buf;
    mc.octets_len            = total;
    mc.decoupe               = OWL_MOCK_DECOUPE_BLOC;
    mc.octets_min_lecture    = PROTO_HDR_LEN;
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 1500;
    mc.fermer_apres_ecriture = 1;

    OwlMockPeer* srv = owl_mock_peer_demarre(&mc);
    CHECK(srv != NULL, "temoin_liv_mock_demarre");
    if (srv == NULL) { vm_free(); free(buf); return; }
    int port = owl_mock_peer_port(srv);

    char src[800];
    snprintf(src, sizeof(src),
        "gAppels est un entier = 0\n"
        "gRecuCorps est une chaine = \"\"\n"
        "gRecuCle est une chaine = \"\"\n"
        "PROCEDURE surLivraison(_cnx est un amqpConnection, msg est un amqpMessage)\n"
        "    gAppels = gAppels + 1\n"
        "    gRecuCorps = \"\" + msg..Corps\n"
        "    gRecuCle = msg..CleRoutage\n"
        "FIN\n"
        "gConn est un amqpConnection\n"
        "gConn..Adresse = \"127.0.0.1\"\n"
        "gConn..Port = %d\n"
        "gRes est un booleen = AMQPConnecte(gConn)\n"
        "gConso est un booleen = Faux\n"
        "SI gRes ALORS\n"
        "    gConso = AMQPConsomme(gConn, \"q\", surLivraison)\n"
        "    SI gConso ALORS\n"
        "        AMQPAttend(gConn, 1500)\n"
        "    FIN\n"
        "FIN\n",
        port);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "temoin_liv_harnais_execute");
    owl_mock_peer_joint(srv);

    CHECK(lit_globale_bool("gRes"), "temoin_liv_connecte_reussit");
    CHECK(lit_globale_bool("gConso"), "temoin_liv_consomme_reussit");

    /* Coeur temoin : le handler a recu UN message au corps INTEGRAL (20 octets
     * reassembles depuis 2 body-frames) et la cle de routage exacte. */
    Value appels;
    CHECK(lit_globale("gAppels", &appels) && IS_NUMBER(appels) && AS_NUMBER(appels) == 1,
          "temoin_liv_handler_appele_une_fois");
    {
        Value v;
        const char* corps = (lit_globale("gRecuCorps", &v) && IS_STRING(v)) ? AS_CSTRING(v) : NULL;
        CHECK(corps != NULL && strcmp(corps, "bonjour-amqp-complet") == 0,
              "temoin_liv_corps_integral");
        const char* cle = (lit_globale("gRecuCle", &v) && IS_STRING(v)) ? AS_CSTRING(v) : NULL;
        CHECK(cle != NULL && strcmp(cle, "rk") == 0, "temoin_liv_cle_routage_exacte");
    }

    /* 0 rejet sur un message legitime (la borne ne gene pas un corps normal). */
    CHECK(owl_amqp_livraison_rejets() == 0, "temoin_liv_aucun_rejet");

    Value session;
    if (lit_globale("gConn", &session)) owl_amqp_ferme(session);
    owl_mock_peer_libere(srv);
    vm_free();
    free(buf);
}

int amqp_securite_self_test_run(void) {
    printf("== AMQP — bornes anti-DoS attente synchrone (fix/2867) ==\n");

    famille_flood_preauth();
    printf("   flood heartbeats pré-auth (amqp_expect borné) : %d/%d\n",
           g_pass, g_pass + g_fail);

    famille_flood_confirm();
    printf("   flood publisher-confirms (amqp_await_confirm borné) : %d/%d\n",
           g_pass, g_pass + g_fail);

    famille_flood_octets();
    printf("   flood grosses trames (borne d'octets ré-injectés) : %d/%d\n",
           g_pass, g_pass + g_fail);

    famille_temoin_legitime();
    printf("   témoin handshake légitime complet : %d/%d\n",
           g_pass, g_pass + g_fail);

    famille_livraison_hostile();
    printf("   livraison body_size surdimensionné rejeté (fix/2869) : %d/%d\n",
           g_pass, g_pass + g_fail);

    famille_livraison_temoin();
    printf("   témoin livraison légitime multi-frame intègre : %d/%d\n",
           g_pass, g_pass + g_fail);

    return g_fail;
}
