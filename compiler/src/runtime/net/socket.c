/* M_RV1 G7: socket API cross-platform - winsock2.h already included via runtime.h before windows.h */
#ifdef _WIN32
#pragma comment(lib, "ws2_32.lib")
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/uio.h>   /* recvmsg + MSG_TRUNC: tamanho real do datagrama */
#endif
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

static int wsa_init = 0;
static void ensure_wsa(void) {
#ifdef _WIN32
    if (!wsa_init) {
        WSADATA d; WSAStartup(MAKEWORD(2,2), &d);
        wsa_init = 1;
    }
#endif
}

int64_t hphl_socket(int64_t af, int64_t type, int64_t proto) {
    ensure_wsa();
    int s = socket((int)af, (int)type, (int)proto);
    return s < 0 ? -1 : s;
}
int64_t hphl_connect(int64_t s, const char* host, int64_t port) {
    if (!host) return -1;
    ensure_wsa();
    struct sockaddr_in addr;
    memset(&addr,0,sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((int)port);
    // try inet_pton first, then gethostbyname
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        struct hostent* he = gethostbyname(host);
        if (!he) return -1;
        memcpy(&addr.sin_addr, he->h_addr_list[0], he->h_length);
    }
    return connect((int)s, (struct sockaddr*)&addr, sizeof(addr)) == 0 ? 0 : -1;
}
/* M_RV1 NET: bind em 0.0.0.0:porta com SO_REUSEADDR (sem ele, restart
 * rápido do servidor falha com "address in use"). Devolve 0 ok / -1 erro. */
int64_t hphl_bind(int64_t s, int64_t port) {
    if (port <= 0 || port > 65535) return -1;
    ensure_wsa();
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((int)port);
#ifdef _WIN32
    {
        BOOL re = 1;
        setsockopt((SOCKET)s, SOL_SOCKET, SO_REUSEADDR, (const char*)&re,
                   sizeof(re));
    }
    if (bind((SOCKET)s, (struct sockaddr*)&addr, sizeof(addr)) != 0) return -1;
#else
    {
        int re = 1;
        setsockopt((int)s, SOL_SOCKET, SO_REUSEADDR, &re, sizeof(re));
    }
    if (bind((int)s, (struct sockaddr*)&addr, sizeof(addr)) != 0) return -1;
#endif
    return 0;
}
int64_t hphl_listen(int64_t s, int64_t backlog) {
    return listen((int)s, (int)backlog) == 0 ? 0 : -1;
}
int64_t hphl_accept(int64_t s) {
    int c = accept((int)s, NULL, NULL);
    return c < 0 ? -1 : c;
}
int64_t hphl_send(int64_t s, const char* buf) {
    if (!buf) return -1;
#ifdef _WIN32
    return send((SOCKET)s, buf, (int)strlen(buf), 0);
#else
    return send((int)s, buf, strlen(buf), 0);
#endif
}
char* hphl_recv(int64_t s, int64_t len) {
    if (len <= 0) len = 4096;
    char* out = (char*)hphl_str_alloc((size_t)len + 1);
    if (!out) return NULL;
#ifdef _WIN32
    int n = recv((SOCKET)s, out, (int)len, 0);
#else
    ssize_t n = recv((int)s, out, (size_t)len, 0);
#endif
    if (n < 0) n = 0;
    out[n] = 0;
    return out;
}
int64_t hphl_close_socket(int64_t s) {
#ifdef _WIN32
    return closesocket((SOCKET)s) == 0 ? 0 : -1;
#else
    return close((int)s) == 0 ? 0 : -1;
#endif
}

/* ---- UDP para multiplayer (snapshot/input em datagramas) ----
 * O formato de snapshot PROKIONSCENE é texto sem byte zero, então viaja
 * como string comum. Para binário futuro será preciso API com length
 * explícito (strlen quebra em \0); estes três usam strlen de propósito e
 * documentam o limite.
 *
 * udp_sendto: envia datagrama; devolve bytes enviados ou -1.
 * udp_recvfrom: recebe um datagrama; devolve "FROM <ip> <port>\n<payload>"
 *   ou string vazia quando não há nada (non-blocking) — mensagens do jogo
 *   nunca são vazias, então vazio = sem pacote. O endereço do remetente é
 *   essencial: o servidor distingue clientes por ele.
 * udp_set_nonblock: põe o socket em non-blocking (o loop do jogo não pode
 *   travar num recv); devolve 0 ok / -1 erro.
 *
 * Orçamento de MTU: datagrama prático sem fragmentação ~1400 bytes.
 * Snapshot de ~20 entidades em texto dá ~2KB — ok em loopback (MTU 64KB),
 * mas em LAN real precisa delta/fatiamento (trabalho futuro, não spike). */
