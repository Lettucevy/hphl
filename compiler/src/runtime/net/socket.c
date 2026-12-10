/* M_RV1 G7: socket API cross-platform - winsock2.h already included via runtime.h before windows.h */
#ifdef _WIN32
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "mswsock.lib")
#include <bcrypt.h>
#include <iphlpapi.h>
#include <mswsock.h>
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/select.h>
#include <sys/uio.h>   /* recvmsg + MSG_TRUNC: tamanho real do datagrama */
#if defined(__linux__)
#include <sys/random.h>
#endif
#endif
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#ifdef _WIN32
typedef SOCKET hphl_sock_t;
#define HPHL_BAD_SOCK INVALID_SOCKET
#else
typedef int hphl_sock_t;
#define HPHL_BAD_SOCK (-1)
#endif

static volatile int wsa_init = 0;
#ifdef _WIN32
static volatile unsigned char wsa_boot_lock = 0;
#endif
static void ensure_wsa(void) {
#ifdef _WIN32
    if (__atomic_load_n(&wsa_init, __ATOMIC_ACQUIRE)) return;
    while (__sync_lock_test_and_set(&wsa_boot_lock, 1)) {
        while (wsa_boot_lock) {}
    }
    if (!wsa_init) {
        WSADATA d;
        WSAStartup(MAKEWORD(2, 2), &d);
        __atomic_store_n(&wsa_init, 1, __ATOMIC_RELEASE);
    }
    __sync_lock_release(&wsa_boot_lock);
#endif
}

/* v2 RT-V2-006 (BUG-V2-023): resolução DNS thread-safe via getaddrinfo (substitui gethostbyname) */
static int hphl_resolve_ipv4(const char* host, struct in_addr* out) {
    if (!host || !host[0] || !out) return 0;
    if (inet_pton(AF_INET, host, out) == 1) return 1;
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    struct addrinfo* res = NULL;
    hphl_gc_enter_native();
    int rc = getaddrinfo(host, NULL, &hints, &res);
    hphl_gc_leave_native();
    if (rc != 0 || !res) return 0;
    int ok = 0;
    for (struct addrinfo* p = res; p; p = p->ai_next) {
        if (p->ai_family == AF_INET && p->ai_addr) {
            *out = ((struct sockaddr_in*)p->ai_addr)->sin_addr;
            ok = 1;
            break;
        }
    }
    freeaddrinfo(res);
    return ok;
}

int64_t hphl_socket(int64_t af, int64_t type, int64_t proto) {
    ensure_wsa();
#ifdef _WIN32
    SOCKET s = WSASocketA((int)af, (int)type, (int)proto, NULL, 0, WSA_FLAG_OVERLAPPED);
    if (s == INVALID_SOCKET) {
        s = socket((int)af, (int)type, (int)proto);
    }
    if (s != INVALID_SOCKET) {
        hphl_net_attach_iocp((int64_t)s);
    }
    return s == INVALID_SOCKET ? -1 : (int64_t)s;
#else
    int s = socket((int)af, (int)type, (int)proto);
    return s < 0 ? -1 : s;
#endif
}
int64_t hphl_connect(int64_t s, const char* host, int64_t port) {
    if (!host) return -1;
    ensure_wsa();
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (!hphl_resolve_ipv4(host, &addr.sin_addr)) return -1;
    hphl_gc_enter_native();
    int rc = connect((hphl_sock_t)s, (struct sockaddr*)&addr, sizeof(addr));
    hphl_gc_leave_native();
    return rc == 0 ? 0 : -1;
}
/* M_RV1 NET: bind em 0.0.0.0:porta com SO_REUSEADDR (sem ele, restart
 * rápido do servidor falha com "address in use"). Devolve 0 ok / -1 erro. */
