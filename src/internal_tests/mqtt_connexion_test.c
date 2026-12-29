// SPDX-License-Identifier: AGPL-3.0-only
/* mqtt_connexion_test.c — client MQTT 3.1.1, Lot A.
 *
 * Test wire C-interne, calque sur mq_livraison_test.c : un pair mock joue
 * le broker MQTT. Contrat mesure du handshake :
 *   - le client (MQTTConnecte) se connecte au listener local, emet un
 *     CONNECT bien forme, lit le CONNACK accepte (0x20 0x02 0x00 0x00)
 *     injecte par le broker, et renvoie Vrai ;
 *   - MQTTDéconnecte emet un DISCONNECT (0xE0 0x00) puis ferme.
 *
 * ETAT ATTENDU AU LOT A RED : les natives sont des STUBS. MQTTConnecte
 * ouvre/referme la socket (ce qui debloque le broker mock) mais n'emet
 * aucune trame et renvoie Faux. Les assertions « connecte », « CONNECT
 * emis » et « DISCONNECT emis » sont donc ROUGES tant que l'impl reelle
 * (Lot A green) n'est pas ecrite.
 *
 * Wire = spec OASIS MQTT 3.1.1 (absente de la doc) :
 *   CONNECT   : 0x10 <remLen> 0x00 0x04 'M' 'Q' 'T' 'T' 0x04 <flags>
 *               <keepAliveHi> <keepAliveLo> <clientIdLen(2)> <clientId...>
 *   CONNACK   : 0x20 0x02 <flags> <returnCode> ; accepte = 0x00 0x00
 *   DISCONNECT: 0xE0 0x00
 *
 * Execute via `owl --self-test-net`. Gere son propre vm_init/vm_free.
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "../net_mock_peer.h"
#include "../net_reacteur.h"
#include "../stdlib_mqtt.h"
#include "../vm.h"
#include "../object.h"
#include "../table.h"
#include "../gc.h"

/* ================================================================
 * Comptage
 * ================================================================ */

static int g_pass = 0;
static int g_fail = 0;

static void compte(int ok, const char* label, int ligne) {
    if (ok) g_pass++;
    else { g_fail++; fprintf(stderr, "  FAIL MQTT [%s] (ligne %d)\n", label, ligne); }
}

#define CHECK(expr, label) compte((expr) ? 1 : 0, (label), __LINE__)

/* ================================================================
 * Lecture de globales OWL depuis le C (assertion).
 * Cle ObjString rootee pendant le lookup (skill gc-root-obj-fresh).
 * ================================================================ */

static bool lit_globale(const char* nom, Value* out) {
    ObjString* k = obj_copy_string(nom, (int)strlen(nom));
    vm_push(OBJ_VAL(k));
    bool ok = table_get(&vm.globals, k, out);
    vm_pop();
    return ok;
}

static bool lit_globale_bool(const char* nom) {
    Value v;
    if (!lit_globale(nom, &v)) return false;
    if (!IS_BOOL(v)) return false;
    return AS_BOOL(v);
}

/* Recherche d'octets bruts dans le tampon recu (binary-safe, contrairement
 * a strstr qui s'arrete au premier 0x00 d'une trame CONNECT). */
static bool contient(const char* buf, size_t len, const char* motif, size_t mlen) {
    if (mlen == 0 || len < mlen) return false;
    for (size_t i = 0; i + mlen <= len; i++) {
        if (memcmp(buf + i, motif, mlen) == 0) return true;
    }
    return false;
}

/* Position (index) de la premiere occurrence de motif, ou -1. Binary-safe. */
static long trouve(const char* buf, size_t len, const char* motif, size_t mlen) {
    if (mlen == 0 || len < mlen) return -1;
    for (size_t i = 0; i + mlen <= len; i++) {
        if (memcmp(buf + i, motif, mlen) == 0) return (long)i;
    }
    return -1;
}

static bool lit_globale_entier(const char* nom, int64_t* out) {
    Value v;
    if (!lit_globale(nom, &v)) return false;
    if (!IS_INTEGER(v)) return false;
    *out = AS_INTEGER(v);
    return true;
}

static const char* lit_globale_chaine(const char* nom) {
    Value v;
    if (!lit_globale(nom, &v)) return NULL;
    if (!IS_STRING(v)) return NULL;
    return AS_CSTRING(v);
}

/* Presence d'un octet exact dans le tampon (binary-safe). Sert a reperer
 * un type de trame MQTT (0x82 SUBSCRIBE, 0xA2 UNSUBSCRIBE) sans dependre
 * du reste de l'encodage. */
static bool contient_octet(const char* buf, size_t len, unsigned char octet) {
    for (size_t i = 0; i < len; i++) {
        if ((unsigned char)buf[i] == octet) return true;
    }
    return false;
}

/* Nombre d'occurrences (non chevauchantes au sens strict mais ici les motifs
 * de trame sont assez longs pour que ca n'arrive pas) d'un motif d'octets dans
 * le tampon. Binary-safe. Sert a compter 2x PUBREC vs 1x PUBCOMP. */
static int compte_motif(const char* buf, size_t len, const char* motif, size_t mlen) {
    if (mlen == 0 || len < mlen) return 0;
    int n = 0;
    for (size_t i = 0; i + mlen <= len; i++) {
        if (memcmp(buf + i, motif, mlen) == 0) n++;
    }
    return n;
}

/* ================================================================
 * Handshake CONNECT/CONNACK + DISCONNECT contre un broker mock.
 * ================================================================ */

static void famille_handshake(void) {
    static const char CONNACK[] = { 0x20, 0x02, 0x00, 0x00 }; /* accepte */
    static const char* CLIENT_ID = "owl-test-client";         /* 15 octets */

    vm_init();

    /* Broker mock : accepte, lit le CONNECT (au moins la partie fixe +
     * variable = 12 octets), repond CONNACK, puis lit le DISCONNECT
     * jusqu'a EOF. */
    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                = OWL_MOCK_ROLE_ECOUTE;
    mc.port                = 0;
    mc.octets              = CONNACK;
    mc.octets_len          = sizeof(CONNACK);
    mc.decoupe             = OWL_MOCK_DECOUPE_BLOC;
    mc.octets_min_lecture  = 12;
    mc.lire_apres_ecriture = 1;
    mc.timeout_lecture_ms  = 2000;
    mc.fermer_apres_ecriture = 1;

    OwlMockPeer* broker = owl_mock_peer_demarre(&mc);
    CHECK(broker != NULL, "broker_mock_demarre");
    if (broker == NULL) { vm_free(); return; }

    int port = owl_mock_peer_port(broker);
    CHECK(port > 0, "broker_port_ephemere");

    /* Harnais OWL : configure la session, connecte, deconnecte si OK.
     * Proprietes via `..` (invariant 6), methode via `.` — ici on
     * exerce la forme native globale. */
    char src[600];
    snprintf(src, sizeof(src),
        "gSess est un mqttSession\n"
        "gSess..Adresse = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gSess..IDClient = \"%s\"\n"
        "gResConnect est un booleen = MQTTConnecte(gSess)\n"
        "SI gResConnect ALORS\n"
        "    MQTTDeconnecte(gSess)\n"
        "FIN\n",
        port, CLIENT_ID);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "harnais_compile_execute");

    /* Le client a couru pendant vm_interpret ; on attend la fin du thread
     * broker avant de lire ce qu'il a accumule. */
    owl_mock_peer_joint(broker);

    /* Coeur du contrat : la connexion a reussi. ROUGE au Lot A (stub). */
    CHECK(lit_globale_bool("gResConnect"), "mqtt_connecte_reussit");

    size_t rlen = 0;
    const char* recu = owl_mock_peer_recu(broker, &rlen);

    /* CONNECT bien forme : type 0x1x, nom de protocole "MQTT", niveau 4,
     * client id present. ROUGE au Lot A (rien n'est emis). */
    CHECK(rlen >= 12 && ((unsigned char)recu[0] & 0xF0) == 0x10, "connect_type_paquet");
    CHECK(contient(recu, rlen, "MQTT", 4), "connect_nom_protocole");
    CHECK(rlen >= 9 && (unsigned char)recu[8] == 0x04, "connect_niveau_protocole_4");
    CHECK(contient(recu, rlen, CLIENT_ID, strlen(CLIENT_ID)), "connect_client_id_present");

    /* DISCONNECT en fin de flux : 0xE0 0x00. ROUGE au Lot A. */
    CHECK(rlen >= 2 &&
          (unsigned char)recu[rlen - 2] == 0xE0 &&
          (unsigned char)recu[rlen - 1] == 0x00,
          "disconnect_emis");

    owl_mock_peer_libere(broker);
    vm_free();
}

/* ================================================================
 * Publication PUBLISH (Lot B) contre un broker mock.
 *
 * Wire = spec OASIS MQTT 3.1.1 :
 *   PUBLISH : byte0 = 0x30 | (retain?0x01) | (QoS<<1) ; remLen ;
 *             topic (len(2)+UTF-8) ; packet-id(2) SI QoS>0 ; payload
 *   PUBACK  : 0x40 0x02 <pid_hi> <pid_lo>  (accuse QoS 1)
 *
 * On reutilise le CONNACK du Lot A pour etablir la session avant de publier.
 * ETAT ATTENDU AU LOT B RED : MQTTPublie est un stub (aucune trame PUBLISH,
 * renvoie -1) -> les assertions type/sujet/payload/packet-id/retour sont
 * rouges tant que l'impl reelle (Lot B green) n'est pas ecrite.
 *
 * Le byte0 de la trame PUBLISH est localise par rapport au sujet : la trame
 * courte a un remLen sur 1 octet, donc byte0 = recu[idx_sujet - 4]
 * (byte0, remLen, topicLen_hi, topicLen_lo, puis le sujet).
 * ================================================================ */

