// SPDX-License-Identifier: AGPL-3.0-only
/* Self-test simple query : mock server + owl_postgres_simple_query.
 * Valide le cycle complet Query -> RowDescription -> DataRow -> CommandComplete
 * -> ReadyForQuery + parsing des résultats. */

#include "sql_postgres_query.h"
#include "sql_postgres_conn.h"
#include "sql_postgres_mock_server.h"

#include "vm.h"
#include "object.h"
#include "table.h"
#include "value.h"

#include <stdio.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define Q_CHECK(expr, label) do { \
    if (expr) { g_pass++; } \
    else { g_fail++; fprintf(stderr, "  FAIL: %s (line %d)\n", label, __LINE__); } \
} while (0)

static void test_simple_query_select(void) {
    /* Le mock répond toujours : RowDescription(INT4 "n") + DataRow "42" +
     * CommandComplete "SELECT 1". */
    PostgresMockServer* m = postgres_mock_server_start(POSTGRES_MOCK_AUTH_OK, NULL);
    if (!m || !postgres_mock_server_is_ready(m)) {
        Q_CHECK(false, "mock setup");
        if (m) postgres_mock_server_free(m);
        return;
    }

    OwlPostgresConn c;
    owl_postgres_conn_init(&c);
    bool ok = owl_postgres_conn_open(&c, "127.0.0.1", postgres_mock_server_port(m),
                                "alice", NULL, "mydb", OWL_SQL_TLS_DESACTIVE, NULL);
    Q_CHECK(ok, "conn_open OK");
    if (!ok) {
        fprintf(stderr, "    last_error: %s\n", owl_postgres_conn_last_error(&c));
        postgres_mock_server_free(m);
        return;
    }

    OwlPostgresResult r;
    owl_postgres_result_init(&r);
    ok = owl_postgres_simple_query(&c, "SELECT 1", &r);
    Q_CHECK(ok, "simple_query reussit");
    Q_CHECK(r.success, "result.success = true");

    /* Schema. */
    Q_CHECK(r.column_count == 1, "1 colonne");
    Q_CHECK(r.columns && r.columns[0].name &&
            strcmp(r.columns[0].name, "n") == 0,
            "column[0].name = 'n'");
    Q_CHECK(r.columns && r.columns[0].type_oid == 23,
            "column[0].oid = 23 (INT4)");
    Q_CHECK(r.columns && r.columns[0].format == 0,
            "column[0].format = 0 (text)");

    /* Data. */
    Q_CHECK(r.row_count == 1, "1 ligne");
    Q_CHECK(r.rows && r.rows[0][0].length == 2,
            "rows[0][0].length = 2 (chars '42')");
    Q_CHECK(r.rows && r.rows[0][0].data &&
            memcmp(r.rows[0][0].data, "42", 2) == 0,
            "rows[0][0].data = '42'");

    /* CommandComplete tag. */
    Q_CHECK(strcmp(r.command_tag, "SELECT 1") == 0,
            "command_tag = 'SELECT 1'");

    /* Close AVANT join : sinon le mock reste bloque dans recv_msg
     * en attente du Terminate du client. */
    owl_postgres_result_free(&r);
    owl_postgres_conn_close(&c);   /* envoie Terminate */
    postgres_mock_server_join(m);   /* mock recoit X, return */

    Q_CHECK(strcmp(postgres_mock_server_last_query(m), "SELECT 1") == 0,
            "mock a recu 'SELECT 1'");
    postgres_mock_server_free(m);
}

static void test_extended_query_with_param(void) {
    PostgresMockServer* m = postgres_mock_server_start(POSTGRES_MOCK_AUTH_OK, NULL);
    if (!m || !postgres_mock_server_is_ready(m)) {
        Q_CHECK(false, "mock setup (extended)");
        if (m) postgres_mock_server_free(m);
        return;
    }

    OwlPostgresConn c;
    owl_postgres_conn_init(&c);
    bool ok = owl_postgres_conn_open(&c, "127.0.0.1", postgres_mock_server_port(m),
                                "alice", NULL, "mydb", OWL_SQL_TLS_DESACTIVE, NULL);
    Q_CHECK(ok, "conn_open OK (extended)");
    if (!ok) { postgres_mock_server_free(m); return; }

    /* 1 parametre text = "hello". */
    const char* params[] = { "hello" };
    OwlPostgresResult r;
    owl_postgres_result_init(&r);
    ok = owl_postgres_extended_query(&c, "SELECT $1::text", 1, params, &r);
    Q_CHECK(ok, "extended_query reussit");
    Q_CHECK(r.success, "result.success = true (extended)");
    Q_CHECK(r.column_count == 1, "1 colonne (extended)");
    Q_CHECK(r.row_count == 1, "1 ligne (extended)");
    Q_CHECK(strcmp(r.command_tag, "SELECT 1") == 0,
            "command_tag = 'SELECT 1' (extended)");

    owl_postgres_result_free(&r);
    owl_postgres_conn_close(&c);
    postgres_mock_server_join(m);

    Q_CHECK(strcmp(postgres_mock_server_last_parse_sql(m), "SELECT $1::text") == 0,
            "mock a recu Parse 'SELECT $1::text'");
    Q_CHECK(strcmp(postgres_mock_server_last_bind_param0(m), "hello") == 0,
            "mock a recu Bind param0 = 'hello'");
    postgres_mock_server_free(m);
}

