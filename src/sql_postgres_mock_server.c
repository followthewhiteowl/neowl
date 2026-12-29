// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
#include "sql_postgres_mock_server.h"

#include "sql_postgres_wire.h"
#include "net_be_buffer.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>
#include <mbedtls/base64.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <windows.h>
  typedef HANDLE mock_thread_t;
  typedef SOCKET mock_socket_t;
  #define MOCK_CLOSESOCKET closesocket
#else
  #include <pthread.h>
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  typedef pthread_t mock_thread_t;
  typedef int mock_socket_t;
  #define MOCK_CLOSESOCKET close
#endif

struct PostgresMockServer {
    PostgresMockAuthMode auth_mode;
    char           expected_password[64];
    int            port;
    int            ready;
    mock_thread_t  thread;
    char           last_query[1024];
    char           last_password[256];
    char           last_parse_sql[1024];
    char           last_bind_param0[1024];
    int            reply_numeric;        /* 1 => repond colonne numeric au lieu de « n int4 » */
    char           reply_numeric_text[64];
};

/* ================================================================
 * Helpers : send buffer / recv exact n bytes sur socket OS direct.
 * On n'utilise PAS notre couche net_tcp ici pour rester independant
 * du client cote infra (le mock teste le client, pas l'inverse).
 * ================================================================ */

static bool sock_send_all(mock_socket_t s, const void* buf, size_t len) {
    const char* p = (const char*)buf;
    size_t total = 0;
    while (total < len) {
        int n = send(s, p + total, (int)(len - total), 0);
        if (n <= 0) return false;
        total += (size_t)n;
    }
    return true;
}

static bool sock_recv_exact(mock_socket_t s, void* buf, size_t len) {
    char* p = (char*)buf;
    size_t total = 0;
    while (total < len) {
        int n = recv(s, p + total, (int)(len - total), 0);
        if (n <= 0) return false;
        total += (size_t)n;
    }
    return true;
}

/* Envoie le contenu d'un OwlBeBuffer (write-mode) puis le free. */
static bool send_buffer_free(mock_socket_t s, OwlBeBuffer* buf) {
    bool ok = sock_send_all(s, buf->data, buf->length);
    owl_be_buffer_free(buf);
    return ok;
}

/* ================================================================
 * Script du serveur mock
 * ================================================================ */

static void mock_send_auth_ok(mock_socket_t s) {
    OwlBeBuffer out; owl_be_buffer_init(&out, 16);
    size_t off = postgres_msg_begin(&out, 'R');
    owl_be_buffer_write_u32(&out, POSTGRES_AUTH_OK);  /* sub-code 0 */
    postgres_msg_end(&out, off);
    send_buffer_free(s, &out);
}

static void mock_send_auth_cleartext(mock_socket_t s) {
    OwlBeBuffer out; owl_be_buffer_init(&out, 16);
    size_t off = postgres_msg_begin(&out, 'R');
    owl_be_buffer_write_u32(&out, POSTGRES_AUTH_CLEARTEXT_PWD);
    postgres_msg_end(&out, off);
    send_buffer_free(s, &out);
}

static void mock_send_error(mock_socket_t s, const char* msg) {
    OwlBeBuffer out; owl_be_buffer_init(&out, 64);
    size_t off = postgres_msg_begin(&out, 'E');
    /* Format ErrorResponse : [code:1 byte][value:cstring]...[0] */
    owl_be_buffer_write_u8(&out, 'S');
    owl_be_buffer_write_cstring(&out, "ERROR");
    owl_be_buffer_write_u8(&out, 'M');
    owl_be_buffer_write_cstring(&out, msg ? msg : "mock error");
    owl_be_buffer_write_u8(&out, 0);  /* terminator */
    postgres_msg_end(&out, off);
    send_buffer_free(s, &out);
}

static void mock_send_parameter_status(mock_socket_t s, const char* key, const char* val) {
    OwlBeBuffer out; owl_be_buffer_init(&out, 64);
    size_t off = postgres_msg_begin(&out, 'S');
    owl_be_buffer_write_cstring(&out, key);
    owl_be_buffer_write_cstring(&out, val);
    postgres_msg_end(&out, off);
    send_buffer_free(s, &out);
}