/* QoS 0 : fire-and-forget. Le broker n'accuse pas ; retour attendu = 0. */
static void cas_publie_qos0(void) {
    static const char CONNACK[] = { 0x20, 0x02, 0x00, 0x00 };
    static const char* CLIENT_ID = "owl-pub-q0";
    static const char* SUJET     = "capteurs/temperature";
    static const char* PAYLOAD   = "bonjour-mqtt";

    vm_init();

    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = CONNACK;
    mc.octets_len            = sizeof(CONNACK);
    mc.decoupe               = OWL_MOCK_DECOUPE_BLOC;
    mc.octets_min_lecture    = 12;
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 2000;
    mc.fermer_apres_ecriture = 1;

    OwlMockPeer* broker = owl_mock_peer_demarre(&mc);
    CHECK(broker != NULL, "q0_broker_demarre");
    if (broker == NULL) { vm_free(); return; }
    int port = owl_mock_peer_port(broker);

    char src[700];
    snprintf(src, sizeof(src),
        "gSess est un mqttSession\n"
        "gSess..Adresse = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gSess..IDClient = \"%s\"\n"
        "gRes est un booleen = MQTTConnecte(gSess)\n"
        "gPub est un entier = -9\n"
        "SI gRes ALORS\n"
        "    gPub = MQTTPublie(gSess, \"%s\", \"%s\")\n"
        "    MQTTDeconnecte(gSess)\n"
        "FIN\n",
        port, CLIENT_ID, SUJET, PAYLOAD);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "q0_harnais_execute");
    owl_mock_peer_joint(broker);

    CHECK(lit_globale_bool("gRes"), "q0_connecte");

    int64_t ret = -99;
    CHECK(lit_globale_entier("gPub", &ret) && ret == 0, "q0_retour_zero");

    size_t rlen = 0;
    const char* recu = owl_mock_peer_recu(broker, &rlen);
    long ti = trouve(recu, rlen, SUJET, strlen(SUJET));
    CHECK(ti >= 4, "q0_sujet_present");
    if (ti >= 4) {
        unsigned char b0 = (unsigned char)recu[ti - 4];
        CHECK((b0 & 0xF0) == 0x30, "q0_type_publish");
        CHECK(((b0 >> 1) & 0x03) == 0, "q0_qos_zero");
        CHECK((b0 & 0x01) == 0, "q0_retain_absent");
        /* QoS 0 : payload immediatement apres le sujet, aucun packet-id. */
        long pi = trouve(recu, rlen, PAYLOAD, strlen(PAYLOAD));
        CHECK(pi == ti + (long)strlen(SUJET), "q0_payload_sans_packet_id");
    }
    CHECK(trouve(recu, rlen, PAYLOAD, strlen(PAYLOAD)) >= 0, "q0_payload_present");

    owl_mock_peer_libere(broker);
    vm_free();
}

/* retain = Vrai : bit0 du byte0 positionne (QoS 0 par ailleurs). */
static void cas_publie_retain(void) {
    static const char CONNACK[] = { 0x20, 0x02, 0x00, 0x00 };
    static const char* CLIENT_ID = "owl-pub-ret";
    static const char* SUJET     = "etat/porte";
    static const char* PAYLOAD   = "verrouillee";

    vm_init();

    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = CONNACK;
    mc.octets_len            = sizeof(CONNACK);
    mc.decoupe               = OWL_MOCK_DECOUPE_BLOC;
    mc.octets_min_lecture    = 12;
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 2000;
    mc.fermer_apres_ecriture = 1;

    OwlMockPeer* broker = owl_mock_peer_demarre(&mc);
    CHECK(broker != NULL, "ret_broker_demarre");
    if (broker == NULL) { vm_free(); return; }
    int port = owl_mock_peer_port(broker);

    char src[700];
    snprintf(src, sizeof(src),
        "gSess est un mqttSession\n"
        "gSess..Adresse = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gSess..IDClient = \"%s\"\n"
        "gRes est un booleen = MQTTConnecte(gSess)\n"
        "gPub est un entier = -9\n"
        "SI gRes ALORS\n"
        "    gPub = MQTTPublie(gSess, \"%s\", \"%s\", Vrai)\n"
        "    MQTTDeconnecte(gSess)\n"
        "FIN\n",
        port, CLIENT_ID, SUJET, PAYLOAD);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "ret_harnais_execute");
    owl_mock_peer_joint(broker);

    CHECK(lit_globale_bool("gRes"), "ret_connecte");

    size_t rlen = 0;
    const char* recu = owl_mock_peer_recu(broker, &rlen);
    long ti = trouve(recu, rlen, SUJET, strlen(SUJET));
    CHECK(ti >= 4, "ret_sujet_present");
    if (ti >= 4) {
        unsigned char b0 = (unsigned char)recu[ti - 4];
        CHECK((b0 & 0xF0) == 0x30, "ret_type_publish");
        CHECK((b0 & 0x01) == 0x01, "ret_retain_positionne");
    }

    owl_mock_peer_libere(broker);
    vm_free();
}

/* QoS 1 : packet-id dans le PUBLISH, PUBACK lu de maniere synchrone ; le
 * retour est le numero du message (packet-id du premier publish = 1). */
static void cas_publie_qos1(void) {
    /* CONNACK (accepte) puis PUBACK (pid 1) emis en un seul bloc : le client
     * lit le CONNACK a la connexion, le PUBACK reste tamponne pour le publish. */
    static const char CONNACK_PUBACK[] = {
        0x20, 0x02, 0x00, 0x00,   /* CONNACK accepte */
        0x40, 0x02, 0x00, 0x01    /* PUBACK packet-id 1 */
    };
    static const char* CLIENT_ID = "owl-pub-q1";
    static const char* SUJET     = "commandes/relais";
    static const char* PAYLOAD   = "avec-accuse";

    vm_init();

    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = CONNACK_PUBACK;
    mc.octets_len            = sizeof(CONNACK_PUBACK);
    mc.decoupe               = OWL_MOCK_DECOUPE_BLOC;
    mc.octets_min_lecture    = 12;
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 2000;
    mc.fermer_apres_ecriture = 1;

    OwlMockPeer* broker = owl_mock_peer_demarre(&mc);
    CHECK(broker != NULL, "q1_broker_demarre");
    if (broker == NULL) { vm_free(); return; }
    int port = owl_mock_peer_port(broker);

    char src[700];
    snprintf(src, sizeof(src),
        "gSess est un mqttSession\n"
        "gSess..Adresse = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gSess..IDClient = \"%s\"\n"
        "gRes est un booleen = MQTTConnecte(gSess)\n"
        "gPub est un entier = -9\n"
        "SI gRes ALORS\n"
        "    gPub = MQTTPublie(gSess, \"%s\", \"%s\", Faux, mqttQualiteAuMoinsUneFois)\n"
        "    MQTTDeconnecte(gSess)\n"
        "FIN\n",
        port, CLIENT_ID, SUJET, PAYLOAD);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "q1_harnais_execute");
    owl_mock_peer_joint(broker);

    CHECK(lit_globale_bool("gRes"), "q1_connecte");

    int64_t ret = -99;
    CHECK(lit_globale_entier("gPub", &ret) && ret == 1, "q1_retour_numero_message");

    size_t rlen = 0;
    const char* recu = owl_mock_peer_recu(broker, &rlen);
    long ti = trouve(recu, rlen, SUJET, strlen(SUJET));
    CHECK(ti >= 4, "q1_sujet_present");
    if (ti >= 4) {
        unsigned char b0 = (unsigned char)recu[ti - 4];
        CHECK((b0 & 0xF0) == 0x30, "q1_type_publish");
        CHECK(((b0 >> 1) & 0x03) == 1, "q1_qos_un");
        /* packet-id (2 octets, big-endian) juste apres le sujet, avant payload. */
        long pid_off = ti + (long)strlen(SUJET);
        CHECK((size_t)(pid_off + 2) <= rlen &&
              (unsigned char)recu[pid_off]     == 0x00 &&
              (unsigned char)recu[pid_off + 1] == 0x01,
              "q1_packet_id_present");
        long pi = trouve(recu, rlen, PAYLOAD, strlen(PAYLOAD));
        CHECK(pi == pid_off + 2, "q1_payload_apres_packet_id");
    }

    owl_mock_peer_libere(broker);
    vm_free();
}

static void famille_publication(void) {
    cas_publie_qos0();
    cas_publie_retain();
    cas_publie_qos1();
}

/* ================================================================
 * Abonnement SUBSCRIBE/SUBACK + livraison PUBLISH entrant (Lot C).
 *
 * Wire = spec OASIS MQTT 3.1.1 :
 *   SUBSCRIBE   : 0x82 <remLen> <pid(2)> [ <filtreLen(2)> <filtre...> <QoS> ]+
 *   SUBACK      : 0x90 <remLen> <pid(2)> <codeRetour>+   (accorde = QoS 0..2)
 *   UNSUBSCRIBE : 0xA2 <remLen> <pid(2)> [ <filtreLen(2)> <filtre...> ]+
 *   PUBLISH(in) : 0x30 <remLen> <sujetLen(2)> <sujet...> <payload...>  (QoS 0)
 *
 * Le broker mock ne fait qu'un aller-retour (lit le CONNECT, ecrit un bloc,
 * accumule la suite). On empile donc CONNACK + SUBACK + PUBLISH en un seul
 * bloc (meme ruse que le PUBACK groupe du Lot B QoS1) : MQTTConnecte lit le
 * CONNACK, MQTTAbonne lit le SUBACK, le PUBLISH reste tamponne pour la pompe.
 *
 * Le reacteur est POSSEDE par la session (branche au 1er abonnement,
 * ) ; ici on le recupere via owl_mqtt_reacteur_session pour un tick
 * manuel a bas niveau (comme mq_livraison_test.c). La surface utilisateur de
 * pompe (MQTTAttend) est couverte par famille_attend ci-dessous.
 * ================================================================ */