/*  — bind numerique/monetaire en parametre SQL (Postgres).
 *
 * Contrairement a test_extended_query_with_param (qui fournit deja le param
 * sous forme const char* et ne touche donc pas pg_value_to_text), ces cas
 * passent par le VRAI chemin OWL : SQLEnvoie -> pg_value_to_text ->
 * extended query. On asserte la representation decimale EXACTE recue cote
 * serveur via last_bind_param0. C'est la preuve testable que IS_NUMERIC /
 * IS_CURRENCY partent en texte decimal (le serveur caste en NUMERIC), sans
 * double intermediaire qui ferait deriver la valeur. */
static bool lit_globale(const char* nom, Value* out) {
    ObjString* k = obj_copy_string(nom, (int)strlen(nom));
    vm_push(OBJ_VAL(k));
    bool ok = table_get(&vm.globals, k, out);
    vm_pop();
    return ok;
}

static int lit_globale_bool(const char* nom) {
    Value v;
    if (!lit_globale(nom, &v)) return -1;
    if (!IS_BOOL(v)) return -1;
    return AS_BOOL(v) ? 1 : 0;
}

static long lit_globale_int(const char* nom) {
    Value v;
    if (!lit_globale(nom, &v)) return -999999;
    if (!IS_INTEGER(v)) return -999999;
    return (long)AS_INTEGER(v);
}

static bool globale_str_egale(const char* nom, const char* attendu) {
    Value v;
    if (!lit_globale(nom, &v)) return false;
    if (!IS_STRING(v)) return false;
    return strcmp(AS_CSTRING(v), attendu) == 0;
}

/*  — relecture d'une colonne PostgreSQL numeric (OID 1700) en
 * owlNumerique (decimal exact), pas en chaine. Preuve e2e : le mock emet
 * une colonne « x numeric » valant `text` ; le script OWL lit la valeur et
 * remonte son TypeVar + sa representation. On passe par le VRAI chemin
 * pg_value_to_owl (static dans stdlib_sql.c), inatteignable autrement. */
#define OWL_TYPE_NUMERIQUE 14   /* cf. WL_NUMERIQUE dans stdlib_reflect.c */

static void test_relit_numeric_en_numerique(const char* text,
                                             const char* attendu,
                                             const char* label) {
    PostgresMockServer* m = postgres_mock_server_start(POSTGRES_MOCK_AUTH_OK, NULL);
    if (!m || !postgres_mock_server_is_ready(m)) {
        Q_CHECK(false, "mock setup (relit numeric)");
        if (m) postgres_mock_server_free(m);
        return;
    }
    postgres_mock_server_set_reply_numeric(m, text);

    static const char* FMT =
        "resType est un entier = 0\n"
        "resVal est une chaîne = \"\"\n"
        "resSucces est un booléen = Faux\n"
        "\n"
        "PROCEDURE lireNumeric()\n"
        "    cnx est une sqlConnexion\n"
        "    cnx..Provider      = sqlPostgres\n"
        "    cnx..Serveur       = \"127.0.0.1:%d\"\n"
        "    cnx..Utilisateur   = \"alice\"\n"
        "    cnx..BaseDeDonnées = \"mydb\"\n"
        "    cnx..ModeTLS       = tlsDesactive\n"
        "    cnx.Ouvre()\n"
        "    req est une sqlRequête\n"
        "    req..Code = \"SELECT x\"\n"
        "    rsp est une sqlRéponse = SQLEnvoie(cnx, req)\n"
        "    resSucces = rsp..Succès\n"
        "    SI rsp..Succès ALORS\n"
        "        resType = TypeVar(rsp..Lignes[1][\"x\"])\n"
        "        resVal = rsp..Lignes[1][\"x\"]\n"
        "    FIN\n"
        "    cnx.Ferme()\n"
        "FIN\n";
    char src[2048];
    snprintf(src, sizeof(src), FMT, postgres_mock_server_port(m));

    vm_init();
    InterpretResult r = vm_interpret(src);
    Q_CHECK(r == INTERPRET_OK, "lireNumeric compile (relit numeric)");
    if (r == INTERPRET_OK) {
        vm_call_global("lireNumeric");
        Q_CHECK(lit_globale_bool("resSucces") == 1,
                "relecture numeric -> Succès = Vrai");
        Q_CHECK(lit_globale_int("resType") == OWL_TYPE_NUMERIQUE, label);
        Q_CHECK(globale_str_egale("resVal", attendu),
                "valeur numeric relue exacte");
    }
    vm_free();

    postgres_mock_server_join(m);
    postgres_mock_server_free(m);
}