static void mock_send_backend_key(mock_socket_t s, int32_t pid, int32_t key) {
    OwlBeBuffer out; owl_be_buffer_init(&out, 16);
    size_t off = postgres_msg_begin(&out, 'K');
    owl_be_buffer_write_i32(&out, pid);
    owl_be_buffer_write_i32(&out, key);
    postgres_msg_end(&out, off);
    send_buffer_free(s, &out);
}

static void mock_send_ready_for_query(mock_socket_t s) {
    OwlBeBuffer out; owl_be_buffer_init(&out, 8);
    size_t off = postgres_msg_begin(&out, 'Z');
    owl_be_buffer_write_u8(&out, 'I');  /* status 'I' = idle, hors transaction */
    postgres_msg_end(&out, off);
    send_buffer_free(s, &out);
}

/* RowDescription pour 1 colonne "n" int4. */
static void mock_send_row_description_int4(mock_socket_t s) {
    OwlBeBuffer out; owl_be_buffer_init(&out, 64);
    size_t off = postgres_msg_begin(&out, 'T');
    owl_be_buffer_write_u16(&out, 1);  /* nFields = 1 */
    owl_be_buffer_write_cstring(&out, "n");
    owl_be_buffer_write_i32(&out, 0);          /* tableOid */
    owl_be_buffer_write_i16(&out, 0);          /* columnAttrNum */
    owl_be_buffer_write_i32(&out, 23);         /* dataTypeOid = INT4 */
    owl_be_buffer_write_i16(&out, 4);          /* typeLen = 4 */
    owl_be_buffer_write_i32(&out, -1);         /* typeModifier */
    owl_be_buffer_write_i16(&out, 0);          /* formatCode = 0 (text) */
    postgres_msg_end(&out, off);
    send_buffer_free(s, &out);
}

static void mock_send_data_row_int(mock_socket_t s, int value) {
    OwlBeBuffer out; owl_be_buffer_init(&out, 32);
    size_t off = postgres_msg_begin(&out, 'D');
    owl_be_buffer_write_u16(&out, 1);  /* nValues = 1 */
    char buf[16];
    int n = snprintf(buf, sizeof(buf), "%d", value);
    owl_be_buffer_write_i32(&out, n);  /* length du value bytes */
    owl_be_buffer_write_bytes(&out, buf, (size_t)n);
    postgres_msg_end(&out, off);
    send_buffer_free(s, &out);
}

/* RowDescription pour 1 colonne "x" numeric (OID 1700). */
static void mock_send_row_description_numeric(mock_socket_t s) {
    OwlBeBuffer out; owl_be_buffer_init(&out, 64);
    size_t off = postgres_msg_begin(&out, 'T');
    owl_be_buffer_write_u16(&out, 1);  /* nFields = 1 */
    owl_be_buffer_write_cstring(&out, "x");
    owl_be_buffer_write_i32(&out, 0);          /* tableOid */
    owl_be_buffer_write_i16(&out, 0);          /* columnAttrNum */
    owl_be_buffer_write_i32(&out, 1700);       /* dataTypeOid = NUMERIC */
    owl_be_buffer_write_i16(&out, -1);         /* typeLen = variable */
    owl_be_buffer_write_i32(&out, -1);         /* typeModifier */
    owl_be_buffer_write_i16(&out, 0);          /* formatCode = 0 (text) */
    postgres_msg_end(&out, off);
    send_buffer_free(s, &out);
}

static void mock_send_data_row_text(mock_socket_t s, const char* text) {
    OwlBeBuffer out; owl_be_buffer_init(&out, 32);
    size_t off = postgres_msg_begin(&out, 'D');
    owl_be_buffer_write_u16(&out, 1);  /* nValues = 1 */
    size_t n = strlen(text);
    owl_be_buffer_write_i32(&out, (int32_t)n);  /* length du value bytes */
    owl_be_buffer_write_bytes(&out, text, n);
    postgres_msg_end(&out, off);
    send_buffer_free(s, &out);
}

