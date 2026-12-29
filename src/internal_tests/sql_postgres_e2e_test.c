// SPDX-License-Identifier: AGPL-3.0-only
/* Self-test end-to-end : mock server + OwlPostgresConn complete handshake.
 *
 * Validation reelle du pipeline complet : TCP -> Startup -> Auth ->
 * Ready -> Query -> response -> Terminate, sans dependance externe
 * (mock server local dans un thread). */

#include "sql_postgres_conn.h"
#include "sql_postgres_mock_server.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int g_pass = 0;
static int g_fail = 0;

#define E2E_CHECK(expr, label) do { \
    if (expr) { g_pass++; } \
    else { g_fail++; fprintf(stderr, "  FAIL: %s (line %d)\n", label, __LINE__); } \
} while (0)

static void test_handshake_auth_ok(void) {
    PostgresMockServer* m = postgres_mock_server_start(POSTGRES_MOCK_AUTH_OK, NULL);
    E2E_CHECK(m != NULL, "mock server start");
    E2E_CHECK(postgres_mock_server_is_ready(m), "mock server ready in 2s");
    if (!m || !postgres_mock_server_is_ready(m)) {
        if (m) postgres_mock_server_free(m);
        return;
    }

    OwlPostgresConn c;
    owl_postgres_conn_init(&c);
    bool ok = owl_postgres_conn_open(&c,
                                "127.0.0.1", postgres_mock_server_port(m),
                                "alice", NULL, "mydb",
                                OWL_SQL_TLS_DESACTIVE /* mock ne fait pas TLS */, NULL);
    E2E_CHECK(ok, "owl_postgres_conn_open auth=OK reussit");
    if (!ok) {
        fprintf(stderr, "    last_error: %s\n", owl_postgres_conn_last_error(&c));
    }
    E2E_CHECK(c.connected, "conn.connected = true apres open");
    E2E_CHECK(c.backend_pid == 12345, "backend_pid recu du mock");
    E2E_CHECK(c.cancel_key == 67890, "cancel_key recu du mock");

    owl_postgres_conn_close(&c);
    postgres_mock_server_join(m);
    postgres_mock_server_free(m);
}

static void test_handshake_auth_cleartext(void) {
    PostgresMockServer* m = postgres_mock_server_start(POSTGRES_MOCK_AUTH_CLEARTEXT, "s3cret");
    if (!m || !postgres_mock_server_is_ready(m)) {
        E2E_CHECK(false, "mock cleartext setup");
        if (m) postgres_mock_server_free(m);
        return;
    }

    OwlPostgresConn c;
    owl_postgres_conn_init(&c);
    bool ok = owl_postgres_conn_open(&c, "127.0.0.1", postgres_mock_server_port(m),
                                "alice", "s3cret", "mydb", OWL_SQL_TLS_DESACTIVE, NULL);
    E2E_CHECK(ok, "handshake auth=cleartext password match");
    if (!ok) {
        fprintf(stderr, "    last_error: %s\n", owl_postgres_conn_last_error(&c));
    }
    owl_postgres_conn_close(&c);
    postgres_mock_server_join(m);
    /* Verifie que le mock a recu le bon password. */
    E2E_CHECK(strcmp(postgres_mock_server_last_password(m), "s3cret") == 0,
              "mock a recu le bon password");
    postgres_mock_server_free(m);
}

static void test_handshake_auth_fail(void) {
    PostgresMockServer* m = postgres_mock_server_start(POSTGRES_MOCK_AUTH_FAIL, NULL);
    if (!m || !postgres_mock_server_is_ready(m)) {
        E2E_CHECK(false, "mock fail setup");
        if (m) postgres_mock_server_free(m);
        return;
    }

    OwlPostgresConn c;
    owl_postgres_conn_init(&c);
    bool ok = owl_postgres_conn_open(&c, "127.0.0.1", postgres_mock_server_port(m),
                                "alice", "wrong", "mydb", OWL_SQL_TLS_DESACTIVE, NULL);
    E2E_CHECK(!ok, "handshake auth=fail echec proprement");
    E2E_CHECK(strstr(owl_postgres_conn_last_error(&c), "auth failed") != NULL,
              "last_error contient le message du serveur");
    owl_postgres_conn_close(&c);
    postgres_mock_server_join(m);
    postgres_mock_server_free(m);
}

static void test_handshake_cleartext_wrong_pwd(void) {
    PostgresMockServer* m = postgres_mock_server_start(POSTGRES_MOCK_AUTH_CLEARTEXT, "right");
    if (!m || !postgres_mock_server_is_ready(m)) {
        E2E_CHECK(false, "mock cleartext setup");
        if (m) postgres_mock_server_free(m);
        return;
    }

    OwlPostgresConn c;
    owl_postgres_conn_init(&c);
    bool ok = owl_postgres_conn_open(&c, "127.0.0.1", postgres_mock_server_port(m),
                                "alice", "wrong", "mydb", OWL_SQL_TLS_DESACTIVE, NULL);
    E2E_CHECK(!ok, "handshake cleartext mauvais password -> echec");
    E2E_CHECK(strstr(owl_postgres_conn_last_error(&c), "bad password") != NULL,
              "last_error mentionne bad password");
    owl_postgres_conn_close(&c);
    postgres_mock_server_join(m);
    postgres_mock_server_free(m);
}