static void test_extended_query_param_decimal(const char* literal,
                                              const char* attendu,
                                              const char* label) {
    PostgresMockServer* m = postgres_mock_server_start(POSTGRES_MOCK_AUTH_OK, NULL);
    if (!m || !postgres_mock_server_is_ready(m)) {
        Q_CHECK(false, "mock setup (param decimal)");
        if (m) postgres_mock_server_free(m);
        return;
    }

    static const char* FMT =
        "paramOk est un booléen = Faux\n"
        "\n"
        "PROCEDURE paramExecute()\n"
        "    cnx est une sqlConnexion\n"
        "    cnx..Provider      = sqlPostgres\n"
        "    cnx..Serveur       = \"127.0.0.1:%d\"\n"
        "    cnx..Utilisateur   = \"alice\"\n"
        "    cnx..BaseDeDonnées = \"mydb\"\n"
        "    cnx..ModeTLS       = tlsDesactive\n"
        "    cnx.Ouvre()\n"
        "    req est une sqlRequête\n"
        "    req..Code              = \"SELECT {v}\"\n"
        "    req..Paramètres[\"v\"] = %s\n"
        "    rsp est une sqlRéponse = SQLEnvoie(cnx, req)\n"
        "    paramOk = rsp..Succès\n"
        "    cnx.Ferme()\n"
        "FIN\n";
    char src[2048];
    snprintf(src, sizeof(src), FMT, postgres_mock_server_port(m), literal);

    vm_init();
    InterpretResult r = vm_interpret(src);
    Q_CHECK(r == INTERPRET_OK, "paramExecute compile (param decimal)");
    if (r == INTERPRET_OK) {
        vm_call_global("paramExecute");
        Q_CHECK(lit_globale_bool("paramOk") == 1,
                "SQLEnvoie (Postgres) param decimal -> Succès = Vrai");
    }
    vm_free();

    postgres_mock_server_join(m);
    Q_CHECK(strcmp(postgres_mock_server_last_bind_param0(m), attendu) == 0, label);
    postgres_mock_server_free(m);
}

int sql_postgres_query_self_test_run(void) {
    g_pass = 0;
    g_fail = 0;

    test_simple_query_select();
    test_extended_query_with_param();

    /*  : numerique / grand numerique / monetaire en parametre. */
    test_extended_query_param_decimal(
        "0n10.29", "10.29",
        "bind numerique 0n10.29 -> last_bind_param0 = '10.29'");
    test_extended_query_param_decimal(
        "0n12345678901234.123456", "12345678901234.123456",
        "bind grand numerique -> recu exact (aucun chiffre perdu)");
    test_extended_query_param_decimal(
        "0m10.29", "10.29",
        "bind monetaire 0m10.29 -> last_bind_param0 = '10.29'");

    /*  : relecture d'une colonne numeric en owlNumerique exact. */
    test_relit_numeric_en_numerique(
        "0.3", "0.3",
        "colonne numeric '0.3' relue -> TypeVar = owlNumerique");
    /* Valeur hors de portee d'un double IEEE 754 : prouve que le chemin
     * numeric_from_string preserve chaque chiffre, la ou un double aurait
     * derive. (Le round-trip chaine est exact ici, contrairement a une
     * valeur a zeros de fin que le numerique normalise a l'affichage.) */
    test_relit_numeric_en_numerique(
        "12345678901234.123456", "12345678901234.123456",
        "colonne numeric haute precision relue -> TypeVar = owlNumerique (aucun chiffre perdu)");

    printf("sql_postgres_query self-test: %d pass, %d fail\n", g_pass, g_fail);
    return g_fail;
}