/* Emet le jeu RowDescription + DataRow canon selon le mode configure. */
static void mock_send_result_rows(mock_socket_t s, const PostgresMockServer* m) {
    if (m->reply_numeric) {
        mock_send_row_description_numeric(s);
        mock_send_data_row_text(s, m->reply_numeric_text);
    } else {
        mock_send_row_description_int4(s);
        mock_send_data_row_int(s, 42);
    }
}

static void mock_send_command_complete(mock_socket_t s, const char* tag) {
    OwlBeBuffer out; owl_be_buffer_init(&out, 32);
    size_t off = postgres_msg_begin(&out, 'C');
    owl_be_buffer_write_cstring(&out, tag);
    postgres_msg_end(&out, off);
    send_buffer_free(s, &out);
}

/* Lit le StartupMessage (pas de type byte, juste length+content). */
static bool mock_recv_startup(mock_socket_t s) {
    uint8_t lenBuf[4];
    if (!sock_recv_exact(s, lenBuf, 4)) return false;
    uint32_t total = ((uint32_t)lenBuf[0] << 24) | ((uint32_t)lenBuf[1] << 16)
                   | ((uint32_t)lenBuf[2] <<  8) |  (uint32_t)lenBuf[3];
    if (total < 8) return false;
    uint32_t payload_len = total - 4;
    uint8_t* payload = (uint8_t*)malloc(payload_len);
    if (!payload) return false;
    bool ok = sock_recv_exact(s, payload, payload_len);
    free(payload);
    return ok;
}

/* Lit un message PG standard (type + length + body). out_payload est
 * alloue, caller doit free. */
static bool mock_recv_msg(mock_socket_t s, char* out_type,
                           uint8_t** out_payload, uint32_t* out_payload_len) {
    uint8_t hdr[5];
    if (!sock_recv_exact(s, hdr, 5)) return false;
    char type = (char)hdr[0];
    uint32_t total = ((uint32_t)hdr[1] << 24) | ((uint32_t)hdr[2] << 16)
                   | ((uint32_t)hdr[3] <<  8) |  (uint32_t)hdr[4];
    if (total < 4) return false;
    uint32_t plen = total - 4;
    uint8_t* p = NULL;
    if (plen > 0) {
        p = (uint8_t*)malloc(plen);
        if (!p) return false;
        if (!sock_recv_exact(s, p, plen)) { free(p); return false; }
    }
    *out_type = type;
    *out_payload = p;
    *out_payload_len = plen;
    return true;
}

/* ================================================================
 * SCRAM-SHA-256 cote serveur (sous-ensemble mock)
 *
 * Secret partage = m->expected_password. Salt et iter fixes (le but
 * est d'exercer la machine d'etat du client, pas d'etre un vrai PG).
 * ================================================================ */

#define MOCK_SCRAM_SALT "mockSALT12345678"  /* 16 octets salt brut */
#define MOCK_SCRAM_ITER 4096
#define MOCK_SCRAM_SNONCE "serverNONCE0123456789"

static int mock_hmac_sha256(const uint8_t* key, size_t key_len,
                             const uint8_t* msg, size_t msg_len,
                             uint8_t out[32]) {
    const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!info) return -1;
    return mbedtls_md_hmac(info, key, key_len, msg, msg_len, out);
}

/* Envoie un AuthenticationXxx message a sous-code SASL (10/11/12) avec
 * les octets `data` en suffixe. */
static void mock_send_sasl(mock_socket_t s, uint32_t subcode,
                           const void* data, size_t data_len) {
    OwlBeBuffer out; owl_be_buffer_init(&out, 64);
    size_t off = postgres_msg_begin(&out, 'R');
    owl_be_buffer_write_u32(&out, subcode);
    if (data_len > 0) owl_be_buffer_write_bytes(&out, data, data_len);
    postgres_msg_end(&out, off);
    send_buffer_free(s, &out);
}

/* AuthenticationSASL : liste de mechanisms (cstrings) + terminator. */
static void mock_send_sasl_offer(mock_socket_t s) {
    OwlBeBuffer out; owl_be_buffer_init(&out, 64);
    size_t off = postgres_msg_begin(&out, 'R');
    owl_be_buffer_write_u32(&out, POSTGRES_AUTH_SASL);
    owl_be_buffer_write_cstring(&out, "SCRAM-SHA-256");
    owl_be_buffer_write_u8(&out, 0);  /* terminator de liste */
    postgres_msg_end(&out, off);
    send_buffer_free(s, &out);
}

