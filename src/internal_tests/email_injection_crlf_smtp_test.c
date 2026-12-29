// SPDX-License-Identifier: AGPL-3.0-only
/* email_injection_crlf_smtp_test.c —  (audit sécurité #4, finding F2).
 *
 * Injection CRLF dans la commande SMTP sortante : les adresses Destinataire/
 * Cc/Cci et l'adresse Expediteur sont formatees directement dans la ligne de
 * commande (smtp_rcpt_array / MAIL FROM dans stdlib_email.c), sans neutraliser
 * CR/LF. Une adresse contenant "\r\n" forge une 2e ligne de commande que le
 * serveur lit comme une commande SMTP independante.
 *
 * Mini-serveur SMTP maison (calque sur net_tcp_test.c : sockets OS directs,
 * pas net_tcp.h — reste orthogonal au client sous test). Il repond assez pour
 * laisser le vrai client (EmailOuvreSession/EmailEnvoieMessage, jamais
 * mockes) completer une session normale, et compte les lignes "RCPT TO:"
 * qu'il recoit reellement sur le fil.
 *
 * Execute via `owl --self-test-net`. Gere son propre vm_init/vm_free. */

#include "../vm.h"
#include "../object.h"
#include "../table.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <windows.h>
  typedef HANDLE eicst_thread_t;
#else
  #include <pthread.h>
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  typedef pthread_t eicst_thread_t;
#endif

static int g_pass = 0;
static int g_fail = 0;

static void compte(int ok, const char* label, int ligne) {
    if (ok) g_pass++;
    else { g_fail++; fprintf(stderr, "  FAIL EMAIL-SMTP-CRLF [%s] (ligne %d)\n", label, ligne); }
}
#define CHECK(expr, label) compte((expr) ? 1 : 0, (label), __LINE__)

/* ================================================================
 * Lecture de globales OWL depuis le C (meme pattern que mqtt_connexion_test).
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

/* Nombre d'occurrences non chevauchantes d'un motif, binary-safe. */
static int compte_motif(const char* buf, size_t len, const char* motif) {
    size_t mlen = strlen(motif);
    if (mlen == 0 || len < mlen) return 0;
    int n = 0;
    for (size_t i = 0; i + mlen <= len; i++) {
        if (memcmp(buf + i, motif, mlen) == 0) n++;
    }
    return n;
}

/* ================================================================
 * Mini-serveur SMTP : accepte une connexion, repond assez pour laisser
 * une session complete se derouler, capture le transcript brut recu.
 * ================================================================ */

#define EICST_TRANSCRIPT_CAP 16384

typedef struct {
    int  port;
    int  ready;
    char transcript[EICST_TRANSCRIPT_CAP];
    size_t transcript_len;
    int  rcpt_count;    /* nb de lignes "RCPT TO:" effectivement recues */
    int  mail_from_count;
} SmtpMockCtx;

#ifdef _WIN32
typedef SOCKET eicst_sock_t;
#define EICST_INVALID INVALID_SOCKET
#else
typedef int eicst_sock_t;
#define EICST_INVALID (-1)
#endif

static void eicst_close(eicst_sock_t s) {
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}

static void eicst_capture(SmtpMockCtx* ctx, const char* data, size_t len) {
    size_t room = sizeof(ctx->transcript) - 1 - ctx->transcript_len;
    size_t cp = (len < room) ? len : room;
    if (cp > 0) {
        memcpy(ctx->transcript + ctx->transcript_len, data, cp);
        ctx->transcript_len += cp;
        ctx->transcript[ctx->transcript_len] = '\0';
    }
}

/* Lit une ligne terminee par '\n' (strip du '\r' final pour le parsing de
 * verbe, octets bruts tout de meme captures dans le transcript). Retourne la
 * longueur de la ligne parsee (sans \r\n), ou -1 sur EOF/erreur. */
static int eicst_read_line(eicst_sock_t fd, SmtpMockCtx* ctx, char* out, int cap) {
    int n = 0;
    for (;;) {
        char c;
        int r = recv(fd, &c, 1, 0);
        if (r <= 0) return (n > 0) ? n : -1;
        eicst_capture(ctx, &c, 1);
        if (c == '\n') break;
        if (n < cap - 1) out[n++] = c;
    }
    out[n] = '\0';
    if (n > 0 && out[n - 1] == '\r') { out[--n] = '\0'; }
    return n;
}