int64_t hphl_udp_sendto(int64_t s, const char* ip, int64_t port, const char* data) {
    if (!ip || !data) return -1;
    if (port <= 0 || port > 65535) return -1;
    ensure_wsa();
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((int)port);
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
        struct hostent* he = gethostbyname(ip);
        if (!he) return -1;
        memcpy(&addr.sin_addr, he->h_addr_list[0], he->h_length);
    }
    size_t n = strlen(data);
#ifdef _WIN32
    int r = sendto((SOCKET)s, data, (int)n, 0, (struct sockaddr*)&addr, sizeof(addr));
#else
    ssize_t r = sendto((int)s, data, n, 0, (struct sockaddr*)&addr, sizeof(addr));
#endif
    return r < 0 ? -1 : (int64_t)r;
}

char* hphl_udp_recvfrom(int64_t s, int64_t maxlen) {
    if (maxlen <= 0) maxlen = 4096;
    if (maxlen > 65536) maxlen = 65536;
    /* payload + header "FROM ip port\n" + NUL */
    char* out = (char*)hphl_str_alloc((size_t)maxlen + 64);
    if (!out) return NULL;
    out[0] = 0;
    struct sockaddr_in from;
    memset(&from, 0, sizeof(from));
#ifdef _WIN32
    int flen = sizeof(from);
    int n = recvfrom((SOCKET)s, out + 64, (int)maxlen, 0, (struct sockaddr*)&from, &flen);
    if (n == SOCKET_ERROR) {
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK) return out; /* vazio = sem pacote */
        return out;
    }
#else
    socklen_t flen = sizeof(from);
    ssize_t n = recvfrom((int)s, out + 64, (size_t)maxlen, 0, (struct sockaddr*)&from, &flen);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return out;
        return out;
    }
#endif
    if (n < 0) n = 0;
    out[64 + n] = 0;
    char ipstr[64];
#ifdef _WIN32
    InetNtopA(AF_INET, &from.sin_addr, ipstr, sizeof(ipstr));
#else
    inet_ntop(AF_INET, &from.sin_addr, ipstr, sizeof(ipstr));
#endif
    /* header no início: "FROM ip port\n" (ip sem espaços, parse por split) */
    char head[64];
    snprintf(head, sizeof(head), "FROM %s %d\n", ipstr, (int)ntohs(from.sin_port));
    size_t hl = strlen(head);
    memmove(out, head, hl);
    memmove(out + hl, out + 64, (size_t)n + 1);
    return out;
}

int64_t hphl_udp_set_nonblock(int64_t s) {
#ifdef _WIN32
    u_long mode = 1;
    return ioctlsocket((SOCKET)s, FIONBIO, &mode) == 0 ? 0 : -1;
#else
    int flags = fcntl((int)s, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl((int)s, F_SETFL, flags | O_NONBLOCK) == 0 ? 0 : -1;
#endif
}

/* ---- UDP BINÁRIO (length explícito) ----
 *
 * As funções de texto acima usam strlen, então um payload com \0 no meio
 * é truncado no envio E no recebimento — medido: "AB\0CD" (5 bytes) chega
 * com 4. Isso não é bug do chamador, é a string C: em HP-HL não existe
 * forma de construir uma string com byte zero.
 *
 * Bit-packing de snapshot (pos 50 bits, rot 29 bits) exige byte zero no
 * meio do payload o tempo todo. Daí estas duas, que recebem/escrevem em
 * buffer do chamador com length explícito e nunca tocam em strlen.
 *
 * udp_send_bytes: envia `len` bytes de `data`. Devolve bytes enviados ou -1.
 * udp_recv_bytes: recebe UM datagrama em `buf` (capacidade `maxlen`).
 *   Devolve o número de bytes recebidos, ou 0 se não havia pacote
 *   (non-blocking). O remetente é escrito em from_ip (string C, sem
 *   \0) e from_port, para o roteamento por (ip, porta) do servidor.
 *   `-2` = datagrama maior que maxlen: o conteúdo foi descartado, mas
 *   o remetente foi preenchido, então a camada de cima ainda sabe de
 *   quem veio e pode fechar a conexão. */
int64_t hphl_udp_send_bytes(int64_t s, const char* ip, int64_t port,
                           const char* data, int64_t len) {
    if (!ip || !data || len < 0) return -1;
    if (len == 0) return 0;
    if (port <= 0 || port > 65535) return -1;
    ensure_wsa();
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((int)port);
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
        struct hostent* he = gethostbyname(ip);
        if (!he) return -1;
        memcpy(&addr.sin_addr, he->h_addr_list[0], he->h_length);
    }
#ifdef _WIN32
    int r = sendto((SOCKET)s, data, (int)len, 0, (struct sockaddr*)&addr, sizeof(addr));
#else
    ssize_t r = sendto((int)s, data, (size_t)len, 0, (struct sockaddr*)&addr, sizeof(addr));
#endif
    return r < 0 ? -1 : (int64_t)r;
}