/* Lit un message 'p' client (SASLInitialResponse / SASLResponse). Copie
 * le payload brut dans out (NUL-termine). Retourne la longueur, -1 si KO. */
static int mock_recv_p(mock_socket_t s, char* out, size_t out_size) {
    char type;
    uint8_t* payload = NULL; uint32_t plen = 0;
    if (!mock_recv_msg(s, &type, &payload, &plen)) return -1;
    if (type != 'p') { free(payload); return -1; }
    size_t cp = plen;
    if (cp >= out_size) cp = out_size - 1;
    if (cp > 0) memcpy(out, payload, cp);
    out[cp] = '\0';
    free(payload);
    return (int)cp;
}

/* Deroule le cote serveur SCRAM selon m->auth_mode. Renvoie true si le
 * handshake doit continuer vers ParameterStatus/ReadyForQuery (serveur
 * a envoye AuthOK), false si le flux s'arrete (client va rejeter). */
static bool mock_do_scram(PostgresMockServer* m, mock_socket_t cli) {
    mock_send_sasl_offer(cli);

    /* 1. SASLInitialResponse : mechanism cstring + i32 len + client-first. */
    char initial[1024];
    int ilen = mock_recv_p(cli, initial, sizeof(initial));
    if (ilen < 0) return false;

    /* Parse : [mechanism\0][i32 len][client-first bytes]. */
    OwlBeBuffer in; owl_be_buffer_attach_read(&in, (uint8_t*)initial, (size_t)ilen);
    const char* mech = owl_be_buffer_read_cstring(&in); (void)mech;
    int32_t cf_len = 0;
    if (!owl_be_buffer_read_i32(&in, &cf_len) || cf_len <= 0) return false;
    if (in.pos + (size_t)cf_len > in.length) return false;
    char client_first[512];
    size_t cfn = (size_t)cf_len;
    if (cfn >= sizeof(client_first)) cfn = sizeof(client_first) - 1;
    memcpy(client_first, initial + in.pos, cfn);
    client_first[cfn] = '\0';

    /* Rogue : AuthOK immediatement, sans jamais prouver le mot de passe. */
    if (m->auth_mode == POSTGRES_MOCK_SCRAM_SKIP_FINAL) {
        mock_send_auth_ok(cli);
        return true;
    }

    /* client-first-bare = client-first sans le GS2 header "n,,". */
    const char* bare = client_first;
    if (strncmp(bare, "n,,", 3) == 0) bare += 3;
    /* client nonce = apres "r=" dans le bare (dernier champ). */
    const char* rp = strstr(bare, "r=");
    if (!rp) return false;
    const char* cnonce = rp + 2;
    const char* cnonce_end = strchr(cnonce, ',');
    size_t cnonce_len = cnonce_end ? (size_t)(cnonce_end - cnonce) : strlen(cnonce);

    /* 2. server-first = "r=<cnonce><snonce>,s=<salt_b64>,i=<iter>". */
    char salt_b64[64]; size_t salt_b64_len = 0;
    mbedtls_base64_encode((unsigned char*)salt_b64, sizeof(salt_b64), &salt_b64_len,
                          (const unsigned char*)MOCK_SCRAM_SALT,
                          sizeof(MOCK_SCRAM_SALT) - 1);
    salt_b64[salt_b64_len] = '\0';
    char server_first[256];
    int sf = snprintf(server_first, sizeof(server_first),
                      "r=%.*s%s,s=%s,i=%d",
                      (int)cnonce_len, cnonce, MOCK_SCRAM_SNONCE,
                      salt_b64, MOCK_SCRAM_ITER);
    if (sf < 0 || (size_t)sf >= sizeof(server_first)) return false;
    mock_send_sasl(cli, POSTGRES_AUTH_SASL_CONTINUE, server_first, (size_t)sf);

    /* 3. SASLResponse : client-final "c=biws,r=<combined>,p=<proof>". */
    char client_final[512];
    if (mock_recv_p(cli, client_final, sizeof(client_final)) < 0) return false;
    /* client-final-without-proof = tout jusqu'a ",p=". */
    char* pp = strstr(client_final, ",p=");
    if (!pp) return false;
    size_t cf_wo_len = (size_t)(pp - client_final);

    /* AuthMessage = client-first-bare + "," + server-first + "," + cf_wo_proof. */
    char auth_msg[1536];
    int am = snprintf(auth_msg, sizeof(auth_msg), "%s,%s,%.*s",
                      bare, server_first, (int)cf_wo_len, client_final);
    if (am < 0 || (size_t)am >= sizeof(auth_msg)) return false;

    /* SaltedPassword = PBKDF2(password, salt, iter). */
    uint8_t salted[32];
    if (mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,
            (const uint8_t*)m->expected_password, strlen(m->expected_password),
            (const uint8_t*)MOCK_SCRAM_SALT, sizeof(MOCK_SCRAM_SALT) - 1,
            MOCK_SCRAM_ITER, 32, salted) != 0) return false;
    /* ServerKey = HMAC(SaltedPassword, "Server Key"). */
    uint8_t server_key[32];
    if (mock_hmac_sha256(salted, 32, (const uint8_t*)"Server Key", 10, server_key) != 0)
        return false;
    /* ServerSignature = HMAC(ServerKey, AuthMessage). */
    uint8_t server_sig[32];
    if (mock_hmac_sha256(server_key, 32, (const uint8_t*)auth_msg, (size_t)am, server_sig) != 0)
        return false;

    if (m->auth_mode == POSTGRES_MOCK_SCRAM_BAD_SIG) {
        /* Corrompt la signature : le client doit rejeter. */
        server_sig[0] ^= 0xFF;
    }

    char sig_b64[64]; size_t sig_b64_len = 0;
    mbedtls_base64_encode((unsigned char*)sig_b64, sizeof(sig_b64), &sig_b64_len,
                          server_sig, 32);
    sig_b64[sig_b64_len] = '\0';
    char server_final[128];
    int sfn = snprintf(server_final, sizeof(server_final), "v=%s", sig_b64);
    mock_send_sasl(cli, POSTGRES_AUTH_SASL_FINAL, server_final, (size_t)sfn);

    if (m->auth_mode == POSTGRES_MOCK_SCRAM_BAD_SIG) {
        /* Client va rejeter sur la verif ; inutile d'envoyer AuthOK. */
        return false;
    }
    mock_send_auth_ok(cli);
    return true;
}

