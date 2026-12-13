// Hayes-style AT command interpreter and online data path. Portable (host-testable).
//
// Dialling: ATDT host[:port] (default port 23), ATDSn for phonebook entry n.
// SLIP gateway: AT+SLIP (or AT+SLIP=1 to start it automatically), see gateway.c / nat.c.
// The original card's ATI0-ATI7 answers are reproduced (docs/ORIGINAL_CARD.md, "Reference values").
#include "modem.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "slip.h"
#include "uart8250.h"

enum { M_CMD, M_DIAL, M_ONLINE, M_SLIP };
enum {
    R_NONE = -1,
    R_OK = 0,
    R_CONNECT = 1,
    R_RING = 2,
    R_NOCARRIER = 3,
    R_ERROR = 4,
    R_NODIALTONE = 6,
    R_BUSY = 7,
    R_NOANSWER = 8
};

static modem_cfg_t cfg;    // live settings
static modem_cfg_t saved;  // what ATZ restores (last loaded/saved)

static int mode;
static bool connected;  // a TCP connection exists (online, or command mode after +++)
static char line[256], lastline[256];
static int linelen;
static uint32_t dial_ms;

// online-mode escape (+++ with guard time)
static uint32_t last_data_ms, plus_ms;
static int plus;

// telnet
static bool telnet_on;
static int tn_state;
static uint8_t tn_cmd;
static bool tn_last_cr;

// bytes waiting to go to the network
static uint8_t txbuf[512];
static size_t txlen;

static bool dtr_last;
static bool dcd_last, dcd_valid;

// SLIP gateway mode
static bool slip_on;  // gateway running (in M_SLIP, or command mode after +++)
static slip_dec_t sdec;
static slip_enc_t senc;
static bool s_txbusy;
static uint8_t s_rx[HAL_PKT_MAX], s_tx[HAL_PKT_MAX];
static int aux_plus;
static bool slip_after_cmd;  // ATZ with AT+SLIP=1: start the gateway after "OK"

// ------------------------------------------------------------------ output
static void out_c(char c) {
    if (hal_dte_space()) hal_dte_putc((uint8_t)c);
}
static void out_s(const char *s) {
    while (*s) out_c(*s++);
}
static void crlf(void) {
    out_c((char)cfg.sreg[3]);
    out_c((char)cfg.sreg[4]);
}
static void info(const char *s) {  // information text: CR LF text CR LF
    crlf();
    out_s(s);
    crlf();
}

static int connect_code(uint32_t baud) {
    switch (baud) {
    case 1200: return 5;
    case 2400: return 10;
    case 4800: return 11;
    case 9600: return 12;
    case 19200: return 16;
    case 38400: return 17;
    case 57600: return 18;
    case 115200: return 19;
    default: return 1;
    }
}

static void result(int rc) {
    if (rc == R_NONE || cfg.quiet) return;
    char buf[32];
    if (cfg.verbose) {
        const char *t = "ERROR";
        switch (rc) {
        case R_OK: t = "OK"; break;
        case R_CONNECT:
            if (cfg.xlevel == 0) {
                t = "CONNECT";
            } else {
                snprintf(buf, sizeof buf, "CONNECT %lu", (unsigned long)hal_dte_baud());
                t = buf;
            }
            break;
        case R_RING: t = "RING"; break;
        case R_NOCARRIER: t = "NO CARRIER"; break;
        case R_NODIALTONE: t = cfg.xlevel >= 2 ? "NO DIALTONE" : "NO CARRIER"; break;
        case R_BUSY: t = cfg.xlevel >= 3 ? "BUSY" : "NO CARRIER"; break;
        case R_NOANSWER: t = "NO ANSWER"; break;
        default: break;
        }
        info(t);
    } else {
        int code = rc;
        if (rc == R_CONNECT && cfg.xlevel) code = connect_code(hal_dte_baud());
        if (rc == R_NODIALTONE && cfg.xlevel < 2) code = R_NOCARRIER;
        if (rc == R_BUSY && cfg.xlevel < 3) code = R_NOCARRIER;
        snprintf(buf, sizeof buf, "%d", code);
        out_s(buf);
        out_c((char)cfg.sreg[3]);
    }
}

