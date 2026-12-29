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
#include <stdlib.h>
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

/*  — double-free (CWE-415) du payload DataRow sur echec de croissance
 * du tableau `rows`. Dans le code vulnerable, l'ownership du payload est
 * transfere dans out->payload_slabs AVANT le realloc de `rows` ; si ce realloc
 * echoue, parse_data_row renvoie false en laissant le payload dans le slab,
 * puis le caller (drain_query_response) le free une 2e fois -> double-free.
 *
 * On ne depend pas d'un OOM reel (non deterministe, et l'overcommit Linux
 * peut l'empecher) : un point d'injection force l'echec de la croissance de
 * `rows`. L'invariant teste est l'ownership : le payload n'est retenu dans le
 * slab QUE si la row a ete ajoutee. Sur echec, payload_count doit rester 0.
 * Le double-free lui-meme (sous ASAN) n'est pas exerce directement — on
 * verifie l'invariant qui le rend impossible. */
extern void owl_postgres_query_test_force_rows_grow_fail(bool on);
extern bool owl_postgres_parse_data_row_for_test(uint8_t* payload, uint32_t plen,
                                                 OwlPostgresResult* out);

static void test_datarow_no_double_free_on_rows_grow_fail(void) {
    /* DataRow bien forme : nValues=1, value length=2 "42" (big-endian). */
    uint8_t* payload = (uint8_t*)malloc(8);
    Q_CHECK(payload != NULL, "alloc payload de test");
    if (!payload) return;
    payload[0] = 0x00; payload[1] = 0x01;              /* nValues = 1 */
    payload[2] = 0x00; payload[3] = 0x00;
    payload[4] = 0x00; payload[5] = 0x02;              /* length = 2 */
    payload[6] = '4';  payload[7] = '2';

    OwlPostgresResult r;
    owl_postgres_result_init(&r);
    r.column_count = 1;
    /* Slab pre-dimensionne : la croissance du slab reussit, c'est la
     * croissance de `rows` qu'on fait echouer. */
    r.payload_capacity = 16;
    r.payload_slabs = (uint8_t**)calloc(16, sizeof(uint8_t*));
    Q_CHECK(r.payload_slabs != NULL, "alloc slab de test");

    owl_postgres_query_test_force_rows_grow_fail(true);
    bool ok = owl_postgres_parse_data_row_for_test(payload, 8, &r);
    owl_postgres_query_test_force_rows_grow_fail(false);

    Q_CHECK(!ok, "parse_data_row renvoie false sur echec de croissance rows");
    /* Coeur du fix : aucune row ajoutee => aucun payload retenu dans le slab.
     * Vulnerable : payload_count == 1 (payload transfere puis abandonne). */
    Q_CHECK(r.row_count == 0, "aucune row ajoutee apres echec (Postgres)");
    Q_CHECK(r.payload_count == 0,
            "payload NON retenu dans le slab sur echec -> free caller unique (Postgres)");

    /* Nettoyage : on possede payload (le fix ne l'a pas transfere). On le
     * libere exactement une fois. On neutralise payload_count pour que
     * result_free ne retouche pas payload meme en code vulnerable. */
    free(payload);
    r.payload_count = 0;
    free(r.payload_slabs);
    r.payload_slabs = NULL;
    r.rows = NULL; r.row_count = 0; r.row_capacity = 0;
    owl_postgres_result_free(&r);
}

/*  — fuites memoire (CWE-401) dans parse_row_description :
 *   F9 : RowDescription repete ecrase out->columns sans free de l'ancien
 *        tableau ni de ses noms strdup'd.
 *   F12 : sur echec de lecture d'un champ, free(cols) n'inclut pas les
 *        cols[0..i-1].name deja strdup'd.
 *
 * La fuite elle-meme est fonctionnellement invisible (les deux chemins
 * renvoient la meme valeur avant/apres fix). La preuve rouge->vert est faite
 * en isole sous un allocateur de tracking (cf. notes du ticket). Les temoins
 * ci-dessous verrouillent la NON-REGRESSION fonctionnelle du fix :
 *   - le remplacement de schema donne bien le dernier 'T' recu (un fix qui
 *     libererait le mauvais tableau corromprait les noms) ;
 *   - le chemin d'erreur tronque renvoie false sans laisser de schema partiel. */