/* ================================================================
 * Thread principal du mock
 * ================================================================ */

static void mock_serve_client(PostgresMockServer* m, mock_socket_t cli) {
    /* 1. StartupMessage attendu. */
    if (!mock_recv_startup(cli)) return;

    /* 2. Auth selon mode. */
    switch (m->auth_mode) {
        case POSTGRES_MOCK_AUTH_FAIL:
            mock_send_error(cli, "mock: auth failed");
            return;

        case POSTGRES_MOCK_AUTH_CLEARTEXT: {
            mock_send_auth_cleartext(cli);
            char type;
            uint8_t* payload = NULL; uint32_t plen = 0;
            if (!mock_recv_msg(cli, &type, &payload, &plen)) return;
            if (type != 'p') { free(payload); return; }
            /* payload = cstring password */
            size_t cap = sizeof(m->last_password) - 1;
            size_t cp = plen > 0 ? (plen - 1) : 0;  /* sans \0 final */
            if (cp > cap) cp = cap;
            memcpy(m->last_password, payload, cp);
            m->last_password[cp] = '\0';
            free(payload);
            if (strcmp(m->last_password, m->expected_password) != 0) {
                mock_send_error(cli, "mock: bad password");
                return;
            }
            /* Auth OK. */
            mock_send_auth_ok(cli);
            break;
        }

        case POSTGRES_MOCK_SCRAM_OK:
        case POSTGRES_MOCK_SCRAM_BAD_SIG:
        case POSTGRES_MOCK_SCRAM_SKIP_FINAL:
            if (!mock_do_scram(m, cli)) return;
            break;

        case POSTGRES_MOCK_AUTH_OK:
        default:
            mock_send_auth_ok(cli);
            break;
    }

    /* 3. ParameterStatus + BackendKeyData + ReadyForQuery. */
    mock_send_parameter_status(cli, "server_version", "16.0 (mock)");
    mock_send_parameter_status(cli, "client_encoding", "UTF8");
    mock_send_backend_key(cli, 12345, 67890);
    mock_send_ready_for_query(cli);

    /* 4. Boucle query/terminate. */
    while (1) {
        char type;
        uint8_t* payload = NULL; uint32_t plen = 0;
        if (!mock_recv_msg(cli, &type, &payload, &plen)) return;

        if (type == 'Q') {
            /* Query : payload = cstring SQL. */
            if (plen > 0) {
                size_t cap = sizeof(m->last_query) - 1;
                size_t cp = plen - 1;  /* sans \0 final */
                if (cp > cap) cp = cap;
                memcpy(m->last_query, payload, cp);
                m->last_query[cp] = '\0';
            }
            free(payload);
            /* Script canon : 1 ligne (int4 "42" ou numeric configure). */
            mock_send_result_rows(cli, m);
            mock_send_command_complete(cli, "SELECT 1");
            mock_send_ready_for_query(cli);
            continue;
        }

        if (type == 'X') {
            /* Terminate : client veut fermer. */
            free(payload);
            return;
        }

        /* Extended query : Parse 'P' | Bind 'B' | Describe 'D' | Execute 'E'
         * | Sync 'S'. On capture le SQL du Parse et le 1er param du Bind,
         * puis on repond uniquement sur Sync avec le script canon
         * (ParseComplete + BindComplete + meme RowDescription/DataRow). */
        if (type == 'P') {
            OwlBeBuffer in; owl_be_buffer_attach_read(&in, payload, plen);
            const char* stmt = owl_be_buffer_read_cstring(&in); (void)stmt;
            const char* sql  = owl_be_buffer_read_cstring(&in);
            if (sql) {
                snprintf(m->last_parse_sql, sizeof(m->last_parse_sql), "%s", sql);
            }
            free(payload);
            continue;
        }
        if (type == 'B') {
            /* Bind : portal_cstring stmt_cstring i16 nFmt [fmts] i16 nParams
             * [length:i32 + bytes] x N + i16 nResFmt [resFmts] */
            OwlBeBuffer in; owl_be_buffer_attach_read(&in, payload, plen);
            const char* portal = owl_be_buffer_read_cstring(&in); (void)portal;
            const char* stmt   = owl_be_buffer_read_cstring(&in); (void)stmt;
            uint16_t nFmt;     owl_be_buffer_read_u16(&in, &nFmt);
            for (uint16_t i = 0; i < nFmt; i++) {
                int16_t f; owl_be_buffer_read_i16(&in, &f);
            }
            uint16_t nParams;  owl_be_buffer_read_u16(&in, &nParams);
            if (nParams > 0) {
                int32_t len;
                if (owl_be_buffer_read_i32(&in, &len) && len > 0 &&
                    in.pos + (size_t)len <= in.length) {
                    size_t cp = (size_t)len;
                    if (cp >= sizeof(m->last_bind_param0)) cp = sizeof(m->last_bind_param0) - 1;
                    memcpy(m->last_bind_param0, payload + in.pos, cp);
                    m->last_bind_param0[cp] = '\0';
                }
            }
            free(payload);
            continue;
        }
        if (type == 'D' || type == 'E') {
            /* Describe / Execute : ignores, on attend Sync. */
            free(payload);
            continue;
        }
        if (type == 'S') {
            /* Sync : envoie la sequence canon. */
            free(payload);
            /* ParseComplete '1' + BindComplete '2'. */
            { OwlBeBuffer out; owl_be_buffer_init(&out, 8);
              size_t off = postgres_msg_begin(&out, '1');
              postgres_msg_end(&out, off);
              send_buffer_free(cli, &out); }
            { OwlBeBuffer out; owl_be_buffer_init(&out, 8);
              size_t off = postgres_msg_begin(&out, '2');
              postgres_msg_end(&out, off);
              send_buffer_free(cli, &out); }
            mock_send_result_rows(cli, m);
            mock_send_command_complete(cli, "SELECT 1");
            mock_send_ready_for_query(cli);
            continue;
        }

        /* Type non geres : on log et on quitte. */
        free(payload);
        return;
    }
}