int64_t hphl_udp_recv_bytes(int64_t s, char* buf, int64_t maxlen,
                           char* from_ip, int64_t from_ip_cap,
                           int64_t* from_port) {
    if (!buf || maxlen <= 0) return -1;
    if (from_ip && from_ip_cap > 0) from_ip[0] = 0;
    if (from_port) *from_port = 0;
    ensure_wsa();
    /* FIONREAD em socket UDP devolve o tamanho do PRÓXIMO datagrama, o que
     * permite detectar "veio maior que maxlen" antes de truncar. Sem isso o
     * contrato de -2 não era cumprível: no POSIX recvfrom trunca e devolve
     * maxlen (parece sucesso) e no Winsock dá WSAEMSGSIZE. */
    struct sockaddr_in from;
    memset(&from, 0, sizeof(from));
    int n = 0;
    int oversized = 0;
    /* Detectar "veio maior que maxlen" é diferente em cada plataforma, e
     * errar aqui é caro: marcar um datagrama BOM como grande CONSOME e
     * descarta o pacote (a camada de cima só vê ""). Nenhuma das duas
     * detecções abaixo pode acusar falso positivo.
     *
     * Não usar FIONREAD: no Winsock ele devolve o TOTAL de bytes em
     * espera, não o tamanho do próximo datagrama (medido: com 2+ datagramas
     * de 1381 bytes na fila acusava oversize e descartava todos — o
     * FramingCheck caía de 35/35 para 1/35). No Linux devolve o tamanho do
     * próximo, ou seja, a mesma chamada se comportaria de jeito diferente
     * em cada SO. */
#ifdef _WIN32
    int flen = sizeof(from);
    n = recvfrom((SOCKET)s, buf, (int)maxlen, 0, (struct sockaddr*)&from, &flen);
    if (n == SOCKET_ERROR) {
        /* WSAEMSGSIZE: o stack já consumiu e descartou o datagrama, e
         * avisa explicitamente que era grande demais. Sinal confiável. */
        if (WSAGetLastError() == WSAEMSGSIZE) {
            oversized = 1;
            n = 0;
        } else {
            return 0;  /* EWOULDBLOCK = sem pacote */
        }
    }
#else
    /* recvmsg com MSG_TRUNC devolve o tamanho REAL do datagrama mesmo
     * quando trunca (aí cabe maxlen bytes). Sinal exato, sem a ambiguidade
     * do "n == maxlen pode ter sido exatamente maxlen". */
    struct msghdr mh;
    struct iovec iov;
    iov.iov_base = buf;
    iov.iov_len = (size_t)maxlen;
    memset(&mh, 0, sizeof(mh));
    mh.msg_name = &from;
    mh.msg_namelen = sizeof(from);
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    ssize_t r = recvmsg((int)s, &mh, MSG_TRUNC);
    if (r < 0) return 0;  /* EAGAIN/EWOULDBLOCK = sem pacote */
    if (r > (ssize_t)maxlen) {
        oversized = 1;
        n = (int)maxlen;   /* o que coube no buffer */
    } else {
        n = (int)r;
    }
#endif
    if (from_ip && from_ip_cap > 0) {
        char ipstr[64];
#ifdef _WIN32
        InetNtopA(AF_INET, &from.sin_addr, ipstr, sizeof(ipstr));
#else
        inet_ntop(AF_INET, &from.sin_addr, ipstr, sizeof(ipstr));
#endif
        size_t cap = (size_t)from_ip_cap - 1;
        size_t l = strlen(ipstr);
        if (l > cap) l = cap;
        memcpy(from_ip, ipstr, l);
        from_ip[l] = 0;
    }
    if (from_port) *from_port = (int64_t)(int)ntohs(from.sin_port);
    /* -2: o remetente foi preenchido acima, então a camada de cima ainda
     * sabe de quem veio; só o conteúdo foi perdido. */
    if (oversized) return -2;
    return (int64_t)n;
}