/* Lit la fin de DATA : accumule jusqu'a rencontrer "\r\n.\r\n" (terminateur
 * standard SMTP, garanti emis par smtp_send_data cote client). */
static void eicst_read_data_until_dot(eicst_sock_t fd, SmtpMockCtx* ctx) {
    char window[5] = {0};
    int wlen = 0;
    for (;;) {
        char c;
        int r = recv(fd, &c, 1, 0);
        if (r <= 0) return;
        eicst_capture(ctx, &c, 1);
        if (wlen < 5) {
            window[wlen++] = c;
        } else {
            memmove(window, window + 1, 4);
            window[4] = c;
        }
        if (wlen >= 5 && memcmp(window, "\r\n.\r\n", 5) == 0) return;
    }
}

static int eicst_starts_with_ci(const char* s, const char* prefix) {
#ifdef _WIN32
    return _strnicmp(s, prefix, strlen(prefix)) == 0;
#else
    return strncasecmp(s, prefix, strlen(prefix)) == 0;
#endif
}

#ifdef _WIN32
static DWORD WINAPI smtp_mock_thread(LPVOID arg) {
#else
static void* smtp_mock_thread(void* arg) {
#endif
    SmtpMockCtx* ctx = (SmtpMockCtx*)arg;
    ctx->ready = 0;

    eicst_sock_t srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == EICST_INVALID) return 0;
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof(one));

    struct sockaddr_in addr = {0};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port        = htons(0);
    if (bind(srv, (struct sockaddr*)&addr, sizeof(addr)) != 0) { eicst_close(srv); return 0; }

    socklen_t addrLen = sizeof(addr);
    if (getsockname(srv, (struct sockaddr*)&addr, &addrLen) != 0) { eicst_close(srv); return 0; }
    ctx->port = ntohs(addr.sin_port);

    if (listen(srv, 1) != 0) { eicst_close(srv); return 0; }
    ctx->ready = 1;

    eicst_sock_t cli = accept(srv, NULL, NULL);
    eicst_close(srv);
    if (cli == EICST_INVALID) return 0;

    /* Banniere. */
    static const char GREETING[] = "220 mock.owl.test ready\r\n";
    eicst_capture(ctx, GREETING, sizeof(GREETING) - 1);
    send(cli, GREETING, (int)(sizeof(GREETING) - 1), 0);

    char line[2048];
    for (;;) {
        int n = eicst_read_line(cli, ctx, line, (int)sizeof(line));
        if (n < 0) break;

        if (eicst_starts_with_ci(line, "QUIT")) {
            static const char R[] = "221 bye\r\n";
            send(cli, R, (int)(sizeof(R) - 1), 0);
            break;
        }
        if (eicst_starts_with_ci(line, "DATA")) {
            static const char R354[] = "354 go ahead\r\n";
            send(cli, R354, (int)(sizeof(R354) - 1), 0);
            eicst_read_data_until_dot(cli, ctx);
            static const char R250[] = "250 queued\r\n";
            send(cli, R250, (int)(sizeof(R250) - 1), 0);
            continue;
        }
        if (eicst_starts_with_ci(line, "RCPT TO:")) ctx->rcpt_count++;
        if (eicst_starts_with_ci(line, "MAIL FROM:")) ctx->mail_from_count++;
        /* Toute autre commande (EHLO/MAIL FROM/RCPT TO/ligne injectee) :
         * reponse generique 250, le serveur ne connait pas le concept de
         * refus — exactement le comportement naif qui rend l'injection
         * exploitable cote serveur reel. */
        static const char R250OK[] = "250 OK\r\n";
        send(cli, R250OK, (int)(sizeof(R250OK) - 1), 0);
    }

    eicst_close(cli);
    return 0;
}