static void update_status(void) {
    bool dcd = cfg.dcd_mode == 0 ? true : (connected || slip_on);
    if (!dcd_valid || dcd != dcd_last) {
        hal_dte_status(dcd, false);
        dcd_last = dcd;
        dcd_valid = true;
    }
}

// ------------------------------------------------------------------ settings
void modem_defaults(modem_cfg_t *c) {
    memset(c, 0, sizeof *c);
    c->magic = MODEM_CFG_MAGIC;
    c->version = MODEM_CFG_VERSION;
    c->size = sizeof *c;
    c->echo = 1;
    c->verbose = 1;
    c->xlevel = 4;
    c->dcd_mode = 0;  // the original card showed DCD asserted at idle
    c->dtr_mode = 2;
    c->telnet = 2;
    c->uart_model = UART_MODEL_16550A;
    c->pace = 1;
    static const uint8_t s[] = {0, 0, 43, 13, 10, 8, 2, 50, 2, 6, 14, 95, 50};
    memcpy(c->sreg, s, sizeof s);
}

// Reset the "modem profile" part only; WiFi credentials and the phonebook survive &F.
static void factory(void) {
    modem_cfg_t d;
    modem_defaults(&d);
    memcpy(d.ssid, cfg.ssid, sizeof d.ssid);
    memcpy(d.pass, cfg.pass, sizeof d.pass);
    memcpy(d.phone, cfg.phone, sizeof d.phone);
    memcpy(d.fwd, cfg.fwd, sizeof d.fwd);
    cfg = d;
}

// ------------------------------------------------------------------ connection
static void hangup(void) {
    if (slip_on) {
        hal_gw_stop();
        slip_on = false;
        hal_dte_binary(false);
        if (mode == M_SLIP) mode = M_CMD;
    }
    if (connected || mode != M_CMD) hal_net_hangup();
    connected = false;
    mode = M_CMD;
    plus = 0;
    txlen = 0;
    update_status();
}

static void tx_byte(uint8_t b) {
    if (txlen < sizeof txbuf) txbuf[txlen++] = b;
}
static void tx_data(uint8_t b) {  // PC data -> network, with telnet escaping
    tx_byte(b);
    if (telnet_on) {
        if (b == 255) tx_byte(255);
        else if (b == '\r') tx_byte(0);
    }
}

enum { TN_DATA, TN_IAC, TN_OPT, TN_SB, TN_SB_IAC };
#define IAC 255
#define T_WILL 251
#define T_WONT 252
#define T_DO 253
#define T_DONT 254
#define T_SB 250
#define T_SE 240

static void tn_reply(uint8_t cmd, uint8_t opt) {
    tx_byte(IAC);
    tx_byte(cmd);
    tx_byte(opt);
}

// network byte -> PC, with telnet negotiation handled here
static void rx_byte(uint8_t b) {
    if (!telnet_on) {
        hal_dte_putc(b);
        return;
    }
    switch (tn_state) {
    case TN_DATA:
        if (b == IAC) {
            tn_state = TN_IAC;
        } else {
            if (!(tn_last_cr && b == 0)) hal_dte_putc(b);  // CR NUL -> CR
            tn_last_cr = (b == '\r');
        }
        break;
    case TN_IAC:
        if (b == IAC) {
            hal_dte_putc(IAC);
            tn_state = TN_DATA;
        } else if (b >= T_WILL) {
            tn_cmd = b;
            tn_state = TN_OPT;
        } else if (b == T_SB) {
            tn_state = TN_SB;
        } else {
            tn_state = TN_DATA;
        }
        break;
    case TN_OPT:
        // accept server ECHO and SUPPRESS-GO-AHEAD; refuse everything else
        if (tn_cmd == T_WILL) tn_reply((b == 1 || b == 3) ? T_DO : T_DONT, b);
        else if (tn_cmd == T_DO) tn_reply(b == 3 ? T_WILL : T_WONT, b);
        tn_state = TN_DATA;
        break;
    case TN_SB:
        if (b == IAC) tn_state = TN_SB_IAC;
        break;
    case TN_SB_IAC:
        tn_state = (b == T_SE) ? TN_DATA : TN_SB;
        break;
    }
}