extern bool owl_postgres_parse_row_description_for_test(const uint8_t* payload,
                                                        uint32_t plen,
                                                        OwlPostgresResult* out);

typedef struct { const char* name; uint32_t oid; } RdCol;

/* Construit un payload RowDescription (i16 nFields + N champs). */
static uint32_t build_row_description(uint8_t* buf, const RdCol* cols, int ncols) {
    size_t o = 0;
    buf[o++] = (uint8_t)((ncols >> 8) & 0xFF);
    buf[o++] = (uint8_t)(ncols & 0xFF);
    for (int i = 0; i < ncols; i++) {
        size_t nlen = strlen(cols[i].name) + 1;
        memcpy(buf + o, cols[i].name, nlen); o += nlen;
        buf[o++] = 0; buf[o++] = 0; buf[o++] = 0; buf[o++] = 0;  /* tableOid */
        buf[o++] = 0; buf[o++] = 0;                              /* colNum   */
        uint32_t x = cols[i].oid;                                /* typeOid  */
        buf[o++] = (uint8_t)((x >> 24) & 0xFF); buf[o++] = (uint8_t)((x >> 16) & 0xFF);
        buf[o++] = (uint8_t)((x >>  8) & 0xFF); buf[o++] = (uint8_t)(x & 0xFF);
        buf[o++] = 0; buf[o++] = 0;                              /* typeLen  */
        buf[o++] = 0; buf[o++] = 0; buf[o++] = 0; buf[o++] = 0;  /* typeMod  */
        buf[o++] = 0; buf[o++] = 0;                              /* fmt      */
    }
    return (uint32_t)o;
}

static void test_rowdesc_repeated_schema_replaced(void) {
    uint8_t buf1[256], buf2[256];
    RdCol first[]  = { { "aa", 23 }, { "bb", 25 } };
    RdCol second[] = { { "cc", 700 } };

    OwlPostgresResult r;
    owl_postgres_result_init(&r);

    uint32_t l1 = build_row_description(buf1, first, 2);
    Q_CHECK(owl_postgres_parse_row_description_for_test(buf1, l1, &r),
            "1er RowDescription (2 colonnes) parse OK");
    Q_CHECK(r.column_count == 2, "apres 1er T : 2 colonnes");

    uint32_t l2 = build_row_description(buf2, second, 1);
    Q_CHECK(owl_postgres_parse_row_description_for_test(buf2, l2, &r),
            "2e RowDescription (1 colonne) parse OK");
    Q_CHECK(r.column_count == 1, "apres 2e T : schema remplace (1 colonne)");
    Q_CHECK(r.columns && r.columns[0].name && strcmp(r.columns[0].name, "cc") == 0,
            "schema remplace : name[0] = 'cc' (pas de corruption)");
    Q_CHECK(r.columns && r.columns[0].type_oid == 700,
            "schema remplace : oid[0] = 700");

    owl_postgres_result_free(&r);
}

static void test_rowdesc_truncated_returns_false(void) {
    /* nFields=3 annonce, mais payload coupe apres le 1er nom : la lecture
     * du 1er champ u32 (tableOid) echoue. */
    uint8_t buf[8];
    size_t o = 0;
    buf[o++] = 0x00; buf[o++] = 0x03;   /* nFields = 3 */
    buf[o++] = 'a';  buf[o++] = 0x00;   /* name[0] = "a" */

    OwlPostgresResult r;
    owl_postgres_result_init(&r);
    bool ok = owl_postgres_parse_row_description_for_test(buf, (uint32_t)o, &r);
    Q_CHECK(!ok, "RowDescription tronque -> parse renvoie false");
    Q_CHECK(r.column_count == 0, "RowDescription tronque -> aucun schema partiel");
    Q_CHECK(r.columns == NULL, "RowDescription tronque -> columns reste NULL");

    owl_postgres_result_free(&r);
}

int sql_postgres_query_self_test_run(void) {
    g_pass = 0;
    g_fail = 0;

    test_simple_query_select();
    test_extended_query_with_param();
    test_datarow_no_double_free_on_rows_grow_fail();
    test_rowdesc_repeated_schema_replaced();
    test_rowdesc_truncated_returns_false();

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