/* Filtre + charge du PUBLISH injecte. */
#define SUB_SUJET  "sujet/test"    /* 10 octets */
#define SUB_CHARGE "capteur-42"    /* 10 octets */

/* CONNACK accepte + SUBACK (pid 1, QoS accorde 1) + PUBLISH QoS0 sur le sujet.
 * PUBLISH remLen = 2 (prefixe sujet) + 10 (sujet) + 10 (charge) = 22 = 0x16. */
static const char SUB_BUNDLE[] = {
    0x20, 0x02, 0x00, 0x00,                         /* CONNACK accepte */
    (char)0x90, 0x03, 0x00, 0x01, 0x01,             /* SUBACK pid=1 accorde=1 */
    0x30, 0x16, 0x00, 0x0A,                          /* PUBLISH byte0/remLen/sujetLen */
    's','u','j','e','t','/','t','e','s','t',         /* sujet */
    'c','a','p','t','e','u','r','-','4','2'          /* charge */
};

/* Broker mock commun aux deux cas : ECOUTE, lit le CONNECT (>=12), ecrit le
 * bundle, accumule ce que le client envoie ensuite, referme sur timeout. */
static OwlMockPeer* demarre_broker_abonnement(void) {
    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = SUB_BUNDLE;
    mc.octets_len            = sizeof(SUB_BUNDLE);
    mc.decoupe               = OWL_MOCK_DECOUPE_BLOC;
    mc.octets_min_lecture    = 12;
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 2000;
    mc.fermer_apres_ecriture = 1;
    return owl_mock_peer_demarre(&mc);
}

/* Cas 1 — livraison : abonnement puis PUBLISH entrant livre au handler OWL
 * pendant un tick de pompe. Le handler survit a des cycles GC forces entre
 * l'abonnement et la pompe (racine tenue par le socle E1). */
static void cas_abonne_livraison(void) {
    static const char* CLIENT_ID = "owl-sub-01";

    vm_init();

    OwlMockPeer* broker = demarre_broker_abonnement();
    CHECK(broker != NULL, "sub_broker_demarre");
    if (broker == NULL) { vm_free(); return; }
    int port = owl_mock_peer_port(broker);

    /* Le handler enregistre le sujet et la charge (Buffer -> chaine par
     * coercion a l'affectation) dans des globales observables. */
    char src[900];
    snprintf(src, sizeof(src),
        "gAbAppels est un entier = 0\n"
        "gAbSujet est une chaine = \"\"\n"
        "gAbCharge est une chaine = \"\"\n"
        "PROCEDURE gAbRecoit(sess est un mqttSession, sujet est une chaine, msg est un Buffer)\n"
        "    gAbAppels = gAbAppels + 1\n"
        "    gAbSujet = sujet\n"
        "    gAbCharge = msg\n"
        "FIN\n"
        "gSess est un mqttSession\n"
        "gSess..Adresse = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gSess..IDClient = \"%s\"\n"
        "gConn est un booleen = MQTTConnecte(gSess)\n"
        "gAb est un booleen = Faux\n"
        "SI gConn ALORS\n"
        "    gAb = MQTTAbonne(gSess, \"%s\", mqttQualiteAuMoinsUneFois, gAbRecoit)\n"
        "FIN\n",
        port, CLIENT_ID, SUB_SUJET);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "sub_harnais_execute");
    CHECK(lit_globale_bool("gConn"), "sub_connecte");

    /* Coeur du contrat : MQTTAbonne a reussi. ROUGE au Lot C (stub -> Faux). */
    CHECK(lit_globale_bool("gAb"), "sub_abonne_reussit");

    /* Cycles GC forces : le handler abonne ne doit pas etre collecte. */
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 32; j++) (void)obj_copy_string("ballast", 7);
        gc_collect();
    }

    /* Pompe C-level : lit le PUBLISH tamponne, frame, livre au handler. Le
     * reacteur est possede par la session (branche au 1er abonnement) ; on le
     * recupere pour un tick manuel a bas niveau. */
    Value session;
    CHECK(lit_globale("gSess", &session) && IS_INSTANCE(session), "sub_session_lue");

    OwlReacteur* r = owl_mqtt_reacteur_session(session);
    CHECK(r != NULL, "sub_reacteur_session");

    int n = r ? owl_reacteur_tick(r, 2000) : 0;
    (void)n;

    /* Le handler a recu le message : appele une fois, sujet + charge exacts.
     * ROUGE au Lot C (aucune livraison). Vaut aussi assertion GC : la
     * livraison apres cycles GC prouve que le handler est reste racine. */
    int64_t appels = -1;
    CHECK(lit_globale_entier("gAbAppels", &appels) && appels == 1,
          "sub_handler_appele_une_fois");
    {
        const char* sujet  = lit_globale_chaine("gAbSujet");
        const char* charge = lit_globale_chaine("gAbCharge");
        CHECK(sujet != NULL && strcmp(sujet, SUB_SUJET) == 0,
              "sub_handler_recoit_le_sujet");
        CHECK(charge != NULL && strcmp(charge, SUB_CHARGE) == 0,
              "sub_handler_recoit_la_charge");
    }

    owl_mqtt_ferme(session);       /* referme la socket + detruit le reacteur possede */
    owl_mock_peer_joint(broker);

    /* Sur le fil : un SUBSCRIBE bien forme est parvenu au broker.
     * ROUGE au Lot C (stub -> rien emis). */
    size_t rlen = 0;
    const char* recu = owl_mock_peer_recu(broker, &rlen);
    long ti = trouve(recu, rlen, SUB_SUJET, strlen(SUB_SUJET));
    CHECK(ti >= 6, "sub_subscribe_sujet_present");
    if (ti >= 6) {
        /* byte0, remLen(1), pid(2), filtreLen(2) precedent le sujet. */
        unsigned char b0 = (unsigned char)recu[ti - 6];
        CHECK((b0 & 0xF0) == 0x80, "sub_subscribe_type_paquet");
        CHECK((b0 & 0x0F) == 0x02, "sub_subscribe_flags_reserves");
    }

    owl_mock_peer_libere(broker);
    vm_free();
}

/* Cas 2 — desabonnement : MQTTDésabonne emet un UNSUBSCRIBE bien forme. */
static void cas_desabonne_wire(void) {
    static const char* CLIENT_ID = "owl-unsub-1";

    vm_init();

    OwlMockPeer* broker = demarre_broker_abonnement();
    CHECK(broker != NULL, "unsub_broker_demarre");
    if (broker == NULL) { vm_free(); return; }
    int port = owl_mock_peer_port(broker);

    char src[900];
    snprintf(src, sizeof(src),
        "PROCEDURE gUnsubRecoit(sess est un mqttSession, sujet est une chaine, msg est un Buffer)\n"
        "FIN\n"
        "gSess est un mqttSession\n"
        "gSess..Adresse = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gSess..IDClient = \"%s\"\n"
        "gConn est un booleen = MQTTConnecte(gSess)\n"
        "gDes est un booleen = Faux\n"
        "SI gConn ALORS\n"
        "    MQTTAbonne(gSess, \"%s\", mqttQualiteAuMoinsUneFois, gUnsubRecoit)\n"
        "    gDes = MQTTDesabonne(gSess, \"%s\")\n"
        "    MQTTDeconnecte(gSess)\n"
        "FIN\n",
        port, CLIENT_ID, SUB_SUJET, SUB_SUJET);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "unsub_harnais_execute");
    CHECK(lit_globale_bool("gConn"), "unsub_connecte");

    /* MQTTDésabonne a rendu Vrai. ROUGE au Lot C (stub -> Faux). */
    CHECK(lit_globale_bool("gDes"), "unsub_desabonne_reussit");

    owl_mock_peer_joint(broker);

    size_t rlen = 0;
    const char* recu = owl_mock_peer_recu(broker, &rlen);
    /* SUBSCRIBE (0x82) puis UNSUBSCRIBE (0xA2) parvenus au broker.
     * ROUGE au Lot C (stubs -> aucune des deux trames). */
    CHECK(contient_octet(recu, rlen, 0x82), "unsub_subscribe_emis");
    CHECK(contient_octet(recu, rlen, 0xA2), "unsub_unsubscribe_emis");

    owl_mock_peer_libere(broker);
    vm_free();
}

static void famille_abonnement(void) {
    cas_abonne_livraison();
    cas_desabonne_wire();
}

/* ================================================================
 * QoS 1 sur un sujet ABONNÉ — accusé PUBACK entrelacé avec l'écho
 * PUBLISH entrant.
 *
 * Reproduit AU NIVEAU UNITAIRE le trou que seul un vrai broker
 * exhibait : sur une connexion abonnée, publier en QoS 1 sur le sujet
 * abonné fait revenir un PUBLISH (écho du message) qui S'ENTRELACE avec
 * le PUBACK attendu. La lecture SYNCHRONE du PUBACK (recv_exact) tombe
 * alors sur l'octet 0x30 du PUBLISH au lieu de 0x40 -> échec (-1) et
 * flux désynchronisé.
 *
 * Le broker mock empile en un seul bloc, DANS L'ORDRE DU FIL :
 *   CONNACK + SUBACK(pid1) + ECHO PUBLISH(QoS0, sujet abonné) + PUBACK(pid2)
 * Le PUBACK arrive donc APRÈS l'écho : impl synchrone -> lit l'écho à la
 * place du PUBACK.
 *
 * ETAT ATTENDU AU RED (impl synchrone) :
 *   - MQTTPublie QoS 1 renvoie -1 (lit l'écho, pas le PUBACK)  -> ROUGE ;
 *   - l'écho n'est jamais livré au handler (MQTTPublie ne pompe pas)
 *     -> gAppels == 0                                          -> ROUGE.
 * ETAT ATTENDU AU GREEN (accusés routés par la pompe / corrélation) :
 *   - MQTTPublie renvoie le n° de message (2) ;
 *   - l'écho PUBLISH est framé et livré au handler (une fois, sujet +
 *     charge intègres).
 * ================================================================ */