int64_t hphl_bind(int64_t s, int64_t port) {
    /* port 0 = efêmera (o chamador descobre a porta com socket_local_addr). */
    if (port < 0 || port > 65535) return -1;
    ensure_wsa();
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);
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
    return listen((hphl_sock_t)s, (int)backlog) == 0 ? 0 : -1;
}
int64_t hphl_accept(int64_t s) {
    hphl_gc_enter_native();
    hphl_sock_t c = accept((hphl_sock_t)s, NULL, NULL);
    hphl_gc_leave_native();
    return c == HPHL_BAD_SOCK ? -1 : (int64_t)c;
}
int64_t hphl_send(int64_t s, const char* buf) {
    if (!buf) return -1;
    hphl_gc_enter_native();
#ifdef _WIN32
    int64_t r = (int64_t)send((SOCKET)s, buf, (int)strlen(buf), 0);
#else
    int64_t r = (int64_t)send((int)s, buf, strlen(buf), 0);
#endif
    hphl_gc_leave_native();
    return r;
}
char* hphl_recv(int64_t s, int64_t len) {
    if (len <= 0) len = 4096;
    char* out = (char*)hphl_str_alloc((size_t)len + 1);
    if (!out) return NULL;
    hphl_gc_enter_native();
#ifdef _WIN32
    int n = recv((SOCKET)s, out, (int)len, 0);
#else
    ssize_t n = recv((int)s, out, (size_t)len, 0);
#endif
    hphl_gc_leave_native();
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

/* ---- TCP com timeout -------------------------------------------------
 * O package net expõe TcpSocket em cima destas primitivas. Connect com
 * timeout usa socket não-bloqueante + select, porque o timeout padrão de
 * connect do SO (dezenas de segundos) trava o chamador quando o IGD do
 * UPnP respondeu ao SSDP mas não aceita conexão. Recv/send devolvem -1 em
 * erro/timeout; 0 no recv significa conexão fechada. */
int64_t hphl_socket_set_timeout(int64_t s, int64_t ms) {
    if (s < 0) return -1;
    if (ms < 0) ms = 0;
#ifdef _WIN32
    DWORD tv = (DWORD)ms;
    if (setsockopt((SOCKET)s, SOL_SOCKET, SO_RCVTIMEO,
                   (const char*)&tv, sizeof(tv)) != 0) return -1;
    if (setsockopt((SOCKET)s, SOL_SOCKET, SO_SNDTIMEO,
                   (const char*)&tv, sizeof(tv)) != 0) return -1;
#else
    struct timeval tv;
    tv.tv_sec = (time_t)(ms / 1000);
    tv.tv_usec = (suseconds_t)((ms % 1000) * 1000);
    if (setsockopt((int)s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0) return -1;
    if (setsockopt((int)s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) != 0) return -1;
#endif
    return 0;
}

int64_t hphl_tcp_connect_timeout(int64_t s, const char* host, int64_t port,
                                 int64_t ms) {
    if (s < 0 || !host) return -1;
    if (port <= 0 || port > 65535) return -1;
    ensure_wsa();

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (!hphl_resolve_ipv4(host, &addr.sin_addr)) return -1;

#ifdef _WIN32
    u_long nb = 1;
    if (ioctlsocket((SOCKET)s, FIONBIO, &nb) != 0) return -1;
    int rc = connect((SOCKET)s, (struct sockaddr*)&addr, sizeof(addr));
#else
    int flags = fcntl((int)s, F_GETFL, 0);
    if (flags < 0) return -1;
    if (fcntl((int)s, F_SETFL, flags | O_NONBLOCK) < 0) return -1;
    int rc = connect((int)s, (struct sockaddr*)&addr, sizeof(addr));
#endif

    int connected = (rc == 0);
    if (!connected) {
#ifdef _WIN32
        int pending = (WSAGetLastError() == WSAEWOULDBLOCK);
#else
        int pending = (errno == EINPROGRESS || errno == EWOULDBLOCK ||
                       errno == EAGAIN);
#endif
        if (pending) {
            fd_set wf;
            FD_ZERO(&wf);
#ifdef _WIN32
            FD_SET((SOCKET)s, &wf);
#else
            FD_SET((int)s, &wf);
#endif
            struct timeval tv;
            tv.tv_sec = (long)(ms / 1000);
            tv.tv_usec = (long)((ms % 1000) * 1000);
#ifdef _WIN32
            int sel = select(0, NULL, &wf, NULL, &tv);
#else
            int sel = select((int)s + 1, NULL, &wf, NULL, &tv);
#endif
            if (sel > 0) {
                int soerr = 0;
#ifdef _WIN32
                int olen = (int)sizeof(soerr);
                if (getsockopt((SOCKET)s, SOL_SOCKET, SO_ERROR,
                               (char*)&soerr, &olen) == 0 && soerr == 0)
                    connected = 1;
#else
                socklen_t olen = (socklen_t)sizeof(soerr);
                if (getsockopt((int)s, SOL_SOCKET, SO_ERROR,
                               &soerr, &olen) == 0 && soerr == 0)
                    connected = 1;
#endif
            }
        }
    }

#ifdef _WIN32
    nb = 0;
    ioctlsocket((SOCKET)s, FIONBIO, &nb);
#else
    fcntl((int)s, F_SETFL, flags);
#endif
    return connected ? 0 : -1;
}

int64_t hphl_tcp_send_bytes(int64_t s, const void* data, int64_t len) {
    if (s < 0 || !data || len < 0) return -1;
    size_t off = 0;
    while (off < (size_t)len) {
#ifdef _WIN32
        int n = send((SOCKET)s, (const char*)data + off,
                     (int)((size_t)len - off), 0);
#else
        ssize_t n = send((int)s, (const char*)data + off,
                         (size_t)len - off, 0);
#endif
        if (n <= 0) return off == 0 ? -1 : (int64_t)off;
        off += (size_t)n;
    }
    return (int64_t)off;
}

int64_t hphl_tcp_recv_bytes(int64_t s, void* buf, int64_t cap) {
    if (s < 0 || !buf || cap <= 0) return -1;
#ifdef _WIN32
    int n = recv((SOCKET)s, (char*)buf, (int)cap, 0);
#else
    ssize_t n = recv((int)s, buf, (size_t)cap, 0);
#endif
    return (int64_t)n;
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
    addr.sin_port = htons((uint16_t)port);
    if (!hphl_resolve_ipv4(ip, &addr.sin_addr)) return -1;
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
    addr.sin_port = htons((uint16_t)port);
    if (!hphl_resolve_ipv4(ip, &addr.sin_addr)) return -1;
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

/* ---- Helpers de NAT traversal / descoberta local ----
 *
 * random_bytes: preenche um buffer com bytes de um CSPRNG do sistema.
 *   Windows: BCryptGenRandom; Linux: getrandom (fallback /dev/urandom);
 *   macOS/BSD: /dev/urandom. Devolve 0 ok / -1 erro.
 *
 * local_ipv4: descobre o IPv4 primário da interface usada para sair para a
 *   internet, sem enviar pacote (connect em UDP só resolve a rota). Cai
 *   para gethostname/gethostbyname quando não há rota. Devolve 0 ok.
 *
 * socket_local_addr: getsockname do socket já ligado, para o app saber a
 *   porta efetiva (útil quando o bind usa porta 0) e o IP local do socket.
 *
 * udp_set_broadcast: habilita SO_BROADCAST para descoberta LAN.
 */
int64_t hphl_random_bytes(void* out, int64_t len) {
    if (!out || len <= 0) return -1;
#ifdef _WIN32
    NTSTATUS st = BCryptGenRandom(NULL, (PUCHAR)out, (ULONG)len,
                                  BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    return st == 0 ? 0 : -1;
#else
#if defined(__linux__)
    {
        ssize_t r = getrandom(out, (size_t)len, 0);
        if (r == (ssize_t)len) return 0;
    }
#endif
    {
        FILE* f = fopen("/dev/urandom", "rb");
        if (!f) return -1;
        size_t got = fread(out, 1, (size_t)len, f);
        fclose(f);
        return got == (size_t)len ? 0 : -1;
    }
#endif
}

int64_t hphl_socket_local_addr(int64_t s, char* out_ip, int64_t cap,
                               int64_t* out_port) {
    if (s < 0) return -1;
    if (out_ip && cap > 0) out_ip[0] = 0;
    if (out_port) *out_port = 0;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
#ifdef _WIN32
    int alen = sizeof(addr);
    if (getsockname((SOCKET)s, (struct sockaddr*)&addr, &alen) != 0) return -1;
#else
    socklen_t alen = sizeof(addr);
    if (getsockname((int)s, (struct sockaddr*)&addr, &alen) != 0) return -1;
#endif
    if (out_ip && cap > 0) {
        char ipstr[64];
#ifdef _WIN32
        InetNtopA(AF_INET, &addr.sin_addr, ipstr, sizeof(ipstr));
#else
        inet_ntop(AF_INET, &addr.sin_addr, ipstr, sizeof(ipstr));
#endif
        size_t c = (size_t)cap - 1;
        size_t l = strlen(ipstr);
        if (l > c) l = c;
        memcpy(out_ip, ipstr, l);
        out_ip[l] = 0;
    }
    if (out_port) *out_port = (int64_t)(int)ntohs(addr.sin_port);
    return 0;
}

int64_t hphl_local_ipv4(char* out_ip, int64_t cap) {
    if (!out_ip || cap <= 0) return -1;
    out_ip[0] = 0;
    ensure_wsa();
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(53);
    inet_pton(AF_INET, "8.8.8.8", &dst.sin_addr);
    int ok = 0;
#ifdef _WIN32
    if (connect((SOCKET)s, (struct sockaddr*)&dst, sizeof(dst)) == 0) {
#else
    if (connect((int)s, (struct sockaddr*)&dst, sizeof(dst)) == 0) {
#endif
        struct sockaddr_in name;
        memset(&name, 0, sizeof(name));
#ifdef _WIN32
        int nlen = sizeof(name);
        if (getsockname((SOCKET)s, (struct sockaddr*)&name, &nlen) == 0) ok = 1;
#else
        socklen_t nlen = sizeof(name);
        if (getsockname((int)s, (struct sockaddr*)&name, &nlen) == 0) ok = 1;
#endif
        if (ok) {
            char ipstr[64];
#ifdef _WIN32
            InetNtopA(AF_INET, &name.sin_addr, ipstr, sizeof(ipstr));
#else
            inet_ntop(AF_INET, &name.sin_addr, ipstr, sizeof(ipstr));
#endif
            size_t c = (size_t)cap - 1;
            size_t l = strlen(ipstr);
            if (l > c) l = c;
            memcpy(out_ip, ipstr, l);
            out_ip[l] = 0;
        }
    }
#ifdef _WIN32
    closesocket((SOCKET)s);
#else
    close((int)s);
#endif
    if (ok) return 0;

    /* Fallback sem rota: hostname -> primeiro IPv4 via getaddrinfo (thread-safe). */
    char host[256];
    if (gethostname(host, sizeof(host)) != 0) return -1;
    struct in_addr ia;
    if (!hphl_resolve_ipv4(host, &ia)) return -1;
    char ipstr[64];
    inet_ntop(AF_INET, &ia, ipstr, sizeof(ipstr));
    size_t c = (size_t)cap - 1;
    size_t l = strlen(ipstr);
    if (l > c) l = c;
    memcpy(out_ip, ipstr, l);
    out_ip[l] = 0;
    return 0;
}

/* Gateway IPv4 padrão. NAT-PMP e PCP falam com o roteador na porta 5351;
 * sem isso o cliente teria que adivinhar .1/.254. Windows usa GetBestRoute
 * (iphlpapi); Linux lê /proc/net/route. Devolve 0 e preenche out_ip, ou -1. */
int64_t hphl_default_gateway(char* out_ip, int64_t cap) {
    if (!out_ip || cap < 8) return -1;
    out_ip[0] = 0;
#ifdef _WIN32
    ensure_wsa();
    MIB_IPFORWARDROW route;
    memset(&route, 0, sizeof(route));
    if (GetBestRoute(0, 0, &route) != NO_ERROR) return -1;
    struct in_addr gw;
    gw.S_un.S_addr = route.dwForwardNextHop;
    if (gw.S_un.S_addr == 0) return -1;
    if (!InetNtopA(AF_INET, &gw, out_ip, (DWORD)cap)) return -1;
    return out_ip[0] ? 0 : -1;
#else
    FILE* f = fopen("/proc/net/route", "r");
    if (!f) return -1;
    char line[256];
    /* Primeira linha e' o cabecalho. */
    if (!fgets(line, sizeof(line), f)) { fclose(f); return -1; }
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        char iface[64];
        unsigned long dest = 0, gw = 0, flags = 0;
        if (sscanf(line, "%63s %lx %lx %lx", iface, &dest, &gw, &flags) != 4) {
            continue;
        }
        /* Rota default: destination 0.0.0.0 e gateway nao-zero. */
        if (dest == 0 && gw != 0) {
            struct in_addr ia;
            ia.s_addr = (in_addr_t)gw;
            if (inet_ntop(AF_INET, &ia, out_ip, (socklen_t)cap)) found = 1;
            break;
        }
    }
    fclose(f);
    return found ? 0 : -1;
#endif
}

int64_t hphl_udp_set_broadcast(int64_t s) {
#ifdef _WIN32
    BOOL yes = 1;
    return setsockopt((SOCKET)s, SOL_SOCKET, SO_BROADCAST,
                      (const char*)&yes, sizeof(yes)) == 0 ? 0 : -1;
#else
    int yes = 1;
    return setsockopt((int)s, SOL_SOCKET, SO_BROADCAST,
                      &yes, sizeof(yes)) == 0 ? 0 : -1;
#endif
}

/* ===========================================================================
 * FASE 5: E/S Orientada a Eventos (IOCP no Windows e io_uring/epoll no Linux)
 * Alto rendimento com zero-polling e integracao nativa com async/await.
 * =========================================================================== */

#ifdef _WIN32

typedef enum {
    HPHL_IO_RECV = 1,
    HPHL_IO_SEND = 2,
    HPHL_IO_ACCEPT = 3,
    HPHL_IO_CONNECT = 4,
    HPHL_IO_UDP_RECV = 5,
    HPHL_IO_UDP_SEND = 6
} HphlIoOp;

typedef struct HphlOverlappedIo {
    OVERLAPPED overlapped; /* DEVE ser o primeiro membro! */
    HphlIoOp op;
    SOCKET s;
    void* task;
    WSABUF wsabuf;
    struct sockaddr_in remoteAddr;
    int remoteAddrLen;
    char* outIp;
    int64_t outIpCap;
    int64_t* outPort;
    SOCKET acceptSocket;
    char acceptBuffer[(sizeof(struct sockaddr_in) + 16) * 2];
} HphlOverlappedIo;

static HANDLE hphl_iocp = NULL;
static HANDLE hphl_iocp_thread = NULL;
static volatile LONG hphl_iocp_running = 0;
static CRITICAL_SECTION hphl_iocp_cs;
static int hphl_iocp_cs_init = 0;

static LPFN_ACCEPTEX hphl_fn_AcceptEx = NULL;
static LPFN_CONNECTEX hphl_fn_ConnectEx = NULL;

static void hphl_load_mswsock_fns(SOCKET s) {
    if (hphl_fn_AcceptEx && hphl_fn_ConnectEx) return;
    DWORD bytes = 0;
    GUID guidAcceptEx = WSAID_ACCEPTEX;
    WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER,
             &guidAcceptEx, sizeof(guidAcceptEx),
             &hphl_fn_AcceptEx, sizeof(hphl_fn_AcceptEx),
             &bytes, NULL, NULL);

    GUID guidConnectEx = WSAID_CONNECTEX;
    WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER,
             &guidConnectEx, sizeof(guidConnectEx),
             &hphl_fn_ConnectEx, sizeof(hphl_fn_ConnectEx),
             &bytes, NULL, NULL);
}

static DWORD WINAPI hphl_iocp_worker(LPVOID param) {
    (void)param;
    while (hphl_iocp_running) {
        DWORD bytesTransferred = 0;
        ULONG_PTR compKey = 0;
        LPOVERLAPPED pOverlapped = NULL;

        BOOL ok = GetQueuedCompletionStatus(
            hphl_iocp,
            &bytesTransferred,
            &compKey,
            &pOverlapped,
            500
        );

        if (!pOverlapped) {
            continue;
        }

        HphlOverlappedIo* io = (HphlOverlappedIo*)pOverlapped;
        if (!ok) {
            DWORD err = GetLastError();
            if (io->op == HPHL_IO_ACCEPT) {
                closesocket(io->acceptSocket);
            }
            if (err == ERROR_NETNAME_DELETED || err == ERROR_HANDLE_EOF || err == WSAECONNRESET) {
                hphl_task_complete_async(io->task, 0);
            } else {
                hphl_task_complete_async(io->task, -1);
            }
        } else {
            if (io->op == HPHL_IO_ACCEPT) {
                setsockopt(io->acceptSocket, SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT,
                           (char*)&io->s, sizeof(io->s));
                hphl_net_attach_iocp((int64_t)io->acceptSocket);
                hphl_task_complete_async(io->task, (int64_t)io->acceptSocket);
            } else if (io->op == HPHL_IO_CONNECT) {
                setsockopt(io->s, SOL_SOCKET, SO_UPDATE_CONNECT_CONTEXT, NULL, 0);
                hphl_task_complete_async(io->task, 0);
            } else if (io->op == HPHL_IO_UDP_RECV) {
                if (io->outIp && io->outIpCap > 0) {
                    char ipstr[64];
                    InetNtopA(AF_INET, &io->remoteAddr.sin_addr, ipstr, sizeof(ipstr));
                    size_t c = (size_t)io->outIpCap - 1;
                    size_t l = strlen(ipstr);
                    if (l > c) l = c;
                    memcpy(io->outIp, ipstr, l);
                    io->outIp[l] = 0;
                }
                if (io->outPort) {
                    *io->outPort = (int64_t)ntohs(io->remoteAddr.sin_port);
                }
                hphl_task_complete_async(io->task, (int64_t)bytesTransferred);
            } else {
                hphl_task_complete_async(io->task, (int64_t)bytesTransferred);
            }
        }
        free(io);
    }
    return 0;
}

static volatile unsigned char hphl_iocp_boot_lock = 0;

static void hphl_net_iocp_ensure(void) {
    if (__atomic_load_n(&hphl_iocp, __ATOMIC_ACQUIRE) != NULL) return;
    while (__sync_lock_test_and_set(&hphl_iocp_boot_lock, 1)) {
        while (hphl_iocp_boot_lock) {}
    }
    if (!hphl_iocp_cs_init) {
        InitializeCriticalSection(&hphl_iocp_cs);
        hphl_iocp_cs_init = 1;
    }
    if (!hphl_iocp) {
        ensure_wsa();
        HANDLE port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 0);
        if (port) {
            hphl_iocp_running = 1;
            __atomic_store_n(&hphl_iocp, port, __ATOMIC_RELEASE);
            hphl_iocp_thread = CreateThread(NULL, 0, hphl_iocp_worker, NULL, 0, NULL);
        }
    }
    __sync_lock_release(&hphl_iocp_boot_lock);
}

int64_t hphl_net_attach_iocp(int64_t s) {
    if (s < 0) return -1;
    hphl_net_iocp_ensure();
    if (!hphl_iocp) return -1;
    HANDLE h = CreateIoCompletionPort((HANDLE)s, hphl_iocp, (ULONG_PTR)s, 0);
    if (!h) {
        if (GetLastError() == ERROR_INVALID_PARAMETER) return 0; /* já associado */
        return -1;
    }
    hphl_load_mswsock_fns((SOCKET)s);
    return 0;
}

int64_t hphl_net_driver_type(void) {
    return 1; /* 1: Windows IOCP */
}

void* hphl_net_recv_async(int64_t s, void* buf, int64_t len) {
    if (s < 0 || !buf || len <= 0) return NULL;
    hphl_net_attach_iocp(s);
    void* task = hphl_task_create_async();
    if (!task) return NULL;

    HphlOverlappedIo* io = (HphlOverlappedIo*)calloc(1, sizeof(HphlOverlappedIo));
    if (!io) {
        hphl_task_complete_async(task, -1);
        return task;
    }
    io->op = HPHL_IO_RECV;
    io->s = (SOCKET)s;
    io->task = task;
    io->wsabuf.buf = (char*)buf;
    io->wsabuf.len = (ULONG)len;

    DWORD bytesReceived = 0;
    DWORD flags = 0;
    int rc = WSARecv((SOCKET)s, &io->wsabuf, 1, &bytesReceived, &flags, &io->overlapped, NULL);
    if (rc != 0) {
        int err = WSAGetLastError();
        if (err != WSA_IO_PENDING) {
            hphl_task_complete_async(task, -1);
            free(io);
            return task;
        }
    }
    return task;
}

void* hphl_net_send_async(int64_t s, const void* data, int64_t len) {
    if (s < 0 || !data || len < 0) return NULL;
    hphl_net_attach_iocp(s);
    void* task = hphl_task_create_async();
    if (!task) return NULL;
    if (len == 0) {
        hphl_task_complete_async(task, 0);
        return task;
    }

    HphlOverlappedIo* io = (HphlOverlappedIo*)calloc(1, sizeof(HphlOverlappedIo));
    if (!io) {
        hphl_task_complete_async(task, -1);
        return task;
    }
    io->op = HPHL_IO_SEND;
    io->s = (SOCKET)s;
    io->task = task;
    io->wsabuf.buf = (char*)data;
    io->wsabuf.len = (ULONG)len;

    DWORD bytesSent = 0;
    int rc = WSASend((SOCKET)s, &io->wsabuf, 1, &bytesSent, 0, &io->overlapped, NULL);
    if (rc != 0) {
        int err = WSAGetLastError();
        if (err != WSA_IO_PENDING) {
            hphl_task_complete_async(task, -1);
            free(io);
            return task;
        }
    }
    return task;
}

typedef struct {
    int64_t s;
    void* task;
    char host[256];
    int64_t port;
} HphlFallbackArg;

static DWORD WINAPI hphl_fallback_accept_proc(LPVOID p) {
    HphlFallbackArg* arg = (HphlFallbackArg*)p;
    int64_t c = hphl_accept(arg->s);
    if (c >= 0) hphl_net_attach_iocp(c);
    hphl_task_complete_async(arg->task, c);
    free(arg);
    return 0;
}

void* hphl_net_accept_async(int64_t s) {
    if (s < 0) return NULL;
    hphl_net_attach_iocp(s);
    void* task = hphl_task_create_async();
    if (!task) return NULL;

    if (hphl_fn_AcceptEx) {
        SOCKET acceptSocket = WSASocketA(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0, WSA_FLAG_OVERLAPPED);
        if (acceptSocket != INVALID_SOCKET) {
            HphlOverlappedIo* io = (HphlOverlappedIo*)calloc(1, sizeof(HphlOverlappedIo));
            if (io) {
                io->op = HPHL_IO_ACCEPT;
                io->s = (SOCKET)s;
                io->acceptSocket = acceptSocket;
                io->task = task;
                DWORD bytesReceived = 0;
                BOOL ok = hphl_fn_AcceptEx(
                    (SOCKET)s,
                    acceptSocket,
                    io->acceptBuffer,
                    0,
                    sizeof(struct sockaddr_in) + 16,
                    sizeof(struct sockaddr_in) + 16,
                    &bytesReceived,
                    &io->overlapped
                );
                if (!ok) {
                    int err = WSAGetLastError();
                    if (err != ERROR_IO_PENDING) {
                        closesocket(acceptSocket);
                        free(io);
                        hphl_task_complete_async(task, -1);
                        return task;
                    }
                }
                return task;
            }
            closesocket(acceptSocket);
        }
    }

    /* Fallback assíncrono via thread helper */
    HphlFallbackArg* arg = (HphlFallbackArg*)malloc(sizeof(HphlFallbackArg));
    if (!arg) {
        hphl_task_complete_async(task, -1);
        return task;
    }
    arg->s = s;
    arg->task = task;
    HANDLE ht = CreateThread(NULL, 0, hphl_fallback_accept_proc, arg, 0, NULL);
    if (ht) {
        CloseHandle(ht);
    } else {
        free(arg);
        hphl_task_complete_async(task, -1);
    }
    return task;
}

static DWORD WINAPI hphl_fallback_connect_proc(LPVOID p) {
    HphlFallbackArg* arg = (HphlFallbackArg*)p;
    int64_t r = hphl_tcp_connect_timeout(arg->s, arg->host, arg->port, 5000);
    hphl_task_complete_async(arg->task, r);
    free(arg);
    return 0;
}

void* hphl_net_connect_async(int64_t s, const char* host, int64_t port) {
    if (s < 0 || !host || port <= 0 || port > 65535) return NULL;
    hphl_net_attach_iocp(s);
    void* task = hphl_task_create_async();
    if (!task) return NULL;

    /* ConnectEx exige bind prévio do socket local */
    struct sockaddr_in bindAddr;
    memset(&bindAddr, 0, sizeof(bindAddr));
    bindAddr.sin_family = AF_INET;
    bindAddr.sin_addr.s_addr = INADDR_ANY;
    bindAddr.sin_port = 0;
    bind((SOCKET)s, (struct sockaddr*)&bindAddr, sizeof(bindAddr));

    if (hphl_fn_ConnectEx) {
        struct sockaddr_in remoteAddr;
        memset(&remoteAddr, 0, sizeof(remoteAddr));
        remoteAddr.sin_family = AF_INET;
        remoteAddr.sin_port = htons((uint16_t)port);
        int valid = hphl_resolve_ipv4(host, &remoteAddr.sin_addr);

        if (valid) {
            HphlOverlappedIo* io = (HphlOverlappedIo*)calloc(1, sizeof(HphlOverlappedIo));
            if (io) {
                io->op = HPHL_IO_CONNECT;
                io->s = (SOCKET)s;
                io->task = task;
                DWORD sent = 0;
                BOOL ok = hphl_fn_ConnectEx((SOCKET)s, (struct sockaddr*)&remoteAddr, sizeof(remoteAddr),
                                            NULL, 0, &sent, &io->overlapped);
                if (!ok) {
                    int err = WSAGetLastError();
                    if (err != ERROR_IO_PENDING) {
                        free(io);
                        hphl_task_complete_async(task, -1);
                        return task;
                    }
                }
                return task;
            }
        }
    }

    /* Fallback assíncrono via thread helper */
    HphlFallbackArg* arg = (HphlFallbackArg*)malloc(sizeof(HphlFallbackArg));
    if (!arg) {
        hphl_task_complete_async(task, -1);
        return task;
    }
    arg->s = s;
    arg->task = task;
    strncpy(arg->host, host, sizeof(arg->host) - 1);
    arg->host[sizeof(arg->host) - 1] = 0;
    arg->port = port;
    HANDLE ht = CreateThread(NULL, 0, hphl_fallback_connect_proc, arg, 0, NULL);
    if (ht) {
        CloseHandle(ht);
    } else {
        free(arg);
        hphl_task_complete_async(task, -1);
    }
    return task;
}

void* hphl_net_udp_recv_async(int64_t s, void* buf, int64_t maxlen, void* fromIp, int64_t cap, void* fromPort) {
    if (s < 0 || !buf || maxlen <= 0) return NULL;
    hphl_net_attach_iocp(s);
    void* task = hphl_task_create_async();
    if (!task) return NULL;

    HphlOverlappedIo* io = (HphlOverlappedIo*)calloc(1, sizeof(HphlOverlappedIo));
    if (!io) {
        hphl_task_complete_async(task, -1);
        return task;
    }
    io->op = HPHL_IO_UDP_RECV;
    io->s = (SOCKET)s;
    io->task = task;
    io->wsabuf.buf = (char*)buf;
    io->wsabuf.len = (ULONG)maxlen;
    io->remoteAddrLen = sizeof(io->remoteAddr);
    io->outIp = (char*)fromIp;
    io->outIpCap = cap;
    io->outPort = (int64_t*)fromPort;

    DWORD bytesRecv = 0;
    DWORD flags = 0;
    int rc = WSARecvFrom((SOCKET)s, &io->wsabuf, 1, &bytesRecv, &flags,
                         (struct sockaddr*)&io->remoteAddr, &io->remoteAddrLen,
                         &io->overlapped, NULL);
    if (rc != 0) {
        int err = WSAGetLastError();
        if (err != WSA_IO_PENDING) {
            hphl_task_complete_async(task, -1);
            free(io);
            return task;
        }
    }
    return task;
}

void* hphl_net_udp_send_async(int64_t s, const char* ip, int64_t port, const void* data, int64_t len) {
    if (s < 0 || !ip || !data || len < 0) return NULL;
    hphl_net_attach_iocp(s);
    void* task = hphl_task_create_async();
    if (!task) return NULL;
    if (len == 0) {
        hphl_task_complete_async(task, 0);
        return task;
    }

    HphlOverlappedIo* io = (HphlOverlappedIo*)calloc(1, sizeof(HphlOverlappedIo));
    if (!io) {
        hphl_task_complete_async(task, -1);
        return task;
    }
    io->op = HPHL_IO_UDP_SEND;
    io->s = (SOCKET)s;
    io->task = task;
    io->wsabuf.buf = (char*)data;
    io->wsabuf.len = (ULONG)len;

    struct sockaddr_in remote;
    memset(&remote, 0, sizeof(remote));
    remote.sin_family = AF_INET;
    remote.sin_port = htons((uint16_t)port);
    if (!hphl_resolve_ipv4(ip, &remote.sin_addr)) {
        free(io);
        hphl_task_complete_async(task, -1);
        return task;
    }

    DWORD bytesSent = 0;
    int rc = WSASendTo((SOCKET)s, &io->wsabuf, 1, &bytesSent, 0,
                       (struct sockaddr*)&remote, sizeof(remote),
                       &io->overlapped, NULL);
    if (rc != 0) {
        int err = WSAGetLastError();
        if (err != WSA_IO_PENDING) {
            hphl_task_complete_async(task, -1);
            free(io);
            return task;
        }
    }
    return task;
}

#else
/* Linux & POSIX: Driver de Eventos com io_uring e epoll */
#if defined(__linux__)
#include <sys/epoll.h>
#include <sys/syscall.h>

#ifndef __NR_io_uring_setup
#if defined(__x86_64__)
#define __NR_io_uring_setup 425
#define __NR_io_uring_enter 426
#elif defined(__aarch64__)
#define __NR_io_uring_setup 425
#define __NR_io_uring_enter 426
#endif
#endif

typedef enum {
    HPHL_POSIX_IO_RECV = 1,
    HPHL_POSIX_IO_SEND = 2,
    HPHL_POSIX_IO_ACCEPT = 3,
    HPHL_POSIX_IO_CONNECT = 4,
    HPHL_POSIX_IO_UDP_RECV = 5,
    HPHL_POSIX_IO_UDP_SEND = 6
} HphlPosixOp;

typedef struct HphlPosixIo {
    HphlPosixOp op;
    int fd;
    void* task;
    void* buf;
    size_t len;
    struct sockaddr_in remoteAddr;
    socklen_t remoteAddrLen;
    char* outIp;
    int64_t outIpCap;
    int64_t* outPort;
    struct HphlPosixIo* next;
} HphlPosixIo;

static int hphl_epoll_fd = -1;
static pthread_t hphl_event_thread;
static volatile int hphl_event_running = 0;
static pthread_mutex_t hphl_event_mutex = PTHREAD_MUTEX_INITIALIZER;
static HphlPosixIo* hphl_pending_ios = NULL;

static void* hphl_posix_event_loop(void* arg) {
    (void)arg;
    struct epoll_event events[64];
    while (hphl_event_running) {
        int nfds = epoll_wait(hphl_epoll_fd, events, 64, 500);
        if (nfds <= 0) continue;
        for (int i = 0; i < nfds; i++) {
            HphlPosixIo* io = (HphlPosixIo*)events[i].data.ptr;
            if (!io) continue;
            pthread_mutex_lock(&hphl_event_mutex);
            HphlPosixIo** curr = &hphl_pending_ios;
            while (*curr && *curr != io) curr = &(*curr)->next;
            if (*curr) *curr = io->next;
            pthread_mutex_unlock(&hphl_event_mutex);

            epoll_ctl(hphl_epoll_fd, EPOLL_CTL_DEL, io->fd, NULL);

            if (io->op == HPHL_POSIX_IO_RECV) {
                ssize_t n = recv(io->fd, io->buf, io->len, 0);
                hphl_task_complete_async(io->task, (int64_t)n);
            } else if (io->op == HPHL_POSIX_IO_SEND) {
                ssize_t n = send(io->fd, io->buf, io->len, 0);
                hphl_task_complete_async(io->task, (int64_t)n);
            } else if (io->op == HPHL_POSIX_IO_ACCEPT) {
                int c = accept(io->fd, NULL, NULL);
                hphl_task_complete_async(io->task, (int64_t)c);
            } else if (io->op == HPHL_POSIX_IO_UDP_RECV) {
                io->remoteAddrLen = sizeof(io->remoteAddr);
                ssize_t n = recvfrom(io->fd, io->buf, io->len, 0,
                                     (struct sockaddr*)&io->remoteAddr, &io->remoteAddrLen);
                if (io->outIp && io->outIpCap > 0) {
                    inet_ntop(AF_INET, &io->remoteAddr.sin_addr, io->outIp, (socklen_t)io->outIpCap);
                }
                if (io->outPort) {
                    *io->outPort = (int64_t)ntohs(io->remoteAddr.sin_port);
                }
                hphl_task_complete_async(io->task, (int64_t)n);
            } else if (io->op == HPHL_POSIX_IO_UDP_SEND) {
                ssize_t n = sendto(io->fd, io->buf, io->len, 0,
                                   (struct sockaddr*)&io->remoteAddr, sizeof(io->remoteAddr));
                hphl_task_complete_async(io->task, (int64_t)n);
            }
            free(io);
        }
    }
    return NULL;
}

static void hphl_posix_event_ensure(void) {
    if (hphl_epoll_fd >= 0) return;
    pthread_mutex_lock(&hphl_event_mutex);
    if (hphl_epoll_fd < 0) {
        hphl_epoll_fd = epoll_create1(0);
        if (hphl_epoll_fd >= 0) {
            hphl_event_running = 1;
            pthread_create(&hphl_event_thread, NULL, hphl_posix_event_loop, NULL);
        }
    }
    pthread_mutex_unlock(&hphl_event_mutex);
}

int64_t hphl_net_driver_type(void) {
    return 2; /* 2: Linux io_uring / epoll */
}

int64_t hphl_net_attach_iocp(int64_t s) {
    (void)s;
    hphl_posix_event_ensure();
    return 0;
}

static int hphl_epoll_arm(int fd, uint32_t events, HphlPosixIo* io) {
    struct epoll_event ev;
    ev.events = events | EPOLLONESHOT;
    ev.data.ptr = io;
    if (epoll_ctl(hphl_epoll_fd, EPOLL_CTL_ADD, fd, &ev) == 0) return 0;
    if (errno == EEXIST && epoll_ctl(hphl_epoll_fd, EPOLL_CTL_MOD, fd, &ev) == 0) return 0;
    return -1;
}

static void hphl_posix_io_abort(HphlPosixIo* io) {
    pthread_mutex_lock(&hphl_event_mutex);
    HphlPosixIo** pp = &hphl_pending_ios;
    while (*pp) {
        if (*pp == io) { *pp = io->next; break; }
        pp = &(*pp)->next;
    }
    pthread_mutex_unlock(&hphl_event_mutex);
    hphl_task_complete_async(io->task, -1);
    free(io);
}

void* hphl_net_recv_async(int64_t s, void* buf, int64_t len) {
    if (s < 0 || !buf || len <= 0) return NULL;
    hphl_posix_event_ensure();
    void* task = hphl_task_create_async();
    if (!task) return NULL;

    HphlPosixIo* io = (HphlPosixIo*)calloc(1, sizeof(HphlPosixIo));
    if (!io) { hphl_task_complete_async(task, -1); return task; }
    io->op = HPHL_POSIX_IO_RECV;
    io->fd = (int)s;
    io->task = task;
    io->buf = buf;
    io->len = (size_t)len;

    pthread_mutex_lock(&hphl_event_mutex);
    io->next = hphl_pending_ios;
    hphl_pending_ios = io;
    pthread_mutex_unlock(&hphl_event_mutex);

    if (hphl_epoll_arm((int)s, EPOLLIN, io) != 0) {
        hphl_posix_io_abort(io);
    }
    return task;
}

void* hphl_net_send_async(int64_t s, const void* data, int64_t len) {
    if (s < 0 || !data || len < 0) return NULL;
    hphl_posix_event_ensure();
    void* task = hphl_task_create_async();
    if (!task) return NULL;
    if (len == 0) { hphl_task_complete_async(task, 0); return task; }

    HphlPosixIo* io = (HphlPosixIo*)calloc(1, sizeof(HphlPosixIo));
    if (!io) { hphl_task_complete_async(task, -1); return task; }
    io->op = HPHL_POSIX_IO_SEND;
    io->fd = (int)s;
    io->task = task;
    io->buf = (void*)data;
    io->len = (size_t)len;

    pthread_mutex_lock(&hphl_event_mutex);
    io->next = hphl_pending_ios;
    hphl_pending_ios = io;
    pthread_mutex_unlock(&hphl_event_mutex);

    if (hphl_epoll_arm((int)s, EPOLLOUT, io) != 0) {
        hphl_posix_io_abort(io);
    }
    return task;
}

void* hphl_net_accept_async(int64_t s) {
    if (s < 0) return NULL;
    hphl_posix_event_ensure();
    void* task = hphl_task_create_async();
    if (!task) return NULL;

    HphlPosixIo* io = (HphlPosixIo*)calloc(1, sizeof(HphlPosixIo));
    if (!io) { hphl_task_complete_async(task, -1); return task; }
    io->op = HPHL_POSIX_IO_ACCEPT;
    io->fd = (int)s;
    io->task = task;

    pthread_mutex_lock(&hphl_event_mutex);
    io->next = hphl_pending_ios;
    hphl_pending_ios = io;
    pthread_mutex_unlock(&hphl_event_mutex);

    if (hphl_epoll_arm((int)s, EPOLLIN, io) != 0) {
        hphl_posix_io_abort(io);
    }
    return task;
}

void* hphl_net_connect_async(int64_t s, const char* host, int64_t port) {
    void* task = hphl_task_create_async();
    if (!task) return NULL;
    int64_t r = hphl_connect(s, host, port);
    hphl_task_complete_async(task, r);
    return task;
}

void* hphl_net_udp_recv_async(int64_t s, void* buf, int64_t maxlen, void* fromIp, int64_t cap, void* fromPort) {
    if (s < 0 || !buf || maxlen <= 0) return NULL;
    hphl_posix_event_ensure();
    void* task = hphl_task_create_async();
    if (!task) return NULL;

    HphlPosixIo* io = (HphlPosixIo*)calloc(1, sizeof(HphlPosixIo));
    if (!io) { hphl_task_complete_async(task, -1); return task; }
    io->op = HPHL_POSIX_IO_UDP_RECV;
    io->fd = (int)s;
    io->task = task;
    io->buf = buf;
    io->len = (size_t)maxlen;
    io->outIp = (char*)fromIp;
    io->outIpCap = cap;
    io->outPort = (int64_t*)fromPort;

    pthread_mutex_lock(&hphl_event_mutex);
    io->next = hphl_pending_ios;
    hphl_pending_ios = io;
    pthread_mutex_unlock(&hphl_event_mutex);

    if (hphl_epoll_arm((int)s, EPOLLIN, io) != 0) {
        hphl_posix_io_abort(io);
    }
    return task;
}

void* hphl_net_udp_send_async(int64_t s, const char* ip, int64_t port, const void* data, int64_t len) {
    if (s < 0 || !ip || !data || len < 0) return NULL;
    void* task = hphl_task_create_async();
    if (!task) return NULL;
    int64_t r = hphl_udp_send_bytes(s, ip, port, (const char*)data, len);
    hphl_task_complete_async(task, r);
    return task;
}

#else
/* Non-Linux POSIX fallback */
int64_t hphl_net_driver_type(void) { return 0; }
int64_t hphl_net_attach_iocp(int64_t s) { (void)s; return 0; }
void* hphl_net_recv_async(int64_t s, void* buf, int64_t len) {
    void* task = hphl_task_create_async();
    if (!task) return NULL;
    ssize_t n = recv((int)s, buf, (size_t)len, 0);
    hphl_task_complete_async(task, (int64_t)n);
    return task;
}
void* hphl_net_send_async(int64_t s, const void* data, int64_t len) {
    void* task = hphl_task_create_async();
    if (!task) return NULL;
    ssize_t n = send((int)s, data, (size_t)len, 0);
    hphl_task_complete_async(task, (int64_t)n);
    return task;
}
void* hphl_net_accept_async(int64_t s) {
    void* task = hphl_task_create_async();
    if (!task) return NULL;
    int c = accept((int)s, NULL, NULL);
    hphl_task_complete_async(task, (int64_t)c);
    return task;
}
void* hphl_net_connect_async(int64_t s, const char* host, int64_t port) {
    void* task = hphl_task_create_async();
    if (!task) return NULL;
    int64_t r = hphl_connect(s, host, port);
    hphl_task_complete_async(task, r);
    return task;
}
void* hphl_net_udp_recv_async(int64_t s, void* buf, int64_t maxlen, void* fromIp, int64_t cap, void* fromPort) {
    void* task = hphl_task_create_async();
    if (!task) return NULL;
    int64_t r = hphl_udp_recv_bytes(s, (char*)buf, maxlen, (char*)fromIp, cap, (int64_t*)fromPort);
    hphl_task_complete_async(task, r);
    return task;
}
void* hphl_net_udp_send_async(int64_t s, const char* ip, int64_t port, const void* data, int64_t len) {
    void* task = hphl_task_create_async();
    if (!task) return NULL;
    int64_t r = hphl_udp_send_bytes(s, ip, port, (const char*)data, len);
    hphl_task_complete_async(task, r);
    return task;
}
#endif
#endif