#ifdef _WIN32
static DWORD WINAPI mock_thread_fn(LPVOID arg) {
#else
static void* mock_thread_fn(void* arg) {
#endif
    PostgresMockServer* m = (PostgresMockServer*)arg;
    mock_socket_t srv;
#ifdef _WIN32
    srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == INVALID_SOCKET) return 0;
#else
    srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) return NULL;
#endif

    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof(one));

    struct sockaddr_in addr = {0};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port        = htons(0);

    if (bind(srv, (struct sockaddr*)&addr, sizeof(addr)) != 0) goto cleanup;

    socklen_t alen = sizeof(addr);
    if (getsockname(srv, (struct sockaddr*)&addr, &alen) != 0) goto cleanup;
    m->port = ntohs(addr.sin_port);

    if (listen(srv, 1) != 0) goto cleanup;
    m->ready = 1;

    mock_socket_t cli;
#ifdef _WIN32
    cli = accept(srv, NULL, NULL);
    MOCK_CLOSESOCKET(srv);
    if (cli == INVALID_SOCKET) return 0;
#else
    cli = accept(srv, NULL, NULL);
    MOCK_CLOSESOCKET(srv);
    if (cli < 0) return NULL;
#endif

    mock_serve_client(m, cli);

#ifdef _WIN32
    shutdown(cli, SD_BOTH);
    MOCK_CLOSESOCKET(cli);
    return 0;