/* Écho publié en retour sur le sujet abonné (charge distincte pour
 * lever toute ambiguïté sur l'origine de la livraison). */
#define ECHO_CHARGE "temp-22"      /* 7 octets */

/* CONNACK + SUBACK(pid1,accordé1) + ECHO PUBLISH QoS0 (sujet abonné) +
 * PUBACK(pid2). ECHO remLen = 2 (préfixe sujet) + 10 (sujet) + 7 (charge)
 * = 19 = 0x13. Le PUBACK (pid 2 = 1er publish après l'abonnement pid 1)
 * est placé APRÈS l'écho : c'est l'entrelacement qui casse la lecture
 * synchrone. */
static const char PUB_ABONNE_BUNDLE[] = {
    0x20, 0x02, 0x00, 0x00,                         /* CONNACK accepte */
    (char)0x90, 0x03, 0x00, 0x01, 0x01,             /* SUBACK pid=1 accorde=1 */
    0x30, 0x13, 0x00, 0x0A,                          /* ECHO PUBLISH byte0/remLen/sujetLen=10 */
    's','u','j','e','t','/','t','e','s','t',         /* sujet (SUB_SUJET) */
    't','e','m','p','-','2','2',                     /* charge écho (ECHO_CHARGE) */
    0x40, 0x02, 0x00, 0x02                          /* PUBACK pid=2 (le publish QoS 1) */
};

static void cas_publie_qos1_sujet_abonne(void) {
    static const char* CLIENT_ID = "owl-pub-echo";
    static const char* PAYLOAD   = "temp=22.7";

    vm_init();

    /* Connexion gardée vivante après l'écriture du bloc : la pompe (green)
     * a besoin que la socket reste ouverte le temps de framer l'écho + le
     * PUBACK. Le mock accumule ensuite les envois du client puis referme
     * sur timeout. */
    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = PUB_ABONNE_BUNDLE;
    mc.octets_len            = sizeof(PUB_ABONNE_BUNDLE);
    mc.decoupe               = OWL_MOCK_DECOUPE_BLOC;
    mc.octets_min_lecture    = 12;
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 1500;
    mc.fermer_apres_ecriture = 0;

    OwlMockPeer* broker = owl_mock_peer_demarre(&mc);
    CHECK(broker != NULL, "pubab_broker_demarre");
    if (broker == NULL) { vm_free(); return; }
    int port = owl_mock_peer_port(broker);

    char src[1000];
    snprintf(src, sizeof(src),
        "gAppels est un entier = 0\n"
        "gSujet est une chaine = \"\"\n"
        "gCharge est une chaine = \"\"\n"
        "PROCEDURE gRecoit(sess est un mqttSession, sujet est une chaine, msg est un Buffer)\n"
        "    gAppels = gAppels + 1\n"
        "    gSujet = sujet\n"
        "    gCharge = msg\n"
        "FIN\n"
        "gSess est un mqttSession\n"
        "gSess..Adresse = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gSess..IDClient = \"%s\"\n"
        "gConn est un booleen = MQTTConnecte(gSess)\n"
        "gAb est un booleen = Faux\n"
        "gPub est un entier = -9\n"
        "SI gConn ALORS\n"
        "    gAb = MQTTAbonne(gSess, \"%s\", mqttQualiteAuMoinsUneFois, gRecoit)\n"
        "    gPub = MQTTPublie(gSess, \"%s\", \"%s\", Faux, mqttQualiteAuMoinsUneFois)\n"
        "FIN\n",
        port, CLIENT_ID, SUB_SUJET, SUB_SUJET, PAYLOAD);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "pubab_harnais_execute");
    CHECK(lit_globale_bool("gConn"), "pubab_connecte");
    CHECK(lit_globale_bool("gAb"), "pubab_abonne");

    /* Coeur du contrat  : le PUBACK est retrouvé malgré l'écho
     * entrelacé -> numéro de message positif. ROUGE contre l'impl
     * synchrone (lit l'écho au lieu du PUBACK -> -1). */
    int64_t ret = -99;
    CHECK(lit_globale_entier("gPub", &ret) && ret > 0,
          "pubab_qos1_numero_message_positif");

    /* L'écho PUBLISH entrant est livré au handler (une seule fois), sujet
     * et charge intègres. ROUGE contre l'impl synchrone (l'écho est
     * consommé par la lecture du PUBACK, jamais livré). */
    int64_t appels = -1;
    CHECK(lit_globale_entier("gAppels", &appels) && appels == 1,
          "pubab_echo_livre_une_fois");
    {
        const char* sujet  = lit_globale_chaine("gSujet");
        const char* charge = lit_globale_chaine("gCharge");
        CHECK(sujet != NULL && strcmp(sujet, SUB_SUJET) == 0,
              "pubab_echo_sujet_integre");
        CHECK(charge != NULL && strcmp(charge, ECHO_CHARGE) == 0,
              "pubab_echo_charge_integre");
    }

    Value session;
    if (lit_globale("gSess", &session) && IS_INSTANCE(session))
        owl_mqtt_ferme(session);
    owl_mock_peer_joint(broker);
    owl_mock_peer_libere(broker);
    vm_free();
}

static void famille_publie_abonne(void) {
    cas_publie_qos1_sujet_abonne();
}

/* ================================================================
 * Pompe de reception pilotee depuis OWL — MQTTAttend.
 *
 * MQTTAttend(session, délai) EST la pompe cote utilisateur : bloquant jusqu'a
 * `délai` ms, elle ticke le reacteur POSSEDE par la session, dispatche les
 * PUBLISH entrants aux procedures abonnees, et renvoie un booleen — Vrai tant
 * que la session reste connectee, Faux si le broker a raccroche pendant
 * l'attente. Aucun tick C manuel ici : MQTTAttend est la pompe.
 *
 * Le broker mock emet CONNACK + SUBACK + PUBLISH en un bloc puis garde la
 * connexion ouverte le temps d'une fenetre de lecture avant de raccrocher :
 *   - la 1re attente livre le PUBLISH tamponne au handler, connexion vivante
 *     -> Vrai ;
 *   - la 2e attente rencontre le raccrochage -> Faux.
 *
 * ETAT ATTENDU AU RED : MQTTAttend est un STUB (ne pompe pas,
 * renvoie Faux). La 1re attente ne livre donc rien (handler jamais appele) et
 * renvoie Faux au lieu de Vrai. La 2e attente renvoie Faux (valeur attendue au
 * green : le stub la satisfait par coincidence).
 * ================================================================ */

static void cas_attend_pompe(void) {
    static const char* CLIENT_ID = "owl-attend";

    vm_init();

    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = SUB_BUNDLE;
    mc.octets_len            = sizeof(SUB_BUNDLE);
    mc.decoupe               = OWL_MOCK_DECOUPE_BLOC;
    mc.octets_min_lecture    = 12;
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 800;   /* fenetre ouverte avant raccrochage */
    mc.fermer_apres_ecriture = 0;     /* garde la connexion vivante d'abord */

    OwlMockPeer* broker = owl_mock_peer_demarre(&mc);
    CHECK(broker != NULL, "attend_broker_demarre");
    if (broker == NULL) { vm_free(); return; }
    int port = owl_mock_peer_port(broker);

    /* Handler observable : compte les appels, memorise sujet + charge. Les
     * deux attentes sont pilotees depuis OWL (MQTTAttend), pas de tick C. */
    char src[1000];
    snprintf(src, sizeof(src),
        "gWSujet est une chaine = \"\"\n"
        "gWCharge est une chaine = \"\"\n"
        "gWAppels est un entier = 0\n"
        "PROCEDURE gWRecoit(sess est un mqttSession, sujet est une chaine, msg est un Buffer)\n"
        "    gWAppels = gWAppels + 1\n"
        "    gWSujet = sujet\n"
        "    gWCharge = msg\n"
        "FIN\n"
        "gSess est un mqttSession\n"
        "gSess..Adresse = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gSess..IDClient = \"%s\"\n"
        "gWait1 est un booleen = Faux\n"
        "gWait2 est un booleen = Faux\n"
        "gConn est un booleen = MQTTConnecte(gSess)\n"
        "gAb est un booleen = Faux\n"
        "SI gConn ALORS\n"
        "    gAb = MQTTAbonne(gSess, \"%s\", mqttQualiteAuMoinsUneFois, gWRecoit)\n"
        "    gWait1 = MQTTAttend(gSess, 100)\n"
        "    gWait2 = MQTTAttend(gSess, 3000)\n"
        "FIN\n",
        port, CLIENT_ID, SUB_SUJET);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "attend_harnais_execute");
    CHECK(lit_globale_bool("gConn"), "attend_connecte");
    CHECK(lit_globale_bool("gAb"), "attend_abonne");

    /* Coeur du contrat . ROUGE au RED (stub ne pompe pas). */
    CHECK(lit_globale_bool("gWait1"), "attend_retour_vrai_connecte");

    int64_t appels = -1;
    CHECK(lit_globale_entier("gWAppels", &appels) && appels == 1,
          "attend_handler_appele_une_fois_pendant_attente");
    {
        const char* sujet  = lit_globale_chaine("gWSujet");
        const char* charge = lit_globale_chaine("gWCharge");
        CHECK(sujet != NULL && strcmp(sujet, SUB_SUJET) == 0,
              "attend_handler_recoit_le_sujet");
        CHECK(charge != NULL && strcmp(charge, SUB_CHARGE) == 0,
              "attend_handler_recoit_la_charge");
    }

    /* Raccrochage du broker pendant la 2e attente -> Faux. */
    CHECK(!lit_globale_bool("gWait2"), "attend_retour_faux_apres_raccrochage");

    Value session;
    if (lit_globale("gSess", &session) && IS_INSTANCE(session))
        owl_mqtt_ferme(session);
    owl_mock_peer_joint(broker);
    owl_mock_peer_libere(broker);
    vm_free();
}