/* ================================================================
 * SCRAM-SHA-256 : enforcement de la verification server-signature.
 *
 * Garantie d'auth mutuelle (RFC 5802) : le client ne doit PAS accepter
 * la connexion tant qu'il n'a pas verifie la server-signature recue en
 * AuthenticationSASLFinal. Un serveur rogue/MITM qui saute SASLFinal et
 * envoie AuthenticationOk directement doit etre REJETE.
 * ================================================================ */

static void test_scram_happy_path(void) {
    PostgresMockServer* m = postgres_mock_server_start(POSTGRES_MOCK_SCRAM_OK, "s3cret");
    if (!m || !postgres_mock_server_is_ready(m)) {
        E2E_CHECK(false, "mock SCRAM_OK setup");
        if (m) postgres_mock_server_free(m);
        return;
    }

    OwlPostgresConn c;
    owl_postgres_conn_init(&c);
    bool ok = owl_postgres_conn_open(&c, "127.0.0.1", postgres_mock_server_port(m),
                                "alice", "s3cret", "mydb", OWL_SQL_TLS_DESACTIVE, NULL);
    E2E_CHECK(ok, "SCRAM complet correct : connexion acceptee");
    if (!ok) {
        fprintf(stderr, "    last_error: %s\n", owl_postgres_conn_last_error(&c));
    }
    E2E_CHECK(c.connected, "SCRAM_OK : conn.connected = true");
    owl_postgres_conn_close(&c);
    postgres_mock_server_join(m);
    postgres_mock_server_free(m);
}

static void test_scram_skip_final_rejected(void) {
    /* Serveur rogue : offre SASL, accepte client-first, puis envoie
     * AuthenticationOk SANS AuthenticationSASLFinal. Le mot de passe
     * n'est jamais prouve -> doit etre REJETE. */
    PostgresMockServer* m = postgres_mock_server_start(POSTGRES_MOCK_SCRAM_SKIP_FINAL, "s3cret");
    if (!m || !postgres_mock_server_is_ready(m)) {
        E2E_CHECK(false, "mock SCRAM_SKIP_FINAL setup");
        if (m) postgres_mock_server_free(m);
        return;
    }

    OwlPostgresConn c;
    owl_postgres_conn_init(&c);
    bool ok = owl_postgres_conn_open(&c, "127.0.0.1", postgres_mock_server_port(m),
                                "alice", "s3cret", "mydb", OWL_SQL_TLS_DESACTIVE, NULL);
    E2E_CHECK(!ok, "serveur qui saute SASLFinal : connexion REJETEE");
    E2E_CHECK(!c.connected, "SCRAM_SKIP_FINAL : conn.connected = false");
    if (ok) {
        fprintf(stderr, "    FAILLE: connexion acceptee sans verif server-signature\n");
    }
    owl_postgres_conn_close(&c);
    postgres_mock_server_join(m);
    postgres_mock_server_free(m);
}

static void test_scram_bad_sig_rejected(void) {
    /* Serveur qui complete SASLFinal mais avec une server-signature
     * bidon -> verif echoue -> REJETE. */
    PostgresMockServer* m = postgres_mock_server_start(POSTGRES_MOCK_SCRAM_BAD_SIG, "s3cret");
    if (!m || !postgres_mock_server_is_ready(m)) {
        E2E_CHECK(false, "mock SCRAM_BAD_SIG setup");
        if (m) postgres_mock_server_free(m);
        return;
    }

    OwlPostgresConn c;
    owl_postgres_conn_init(&c);
    bool ok = owl_postgres_conn_open(&c, "127.0.0.1", postgres_mock_server_port(m),
                                "alice", "s3cret", "mydb", OWL_SQL_TLS_DESACTIVE, NULL);
    E2E_CHECK(!ok, "server-signature invalide : connexion REJETEE");
    E2E_CHECK(!c.connected, "SCRAM_BAD_SIG : conn.connected = false");
    owl_postgres_conn_close(&c);
    postgres_mock_server_join(m);
    postgres_mock_server_free(m);
}