// ------------------------------------------------------------------ AT commands
static int num(const char **p, bool *has) {
    int v = 0;
    bool h = false;
    while (isdigit((unsigned char)**p)) {
        v = v * 10 + (**p - '0');
        if (v > 99999) v = 99999;
        (*p)++;
        h = true;
    }
    if (has) *has = h;
    return v;
}

static void trim(char *s) {
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == ';')) s[--n] = 0;
}

static void unquote(char *dst, size_t dstlen, const char *src) {
    while (*src == ' ') src++;
    size_t n = strlen(src);
    if (n >= 2 && src[0] == '"' && src[n - 1] == '"') {
        src++;
        n -= 2;
    }
    if (n >= dstlen) n = dstlen - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

static int dial(const char *s) {
    while (*s == ' ') s++;
    if (toupper((unsigned char)*s) == 'T' || toupper((unsigned char)*s) == 'P') s++;
    while (*s == ' ') s++;
    char target[80];
    if (toupper((unsigned char)*s) == 'S') {
        s++;
        if (*s == '=') s++;
        bool has;
        int n = num(&s, &has);
        if (n >= MODEM_NPHONE || !cfg.phone[n][0]) return R_ERROR;
        snprintf(target, sizeof target, "%s", cfg.phone[n]);
    } else {
        snprintf(target, sizeof target, "%s", s);
    }
    trim(target);
    uint16_t port = 23;
    char *colon = strrchr(target, ':');
    if (colon) {
        long p = 0;
        for (char *q = colon + 1; *q; q++) {
            if (!isdigit((unsigned char)*q)) return R_ERROR;
            p = p * 10 + (*q - '0');
            if (p > 65535) return R_ERROR;
        }
        if (p == 0) return R_ERROR;
        port = (uint16_t)p;
        *colon = 0;
    }
    if (!target[0]) return R_NOCARRIER;
    char ip[20];
    if (hal_wifi_state(ip, sizeof ip) != WIFI_UP) return R_NODIALTONE;
    if (connected || slip_on) hangup();
    if (hal_net_dial(target, port) != 0) return R_NOCARRIER;
    telnet_on = cfg.telnet == 1 || (cfg.telnet == 2 && port == 23);
    tn_state = TN_DATA;
    tn_last_cr = false;
    mode = M_DIAL;
    dial_ms = hal_millis();
    return R_NONE;
}

static const char *wifi_text(int st) {
    switch (st) {
    case WIFI_UP: return "UP";
    case WIFI_JOINING: return "JOINING";
    case WIFI_FAILED: return "FAILED";
    case WIFI_NONET: return "NO NETWORK";
    case WIFI_BADAUTH: return "BAD PASSWORD";
    default: return "DOWN";
    }
}

static void show_settings(void) {
    char b[96];
    snprintf(b, sizeof b, "E%u V%u Q%u X%u &C%u &D%u", cfg.echo, cfg.verbose, cfg.quiet,
             cfg.xlevel, cfg.dcd_mode, cfg.dtr_mode);
    info(b);
    for (int i = 0; i <= 12; i++) {  // S-registers, two rows
        snprintf(b, sizeof b, "S%02d:%03u ", i, cfg.sreg[i]);
        out_s(b);
        if (i == 6 || i == 12) crlf();
    }
    char ip[20] = "";
    int st = hal_wifi_state(ip, sizeof ip);
    snprintf(b, sizeof b, "WIFI: %s %s  SSID: %s", wifi_text(st), st == WIFI_UP ? ip : "",
             cfg.ssid);
    out_s(b);
    crlf();
    snprintf(b, sizeof b, "UART: %s  PACE: %u  TELNET: %u",
             cfg.uart_model == UART_MODEL_8250 ? "8250" : "16550A", cfg.pace, cfg.telnet);
    out_s(b);
    crlf();
    snprintf(b, sizeof b, "SLIP AUTO: %u  FWD: %u %u %u %u", cfg.slip_auto, cfg.fwd[0], cfg.fwd[1],
             cfg.fwd[2], cfg.fwd[3]);
    out_s(b);
    crlf();
    for (int i = 0; i < MODEM_NPHONE; i++) {
        snprintf(b, sizeof b, "&Z%d=%s", i, cfg.phone[i]);
        out_s(b);
        crlf();
    }
}

static void slip_start(bool announce);

// AT+NAME[=value | ?]  (rest of the line)
static int extended(const char *s) {
    char name[16];
    int n = 0;
    while (*s && *s != '=' && *s != '?' && n < 15) name[n++] = (char)toupper((unsigned char)*s++);
    name[n] = 0;
    bool query = (*s == '?') || (s[0] == '=' && s[1] == '?');
    bool set = (*s == '=') && !query;
    const char *val = set ? s + 1 : "";
    char b[96];

    if (!strcmp(name, "SSID")) {
        if (set) unquote(cfg.ssid, sizeof cfg.ssid, val);
        else if (query) info(cfg.ssid);
        else return R_ERROR;
        return R_OK;
    }
    if (!strcmp(name, "PASS")) {
        if (set) unquote(cfg.pass, sizeof cfg.pass, val);
        else if (query) info(cfg.pass[0] ? "********" : "");
        else return R_ERROR;
        return R_OK;
    }
    if (!strcmp(name, "WIFI")) {
        if (query) {
            char ip[20] = "";
            int st = hal_wifi_state(ip, sizeof ip);
            snprintf(b, sizeof b, "+WIFI: %s%s%s", wifi_text(st), st == WIFI_UP ? " " : "",
                     st == WIFI_UP ? ip : "");
            info(b);
            return R_OK;
        }
        if (!cfg.ssid[0]) return R_ERROR;
        return hal_wifi_join(cfg.ssid, cfg.pass) == 0 ? R_OK : R_ERROR;
    }
    if (!strcmp(name, "SLIP")) {
        if (query) {
            snprintf(b, sizeof b, "+SLIP: %s, AUTO=%u", slip_on ? "ON" : "OFF", cfg.slip_auto);
            info(b);
            hal_gw_stats(b, sizeof b);
            info(b);
            return R_OK;
        }
        if (set) {
            const char *v = val;
            int x = num(&v, NULL);
            if (*v || x > 1) return R_ERROR;
            cfg.slip_auto = (uint8_t)x;
            return R_OK;
        }
        char ip[20];
        if (hal_wifi_state(ip, sizeof ip) != WIFI_UP) return R_NODIALTONE;
        slip_start(true);
        return R_NONE;
    }
    if (!strcmp(name, "FWD")) {
        if (query) {
            snprintf(b, sizeof b, "+FWD: 0=%u 1=%u 2=%u 3=%u", cfg.fwd[0], cfg.fwd[1], cfg.fwd[2],
                     cfg.fwd[3]);
            info(b);
            return R_OK;
        }
        if (!set) return R_ERROR;
        const char *v = val;
        bool h1, h2;
        int slot = num(&v, &h1);
        if (!h1 || *v++ != ',' || slot >= MODEM_NFWD) return R_ERROR;
        long port = num(&v, &h2);
        if (!h2 || *v || port > 65535) return R_ERROR;
        cfg.fwd[slot] = (uint16_t)port;
        if (slip_on) hal_gw_forwards(cfg.fwd, MODEM_NFWD);
        return R_OK;
    }
    if (!strcmp(name, "TELNET") || !strcmp(name, "PACE") || !strcmp(name, "UART")) {
        uint8_t *field = name[0] == 'T' ? &cfg.telnet : name[0] == 'P' ? &cfg.pace : &cfg.uart_model;
        if (query) {
            if (name[0] == 'U') snprintf(b, sizeof b, "%s", cfg.uart_model ? "16550A" : "8250");
            else snprintf(b, sizeof b, "%u", *field);
            info(b);
            return R_OK;
        }
        if (!set) return R_ERROR;
        const char *v = val;
        int x = num(&v, NULL);
        if (*v) return R_ERROR;
        if (name[0] == 'U') {
            if (x == 8250) x = UART_MODEL_8250;
            else if (x == 16550) x = UART_MODEL_16550A;
            else return R_ERROR;
        } else if (x > (name[0] == 'T' ? 2 : 1)) {
            return R_ERROR;
        }
        *field = (uint8_t)x;
        if (name[0] != 'T') hal_uart_options(cfg.uart_model, cfg.pace);
        return R_OK;
    }
    return R_ERROR;
}

static int ampersand(const char **pp) {
    const char *p = *pp;
    char c = (char)toupper((unsigned char)*p++);
    bool has;
    int n;
    int rc = R_OK;
    switch (c) {
    case 'C':
        n = num(&p, &has);
        if (n > 1) rc = R_ERROR;
        else cfg.dcd_mode = (uint8_t)n;
        update_status();
        break;
    case 'D':
        n = num(&p, &has);
        if (n > 3) rc = R_ERROR;
        else cfg.dtr_mode = (uint8_t)(n == 3 ? 2 : n);
        break;
    case 'F':
        num(&p, &has);
        factory();
        hal_uart_options(cfg.uart_model, cfg.pace);
        update_status();
        break;
    case 'W':
        num(&p, &has);
        cfg.magic = MODEM_CFG_MAGIC;
        cfg.version = MODEM_CFG_VERSION;
        cfg.size = sizeof cfg;
        hal_save_config(&cfg);
        saved = cfg;
        break;
    case 'V':
        num(&p, &has);
        show_settings();
        break;
    case 'Z':
        n = num(&p, &has);
        if (n >= MODEM_NPHONE) return R_ERROR;
        if (*p == '?') {
            info(cfg.phone[n]);
            p++;
        } else if (*p == '=') {
            char tmp[64];
            unquote(tmp, sizeof tmp, p + 1);
            trim(tmp);
            memcpy(cfg.phone[n], tmp, sizeof tmp);
            p += strlen(p);
        } else {
            rc = R_ERROR;
        }
        break;
    case 'B': case 'G': case 'J': case 'K': case 'L': case 'M': case 'P': case 'Q':
    case 'R': case 'S': case 'T': case 'X': case 'Y':
        num(&p, &has);  // accepted and ignored
        break;
    default:
        rc = R_ERROR;
    }
    *pp = p;
    return rc;
}

static void execute(const char *s) {  // s = text after "AT"
    int rc = R_OK;
    bool has;
    int n;
    while (*s && rc == R_OK) {
        char c = (char)toupper((unsigned char)*s++);
        switch (c) {
        case ' ':
            break;
        case 'A':  // answer: no incoming calls yet
            hangup();
            rc = R_NOCARRIER;
            s += strlen(s);
            break;
        case 'D':
            rc = dial(s);
            s += strlen(s);
            if (rc == R_NONE) return;  // result comes later
            break;
        case 'E':
            n = num(&s, &has);
            if (n > 1) rc = R_ERROR;
            else cfg.echo = (uint8_t)n;
            break;
        case 'H':
            num(&s, &has);
            hangup();
            break;
        case 'I':
            n = num(&s, &has);
            // ATI0-7 answers of the original Compaq/Hayes card
            switch (n) {
            case 0: info("139"); break;
            case 1: info("000"); break;
            case 3: info("04-00001-13"); break;
            case 4: info("000"); break;
            case 2: case 5: case 6: case 7: break;
            case 8: info("Compaq Portable III WiFi modem, firmware " FW_VERSION); break;
            case 9: {
                char b[160];
                hal_bus_stats(b, sizeof b);
                info(b);
                hal_gw_stats(b, sizeof b);
                info(b);
                break;
            }
            default: rc = R_ERROR;
            }
            break;
        case 'O':
            num(&s, &has);
            if (slip_on) {
                slip_start(true);
                return;
            } else if (!connected) {
                rc = R_NOCARRIER;
            } else {
                mode = M_ONLINE;
                last_data_ms = hal_millis();
                result(R_CONNECT);
                return;
            }
            break;
        case 'Q':
            n = num(&s, &has);
            if (n > 1) rc = R_ERROR;
            else cfg.quiet = (uint8_t)n;
            break;
        case 'S': {
            n = num(&s, &has);
            if (!has || n >= MODEM_NSREG) {
                rc = R_ERROR;
            } else if (*s == '=') {
                s++;
                int v = num(&s, &has);
                if (v > 255) rc = R_ERROR;
                else cfg.sreg[n] = (uint8_t)v;
            } else if (*s == '?') {
                s++;
                char b[8];
                snprintf(b, sizeof b, "%03u", cfg.sreg[n]);
                info(b);
            } else {
                rc = R_ERROR;
            }
            break;
        }
        case 'V':
            n = num(&s, &has);
            if (n > 1) rc = R_ERROR;
            else cfg.verbose = (uint8_t)n;
            break;
        case 'X':
            n = num(&s, &has);
            if (n > 4) rc = R_ERROR;
            else cfg.xlevel = (uint8_t)n;
            break;
        case 'Z':
            num(&s, &has);
            hangup();
            cfg = saved;
            hal_uart_options(cfg.uart_model, cfg.pace);
            update_status();
            slip_after_cmd = cfg.slip_auto;
            break;
        case '&':
            rc = ampersand(&s);
            break;
        case '+':
            rc = extended(s);
            s += strlen(s);
            if (rc == R_NONE) return;  // AT+SLIP: CONNECT already sent
            break;
        case 'B': case 'C': case 'L': case 'M': case 'N': case 'P': case 'T': case 'W': case 'Y':
            num(&s, &has);  // accepted and ignored (speaker, pulse/tone, ...)
            break;
        default:
            rc = R_ERROR;
        }
    }
    result(rc);
    if (slip_after_cmd) {
        slip_after_cmd = false;
        if (rc == R_OK) slip_start(false);
    }
}

static void run_line(const char *l) {
    // the line must start with AT (any case)
    if ((l[0] == 'A' || l[0] == 'a') && (l[1] == 'T' || l[1] == 't')) {
        snprintf(lastline, sizeof lastline, "%s", l);
        execute(l + 2);
    }
}

static void command_char(uint8_t c) {
    if (c == cfg.sreg[3]) {  // CR
        if (cfg.echo) out_c((char)c);
        line[linelen] = 0;
        linelen = 0;
        run_line(line);
        return;
    }
    if (c == '\n') return;
    if (c == cfg.sreg[5] || c == 0x7F) {  // backspace
        if (linelen) {
            linelen--;
            if (cfg.echo) out_s("\b \b");
        }
        return;
    }
    if (cfg.echo) out_c((char)c);
    // "A/" repeats the last command immediately
    if (c == '/' && linelen == 1 && (line[0] == 'A' || line[0] == 'a')) {
        linelen = 0;
        if (cfg.echo) crlf();
        if (lastline[0]) execute(lastline + 2);
        return;
    }
    // hunt for "AT": ignore anything before it, restart if 'A' isn't followed by 'T'
    if (linelen == 1 && c != 'T' && c != 't') linelen = 0;
    if (linelen == 0 && c != 'A' && c != 'a') return;
    if (linelen < (int)sizeof line - 1) line[linelen++] = (char)c;
}

// ------------------------------------------------------------------ main loop
void modem_init(const modem_cfg_t *c) {
    cfg = *c;
    saved = *c;
    mode = M_CMD;
    connected = false;
    linelen = 0;
    lastline[0] = 0;
    txlen = 0;
    plus = 0;
    dcd_valid = false;
    dtr_last = hal_dte_dtr();
    slip_on = false;
    slip_after_cmd = false;
    hal_dte_binary(false);
    hal_uart_options(cfg.uart_model, cfg.pace);
    update_status();
    if (cfg.ssid[0]) hal_wifi_join(cfg.ssid, cfg.pass);
    if (cfg.slip_auto) slip_start(false);
}

// ------------------------------------------------------------------ +++ escape
// Used online and in SLIP mode. In SLIP mode it can't be confused with data:
// ktcp starts every frame with END (0xC0), so after a 1 s gap the next byte is never '+'.
static void slip_in(uint8_t c) {
    size_t n = slip_dec(&sdec, c);
    if (n) hal_gw_send(s_rx, n);
}

static void flush_plus(void) {
    for (; plus > 0; plus--) {
        if (mode == M_SLIP) slip_in(cfg.sreg[2]);
        else tx_data(cfg.sreg[2]);
    }
}

static uint32_t guard_ms(void) { return (uint32_t)cfg.sreg[12] * 20; }  // S12 is in 1/50 s

// Is c part of a possible escape? (Then the caller must not pass it on yet.)
static bool escape_char(int c, uint32_t now) {
    uint8_t esc = cfg.sreg[2];
    if (esc < 128 && c == esc && plus < 3 &&
        (plus ? (now - plus_ms) < guard_ms() : (now - last_data_ms) >= guard_ms())) {
        plus++;
        plus_ms = now;
        return true;
    }
    return false;
}

// Call every poll: true once "+++" was followed by the guard time.
static bool escape_done(uint32_t now) {
    if (plus && (now - plus_ms) >= guard_ms()) {
        if (plus == 3) {
            plus = 0;
            return true;
        }
        flush_plus();
        last_data_ms = now;
    }
    return false;
}

// ------------------------------------------------------------------ SLIP gateway mode
// The PC's serial port carries SLIP frames; each IP packet goes to the gateway
// (NAT to WiFi). Leave with +++ (guard time) from the PC or "+++" typed on USB;
// ATO resumes, ATH stops the gateway. DTR is ignored here: ELKS's ktcp doesn't
// manage it, and a script that sends AT+SLIP may close the port (dropping DTR).
static void slip_start(bool announce) {
    if (connected) hangup();
    if (announce) result(R_CONNECT);
    if (!slip_on) {
        hal_gw_start();
        hal_gw_forwards(cfg.fwd, MODEM_NFWD);
        slip_on = true;
    }
    slip_dec_init(&sdec, s_rx, sizeof s_rx);
    s_txbusy = false;
    mode = M_SLIP;
    plus = 0;
    aux_plus = 0;
    last_data_ms = hal_millis();
    hal_dte_binary(true);
    update_status();
}

static void slip_leave(void) {  // to command mode; the gateway keeps its connections
    mode = M_CMD;
    plus = 0;
    linelen = 0;
    s_txbusy = false;  // a half-sent frame is simply dropped by ELKS
    hal_dte_binary(false);
    result(R_OK);
}

static void slip_poll(uint32_t now) {
    // gateway -> PC
    while (hal_dte_space() > 0) {
        if (!s_txbusy) {
            size_t n = hal_gw_recv(s_tx, sizeof s_tx);
            if (!n) break;
            slip_enc_start(&senc, s_tx, n);
            s_txbusy = true;
        }
        int b = slip_enc_next(&senc);
        if (b < 0) {
            s_txbusy = false;
            continue;
        }
        hal_dte_putc((uint8_t)b);
    }

    // PC -> gateway
    for (int i = 0; i < 4096; i++) {
        int c = hal_dte_getc();
        if (c < 0) break;
        if (escape_char(c, now)) continue;
        flush_plus();
        slip_in((uint8_t)c);
        last_data_ms = now;
    }
    if (escape_done(now)) {
        slip_leave();
        return;
    }

    // USB status console: Enter shows statistics, +++ leaves SLIP mode
    int c;
    while ((c = hal_aux_getc()) >= 0) {
        if (c == '+') {
            if (++aux_plus == 3) {
                slip_leave();
                return;
            }
            continue;
        }
        aux_plus = 0;
        if (c == '\r') {
            char b[160];
            hal_gw_stats(b, sizeof b);
            hal_aux_puts(b);
            hal_aux_puts("\r\n(SLIP mode; type +++ here to return to AT commands)\r\n");
        }
    }
}

static void online_poll(uint32_t now) {
    // network -> PC
    size_t space = hal_dte_space();
    if (space > 2) {
        uint8_t buf[256];
        size_t want = space - 2 < sizeof buf ? space - 2 : sizeof buf;
        if (txlen > sizeof txbuf - 16) want = 0;  // leave room for telnet replies
        int n = want ? hal_net_recv(buf, want) : 0;
        for (int i = 0; i < n; i++) rx_byte(buf[i]);
    }

    // PC -> network, watching for the +++ escape
    while (txlen < sizeof txbuf - 8) {
        int c = hal_dte_getc();
        if (c < 0) break;
        if (escape_char(c, now)) continue;
        flush_plus();
        tx_data((uint8_t)c);
        last_data_ms = now;
    }
    if (escape_done(now)) {  // back to command mode, connection stays up
        mode = M_CMD;
        linelen = 0;
        result(R_OK);
    }
}

void modem_poll(void) {
    uint32_t now = hal_millis();

    if (hal_dte_reset_seen()) {  // PC was reset: behave like power-on
        hangup();
        cfg = saved;
        hal_uart_options(cfg.uart_model, cfg.pace);
        linelen = 0;
        update_status();
        if (cfg.slip_auto) slip_start(false);
    }

    bool dtr = hal_dte_dtr();
    if (dtr_last && !dtr) {
        if (cfg.dtr_mode == 2 && (connected || mode == M_DIAL)) {
            bool was = connected || mode != M_CMD;
            hangup();
            if (was) result(R_NOCARRIER);
        } else if (cfg.dtr_mode == 1 && mode == M_ONLINE) {
            mode = M_CMD;
            result(R_OK);
        }
    }
    dtr_last = dtr;

    switch (mode) {
    case M_CMD: {
        int c;
        while (mode == M_CMD && (c = hal_dte_getc()) >= 0) command_char((uint8_t)c);
        break;
    }
    case M_DIAL: {
        int st = hal_net_state();
        if (st == NET_CONNECTED) {
            connected = true;
            mode = M_ONLINE;
            last_data_ms = now;
            plus = 0;
            update_status();
            result(R_CONNECT);
        } else if (st != NET_CONNECTING ||
                   (now - dial_ms) >= (uint32_t)(cfg.sreg[7] ? cfg.sreg[7] : 50) * 1000) {
            hangup();
            result(R_NOCARRIER);
        } else if (hal_dte_getc() >= 0) {  // any key aborts dialling
            hangup();
            result(R_NOCARRIER);
        }
        break;
    }
    case M_ONLINE:
        online_poll(now);
        break;
    case M_SLIP:
        slip_poll(now);
        break;
    }

    if (txlen) {  // push pending bytes to the network
        size_t n = hal_net_send(txbuf, txlen);
        if (n) {
            memmove(txbuf, txbuf + n, txlen - n);
            txlen -= n;
        }
    }

    if (connected) {  // remote side closed and everything was delivered?
        int st = hal_net_state();
        if (st != NET_CONNECTED) {
            uint8_t b;
            bool more = hal_dte_space() > 0 && hal_net_recv(&b, 1) == 1;
            if (more) {
                rx_byte(b);
            } else if (st != NET_CONNECTING) {
                bool was_online = mode == M_ONLINE;
                hangup();
                if (was_online || mode == M_CMD) result(R_NOCARRIER);
            }
        }
    }
}