static void famille_attend(void) {
    cas_attend_pompe();
}

/* ================================================================
 * Réception QoS 2 exactly-once — dédup d'un PUBLISH DUP.
 *
 * Verrouille en test permanent déterministe la dédup côté réception :
 * sur une connexion abonnée, le broker livre un PUBLISH QoS 2 (pid 5)
 * PUIS le retransmet avec DUP=1 (notre PUBREC supposé perdu — cas réseau
 * MQTT standard), PUIS relance par un PUBREL. Le contrat  :
 *   - le handler abonné est appelé EXACTEMENT 1 fois (le DUP ne re-livre
 *     pas : exactly-once applicatif) ;
 *   - côté fil, le client émet 2× PUBREC (un par PUBLISH reçu, DUP compris)
 *     puis 1× PUBCOMP (clôture du handshake sur réception du PUBREL).
 *
 * Tout est piloté par des trames broker pré-empilées (modèle bundle
 * one-shot) : un seul tick du réacteur frame les 2 PUBLISH + le PUBREL et
 * déclenche les réponses du client -> parfaitement déterministe.
 *
 * Le comportement EXISTE DÉJÀ (mqtt_traite_publish + fenêtre qos2_rx_pids) :
 * cette famille passe VERT immédiatement. Un rouge = dédup cassée.
 *
 * PUBLISH QoS 2 : byte0 = 0x30 | (2<<1) = 0x34 ; +DUP(0x08) = 0x3C.
 * remLen = 2 (préfixe sujet) + 10 (sujet) + 2 (packet-id) + 5 (charge) = 19 = 0x13.
 * ================================================================ */

#define QOS2_SUJET  "sujet/test"    /* 10 octets (= SUB_SUJET) */
#define QOS2_CHARGE "hello"         /* 5 octets */

/* CONNACK + SUBACK(pid1, accordé QoS2) + PUBLISH QoS2(pid5) +
 * PUBLISH QoS2 DUP(pid5) + PUBREL(pid5). */
static const char QOS2_BUNDLE[] = {
    0x20, 0x02, 0x00, 0x00,                          /* CONNACK accepte */
    (char)0x90, 0x03, 0x00, 0x01, 0x02,              /* SUBACK pid=1 accorde=QoS2 */
    0x34, 0x13, 0x00, 0x0A,                           /* PUBLISH QoS2 pid=5 */
    's','u','j','e','t','/','t','e','s','t',          /* sujet */
    0x00, 0x05,                                       /* packet-id = 5 */
    'h','e','l','l','o',                              /* charge */
    0x3C, 0x13, 0x00, 0x0A,                           /* PUBLISH QoS2 DUP=1 pid=5 */
    's','u','j','e','t','/','t','e','s','t',          /* sujet (identique) */
    0x00, 0x05,                                       /* packet-id = 5 (même) */
    'h','e','l','l','o',                              /* charge (identique) */
    0x62, 0x02, 0x00, 0x05                            /* PUBREL pid=5 */
};

static void cas_qos2_reception_dedup(void) {
    static const char* CLIENT_ID = "owl-qos2-rx";

    vm_init();

    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = QOS2_BUNDLE;
    mc.octets_len            = sizeof(QOS2_BUNDLE);
    mc.decoupe               = OWL_MOCK_DECOUPE_BLOC;
    mc.octets_min_lecture    = 12;
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 2000;
    mc.fermer_apres_ecriture = 1;

    OwlMockPeer* broker = owl_mock_peer_demarre(&mc);
    CHECK(broker != NULL, "qos2_broker_demarre");
    if (broker == NULL) { vm_free(); return; }
    int port = owl_mock_peer_port(broker);

    char src[1000];
    snprintf(src, sizeof(src),
        "gQAppels est un entier = 0\n"
        "gQSujet est une chaine = \"\"\n"
        "gQCharge est une chaine = \"\"\n"
        "PROCEDURE gQRecoit(sess est un mqttSession, sujet est une chaine, msg est un Buffer)\n"
        "    gQAppels = gQAppels + 1\n"
        "    gQSujet = sujet\n"
        "    gQCharge = msg\n"
        "FIN\n"
        "gSess est un mqttSession\n"
        "gSess..Adresse = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gSess..IDClient = \"%s\"\n"
        "gConn est un booleen = MQTTConnecte(gSess)\n"
        "gAb est un booleen = Faux\n"
        "SI gConn ALORS\n"
        "    gAb = MQTTAbonne(gSess, \"%s\", mqttQualiteExactementUneFois, gQRecoit)\n"
        "FIN\n",
        port, CLIENT_ID, QOS2_SUJET);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "qos2_harnais_execute");
    CHECK(lit_globale_bool("gConn"), "qos2_connecte");
    CHECK(lit_globale_bool("gAb"), "qos2_abonne");

    Value session;
    CHECK(lit_globale("gSess", &session) && IS_INSTANCE(session), "qos2_session_lue");

    OwlReacteur* r = owl_mqtt_reacteur_session(session);
    CHECK(r != NULL, "qos2_reacteur_session");

    /* Un tick frame tout le bundle (2 PUBLISH pid 5 + PUBREL) et déclenche les
     * réponses du client. La dédup ne doit livrer qu'au PREMIER PUBLISH. */
    if (r) owl_reacteur_tick(r, 2000);

    /* Coeur  : le PUBLISH DUP ne re-livre pas -> handler appelé 1 fois. */
    int64_t appels = -1;
    CHECK(lit_globale_entier("gQAppels", &appels) && appels == 1,
          "qos2_handler_appele_une_seule_fois");
    {
        const char* sujet  = lit_globale_chaine("gQSujet");
        const char* charge = lit_globale_chaine("gQCharge");
        CHECK(sujet != NULL && strcmp(sujet, QOS2_SUJET) == 0,
              "qos2_handler_recoit_le_sujet");
        CHECK(charge != NULL && strcmp(charge, QOS2_CHARGE) == 0,
              "qos2_handler_recoit_la_charge");
    }

    owl_mqtt_ferme(session);
    owl_mock_peer_joint(broker);

    /* Côté fil : 2× PUBREC (0x50 pid5, un par PUBLISH reçu DUP compris) et
     * 1× PUBCOMP (0x70 pid5, émis sur réception du PUBREL). */
    size_t rlen = 0;
    const char* recu = owl_mock_peer_recu(broker, &rlen);
    static const char PUBREC[]  = { 0x50, 0x02, 0x00, 0x05 };
    static const char PUBCOMP[] = { 0x70, 0x02, 0x00, 0x05 };
    CHECK(compte_motif(recu, rlen, PUBREC, sizeof(PUBREC)) == 2,
          "qos2_deux_pubrec_emis");
    CHECK(compte_motif(recu, rlen, PUBCOMP, sizeof(PUBCOMP)) == 1,
          "qos2_un_pubcomp_emis");

    owl_mock_peer_libere(broker);
    vm_free();
}

/* ================================================================
 * Réception QoS 2 — débordement de fenêtre de dédup.
 *
 * Durcissement : la table de dédup RX doit couvrir TOUT l'espace
 * packet-id, pas une fenêtre bornée. On injecte 17 PUBLISH QoS 2 à
 * pids DISTINCTS (1..17), SANS PUBREL (donc 17 handshakes en vol
 * simultané), puis un PUBLISH DUP du pid 1 (le plus ancien). Aucun
 * PUBREL n'étant émis par le broker, aucun pid n'est libéré : les 17
 * restent « en vol ».
 *
 * Contrat exactly-once : le pid 1 ne doit être livré qu'UNE fois. Le
 * DUP n'ajoute aucune livraison -> handler appelé 17 fois (une par pid
 * distinct), jamais 18.
 *
 * RED attendu sur une fenêtre fixe de 16 : l'ajout du pid 17 évince le
 * pid 1 (FIFO plein) -> le DUP du pid 1 n'est plus « vu » -> re-livré ->
 * 18 appels. VERT après le bitmap plein (zéro éviction).
 * ================================================================ */

/* Empile une trame PUBLISH QoS 2 (sujet "sujet/test", charge "hello")
 * pour `pid`, avec ou sans drapeau DUP. Retourne le nombre d'octets
 * écrits. */
static size_t empile_publish_qos2(uint8_t* dst, uint16_t pid, bool dup) {
    size_t n = 0;
    dst[n++] = dup ? 0x3C : 0x34;          /* PUBLISH QoS2 (+DUP si retransmis) */
    dst[n++] = 0x13;                        /* remLen = 19 */
    dst[n++] = 0x00; dst[n++] = 0x0A;       /* longueur sujet = 10 */
    memcpy(dst + n, "sujet/test", 10); n += 10;
    dst[n++] = (uint8_t)(pid >> 8);
    dst[n++] = (uint8_t)(pid & 0xFF);
    memcpy(dst + n, "hello", 5); n += 5;
    return n;
}