static int spawn(eicst_thread_t* th, SmtpMockCtx* ctx) {
#ifdef _WIN32
    *th = CreateThread(NULL, 0, smtp_mock_thread, ctx, 0, NULL);
    return (*th != NULL) ? 0 : -1;
#else
    return pthread_create(th, NULL, smtp_mock_thread, ctx);
#endif
}

static void join(eicst_thread_t th) {
#ifdef _WIN32
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
#else
    pthread_join(th, NULL);
#endif
}

static int wait_ready(SmtpMockCtx* ctx, int timeout_ms) {
    int waited = 0;
    while (ctx->ready == 0 && waited < timeout_ms) {
#ifdef _WIN32
        Sleep(10);
#else
        struct timespec ts = { 0, 10 * 1000 * 1000 }; nanosleep(&ts, NULL);
#endif
        waited += 10;
    }
    return ctx->ready;
}

/* ================================================================
 * Cas A — adresse Destinataire contenant CRLF : injecte une 2e ligne
 * "RCPT TO:" independante (recipient smuggling). Rouge attendu : le
 * serveur recoit 2 commandes RCPT TO pour 1 seul destinataire fourni.
 * ================================================================ */

static void cas_destinataire_crlf_injecte_rcpt(void) {
    vm_init();

    SmtpMockCtx ctx; memset(&ctx, 0, sizeof(ctx));
    eicst_thread_t th;
    CHECK(spawn(&th, &ctx) == 0, "A_thread_demarre");
    CHECK(wait_ready(&ctx, 2000), "A_serveur_pret");
    int port = ctx.port;

    char src[1024];
    snprintf(src, sizeof(src),
        "gSess est un emailSessionSMTP\n"
        "gSess..AdresseServeur = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gOuvert est un booleen = EmailOuvreSession(gSess)\n"
        "gE est un Email\n"
        "gE..Expediteur = \"alice@example.org\"\n"
        "gAdresse est une chaine = \"bob@example.org>\" + CRLF + \"RCPT TO:<cible-injectee@evil.org\"\n"
        "gE..Destinataire = [gAdresse]\n"
        "gE..Sujet = \"Suivi\"\n"
        "gE..Message = \"Corps du message.\"\n"
        "gEnvoye est un booleen = Faux\n"
        "SI gOuvert ALORS\n"
        "    gEnvoye = EmailEnvoieMessage(gSess, gE)\n"
        "    EmailFermeSession(gSess)\n"
        "FIN\n",
        port);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "A_harnais_compile_execute");
    CHECK(lit_globale_bool("gOuvert"), "A_session_ouverte");

    join(th);

    /* Coeur du contrat : un seul destinataire fourni -> une seule commande
     * RCPT TO devrait atteindre le serveur. ROUGE tant que l'adresse n'est
     * pas neutralisee : le CRLF forge une 2e commande RCPT TO independante. */
    CHECK(ctx.rcpt_count == 1,
          "A_un_seul_rcpt_to_recu_malgre_injection_crlf_dans_destinataire");
    CHECK(compte_motif(ctx.transcript, ctx.transcript_len, "RCPT TO:<cible-injectee@evil.org>") == 0,
          "A_destinataire_injecte_absent_du_transcript_comme_commande_distincte");

    vm_free();
}

/* ================================================================
 * Cas B — adresse Expediteur contenant CRLF : injecte une ligne "RCPT TO:"
 * via la commande MAIL FROM (le destinataire legitime n'a rien a voir avec
 * la ligne injectee). Rouge attendu : 2 RCPT TO recus pour 1 destinataire
 * legitime fourni.
 * ================================================================ */