/* ================================================================
 * Parse de la liste de mechanisms SASL : scan borne (CWE-125).
 *
 * Le payload AuthenticationSASL est une liste de cstrings allouee a
 * exactement mechs_len octets. Un serveur malveillant peut omettre le
 * NUL terminateur dans la longueur declaree. Le scan NE DOIT JAMAIS
 * lire hors [mechs, mechs+mechs_len). On instrumente avec un buffer
 * sur-alloue dont la zone au-dela de mechs_len est une sentinelle : un
 * scan correctement borne l'ignore ; un scan non borne la consulte et
 * produit un resultat observablement faux.
 * ================================================================ */

static void test_sasl_mechs_unterminated_sentinel(void) {
    /* 13 octets declares = "SCRAM-SHA-256" SANS NUL. Sentinelle : un NUL
     * place juste apres la zone declaree (index 13 == mechs_len). Un scan
     * non borne lit ce NUL comme terminateur et matche a tort ; un scan
     * borne voit une liste sans terminateur -> rejet. */
    uint8_t* b = (uint8_t*)malloc(32);
    E2E_CHECK(b != NULL, "alloc sentinel buffer");
    if (!b) return;
    memcpy(b, "SCRAM-SHA-256", 13);
    b[13] = 0;                 /* sentinelle hors [0,13) */
    memset(b + 14, 'Z', 18);
    bool r = sasl_supports_scram_sha256(b, 13);
    E2E_CHECK(r == false,
              "liste SASL non NUL-terminee (NUL hors longueur) -> rejet, pas d'OOB");
    free(b);
}

static void test_sasl_mechs_declared_len_cuts_short(void) {
    /* Nom complet present dans le buffer mais mechs_len declare ne couvre
     * que "SCRAM" (5 octets, pas de NUL). Un scan non borne lit au-dela et
     * matche "SCRAM-SHA-256" ; un scan borne rejette. */
    uint8_t* b = (uint8_t*)malloc(32);
    E2E_CHECK(b != NULL, "alloc cut-short buffer");
    if (!b) return;
    memcpy(b, "SCRAM-SHA-256", 13);
    b[13] = 0;
    memset(b + 14, 'Z', 18);
    bool r = sasl_supports_scram_sha256(b, 5);
    E2E_CHECK(r == false,
              "mechs_len tronque la liste -> rejet, aucune lecture au-dela");
    free(b);
}

static void test_sasl_mechs_no_nul_at_all(void) {
    /* Aucun NUL dans toute la zone declaree : un scan borne ne doit pas
     * lire au-dela (la sentinelle 'Z' n'est jamais un terminateur). */
    uint8_t* b = (uint8_t*)malloc(32);
    E2E_CHECK(b != NULL, "alloc no-nul buffer");
    if (!b) return;
    memset(b, 'A', 32);        /* aucun NUL */
    bool r = sasl_supports_scram_sha256(b, 16);
    E2E_CHECK(r == false, "liste sans aucun NUL -> rejet, scan borne");
    free(b);
}

static void test_sasl_mechs_wellformed_present(void) {
    /* Liste bien formee avec SCRAM-SHA-256 present. */
    const uint8_t mechs[] = "SCRAM-SHA-256\0";  /* 14 octets avec NUL */
    bool r = sasl_supports_scram_sha256(mechs, 14);
    E2E_CHECK(r == true, "liste bien formee SCRAM-SHA-256 present -> accepte");
}

static void test_sasl_mechs_wellformed_present_multi(void) {
    /* Deux mechanisms, SCRAM-SHA-256 en seconde position + terminateur. */
    const uint8_t mechs[] = "SCRAM-SHA-1\0SCRAM-SHA-256\0";  /* 26 octets */
    bool r = sasl_supports_scram_sha256(mechs, 26);
    E2E_CHECK(r == true, "liste multi, SCRAM-SHA-256 present -> accepte");
}

static void test_sasl_mechs_wellformed_absent(void) {
    /* Liste bien formee sans SCRAM-SHA-256. */
    const uint8_t mechs[] = "SCRAM-SHA-1\0\0";  /* 13 octets, liste + terminateur */
    bool r = sasl_supports_scram_sha256(mechs, 13);
    E2E_CHECK(r == false, "liste bien formee SCRAM-SHA-256 absent -> refuse");
}

int sql_postgres_e2e_self_test_run(void) {
    g_pass = 0;
    g_fail = 0;

    test_handshake_auth_ok();
    test_handshake_auth_cleartext();
    test_handshake_auth_fail();
    test_handshake_cleartext_wrong_pwd();
    test_scram_happy_path();
    test_scram_skip_final_rejected();
    test_scram_bad_sig_rejected();
    test_sasl_mechs_unterminated_sentinel();
    test_sasl_mechs_declared_len_cuts_short();
    test_sasl_mechs_no_nul_at_all();
    test_sasl_mechs_wellformed_present();
    test_sasl_mechs_wellformed_present_multi();
    test_sasl_mechs_wellformed_absent();

    printf("sql_postgres_e2e self-test: %d pass, %d fail\n", g_pass, g_fail);
    return g_fail;
}