static void cas_qos2_reception_fenetre_debordement(void) {
    static const char* CLIENT_ID = "owl-qos2-win";

    vm_init();

    /* CONNACK + SUBACK(pid1, QoS2) + 17 PUBLISH QoS2 (pids 1..17) +
     * 1 PUBLISH DUP du pid 1. Aucun PUBREL : tous les pids restent en vol. */
    uint8_t bundle[512];
    size_t  b = 0;
    static const uint8_t PREAMBULE[] = {
        0x20, 0x02, 0x00, 0x00,                /* CONNACK accepte */
        0x90, 0x03, 0x00, 0x01, 0x02,          /* SUBACK pid=1 accorde=QoS2 */
    };
    memcpy(bundle + b, PREAMBULE, sizeof(PREAMBULE)); b += sizeof(PREAMBULE);
    for (uint16_t pid = 1; pid <= 17; pid++)
        b += empile_publish_qos2(bundle + b, pid, false);
    b += empile_publish_qos2(bundle + b, 1, true);   /* DUP du plus ancien pid */

    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = (const char*)bundle;
    mc.octets_len            = b;
    mc.decoupe               = OWL_MOCK_DECOUPE_BLOC;
    mc.octets_min_lecture    = 12;
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 2000;
    mc.fermer_apres_ecriture = 1;

    OwlMockPeer* broker = owl_mock_peer_demarre(&mc);
    CHECK(broker != NULL, "qos2win_broker_demarre");
    if (broker == NULL) { vm_free(); return; }
    int port = owl_mock_peer_port(broker);

    char src[1000];
    snprintf(src, sizeof(src),
        "gQAppels est un entier = 0\n"
        "PROCEDURE gQRecoit(sess est un mqttSession, sujet est une chaine, msg est un Buffer)\n"
        "    gQAppels = gQAppels + 1\n"
        "FIN\n"
        "gSess est un mqttSession\n"
        "gSess..Adresse = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gSess..IDClient = \"%s\"\n"
        "gConn est un booleen = MQTTConnecte(gSess)\n"
        "gAb est un booleen = Faux\n"
        "SI gConn ALORS\n"
        "    gAb = MQTTAbonne(gSess, \"%s\", mqttQualiteExactementUneFois, gQRecoit)\n"
        "FIN\n",
        port, CLIENT_ID, QOS2_SUJET);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "qos2win_harnais_execute");
    CHECK(lit_globale_bool("gConn"), "qos2win_connecte");
    CHECK(lit_globale_bool("gAb"), "qos2win_abonne");

    Value session;
    CHECK(lit_globale("gSess", &session) && IS_INSTANCE(session), "qos2win_session_lue");

    OwlReacteur* r = owl_mqtt_reacteur_session(session);
    CHECK(r != NULL, "qos2win_reacteur_session");

    /* Le bundle (~390 octets) peut arriver en plusieurs recv : on ticke
     * tant qu'il progresse, l'accumulateur rx frame paquet par paquet. */
    for (int k = 0; k < 40; k++) {
        if (r) owl_reacteur_tick(r, 100);
    }

    /* Coeur  : le DUP du pid 1 (évincé sur une fenêtre de 16) ne
     * re-livre pas. 17 pids distincts -> 17 livraisons, jamais 18. */
    int64_t appels = -1;
    CHECK(lit_globale_entier("gQAppels", &appels) && appels == 17,
          "qos2win_dup_hors_fenetre_non_relivre");

    owl_mqtt_ferme(session);
    owl_mock_peer_joint(broker);
    owl_mock_peer_libere(broker);
    vm_free();
}

static void famille_qos2_reception(void) {
    cas_qos2_reception_dedup();
    cas_qos2_reception_fenetre_debordement();
}

/* ================================================================
 * Ré-entrance du framing rx pendant la livraison d'un PUBLISH — offset
 * `off` périmé par un tick imbriqué (audit sécurité #4, F1+F8, ).
 *
 * `mqtt_rx_parse` livre les PUBLISH INLINE pendant qu'elle itère `c->rx`
 * avec un offset local `off` (non encore avancé au-delà du PUBLISH en
 * cours de livraison). Le handler OWL abonné peut ré-entrer la pompe
 * (MQTTPublie QoS 1 → mqtt_pump_until_ack → owl_reacteur_tick). Si cette
 * pompe imbriquée lit de nouvelles données sur le même fd, elle déclenche
 * un `mqtt_rx_parse` imbriqué qui RE-PARSE depuis le début du tampon
 * encore non compacté (donc re-livre le PUBLISH en cours — double
 * dispatch applicatif) puis COMPACTE et RÉDUIT `c->rx_len`. Au retour,
 * la boucle externe reprend avec `off` > `c->rx_len` : l'arithmétique
 * `c->rx_len - off` (size_t) sous-déborde vers une valeur énorme, et le
 * `memmove` final de compaction copie cette taille délirante → écriture
 * hors-limites quasi certaine de crasher net (la zone visée dépasse la
 * mémoire mappée du process en quelques instructions).
 *
 * Montage déterministe (pas de course) :
 *   - fragment 1 (lu par le PREMIER recv du client) : CONNACK + SUBACK
 *     (pid=1) + PUBLISH_A (QoS0, sujet abonné). Le CONNACK est consommé
 *     par un recv_exact SYNCHRONE dans MQTTConnecte (hors reacteur) :
 *     SUBACK+PUBLISH_A restent intacts pour le tick déclenché par la
 *     pompe SUBACK de MQTTAbonne (ancre de ré-entrance) ;
 *   - le handler, à la LIVRAISON de PUBLISH_A (inline, pendant que la
 *     boucle externe de mqtt_rx_parse est encore à `off` = début de
 *     PUBLISH_A), publie en retour en QoS 1 (MQTTPublie) → pompe imbriquée
 *     (mqtt_pump_until_ack) → tick imbriqué ;
 *   - fragment 2, écrit par le mock APRÈS un délai (laisse le temps au
 *     client de traiter le fragment 1 et d'entrer dans la pompe
 *     imbriquée) : PUBLISH_B (même sujet) + PUBACK(pid=2) — l'accusé du
 *     PUBLISH ré-entrant émis par le handler (1er publish applicatif
 *     après le SUBSCRIBE pid=1 → pid=2). Le tick imbriqué lit ce
 *     fragment, l'ajoute au tampon encore non compacté par la boucle
 *     externe, et sa propre passe de `mqtt_rx_parse` compacte tout —
 *     déclenchant la corruption au retour dans la boucle externe.
 *
 * Le handler ne republie qu'UNE fois (garde `gDejaPublie`) : la
 * double-livraison de PUBLISH_A par le parse imbriqué (symptôme observable
 * du bug, cf. critère ticket « pas de double-dispatch ») ne doit pas
 * ré-entrer indéfiniment la pompe.
 *
 * ÉTAT ATTENDU AU ROUGE (avant fix) : le process du self-test réseau
 * CRASHE (SIGSEGV) pendant `vm_interpret` — signal fort et net, pas une
 * corruption silencieuse. Les assertions C après `vm_interpret` ne sont
 * donc jamais atteintes tant que le fix n'est pas posé ; c'est le crash
 * lui-même qui constitue la preuve rouge (cf. précédent , UAF
 * LDAP). ÉTAT ATTENDU AU VERT (après fix) : pas de crash, PUBLISH_A ET
 * PUBLISH_B livrés chacun une fois (`gAppels == 2`, jamais 3), le
 * ré-entrant accusé (`gPubRet` = numéro de message positif).
 * ================================================================ */

#define REENT_CHARGE_A "gachetteA"   /* 9 octets */
#define REENT_CHARGE_B "gachetteB"   /* 9 octets */

/* Fragment 1 : CONNACK + SUBACK(pid=1, accordé QoS1) + PUBLISH_A (QoS0,
 * sujet abonné SUB_SUJET, charge A). PUBLISH_A remLen = 2 (préfixe sujet)
 * + 10 (sujet) + 9 (charge) = 21 = 0x15. */
static const char REENT_FRAG1[] = {
    0x20, 0x02, 0x00, 0x00,                          /* CONNACK accepte */
    (char)0x90, 0x03, 0x00, 0x01, 0x01,              /* SUBACK pid=1 accorde=1 */
    0x30, 0x15, 0x00, 0x0A,                           /* PUBLISH_A byte0/remLen/sujetLen */
    's','u','j','e','t','/','t','e','s','t',          /* sujet (SUB_SUJET) */
    'g','a','c','h','e','t','t','e','A'               /* charge A */
};

/* Fragment 2 (écrit par le mock APRÈS un délai) : PUBLISH_B (même forme
 * que A, charge B) + PUBACK(pid=2) — accuse le PUBLISH ré-entrant émis
 * par le handler pendant la livraison de PUBLISH_A. */
static const char REENT_FRAG2[] = {
    0x30, 0x15, 0x00, 0x0A,                           /* PUBLISH_B byte0/remLen/sujetLen */
    's','u','j','e','t','/','t','e','s','t',
    'g','a','c','h','e','t','t','e','B',
    0x40, 0x02, 0x00, 0x02                            /* PUBACK pid=2 */
};