#else
    shutdown(cli, SHUT_RDWR);
    MOCK_CLOSESOCKET(cli);
    return NULL;
#endif

cleanup:
    MOCK_CLOSESOCKET(srv);
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

/* ================================================================
 * API publique
 * ================================================================ */

PostgresMockServer* postgres_mock_server_start(PostgresMockAuthMode mode,
                                    const char* expected_password) {
    PostgresMockServer* m = (PostgresMockServer*)calloc(1, sizeof(PostgresMockServer));
    if (!m) return NULL;
    m->auth_mode = mode;
    if (expected_password) {
        snprintf(m->expected_password, sizeof(m->expected_password),
                 "%s", expected_password);
    }
#ifdef _WIN32
    m->thread = CreateThread(NULL, 0, mock_thread_fn, m, 0, NULL);
    if (m->thread == NULL) { free(m); return NULL; }
#else
    if (pthread_create(&m->thread, NULL, mock_thread_fn, m) != 0) {
        free(m); return NULL;
    }
#endif
    /* Attend la disponibilité du listen (max 2s). */
    int waited = 0;
    while (!m->ready && waited < 2000) {
#ifdef _WIN32
        Sleep(10);
#else
        struct timespec ts = { 0, 10 * 1000 * 1000 }; nanosleep(&ts, NULL);
#endif
        waited += 10;
    }
    return m;
}

void postgres_mock_server_set_reply_numeric(PostgresMockServer* m, const char* text) {
    m->reply_numeric = 1;
    snprintf(m->reply_numeric_text, sizeof(m->reply_numeric_text), "%s",
             text ? text : "0");
}

int  postgres_mock_server_port(const PostgresMockServer* m) { return m->port; }
int  postgres_mock_server_is_ready(const PostgresMockServer* m) { return m->ready; }

void postgres_mock_server_join(PostgresMockServer* m) {
#ifdef _WIN32
    WaitForSingleObject(m->thread, INFINITE);
    CloseHandle(m->thread);
#else
    pthread_join(m->thread, NULL);
#endif
}

void postgres_mock_server_free(PostgresMockServer* m) {
    free(m);
}

const char* postgres_mock_server_last_query(const PostgresMockServer* m) {
    return m->last_query;
}

const char* postgres_mock_server_last_password(const PostgresMockServer* m) {
    return m->last_password;
}

const char* postgres_mock_server_last_parse_sql(const PostgresMockServer* m) {
    return m->last_parse_sql;
}

const char* postgres_mock_server_last_bind_param0(const PostgresMockServer* m) {
    return m->last_bind_param0;
}
