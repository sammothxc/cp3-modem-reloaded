// Host tests for the AT interpreter, using fake DTE / network / WiFi / clock.
#include <stdio.h>
#include <string.h>

#include "../src/modem.h"
#include "../src/uart8250.h"

static int fails, checks;
#define CHECK(cond, ...)                                \
    do {                                                \
        checks++;                                       \
        if (!(cond)) {                                  \
            fails++;                                    \
            printf("FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                        \
            printf("\n");                               \
        }                                               \
    } while (0)

// ---------------------------------------------------------------- fakes
static char in_q[4096];
static size_t in_head, in_len;
static char out_b[8192];
static size_t out_len;
static uint32_t ms;
static bool dtr = true, reset_flag, dcd_state;
static int wifi = WIFI_UP;
static char join_ssid[64], join_pass[80];
static int net = NET_IDLE;
static char dial_host[80];
static uint16_t dial_port;
static uint8_t net_in[4096];
static size_t net_in_head, net_in_len;
static uint8_t net_out[4096];
static size_t net_out_len;
static int saves;
static uint8_t opt_model, opt_pace;

int hal_dte_getc(void) { return in_head < in_len ? (uint8_t)in_q[in_head++] : -1; }
size_t hal_dte_space(void) { return sizeof out_b - 1 - out_len; }
void hal_dte_putc(uint8_t c) { out_b[out_len++] = (char)c, out_b[out_len] = 0; }
bool hal_dte_dtr(void) { return dtr; }
bool hal_dte_reset_seen(void) { bool r = reset_flag; reset_flag = false; return r; }
void hal_dte_status(bool dcd, bool ri) { dcd_state = dcd; (void)ri; }
uint32_t hal_dte_baud(void) { return 9600; }
void hal_uart_options(uint8_t model, bool pace) { opt_model = model, opt_pace = pace; }
uint32_t hal_millis(void) { return ms; }
void hal_bus_stats(char *buf, size_t len) { snprintf(buf, len, "bus: test"); }
int hal_net_dial(const char *host, uint16_t port) {
    snprintf(dial_host, sizeof dial_host, "%s", host);
    dial_port = port;
    net = NET_CONNECTING;
    return 0;
}
int hal_net_state(void) { return net; }
int hal_net_recv(uint8_t *buf, size_t max) {
    size_t n = 0;
    while (n < max && net_in_head < net_in_len) buf[n++] = net_in[net_in_head++];
    return (int)n;
}
size_t hal_net_send(const uint8_t *buf, size_t n) {
    if (net != NET_CONNECTED) return 0;
    memcpy(net_out + net_out_len, buf, n);
    net_out_len += n;
    return n;
}
void hal_net_hangup(void) { net = NET_IDLE; }
int hal_wifi_join(const char *ssid, const char *pass) {
    snprintf(join_ssid, sizeof join_ssid, "%s", ssid);
    snprintf(join_pass, sizeof join_pass, "%s", pass);
    return 0;
}
int hal_wifi_state(char *ip, size_t n) {
    if (wifi == WIFI_UP) snprintf(ip, n, "192.168.1.50");
    return wifi;
}
void hal_save_config(const modem_cfg_t *c) { (void)c; saves++; }

// SLIP gateway fakes: packets from the PC are recorded; packets for the PC are queued
static bool binary, gw_running;
static uint8_t gw_got[8][HAL_PKT_MAX];
static size_t gw_got_len[8];
static int gw_ngot, gw_starts;
static uint8_t gw_q[8][HAL_PKT_MAX];
static size_t gw_q_len[8];
static int gw_qh, gw_qn;
static uint16_t gw_fwd[4];
static char aux_in[64];
static size_t aux_head, aux_len;
static char aux_out[1024];
void hal_dte_binary(bool on) { binary = on; }
int hal_aux_getc(void) { return aux_head < aux_len ? (uint8_t)aux_in[aux_head++] : -1; }
void hal_aux_puts(const char *s) { strncat(aux_out, s, sizeof aux_out - strlen(aux_out) - 1); }
void hal_gw_start(void) { gw_running = true, gw_starts++, gw_ngot = 0, gw_qn = 0; }
void hal_gw_stop(void) { gw_running = false; }
void hal_gw_forwards(const uint16_t *p, int n) { memcpy(gw_fwd, p, sizeof(uint16_t) * (size_t)n); }
void hal_gw_send(const uint8_t *pkt, size_t len) {
    if (gw_ngot < 8) memcpy(gw_got[gw_ngot], pkt, len), gw_got_len[gw_ngot++] = len;
}
size_t hal_gw_recv(uint8_t *buf, size_t max) {
    if (!gw_qn) return 0;
    size_t n = gw_q_len[gw_qh];
    if (n > max) n = max;
    memcpy(buf, gw_q[gw_qh], n);
    gw_qh = (gw_qh + 1) % 8, gw_qn--;
    return n;
}
void hal_gw_stats(char *buf, size_t len) { snprintf(buf, len, "slip: test"); }
static void gw_push(const void *d, size_t n) {
    int i = (gw_qh + gw_qn) % 8;
    memcpy(gw_q[i], d, n), gw_q_len[i] = n, gw_qn++;
}

// ---------------------------------------------------------------- helpers
static void type(const char *s) {
    size_t n = strlen(s);
    memcpy(in_q + in_len, s, n);
    in_len += n;
}
static void step(uint32_t dt) {  // run the modem for dt ms in 1 ms steps
    for (uint32_t i = 0; i < dt; i++) {
        ms++;
        modem_poll();
    }
}
static void clear_out(void) { out_len = 0, out_b[0] = 0; }
static void net_feed(const void *d, size_t n) {
    memcpy(net_in + net_in_len, d, n);
    net_in_len += n;
}
static void fresh(void) {
    in_head = in_len = 0;
    clear_out();
    net = NET_IDLE;
    net_in_head = net_in_len = net_out_len = 0;
    wifi = WIFI_UP;
    dtr = true;
    gw_running = false, gw_starts = 0, gw_ngot = 0, gw_qn = 0, gw_qh = 0;
    aux_head = aux_len = 0, aux_out[0] = 0;
    modem_cfg_t c;
    modem_defaults(&c);
    modem_init(&c);
    step(2);
}
static bool has(const char *s) { return strstr(out_b, s) != NULL; }
static bool cmd(const char *c, const char *expect) {
    clear_out();
    type(c);
    step(5);
    bool ok = has(expect);
    if (!ok) printf("  after %s got: [%s]\n", c, out_b);
    return ok;
}

// ---------------------------------------------------------------- tests
static void test_basic(void) {
    fresh();
    CHECK(cmd("AT\r", "AT\r\r\nOK\r\n"), "AT -> echo + OK");
    CHECK(cmd("at\r", "OK"), "lower case");
    CHECK(cmd("ATI0\r", "\r\n139\r\n\r\nOK\r\n"), "ATI0 = 139 like the original");
    CHECK(cmd("ATI3\r", "\r\n04-00001-13\r\n"), "ATI3");
    CHECK(cmd("ATI1\r", "\r\n000\r\n"), "ATI1");
    CHECK(cmd("ATI9\r", "bus: test"), "ATI9 diagnostics");
    CHECK(cmd("ATG\r", "ERROR"), "unknown command");
    CHECK(cmd("ATS12?\r", "\r\n050\r\n"), "S12 default 050");
    CHECK(cmd("ATS0=2S0?\r", "\r\n002\r\n"), "S-register set");
    CHECK(cmd("ATE0\r", "OK"), "E0");
    CHECK(cmd("AT\r", "\r\nOK\r\n") && !has("AT\r"), "no echo after E0");
    CHECK(cmd("ATV0\r", "0\r"), "numeric result");
    CHECK(cmd("ATQ1\r", "") && out_len == 0, "quiet");
    CHECK(cmd("ATZ\r", ""), "ATZ");
    CHECK(cmd("AT\r", "AT\r\r\nOK\r\n"), "ATZ restored E1 V1 Q0");
    CHECK(cmd("garbage AT\r", "OK"), "junk before AT ignored");
    CHECK(cmd("A/", "OK"), "A/ repeats");
    CHECK(cmd("ATX0 L2 M1 &K3 &D2\r", "OK"), "accepted no-op commands");
}

static void test_wifi_cmds(void) {
    fresh();
    CHECK(cmd("AT+SSID=My Home Net\r", "OK"), "ssid");
    CHECK(cmd("AT+PASS=\"pa ss\"\r", "OK"), "pass");
    CHECK(cmd("AT+WIFI\r", "OK") && !strcmp(join_ssid, "My Home Net") && !strcmp(join_pass, "pa ss"),
          "join with %s / %s", join_ssid, join_pass);
    CHECK(cmd("AT+WIFI?\r", "+WIFI: UP 192.168.1.50"), "wifi status");
    CHECK(cmd("AT+PASS?\r", "********"), "password hidden");
    CHECK(cmd("AT&W\r", "OK") && saves == 1, "save");
    CHECK(cmd("AT+UART=8250\r", "OK") && opt_model == UART_MODEL_8250, "uart model");
    CHECK(cmd("AT+UART=1234\r", "ERROR"), "bad uart model");
    CHECK(cmd("AT&V\r", "SSID: My Home Net"), "&V");
}

static void test_dial_online_escape(void) {
    fresh();
    wifi = WIFI_DOWN;
    CHECK(cmd("ATDT bbs.example.com\r", "NO DIALTONE"), "no wifi");
    wifi = WIFI_UP;
    CHECK(cmd("ATDTbbs.example.com:2323\r", "") && net == NET_CONNECTING, "dialling");
    CHECK(!strcmp(dial_host, "bbs.example.com") && dial_port == 2323, "host %s port %u", dial_host,
          dial_port);
    clear_out();
    net = NET_CONNECTED;
    step(3);
    CHECK(has("CONNECT 9600"), "connect message: [%s]", out_b);
    type("hello");
    step(3);
    CHECK(net_out_len == 5 && !memcmp(net_out, "hello", 5), "PC data to network");
    clear_out();
    net_feed("world", 5);
    step(3);
    CHECK(!strcmp(out_b, "world"), "network data to PC: [%s]", out_b);

    // a+++b inside data is not an escape
    net_out_len = 0;
    type("a+++b");
    step(3);
    CHECK(net_out_len == 5 && !memcmp(net_out, "a+++b", 5), "pluses inside data pass through");

    // real escape: 1 s guard, +++, 1 s guard
    net_out_len = 0;
    clear_out();
    step(1100);
    type("+++");
    step(500);
    CHECK(!has("OK"), "no OK before the guard time ends");
    step(700);
    CHECK(has("OK"), "escape to command mode: [%s]", out_b);
    CHECK(net_out_len == 0, "pluses not sent");
    CHECK(cmd("ATO\r", "CONNECT"), "back online");
    step(1100);
    type("+++");
    step(1200);
    CHECK(cmd("ATH\r", "OK") && net == NET_IDLE, "hang up");
}

static void test_remote_close_and_dtr(void) {
    fresh();
    cmd("AT&C1\r", "OK");
    CHECK(!dcd_state, "&C1: DCD off while idle");
    cmd("ATDT10.0.0.5:80\r", "");
    net = NET_CONNECTED;
    step(3);
    CHECK(dcd_state, "DCD on when connected");
    net_feed("bye", 3);
    net = NET_CLOSED;
    clear_out();
    step(5);
    CHECK(has("bye") && has("NO CARRIER"), "data drained then NO CARRIER: [%s]", out_b);
    CHECK(!dcd_state, "DCD off again");

    cmd("ATDT10.0.0.5:80\r", "");
    net = NET_CONNECTED;
    step(3);
    clear_out();
    dtr = false;  // &D2: DTR drop hangs up
    step(3);
    CHECK(has("NO CARRIER") && net == NET_IDLE, "DTR drop hangs up");
    dtr = true;
}

static void test_telnet_and_phonebook(void) {
    fresh();
    CHECK(cmd("AT&Z1=telnet.example.org\r", "OK"), "store number");
    CHECK(cmd("AT&Z1?\r", "telnet.example.org"), "read number");
    cmd("ATDS1\r", "");
    CHECK(!strcmp(dial_host, "telnet.example.org") && dial_port == 23, "phonebook dial");
    net = NET_CONNECTED;
    step(3);
    clear_out();
    net_out_len = 0;
    const uint8_t neg[] = {255, 253, 24, 'H', 'i', 255, 255, '\r', 0, '!', 255, 251, 1};
    net_feed(neg, sizeof neg);
    step(3);
    CHECK(out_len == 5 && !memcmp(out_b, "Hi\xff\r!", 5), "telnet filtered to PC (%zu bytes)", out_len);
    const uint8_t want[] = {255, 252, 24, 255, 253, 1};  // WONT TTYPE, DO ECHO
    CHECK(net_out_len == sizeof want && !memcmp(net_out, want, sizeof want), "telnet replies (%zu)",
          net_out_len);
    net_out_len = 0;
    type("\xff");
    step(3);
    CHECK(net_out_len == 2 && net_out[0] == 255 && net_out[1] == 255, "0xFF escaped as IAC IAC");
}

static void test_pc_reset(void) {
    fresh();
    cmd("ATE0\r", "OK");
    reset_flag = true;
    step(2);
    CHECK(cmd("AT\r", "AT\r"), "PC reset restores the saved profile (echo back on)");
}

static void type_bytes(const uint8_t *d, size_t n) {
    memcpy(in_q + in_len, d, n);
    in_len += n;
}

static void test_slip_mode(void) {
    fresh();
    wifi = WIFI_JOINING;
    CHECK(cmd("AT+SLIP\r", "NO DIALTONE") && !gw_running, "AT+SLIP needs WiFi");
    wifi = WIFI_UP;
    CHECK(cmd("AT+SLIP\r", "CONNECT 9600") && gw_running && binary, "AT+SLIP -> CONNECT, gateway on");
    CHECK(!has("OK"), "no OK after CONNECT");

    // a SLIP frame from the PC (with escapes) reaches the gateway as one packet
    clear_out();
    uint8_t frame[] = {0xC0, 0x45, 0xDB, 0xDC, 0x01, 0xDB, 0xDD, 0x02, 0xC0};
    type_bytes(frame, sizeof frame);
    step(3);
    uint8_t want[] = {0x45, 0xC0, 0x01, 0xDB, 0x02};
    CHECK(gw_ngot == 1 && gw_got_len[0] == sizeof want && !memcmp(gw_got[0], want, sizeof want),
          "frame decoded and sent to the gateway (%d packets)", gw_ngot);

    // a packet from the gateway goes to the PC SLIP-encoded
    uint8_t pkt[] = {0x45, 0x00, 0xC0, 0x99};
    gw_push(pkt, sizeof pkt);
    step(2);
    uint8_t wire[] = {0xC0, 0x45, 0x00, 0xDB, 0xDC, 0x99, 0xC0};
    CHECK(out_len == sizeof wire && !memcmp(out_b, wire, sizeof wire), "packet framed to the PC");

    // '+' inside a frame is data
    gw_ngot = 0;
    uint8_t plusframe[] = {0xC0, '+', '+', '+', 0xC0};
    type_bytes(plusframe, sizeof plusframe);
    step(1500);
    CHECK(gw_ngot == 1 && gw_got_len[0] == 3, "+++ inside a frame is passed as data");

    // +++ with guard time leaves SLIP mode; the gateway keeps running
    step(1100);
    clear_out();
    type("+++");
    step(1200);
    CHECK(has("OK") && !binary && gw_running, "+++ -> OK, command mode, gateway still on");
    CHECK(cmd("ATI0\r", "139"), "AT commands work after +++");
    CHECK(cmd("ATO\r", "CONNECT") && binary, "ATO resumes SLIP");
    CHECK(gw_starts == 1, "ATO didn't restart the gateway (NAT table kept)");
    step(1100);
    type("+++");
    step(1200);
    CHECK(cmd("ATH\r", "OK") && !gw_running, "ATH stops the gateway");
    CHECK(cmd("ATO\r", "NO CARRIER"), "ATO after ATH: nothing to resume");

    // DTR drop doesn't end SLIP mode
    cmd("AT+SLIP\r", "CONNECT");
    dtr = false;
    step(5);
    dtr = true;
    step(5);
    CHECK(gw_running && binary, "DTR drop ignored in SLIP mode");

    // USB console: Enter -> stats, +++ -> leave
    aux_len = 0, aux_head = 0;
    memcpy(aux_in, "\r", 1), aux_len = 1;
    step(2);
    CHECK(strstr(aux_out, "slip: test") != NULL, "USB console shows statistics");
    clear_out();
    memcpy(aux_in + aux_len, "+++", 3), aux_len += 3;
    step(2);
    CHECK(has("OK") && !binary && gw_running, "+++ on USB leaves SLIP mode");

    // dialling stops the gateway
    cmd("ATDT bbs.example.com\r", "");
    CHECK(!gw_running, "ATD stops the gateway");
}

static void test_slip_auto_and_fwd(void) {
    fresh();
    CHECK(cmd("AT+FWD=0,80\r", "OK") && cmd("AT+FWD=1,23\r", "OK"), "AT+FWD set");
    CHECK(cmd("AT+FWD?\r", "+FWD: 0=80 1=23 2=0 3=0"), "AT+FWD? lists");
    CHECK(cmd("AT+FWD=4,80\r", "ERROR") && cmd("AT+FWD=0,70000\r", "ERROR") && cmd("AT+FWD=80\r", "ERROR"),
          "AT+FWD range checks");
    CHECK(cmd("AT+SLIP=1\r", "OK") && cmd("AT+SLIP?\r", "+SLIP: OFF, AUTO=1"), "AT+SLIP=1");
    CHECK(cmd("AT&V\r", "SLIP AUTO: 1  FWD: 80 23 0 0"), "AT&V shows SLIP settings");
    CHECK(cmd("AT+SLIP=2\r", "ERROR"), "AT+SLIP=2 rejected");

    // power-on with auto: straight into SLIP, silently
    modem_cfg_t c;
    modem_defaults(&c);
    c.slip_auto = 1;
    c.fwd[0] = 80;
    in_head = in_len = 0;
    clear_out();
    gw_running = false;
    modem_init(&c);
    step(5);
    CHECK(gw_running && binary && out_len == 0, "auto: SLIP at power-on, no text sent");
    CHECK(gw_fwd[0] == 80, "forwards passed to the gateway");
    CHECK(dcd_state, "DCD on");

    // PC reset: auto profile -> SLIP again
    step(1100);
    type("+++");
    step(1200);
    CHECK(!binary, "+++ out of auto SLIP");
    reset_flag = true;
    step(3);
    CHECK(gw_running && binary, "PC reset restarts SLIP (auto)");

    // ATZ with the auto profile: OK, then SLIP
    step(1100);
    type("+++");
    step(1200);
    clear_out();
    type("ATZ\r");
    step(3);
    CHECK(has("OK") && binary, "ATZ -> OK then SLIP (auto)");

    // &F turns auto off but keeps forwards
    step(1100);
    type("+++");
    step(1200);
    CHECK(cmd("AT&F\r", "OK") && cmd("AT+SLIP?\r", "AUTO=0") && cmd("AT+FWD?\r", "0=80"),
          "&F: auto off, forwards kept");
    CHECK(cmd("ATI9\r", "slip: test"), "ATI9 includes gateway stats");
}

int main(void) {
    test_basic();
    test_wifi_cmds();
    test_dial_online_escape();
    test_remote_close_and_dtr();
    test_telnet_and_phonebook();
    test_pc_reset();
    test_slip_mode();
    test_slip_auto_and_fwd();
    printf("modem: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