static void cas_reentrance_pompe_corrompt_offset(void) {
    static const char* CLIENT_ID = "owl-reentr-01";

    vm_init();

    uint8_t bundle[sizeof(REENT_FRAG1) + sizeof(REENT_FRAG2)];
    memcpy(bundle, REENT_FRAG1, sizeof(REENT_FRAG1));
    memcpy(bundle + sizeof(REENT_FRAG1), REENT_FRAG2, sizeof(REENT_FRAG2));
    size_t frontiere = sizeof(REENT_FRAG1);

    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = (const char*)bundle;
    mc.octets_len            = sizeof(bundle);
    mc.decoupe               = OWL_MOCK_DECOUPE_OFFSETS;
    mc.offsets               = &frontiere;
    mc.offsets_len           = 1;
    /* Laisse le temps au client de lire le fragment 1 (SUBACK + PUBLISH_A),
     * livrer au handler et entrer dans la pompe imbriquée AVANT que le
     * fragment 2 n'arrive sur le fil — montage déterministe, pas une
     * course (cf. commentaire de tête). */
    mc.delai_ms              = 250;
    mc.octets_min_lecture    = 12;
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 3000;
    mc.fermer_apres_ecriture = 1;

    OwlMockPeer* broker = owl_mock_peer_demarre(&mc);
    CHECK(broker != NULL, "reentr_broker_demarre");
    if (broker == NULL) { vm_free(); return; }
    int port = owl_mock_peer_port(broker);

    /* Le handler ne republie qu'une fois (garde gDejaPublie) : si le parse
     * imbriqué double-livre PUBLISH_A (symptôme du bug), on ne ré-entre
     * pas indéfiniment la pompe — seule la première livraison déclenche
     * MQTTPublie. */
    char src[1100];
    snprintf(src, sizeof(src),
        "gAppels est un entier = 0\n"
        "gDejaPublie est un booleen = Faux\n"
        "gPubRet est un entier = -9\n"
        "PROCEDURE gRecoit(sess est un mqttSession, sujet est une chaine, msg est un Buffer)\n"
        "    gAppels = gAppels + 1\n"
        "    SI PAS gDejaPublie ALORS\n"
        "        gDejaPublie = Vrai\n"
        "        gPubRet = MQTTPublie(sess, sujet, \"echo-reentrant\", Faux, mqttQualiteAuMoinsUneFois)\n"
        "    FIN\n"
        "FIN\n"
        "gSess est un mqttSession\n"
        "gSess..Adresse = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gSess..IDClient = \"%s\"\n"
        "gConn est un booleen = MQTTConnecte(gSess)\n"
        "gAb est un booleen = Faux\n"
        "SI gConn ALORS\n"
        "    gAb = MQTTAbonne(gSess, \"%s\", mqttQualiteAuMoinsUneFois, gRecoit)\n"
        "FIN\n",
        port, CLIENT_ID, SUB_SUJET);

    /* Coeur du contrat  : AVANT fix, le process CRASHE ici (SIGSEGV)
     * pendant l'interprétation — le tick imbriqué déclenché par le handler
     * corrompt `off`/`rx_len`, le memmove de compaction final copie une
     * taille sous-débordée. Aucune assertion C après ce point n'est donc
     * atteinte tant que le fix n'est pas posé ; le crash lui-même est la
     * preuve rouge. APRÈS fix : pas de crash, livraison propre. */
    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "reentr_harnais_execute");
    CHECK(lit_globale_bool("gConn"), "reentr_connecte");
    CHECK(lit_globale_bool("gAb"), "reentr_abonne");

    /* Pas de double-dispatch applicatif PERSISTANT : PUBLISH_A (une fois,
     * potentiellement re-livré par le parse imbriqué avant fix) et
     * PUBLISH_B (une fois) -> 2 livraisons attendues au vert. Une valeur
     * de 3 trahirait la double-livraison de PUBLISH_A par le parse
     * imbriqué (symptôme du bug, même quand il ne crashe pas). */
    int64_t appels = -1;
    CHECK(lit_globale_entier("gAppels", &appels) && appels == 2,
          "reentr_deux_livraisons_pas_de_double_dispatch");

    int64_t pubret = -99;
    CHECK(lit_globale_entier("gPubRet", &pubret) && pubret > 0,
          "reentr_publish_reentrant_accuse");

    Value session;
    if (lit_globale("gSess", &session) && IS_INSTANCE(session))
        owl_mqtt_ferme(session);
    owl_mock_peer_joint(broker);
    owl_mock_peer_libere(broker);
    vm_free();
}

static void famille_reentrance(void) {
    cas_reentrance_pompe_corrompt_offset();
}

/* ================================================================
 * Matching de filtre de sujet MQTT 3.1.1 §4.7 — fonction
 * PURE (aucun reseau). Garde rapide du routage de livraison : sans elle,
 * un filtre wildcard (`owl/#`) ne matche jamais un sujet concret
 * (`owl/x`), et le PUBLISH entrant n'atteint pas le handler abonne.
 * Le `sujet` est passe en (ptr,len) — non NUL-termine, comme dans le
 * tampon rx.
 * ================================================================ */

static void famille_topic_match(void) {
    /* Le sujet est volontairement non NUL-termine : sous-chaine d'un buffer
     * plus large, coupee par la longueur. */
    static const char BUF[] = "a/b/c!!!GARBAGE";  /* "a/b/c" = 5 premiers octets */

    CHECK(mqtt_topic_filter_match("a/b/#", "a/b/c", 5),   "topic_hash_descendant");
    CHECK(mqtt_topic_filter_match("a/b/#", "a/b",   3),   "topic_hash_parent");
    CHECK(!mqtt_topic_filter_match("a/b/#", "a/x",  3),   "topic_hash_rejette_autre_branche");
    CHECK(mqtt_topic_filter_match("a/+/c", "a/x/c", 5),   "topic_plus_un_niveau");
    CHECK(!mqtt_topic_filter_match("a/+/c", "a/x/y/c", 7),"topic_plus_rejette_deux_niveaux");
    CHECK(mqtt_topic_filter_match("#", "a/b/c", 5),       "topic_hash_seul_matche_tout");
    CHECK(mqtt_topic_filter_match("a/b/c", "a/b/c", 5),   "topic_exact_matche");
    CHECK(!mqtt_topic_filter_match("a/b", "a/c", 3),      "topic_litteral_non_match");
    /* Non NUL-termine : seuls les 5 premiers octets de BUF ("a/b/c") comptent,
     * la suite "!!!GARBAGE" est ignoree. */
    CHECK(mqtt_topic_filter_match("a/+/c", BUF, 5),       "topic_ptr_len_ignore_suite");
    CHECK(mqtt_topic_filter_match("a/b/c", BUF, 5),       "topic_ptr_len_exact");
}

/* ================================================================
 * Durcissement du tampon de réception — borne anti-OOM + varint
 * remaining-length aberrant (audit sécurité #4, F7 CWE-770 + F18,
 * ).
 *
 * `mqtt_rx_append` grossissait `rx_cap` par doublement SANS AUCUNE borne.
 * Deux vecteurs broker-hostile :
 *   (a) un varint remaining-length dont le 4e octet garde le bit de
 *       continuation → le framing sort « incomplet » sans jamais consommer
 *       d'octet, `off` reste 0, pas de compaction → chaque recv ré-append →
 *       accumulation infinie, et la session n'est MÊME PAS fermée (silence) ;
 *   (b) un remaining-length géant déclaré (~256 Mo, varint 4 octets valide)
 *       → grosse allocation pilotée par le broker, sans plafond.
 *
 * Contrat après durcissement (miroir d'AMQP_READ_CAP) :
 *   - varint remaining-length > 4 octets → erreur de protocole → session
 *     fermée (connected=false), pas d'accumulation muette ;
 *   - remaining-length déclaré au-delà du cap → rejet immédiat, pas d'alloc ;
 *   - cap sur la taille totale de `rx` → session fermée au dépassement.
 *
 * Montage déterministe (même ruse que la famille ré-entrance) : fragment 1
 * = CONNACK + SUBACK, fragment 2 (écrit après un délai, une fois le client
 * abonné et entré dans MQTTAttend) = l'en-tête aberrant. Observable du flip
 * via le retour de MQTTAttend, qui renvoie le statut connecté :
 *   - AVANT durcissement : l'en-tête aberrant est laissé en silence,
 *     MQTTAttend pompe la fenêtre entière puis renvoie Vrai (session
 *     jamais fermée — le trou) ;
 *   - APRÈS : la session est fermée dès le framing, MQTTAttend renvoie Faux.
 * ================================================================ */

/* Pilote commun : connecte + abonne (branche le réacteur), puis MQTTAttend
 * sur une large fenêtre. `entete` (len `entete_len`) est l'en-tête aberrant
 * injecté en fragment 2. Écrit dans `*out_wait` le retour de MQTTAttend
 * (statut connecté). Renvoie faux si le montage (connexion/abonnement)
 * échoue avant même l'injection. */