static void cas_expediteur_crlf_injecte_rcpt_via_mail_from(void) {
    vm_init();

    SmtpMockCtx ctx; memset(&ctx, 0, sizeof(ctx));
    eicst_thread_t th;
    CHECK(spawn(&th, &ctx) == 0, "B_thread_demarre");
    CHECK(wait_ready(&ctx, 2000), "B_serveur_pret");
    int port = ctx.port;

    char src[1024];
    snprintf(src, sizeof(src),
        "gSess est un emailSessionSMTP\n"
        "gSess..AdresseServeur = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gOuvert est un booleen = EmailOuvreSession(gSess)\n"
        "gE est un Email\n"
        "gExp est une chaine = \"alice@example.org>\" + CRLF + \"RCPT TO:<fantome-injecte@evil.org\"\n"
        "gE..Expediteur = gExp\n"
        "gE..Destinataire = [\"bob@example.org\"]\n"
        "gE..Sujet = \"Suivi\"\n"
        "gE..Message = \"Corps du message.\"\n"
        "gEnvoye est un booleen = Faux\n"
        "SI gOuvert ALORS\n"
        "    gEnvoye = EmailEnvoieMessage(gSess, gE)\n"
        "    EmailFermeSession(gSess)\n"
        "FIN\n",
        port);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "B_harnais_compile_execute");
    CHECK(lit_globale_bool("gOuvert"), "B_session_ouverte");

    join(th);

    /* Un seul destinataire legitime ("bob@example.org") -> une seule
     * commande RCPT TO attendue. ROUGE tant que l'adresse Expediteur n'est
     * pas neutralisee : le CRLF forge une commande RCPT TO via MAIL FROM. */
    CHECK(ctx.rcpt_count == 1,
          "B_un_seul_rcpt_to_recu_malgre_injection_crlf_dans_expediteur");
    CHECK(compte_motif(ctx.transcript, ctx.transcript_len, "RCPT TO:<fantome-injecte@evil.org>") == 0,
          "B_destinataire_fantome_absent_du_transcript");

    vm_free();
}

/* ================================================================
 * Temoin — email legitime, multi-destinataires, construit et envoye
 * normalement. Doit rester vert avant ET apres le correctif.
 * ================================================================ */

static void cas_temoin_legitime_multi_destinataires(void) {
    vm_init();

    SmtpMockCtx ctx; memset(&ctx, 0, sizeof(ctx));
    eicst_thread_t th;
    CHECK(spawn(&th, &ctx) == 0, "T_thread_demarre");
    CHECK(wait_ready(&ctx, 2000), "T_serveur_pret");
    int port = ctx.port;

    char src[1024];
    snprintf(src, sizeof(src),
        "gSess est un emailSessionSMTP\n"
        "gSess..AdresseServeur = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gOuvert est un booleen = EmailOuvreSession(gSess)\n"
        "gE est un Email\n"
        "gE..Expediteur = \"alice@example.org\"\n"
        "gE..Destinataire = [\"bob@example.org\", \"carla@example.org\"]\n"
        "gE..Cc = [\"dave@example.org\"]\n"
        "gE..Sujet = \"Reunion budgetaire\"\n"
        "gE..Message = \"Merci de confirmer votre presence.\"\n"
        "gEnvoye est un booleen = Faux\n"
        "SI gOuvert ALORS\n"
        "    gEnvoye = EmailEnvoieMessage(gSess, gE)\n"
        "    EmailFermeSession(gSess)\n"
        "FIN\n",
        port);

    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "T_harnais_compile_execute");
    CHECK(lit_globale_bool("gOuvert"), "T_session_ouverte");

    join(th);

    CHECK(lit_globale_bool("gEnvoye"), "T_envoi_reussit_sur_email_legitime");
    CHECK(ctx.mail_from_count == 1, "T_une_seule_commande_mail_from");
    CHECK(ctx.rcpt_count == 3, "T_exactement_3_rcpt_to_pour_3_destinataires_legitimes");

    vm_free();
}

int email_injection_crlf_smtp_self_test_run(void) {
    printf("== Injection CRLF commande SMTP sortante (fix/2870 F2) ==\n");

    cas_destinataire_crlf_injecte_rcpt();
    int apres_a = g_pass + g_fail;
    printf("   destinataire CRLF -> RCPT TO injecte : %d/%d\n", g_pass, apres_a);

    cas_expediteur_crlf_injecte_rcpt_via_mail_from();
    printf("   expediteur CRLF -> RCPT TO injecte via MAIL FROM : %d/%d\n",
           g_pass, g_pass + g_fail);

    cas_temoin_legitime_multi_destinataires();
    printf("   temoin legitime multi-destinataires (non-regression) : %d/%d\n",
           g_pass, g_pass + g_fail);

    printf("Injection CRLF SMTP: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