static bool pilote_rx_entete_aberrant(const char* client_id,
                                      const uint8_t* entete, size_t entete_len,
                                      bool* out_wait) {
    uint8_t bundle[64];
    size_t  b = 0;
    static const uint8_t FRAG1[] = {
        0x20, 0x02, 0x00, 0x00,              /* CONNACK accepte */
        0x90, 0x03, 0x00, 0x01, 0x01,        /* SUBACK pid=1 accorde=1 */
    };
    memcpy(bundle + b, FRAG1, sizeof(FRAG1)); b += sizeof(FRAG1);
    size_t frontiere = b;                    /* coupe FRAG1 | en-tête aberrant */
    memcpy(bundle + b, entete, entete_len);  b += entete_len;

    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = (const char*)bundle;
    mc.octets_len            = b;
    mc.decoupe               = OWL_MOCK_DECOUPE_OFFSETS;
    mc.offsets               = &frontiere;
    mc.offsets_len           = 1;
    /* Laisse le client lire FRAG1 (CONNACK + SUBACK), s'abonner et entrer
     * dans MQTTAttend AVANT que l'en-tête aberrant n'arrive sur le fil. */
    mc.delai_ms              = 200;
    mc.octets_min_lecture    = 12;
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 3000;
    mc.fermer_apres_ecriture = 0;            /* garde le fil ouvert : seul le
                                              * durcissement doit fermer, pas
                                              * un EOF du broker */

    OwlMockPeer* broker = owl_mock_peer_demarre(&mc);
    CHECK(broker != NULL, "rxh_broker_demarre");
    if (broker == NULL) return false;
    int port = owl_mock_peer_port(broker);

    char src[900];
    snprintf(src, sizeof(src),
        "PROCEDURE gRxRecoit(sess est un mqttSession, sujet est une chaine, msg est un Buffer)\n"
        "FIN\n"
        "gSess est un mqttSession\n"
        "gSess..Adresse = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gSess..IDClient = \"%s\"\n"
        "gConn est un booleen = MQTTConnecte(gSess)\n"
        "gAb est un booleen = Faux\n"
        "gWait est un booleen = Vrai\n"
        "SI gConn ALORS\n"
        "    gAb = MQTTAbonne(gSess, \"%s\", mqttQualiteAuMoinsUneFois, gRxRecoit)\n"
        "    gWait = MQTTAttend(gSess, 2000)\n"
        "FIN\n",
        port, client_id, SUB_SUJET);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "rxh_harnais_execute");
    CHECK(lit_globale_bool("gConn"), "rxh_connecte");
    CHECK(lit_globale_bool("gAb"), "rxh_abonne");

    *out_wait = lit_globale_bool("gWait");

    Value session;
    if (lit_globale("gSess", &session) && IS_INSTANCE(session))
        owl_mqtt_ferme(session);
    owl_mock_peer_joint(broker);
    owl_mock_peer_libere(broker);
    return true;
}

/* Vecteur (a) : varint remaining-length à 4 octets de continuation
 * (0xFF×4) — jamais terminé, jamais consommé. Avant durcissement : jamais
 * fermé (accumulation infinie sur un vrai flux). */
static void cas_rx_varint_continuation_malforme(void) {
    vm_init();
    static const uint8_t ENTETE[] = { 0x30, 0xFF, 0xFF, 0xFF, 0xFF };
    bool wait = true;
    if (pilote_rx_entete_aberrant("owl-rx-varint", ENTETE, sizeof(ENTETE), &wait)) {
        /* Coeur F7 : la session est fermée (MQTTAttend renvoie Faux). ROUGE
         * avant durcissement (break silencieux -> session vivante -> Vrai). */
        CHECK(!wait, "rxh_varint_malforme_ferme_session");
    }
    vm_free();
}

/* Vecteur (b) : remaining-length géant déclaré (varint 4 octets valide,
 * 0xFF 0xFF 0xFF 0x7F = 268435455 ≈ 256 Mo) au-delà du cap. Avant
 * durcissement : le framing attend 256 Mo (aucune borne) -> session jamais
 * fermée. Après : rejet immédiat au cap, pas d'allocation géante. */
static void cas_rx_remlen_geant(void) {
    vm_init();
    static const uint8_t ENTETE[] = { 0x30, 0xFF, 0xFF, 0xFF, 0x7F };
    bool wait = true;
    if (pilote_rx_entete_aberrant("owl-rx-geant", ENTETE, sizeof(ENTETE), &wait)) {
        /* Coeur F18 : remlen > cap -> session fermée. ROUGE avant
         * durcissement (attente passive de 256 Mo -> session vivante). */
        CHECK(!wait, "rxh_remlen_geant_ferme_session");
    }
    vm_free();
}

/* Témoin : un PUBLISH valide avec un remaining-length sur 2 octets (charge
 * de 200 octets) est livré normalement. Prouve que le durcissement ne
 * rejette NI les varints multi-octets légitimes NI les paquets plus gros
 * que la poignée d'octets des cas précédents (0 régression). */
static void cas_rx_gros_paquet_legitime(void) {
    static const char* CLIENT_ID = "owl-rx-gros";

    vm_init();

    /* CONNACK + SUBACK(pid1) + PUBLISH QoS0 sujet abonné, charge 200 'A'.
     * remLen = 2 (préfixe sujet) + 10 (sujet) + 200 (charge) = 212 → varint
     * 2 octets : 0xD4 0x01. */
    uint8_t bundle[256];
    size_t  b = 0;
    static const uint8_t PRE[] = {
        0x20, 0x02, 0x00, 0x00,              /* CONNACK accepte */
        0x90, 0x03, 0x00, 0x01, 0x01,        /* SUBACK pid=1 accorde=1 */
        0x30, 0xD4, 0x01, 0x00, 0x0A,        /* PUBLISH, remLen=212 (2 octets), sujetLen=10 */
    };
    memcpy(bundle + b, PRE, sizeof(PRE)); b += sizeof(PRE);
    memcpy(bundle + b, SUB_SUJET, 10);    b += 10;
    memset(bundle + b, 'A', 200);         b += 200;

    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                  = OWL_MOCK_ROLE_ECOUTE;
    mc.port                  = 0;
    mc.octets                = (const char*)bundle;
    mc.octets_len            = b;
    mc.decoupe               = OWL_MOCK_DECOUPE_BLOC;
    mc.octets_min_lecture    = 12;
    mc.lire_apres_ecriture   = 1;
    mc.timeout_lecture_ms    = 2000;
    mc.fermer_apres_ecriture = 1;

    OwlMockPeer* broker = owl_mock_peer_demarre(&mc);
    CHECK(broker != NULL, "rxgros_broker_demarre");
    if (broker == NULL) { vm_free(); return; }
    int port = owl_mock_peer_port(broker);

    char src[900];
    snprintf(src, sizeof(src),
        "gGAppels est un entier = 0\n"
        "gGCharge est une chaine = \"\"\n"
        "PROCEDURE gGRecoit(sess est un mqttSession, sujet est une chaine, msg est un Buffer)\n"
        "    gGAppels = gGAppels + 1\n"
        "    gGCharge = msg\n"
        "FIN\n"
        "gSess est un mqttSession\n"
        "gSess..Adresse = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gSess..IDClient = \"%s\"\n"
        "gConn est un booleen = MQTTConnecte(gSess)\n"
        "gAb est un booleen = Faux\n"
        "SI gConn ALORS\n"
        "    gAb = MQTTAbonne(gSess, \"%s\", mqttQualiteAuMoinsUneFois, gGRecoit)\n"
        "FIN\n",
        port, CLIENT_ID, SUB_SUJET);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "rxgros_harnais_execute");
    CHECK(lit_globale_bool("gConn"), "rxgros_connecte");
    CHECK(lit_globale_bool("gAb"), "rxgros_abonne");

    /* Pompe C-level : lit le PUBLISH tamponné, frame, livre au handler. */
    Value session;
    CHECK(lit_globale("gSess", &session) && IS_INSTANCE(session), "rxgros_session_lue");
    OwlReacteur* r = owl_mqtt_reacteur_session(session);
    if (r) owl_reacteur_tick(r, 2000);

    /* Le gros paquet valide est livré une fois, charge intègre (200 octets). */
    int64_t appels = -1;
    CHECK(lit_globale_entier("gGAppels", &appels) && appels == 1,
          "rxgros_handler_appele_une_fois");
    {
        const char* charge = lit_globale_chaine("gGCharge");
        CHECK(charge != NULL && strlen(charge) == 200,
              "rxgros_charge_200_octets_integre");
    }

    owl_mqtt_ferme(session);
    owl_mock_peer_joint(broker);
    owl_mock_peer_libere(broker);
    vm_free();
}

static void famille_rx_durcissement(void) {
    cas_rx_varint_continuation_malforme();
    cas_rx_remlen_geant();
    cas_rx_gros_paquet_legitime();
}

/* ================================================================
 * Point d'entree
 * ================================================================ */

int mqtt_connexion_self_test_run(void) {
    printf("== Client MQTT 3.1.1 — handshake + publication (feat/1998) ==\n");

    famille_handshake();
    int apres_handshake = g_pass + g_fail;
    printf("   handshake CONNECT/CONNACK/DISCONNECT : %d/%d\n",
           g_pass, apres_handshake);

    famille_publication();
    printf("   publication PUBLISH QoS 0/1 + retain : %d/%d\n",
           g_pass, g_pass + g_fail);

    famille_abonnement();
    printf("   abonnement SUBSCRIBE/SUBACK + livraison + UNSUBSCRIBE : %d/%d\n",
           g_pass, g_pass + g_fail);

    famille_publie_abonne();
    printf("   QoS 1 sur sujet abonné (PUBACK vs écho entrelacé) : %d/%d\n",
           g_pass, g_pass + g_fail);

    famille_attend();
    printf("   pompe MQTTAttend (livraison + connexion/raccrochage) : %d/%d\n",
           g_pass, g_pass + g_fail);

    famille_qos2_reception();
    printf("   réception QoS 2 exactly-once (dédup PUBLISH DUP) : %d/%d\n",
           g_pass, g_pass + g_fail);

    famille_topic_match();
    printf("   matching filtre de sujet §4.7 (fonction pure) : %d/%d\n",
           g_pass, g_pass + g_fail);

    famille_rx_durcissement();
    printf("   durcissement tampon rx (cap + varint remlen aberrant) : %d/%d\n",
           g_pass, g_pass + g_fail);

    /*  — placée en DERNIER : avant fix, cette famille CRASHE le
     * process (SIGSEGV attendu, cf. commentaire de tête de
     * cas_reentrance_pompe_corrompt_offset). Les familles ci-dessus ont
     * déjà imprimé leur bilan avant que ce crash n'interrompe le run. */
    famille_reentrance();
    printf("   ré-entrance pompe pendant livraison PUBLISH (offset rx) : %d/%d\n",
           g_pass, g_pass + g_fail);
    return g_fail;
}
