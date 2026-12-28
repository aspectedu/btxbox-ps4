/* btxbox, fase 1 y 2: busca y empareja un mando BLE (Xbox Series) con un
 * adaptador Bluetooth USB conectado a la PS4, y muestra sus informes HID en una
 * web (puerto 4265). Todavia NO crea el mando en la PS4.
 *
 * Bluetooth: BTstack (BlueKitchen), licencia de uso no comercial. */
#include <arpa/inet.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <ps4/kernel.h>

#include "btstack.h"
#include "hci_dump.h"
#include "btstack_run_loop_posix.h"
#include "btstack_tlv_posix.h"
#include "ble/le_device_db_tlv.h"
/* mando virtual: codigo de Control4Free */
#include <errno.h>
#include "c4f_log.h"
#include "c4f_sce.h"
#include "c4f_vda.h"

#define DIR_PATH "/data/btxbox"
#define PORT 4265

/* ---------- registro y avisos ---------- */
static int g_log = -1;
static char g_tail[4096];

static void say(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line) - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof(line) - 2) n = sizeof(line) - 2;
    line[n++] = '\n';
    line[n] = 0;
    if (g_log >= 0) (void)write(g_log, line, n);
    size_t have = strlen(g_tail);
    if (have + n >= sizeof(g_tail)) {
        size_t drop = have + n - sizeof(g_tail) + 512;
        if (drop > have) drop = have;
        memmove(g_tail, g_tail + drop, have - drop + 1);
    }
    strcat(g_tail, line);
}

static void notify(const char *text)
{
    struct { char unused[45]; char message[3075]; } req;
    memset(&req, 0, sizeof(req));
    snprintf(req.message, sizeof(req.message), "%s", text);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
    say("notice: %s", text);
}

/* vda.c escribe su registro con esta funcion. */
void c4fLog(const char *fmt, ...)
{
    char line[220];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    line[strcspn(line, "\n")] = 0;
    say("%s", line);
}

/* ---------- idioma de la consola ---------- */
static int g_spanish;

static void detectLanguage(void)
{
    int (*getInt)(int, int32_t *);
    int32_t lang = -1;
    void *lib = dlopen("/system/common/lib/libSceSystemService.sprx", 2 | 0x100);
    if (lib) {
        *(void **)&getInt = dlsym(lib, "sceSystemServiceParamGetInt");
        /* parametro 1 = idioma; 3 = espanol, 20 = espanol de Latinoamerica */
        if (getInt && getInt(1, &lang) == 0) g_spanish = lang == 3 || lang == 20;
    }
    say("system language %d", lang);
}

static int g_langChoice;    /* avisos: 0 segun la consola, 1 espanol, 2 ingles */
#define TAG_LANG 0x58424f4cu
#define TR(es, en) ((g_langChoice == 1 || (g_langChoice == 0 && g_spanish)) ? (es) : (en))

/* ---------- mando virtual de la PS4 ---------- */
static C4fVirtualPad g_pad;
static ScePadData g_data;
static const char *g_padState = "not created";
static int g_padReady, g_padFailed, g_insertError;

static uint64_t nowMs(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

/* Lee el registro del kernel hasta que aparezca el mando nuevo (o hasta que
 * calle, si id == NULL). El DeviceId solo sale por ahi. */
static void klogWait(int fd, uint64_t *id, int maxMs)
{
    static char line[1024];
    size_t used = 0;
    uint64_t start = nowMs(), quiet = start;
    while (nowMs() - start < (uint64_t)maxMs) {
        char buf[1024];
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n > 0) {
            quiet = nowMs();
            for (ssize_t i = 0; i < n; i++) {
                if (buf[i] != '\n') {
                    if (buf[i] != '\r' && used + 1 < sizeof(line)) line[used++] = buf[i];
                    continue;
                }
                line[used] = 0;
                used = 0;
                if (id && !strstr(line, "[c4f]") && c4fKlogIsVirtualAdd(line)) {
                    *id = c4fKlogDeviceId(line);
                    if (*id) return;
                }
            }
            continue;
        }
        if (!id && nowMs() - quiet > 200) return;
        usleep(5000);
    }
}

static void padCreate(void)
{
    uint64_t id = 0;
    if (g_padReady || g_padFailed) return;
    int fd = c4fKlogOpenDevice();
    if (fd < 0) {
        g_padState = "cannot read the system log (close any klog viewer)";
        notify("btxbox: the system log is busy");
        return;
    }
    klogWait(fd, NULL, 3000);
    (void)c4fVirtualPadAdd(C4F_VDA_USER_SELECT);
    klogWait(fd, &id, 3000);
    close(fd);
    if (!id) {
        g_padFailed = 1;
        g_padState = "the PS4 did not create the controller; restart it";
        notify("btxbox: could not create the virtual controller");
        return;
    }
    c4fVirtualPadAdopt(&g_pad, C4F_USER_ID_INVALID, C4F_VDA_USER_SELECT, id);
    g_padReady = 1;
    g_padState = "created";
}

/* ---------- movimiento simulado ----------
 * El mando Xbox no tiene giroscopio. Mantener Compartir activa o desactiva el
 * modo: stick izquierdo inclina, derecho apunta y RB agita. Un toque corto
 * sigue siendo Share.
 * Ejes como en el DualShock 4: x derecha, y arriba, z hacia el jugador. */
#define HOLD_MS 600
static int g_shareDown, g_shareUsed, g_motion;
static int g_aimSpeed = 100;    /* % de la velocidad del puntero; se ajusta en la web */
#define TAG_AIM 0x58424f41u
static uint64_t g_shareSince, g_shareTapUntil, g_motionAt;
static float g_roll, g_pitch;

/* giro total: apuntar (vertical), cabecear y ladear; q = {x, y, z, w} */
static void motionQuat(float yaw, float pitch, float roll, float q[4])
{
    float sy = sinf(yaw / 2), cy = cosf(yaw / 2);
    float sp = sinf(pitch / 2), cp = cosf(pitch / 2);
    float sr = sinf(roll / 2), cr = cosf(roll / 2);
    q[0] = cy * sp * cr + sy * cp * sr;
    q[1] = sy * cp * cr - cy * sp * sr;
    q[2] = cy * cp * sr - sy * sp * cr;
    q[3] = cy * cp * cr + sy * sp * sr;
}

static float stick(uint8_t v)
{
    float f = (v - 128) / 127.0f;
    return fabsf(f) > 0.12f ? f : 0;
}

static float limit(float v, float max)
{
    return v > max ? max : v < -max ? -max : v;
}

static void applyMotion(ScePadData *d)
{
    static float aimYaw, aimPitch, prev[4] = { 0, 0, 0, 1 };
    uint64_t now = nowMs();
    float dt = g_motionAt ? (now - g_motionAt) / 1000.0f : 0.016f;
    if (dt < 0.004f) dt = 0.004f;
    if (dt > 0.1f) dt = 0.1f;
    g_motionAt = now;

    if (g_shareDown && !g_shareUsed && now - g_shareSince >= HOLD_MS) {
        g_shareUsed = 1;
        g_motion = !g_motion;
        notify(g_motion ? TR("Movimiento activado", "Motion controls on")
                        : TR("Movimiento desactivado", "Motion controls off"));
    }
    if (now < g_shareTapUntil) d->buttons |= 0x0001;

    float roll = 0, pitch = 0;
    if (g_motion) {
        roll = -stick(d->lx) * 1.5708f;
        pitch = stick(d->ly) * 1.5708f;
        /* stick derecho: mueve el puntero y se queda donde lo dejes */
        /* curva al cuadrado: fino cerca del centro, 0,6 rad/s a fondo al 100 % */
        float ax = stick(d->rx), ay = stick(d->ry);
        aimYaw = limit(aimYaw - ax * fabsf(ax) * 0.006f * g_aimSpeed * dt, 1.4f);
        aimPitch = limit(aimPitch - ay * fabsf(ay) * 0.006f * g_aimSpeed * dt, 1.2f);
    } else {
        aimYaw *= 0.65f;
        aimPitch *= 0.65f;
    }
    /* suavizado: un mando real no salta de golpe */
    g_roll += (roll - g_roll) * 0.35f;
    g_pitch += (pitch - g_pitch) * 0.35f;

    float q[4];
    motionQuat(aimYaw, g_pitch + aimPitch, g_roll, q);
    float x = q[0], y = q[1], z = q[2], w = q[3];
    memcpy(d->quat, q, sizeof(q));
    /* la gravedad vista desde el mando */
    d->accel[0] = 2 * (x * y + w * z);
    d->accel[1] = 1 - 2 * (x * x + z * z);
    d->accel[2] = 2 * (y * z - w * x);
    /* velocidad de giro, medida desde el mando: conj(anterior) * actual */
    float px = prev[0], py = prev[1], pz = prev[2], pw = prev[3];
    float dw = pw * w + px * x + py * y + pz * z;
    float k = (dw < 0 ? -2.0f : 2.0f) / dt;
    d->gyro[0] = k * (pw * x - px * w - py * z + pz * y);
    d->gyro[1] = k * (pw * y - py * w - pz * x + px * z);
    d->gyro[2] = k * (pw * z - pz * w - px * y + py * x);
    memcpy(prev, q, sizeof(q));

    if (!g_motion) return;
    d->lx = d->ly = d->rx = d->ry = 128;    /* los sticks estan moviendo el mando */
    if (d->buttons & 0x0800) {
        float wave = sinf((now % 125) / 125.0f * 6.2832f);    /* 8 veces/s */
        d->buttons &= ~0x0800u;
        d->accel[0] += 2.5f * wave;
        d->accel[1] += 2.5f * wave;
        d->gyro[0] += 8.0f * wave;
        d->gyro[2] += 8.0f * wave;
    }
}

static void motionShare(int down)
{
    if (down && !g_shareDown) {
        g_shareSince = nowMs();
        g_shareUsed = 0;
    }
    if (!down && g_shareDown && !g_shareUsed) g_shareTapUntil = nowMs() + 100;
    g_shareDown = down;
}

/* ---------- panel tactil ----------
 * View = dedo en el centro del panel: un toque corto lo toca y lo pulsa.
 * Con View mantenido, el stick derecho desliza el dedo (sin pulsar). */
static int g_viewDown, g_viewSwiped;
static uint64_t g_viewSince, g_viewClickUntil;
static uint8_t g_fingerId;

static void touchView(int down)
{
    if (down && !g_viewDown) {
        g_viewSince = nowMs();
        g_viewSwiped = 0;
        g_fingerId = (g_fingerId + 1) & 127;
    }
    if (!down && g_viewDown && !g_viewSwiped && nowMs() - g_viewSince < 300)
        g_viewClickUntil = nowMs() + 100;
    g_viewDown = down;
}

static void applyTouch(ScePadData *d)
{
    static float x, y;
    static uint64_t last;
    static uint8_t finger;
    uint64_t now = nowMs();
    float dt = last ? (now - last) / 1000.0f : 0;
    if (dt > 0.1f) dt = 0.1f;
    last = now;
    d->buttons &= ~0x100000u;
    int tap = now < g_viewClickUntil;
    if (!g_viewDown && !tap) return;
    if (finger != g_fingerId) {
        finger = g_fingerId;
        x = 960;
        y = 470;
    }
    if (g_viewDown) {
        float sx = (d->rx - 128) / 127.0f, sy = (d->ry - 128) / 127.0f;
        if (fabsf(sx) > 0.25f) { x += sx * 3000 * dt; g_viewSwiped = 1; }
        if (fabsf(sy) > 0.25f) { y += sy * 1800 * dt; g_viewSwiped = 1; }
        x = x < 0 ? 0 : x > 1919 ? 1919 : x;
        y = y < 0 ? 0 : y > 941 ? 941 : y;
        d->rx = d->ry = 128;    /* el stick esta moviendo el dedo, no la camara */
    }
    d->touchData.fingers = 1;
    d->touchData.touch[0].finger = finger;
    d->touchData.touch[0].x = (uint16_t)x;
    d->touchData.touch[0].y = (uint16_t)y;
    if (tap || (!g_viewSwiped && now - g_viewSince >= 300)) d->buttons |= 0x100000;
}

static void padSend(void)
{
    if (!g_padReady) return;
    ScePadData out = g_data;
    applyTouch(&out);
    applyMotion(&out);
    int32_t ret = c4fVirtualPadInsert(&g_pad, &out);
    if (ret != 0 && ret != g_insertError) say("InsertData = 0x%08x", (uint32_t)ret);
    g_insertError = ret;
}

/* Informe BLE del mando Xbox Series: id 01, 4 ejes de 16 bits, 2 gatillos de
 * 10 bits, cruceta (1..8 en sentido horario desde arriba) y 3 bytes de botones. */
static void padFromXbox(const uint8_t *r, int n)
{
    static const uint32_t hat[9] = { 0, 0x10, 0x30, 0x20, 0x60, 0x40, 0xc0, 0x80, 0x90 };
    if (n == 17 && r[0] == 1) { r++; n--; }
    if (n != 16) return;
    c4fPadDataNeutral(&g_data);
    g_data.lx = r[1];
    g_data.ly = r[3];
    g_data.rx = r[5];
    g_data.ry = r[7];
    g_data.l2 = (r[8] | (r[9] << 8)) >> 2;
    g_data.r2 = (r[10] | (r[11] << 8)) >> 2;
    uint32_t b = r[12] <= 8 ? hat[r[12]] : 0;
    uint8_t x = r[13], y = r[14];
    if (x & 0x01) b |= 0x4000;    /* A -> cruz */
    if (x & 0x02) b |= 0x2000;    /* B -> circulo */
    if (x & 0x08) b |= 0x8000;    /* X -> cuadrado */
    if (x & 0x10) b |= 0x1000;    /* Y -> triangulo */
    if (x & 0x40) b |= 0x0400;    /* LB -> L1 */
    if (x & 0x80) b |= 0x0800;    /* RB -> R1 */
    if (y & 0x04) b |= 0x100000;  /* View -> panel tactil */
    if (y & 0x08) b |= 0x0008;    /* Menu -> Options */
    if (y & 0x10) b |= 0x10000;   /* Xbox -> PS */
    if (y & 0x20) b |= 0x0002;    /* L3 */
    if (y & 0x40) b |= 0x0004;    /* R3 */
    touchView(y & 0x04);
    motionShare(r[15] & 0x01);    /* Compartir: Share o movimiento */
    if (g_data.l2 > 20) b |= 0x0100;
    if (g_data.r2 > 20) b |= 0x0200;
    g_data.buttons = b;
    padSend();
}

/* ---------- anotar la caida ---------- */
static const int g_signals[] = { SIGSEGV, SIGBUS, SIGILL, SIGABRT, SIGFPE, SIGTRAP, SIGSYS, SIGPIPE };
#define N_SIGNALS 8
static struct sigaction g_oldActions[N_SIGNALS];

/* Rastreo: tras una desconexion se anota lo que hace BTstack paso a paso. */
static int g_trace, g_alive;

static void dumpReset(void) {}

static void dumpPacket(uint8_t type, uint8_t in, uint8_t *packet, uint16_t len)
{
    if (g_trace <= 0) return;
    g_trace--;
    say(" pkt type=%d in=%d len=%d: %02x %02x %02x", type, in, len,
        len > 0 ? packet[0] : 0, len > 1 ? packet[1] : 0, len > 2 ? packet[2] : 0);
}

static void dumpMessage(int level, const char *format, va_list args)
{
    char line[200];
    (void)level;
    if (g_trace <= 0) return;
    g_trace--;
    vsnprintf(line, sizeof(line), format, args);
    say(" bt: %s", line);
}

static const hci_dump_t g_dump = { dumpReset, dumpPacket, dumpMessage };

int main(void);

/* Escribe las direcciones del contexto que caen dentro del programa (como
 * desplazamiento respecto a main): entre ellas esta la instruccion que fallo. */
static void crashed(int sig, siginfo_t *info, void *context)
{
    const uintptr_t *w = context;
    uintptr_t base = (uintptr_t)&main;
    say("CRASH signal %d addr 0x%lx", sig, (unsigned long)(info ? (uintptr_t)info->si_addr : 0));
    for (int i = 0; w && i < 64; i++)
        if (w[i] > base - 0x80000 && w[i] < base + 0x80000)
            say("CRASH ctx[%d] main%+ld", i, (long)(w[i] - base));
    for (int i = 0; i < N_SIGNALS; i++)
        sigaction(g_signals[i], &g_oldActions[i], NULL);
}

static void crashHandlers(int install)
{
    struct sigaction a;
    memset(&a, 0, sizeof(a));
    a.sa_sigaction = crashed;
    a.sa_flags = SA_SIGINFO | SA_ONSTACK;
    for (int i = 0; i < N_SIGNALS; i++) {
        if (install) sigaction(g_signals[i], &a, &g_oldActions[i]);
        else sigaction(g_signals[i], &g_oldActions[i], NULL);
    }
}

void btxboxAssert(const char *file, int line)
{
    const char *name = strrchr(file, '/');
    say("ASSERT %s:%d", name ? name + 1 : file, line);
}

/* ---------- USB (libSceUsbd = libusb) ---------- */
typedef struct {
    uint8_t  bLength, bDescriptorType;
    uint16_t bcdUSB;
    uint8_t  bDeviceClass, bDeviceSubClass, bDeviceProtocol, bMaxPacketSize0;
    uint16_t idVendor, idProduct, bcdDevice;
    uint8_t  iManufacturer, iProduct, iSerialNumber, bNumConfigurations;
} UsbDesc;

static int  (*usbInit)(void);
static void (*usbExit)(void);
static long (*usbList)(void ***);
static void (*usbFreeList)(void **, int);
static int  (*usbDesc)(void *, UsbDesc *);
static int  (*usbOpen)(void *, void **);
static void (*usbClose)(void *);
static int  (*usbClaim)(void *, int);
static int  (*usbRelease)(void *, int);
static int  (*usbControl)(void *, uint8_t, uint8_t, uint16_t, uint16_t, unsigned char *, uint16_t, unsigned int);
static int  (*usbInterrupt)(void *, unsigned char, unsigned char *, int, int *, unsigned int);
static int  (*usbBulk)(void *, unsigned char, unsigned char *, int, int *, unsigned int);

/* sceUsbd devuelve los errores de libusb como 0x802400xx: 07 = sin datos aun. */
#define USB_TIMEOUT ((int)0x80240007)

static void *g_usb;
static int g_pipe[2];
static volatile int g_reading;
static pthread_t g_evThread, g_aclThread;
static pthread_mutex_t g_pipeLock = PTHREAD_MUTEX_INITIALIZER;
static void (*g_handler)(uint8_t, uint8_t *, uint16_t);

static int usbLoad(void)
{
    void *lib = dlopen("/system/common/lib/libSceUsbd.sprx", 2 | 0x100);
    if (!lib) return -1;
#define SYM(var, name) do { *(void **)&var = dlsym(lib, name); if (!var) { say("missing %s", name); return -1; } } while (0)
    SYM(usbInit, "sceUsbdInit");
    SYM(usbExit, "sceUsbdExit");
    SYM(usbList, "sceUsbdGetDeviceList");
    SYM(usbFreeList, "sceUsbdFreeDeviceList");
    SYM(usbDesc, "sceUsbdGetDeviceDescriptor");
    SYM(usbOpen, "sceUsbdOpen");
    SYM(usbClose, "sceUsbdClose");
    SYM(usbClaim, "sceUsbdClaimInterface");
    SYM(usbRelease, "sceUsbdReleaseInterface");
    SYM(usbControl, "sceUsbdControlTransfer");
    SYM(usbInterrupt, "sceUsbdInterruptTransfer");
    SYM(usbBulk, "sceUsbdBulkTransfer");
    return 0;
}

static int usbFind(void)
{
    void **list = NULL;
    UsbDesc d;
    long count = usbList(&list);
    for (long i = 0; i < count && !g_usb; i++) {
        if (usbDesc(list[i], &d) != 0) continue;
        if ((d.bDeviceClass == 0xe0 && d.bDeviceSubClass == 1 && d.bDeviceProtocol == 1) ||
            (d.idVendor == 0x0a12 && d.idProduct == 0x0001)) {
            say("adapter %04x:%04x", d.idVendor, d.idProduct);
            if (usbOpen(list[i], &g_usb) != 0) g_usb = NULL;
        }
    }
    if (count >= 0) usbFreeList(list, 1);
    if (!g_usb) return -1;
    if (usbClaim(g_usb, 0) != 0) { usbClose(g_usb); g_usb = NULL; return -1; }
    return 0;
}

static int writeAll(int fd, const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n) {
        ssize_t w = write(fd, b, n);
        if (w <= 0) return -1;
        b += w;
        n -= w;
    }
    return 0;
}

static int readAll(int fd, void *p, size_t n)
{
    uint8_t *b = p;
    while (n) {
        ssize_t r = read(fd, b, n);
        if (r <= 0) return -1;
        b += r;
        n -= r;
    }
    return 0;
}

/* Un hilo por endpoint: junta los trozos en paquetes HCI y los pasa por la
 * tuberia al bucle principal, que es el unico que toca BTstack. */
static void *reader(void *arg)
{
    int acl = arg != NULL;
    static uint8_t bufs[2][4096];
    uint8_t *acc = bufs[acl];
    int have = 0, errors = 0;

    while (g_reading) {
        int got = 0;
        int room = 4096 - have;
        int want = room > 1088 ? 1088 : room;
        int ret = acl ? usbBulk(g_usb, 0x82, acc + have, want, &got, 1000)
                      : usbInterrupt(g_usb, 0x81, acc + have, want, &got, 1000);
        if (got > 0) have += got;
        if (ret == 0 || ret == USB_TIMEOUT) {
            errors = 0;
        } else {
            if (++errors > 50) {
                say("USB %s read failed: 0x%08x", acl ? "ACL" : "event", (uint32_t)ret);
                break;
            }
            usleep(20000);
        }

        for (;;) {
            int head = acl ? 4 : 2;
            if (have < head) break;
            int len = head + (acl ? acc[2] | (acc[3] << 8) : acc[1]);
            if (len > 1088) { have = 0; break; }
            if (have < len) break;
            uint8_t hdr[3] = { acl ? HCI_ACL_DATA_PACKET : HCI_EVENT_PACKET,
                               (uint8_t)len, (uint8_t)(len >> 8) };
            pthread_mutex_lock(&g_pipeLock);
            writeAll(g_pipe[1], hdr, 3);
            writeAll(g_pipe[1], acc, len);
            pthread_mutex_unlock(&g_pipeLock);
            have -= len;
            memmove(acc, acc + len, have);
        }
    }
    return NULL;
}

static void pipeReady(btstack_data_source_t *ds, btstack_data_source_callback_type_t type)
{
    static uint8_t buf[HCI_INCOMING_PRE_BUFFER_SIZE + 1100];
    uint8_t hdr[3];
    (void)ds;
    (void)type;
    if (readAll(g_pipe[0], hdr, 3)) return;
    int len = hdr[1] | (hdr[2] << 8);
    if (len > 1100 || readAll(g_pipe[0], buf + HCI_INCOMING_PRE_BUFFER_SIZE, len)) return;
    if (g_handler) g_handler(hdr[0], buf + HCI_INCOMING_PRE_BUFFER_SIZE, len);
}

static void tInit(const void *config) { (void)config; }

static int tOpen(void)
{
    g_reading = 1;
    if (pthread_create(&g_evThread, NULL, reader, NULL)) return -1;
    if (pthread_create(&g_aclThread, NULL, reader, (void *)1)) return -1;
    return 0;
}

static int tClose(void)
{
    if (!g_reading) return 0;
    g_reading = 0;
    pthread_join(g_evThread, NULL);
    pthread_join(g_aclThread, NULL);
    return 0;
}

static void tRegister(void (*handler)(uint8_t, uint8_t *, uint16_t)) { g_handler = handler; }

static int tSend(uint8_t type, uint8_t *packet, int size)
{
    int sent = 0, ret = -1;
    if (type == HCI_COMMAND_DATA_PACKET)
        ret = usbControl(g_usb, 0x20, 0, 0, 0, packet, size, 1000);
    else if (type == HCI_ACL_DATA_PACKET)
        ret = usbBulk(g_usb, 0x02, packet, size, &sent, 1000);
    if (ret < 0) say("USB send type %d failed: %d", type, ret);
    return ret < 0 ? -1 : 0;
}

/* can_send_packet_now = NULL: transporte sincrono. */
static const hci_transport_t g_transport = {
    "usbd", tInit, tOpen, tClose, tRegister, NULL, tSend, NULL, NULL, NULL,
};

/* ---------- Bluetooth ---------- */
typedef struct {
    bd_addr_t addr;
    bd_addr_type_t type;
    char name[32];
    int hid;
    int8_t rssi;
} Found;

#define MAX_FOUND 24
static Found g_found[MAX_FOUND];
static int g_nFound;
static const char *g_state = "Starting...";
static hci_con_handle_t g_con = HCI_CON_HANDLE_INVALID;
static uint16_t g_hids;
static uint8_t g_descriptors[1024];
static char g_report[200];
static uint32_t g_reports;
static int g_working, g_connecting;
static Found g_target;
static struct { bd_addr_t addr; bd_addr_type_t type; int valid; } g_saved;
static const btstack_tlv_t *g_tlv;
static btstack_tlv_posix_t g_tlvContext;
static btstack_packet_callback_registration_t g_hciCb, g_smCb;
static btstack_timer_source_t g_connTimer, g_exitTimer, g_padTimer, g_tickTimer, g_scanTimer;
#define TAG_SAVED 0x58424f58u

/* ---------- vibracion ----------
 * Informe de salida 3 del mando Xbox: que motores, fuerza 0..100 de gatillo
 * izquierdo, gatillo derecho, motor fuerte y motor suave, duracion (x10 ms),
 * pausa y repeticiones. */
static uint8_t g_rumble[4], g_rumbleSent[4];    /* LT, RT, fuerte, suave */
static uint64_t g_rumbleSentAt, g_testUntil, g_feedbackAt;
static int g_test = -1, g_rumbleError, g_gameLarge, g_gameSmall;
static int g_gain = 220;    /* % que se aplica a lo que pide el juego; se ajusta en la web */
#define TAG_GAIN 0x58424f47u

/* 0..255 del juego a 0..100 del mando. Los motores apenas se notan por debajo
 * de ~15, asi que con refuerzo se parte de ahi. */
static uint8_t boost(int game)
{
    if (!game || !g_gain) return 0;
    int v = game * g_gain / 255 + (g_gain > 100 ? 15 : 0);
    return v > 100 ? 100 : v;
}

/* BTstack no copia el informe: guarda el puntero y lo envia despues. Por eso el
 * buffer es estatico y no se toca hasta que llega REPORT_WRITTEN. */
static uint8_t g_rumbleOut[8];
static int g_rumbleBusy, g_rumbleStuck, g_rumbleWrites, g_gameLogs;

static void rumbleTick(void)
{
    uint64_t now = nowMs();
    if (g_con == HCI_CON_HANDLE_INVALID || !g_reports) return;

    if (g_padReady && now - g_feedbackAt >= 30) {
        C4fPadFeedback fb;
        g_feedbackAt = now;
        if (c4fVirtualPadFeedback(&g_pad, &fb) == 0) {
            if ((fb.large != g_gameLarge || fb.small != g_gameSmall) && g_gameLogs < 30) {
                g_gameLogs++;
                say("game rumble: %d %d", fb.large, fb.small);
            }
            g_gameLarge = fb.large;
            g_gameSmall = fb.small;
        }
    }

    memset(g_rumble, 0, sizeof(g_rumble));
    if (g_test >= 0 && now < g_testUntil) {
        g_rumble[g_test] = 100;
    } else {
        g_test = -1;
        g_rumble[2] = boost(g_gameLarge);
        g_rumble[3] = boost(g_gameSmall);
        /* los gatillos vibran con el juego mientras los tienes apretados */
        uint8_t strength = g_rumble[2] > g_rumble[3] ? g_rumble[2] : g_rumble[3];
        if (g_data.l2 > 20) g_rumble[0] = strength;
        if (g_data.r2 > 20) g_rumble[1] = strength;
    }

    if (g_rumbleBusy) {
        if (now - g_rumbleSentAt > 2000 && !g_rumbleStuck) {
            g_rumbleStuck = 1;
            say("rumble: write not confirmed");
        }
        return;
    }
    int on = g_rumble[0] | g_rumble[1] | g_rumble[2] | g_rumble[3];
    int changed = memcmp(g_rumble, g_rumbleSent, 4) != 0;
    if (!changed && !(on && now - g_rumbleSentAt > 1500)) return;
    if (now - g_rumbleSentAt < 50) return;

    const uint8_t out[8] = { 0x0f, g_rumble[0], g_rumble[1], g_rumble[2], g_rumble[3], 200, 0, 0 };
    memcpy(g_rumbleOut, out, sizeof(out));
    g_rumbleBusy = 1;    /* antes de llamar: la confirmacion puede llegar dentro */
    g_rumbleSentAt = now;
    uint8_t ret = hids_host_send_write_report(g_hids, 3, HID_REPORT_TYPE_OUTPUT, g_rumbleOut, sizeof(g_rumbleOut));
    if (ret == ERROR_CODE_SUCCESS) {
        memcpy(g_rumbleSent, g_rumble, 4);
        if (g_rumbleWrites++ < 30)
            say("rumble sent: %d %d %d %d", out[1], out[2], out[3], out[4]);
    } else {
        g_rumbleBusy = 0;
        if (ret != g_rumbleError) say("rumble: error 0x%02x", ret);
    }
    g_rumbleError = ret;
}

static void scan(void);

static void scanLater(btstack_timer_source_t *t)
{
    (void)t;
    scan();
}

static void createTimeout(btstack_timer_source_t *t)
{
    (void)t;
    padCreate();
}

/* Un mando de verdad informa sin parar: repetimos la ultima muestra. */
static void tick(btstack_timer_source_t *t)
{
    padSend();
    rumbleTick();
    static int ticks;
    if (g_alive > 0 && ++ticks % 32 == 0) say("alive %d", g_alive--);
    btstack_run_loop_set_timer(t, 16);
    btstack_run_loop_add_timer(t);
}

static void scan(void)
{
    say("scan (saved=%d)", g_saved.valid);
    g_connecting = 0;
    if (!g_working) return;
    g_state = g_saved.valid ? "Waiting for the saved controller (turn it on with the Xbox button)"
                            : "Searching (hold the pairing button on the controller)";
    gap_set_scan_parameters(1, 48, 48);
    gap_start_scan();
}

static void connTimeout(btstack_timer_source_t *t)
{
    (void)t;
    say("connection timed out");
    gap_connect_cancel();
    scan();
}

static void connectTo(const Found *f)
{
    g_target = *f;
    g_connecting = 1;
    g_state = "Connecting...";
    gap_stop_scan();
    say("connecting to %s (%s)", bd_addr_to_str(g_target.addr), g_target.name);
    btstack_run_loop_set_timer(&g_connTimer, 10000);
    btstack_run_loop_set_timer_handler(&g_connTimer, connTimeout);
    btstack_run_loop_add_timer(&g_connTimer);
    gap_connect(g_target.addr, g_target.type);
}

static void advert(uint8_t *packet)
{
    bd_addr_t addr;
    Found *f = NULL;
    gap_event_advertising_report_get_address(packet, addr);
    for (int i = 0; i < g_nFound; i++)
        if (!memcmp(g_found[i].addr, addr, 6)) f = &g_found[i];
    if (!f) {
        if (g_nFound == MAX_FOUND) return;
        f = &g_found[g_nFound++];
        memset(f, 0, sizeof(*f));
        memcpy(f->addr, addr, 6);
    }
    f->type = gap_event_advertising_report_get_address_type(packet);
    f->rssi = (int8_t)gap_event_advertising_report_get_rssi(packet);

    ad_context_t ctx;
    for (ad_iterator_init(&ctx, gap_event_advertising_report_get_data_length(packet),
                          gap_event_advertising_report_get_data(packet));
         ad_iterator_has_more(&ctx); ad_iterator_next(&ctx)) {
        uint8_t kind = ad_iterator_get_data_type(&ctx);
        uint8_t len = ad_iterator_get_data_len(&ctx);
        const uint8_t *data = ad_iterator_get_data(&ctx);
        if (kind == 0x08 || kind == 0x09) {
            int n = len < sizeof(f->name) - 1 ? len : (int)sizeof(f->name) - 1;
            for (int i = 0; i < n; i++)
                f->name[i] = (data[i] < 32 || data[i] > 126 || data[i] == '"' || data[i] == '\\' ||
                              data[i] == '<' || data[i] == '&') ? '?' : (char)data[i];
            f->name[n] = 0;
        }
        if (kind == 0x02 || kind == 0x03)
            for (int i = 0; i + 1 < len; i += 2)
                if (data[i] == 0x12 && data[i + 1] == 0x18) f->hid = 1;
    }

    if (g_saved.valid && !g_connecting && !memcmp(addr, g_saved.addr, 6)) connectTo(f);
}

/* ---------- bateria del mando (servicio BLE 0x180F) ---------- */
static int g_battery = -1, g_batteryWarned, g_batteryShown;
static btstack_timer_source_t g_batteryTimer;

static void batteryEvent(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size)
{
    (void)type;
    (void)channel;
    (void)size;
    if (hci_event_packet_get_type(packet) != GATT_EVENT_CHARACTERISTIC_VALUE_QUERY_RESULT ||
        gatt_event_characteristic_value_query_result_get_value_length(packet) < 1)
        return;
    int level = gatt_event_characteristic_value_query_result_get_value(packet)[0];
    if (level > 100) return;
    char text[96];
    if (level != g_battery) say("battery %d %%", level);
    g_battery = level;
    if (level <= 15 && !g_batteryWarned) {
        g_batteryWarned = g_batteryShown = 1;
        snprintf(text, sizeof(text), TR("Bateria del mando baja: %d %%", "Controller battery low: %d %%"), level);
        notify(text);
    } else if (!g_batteryShown) {
        g_batteryShown = 1;
        snprintf(text, sizeof(text), TR("Bateria del mando: %d %%", "Controller battery: %d %%"), level);
        notify(text);
    }
}

static void batteryTimeout(btstack_timer_source_t *t)
{
    if (g_con == HCI_CON_HANDLE_INVALID) return;
    /* si el cliente GATT esta ocupado, se reintenta enseguida */
    uint8_t status = gatt_client_read_value_of_characteristics_by_uuid16(
        batteryEvent, g_con, 0x0001, 0xffff, 0x2a19);
    btstack_run_loop_set_timer(t, status ? 5000 : 60000);
    btstack_run_loop_add_timer(t);
}

static void hidsHandler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size)
{
    (void)type; (void)channel; (void)size;
    if (hci_event_packet_get_type(packet) != HCI_EVENT_GATTSERVICE_META) return;
    switch (hci_event_gattservice_meta_get_subevent_code(packet)) {
    case GATTSERVICE_SUBEVENT_HID_SERVICE_CONNECTED: {
        uint8_t status = gattservice_subevent_hid_service_connected_get_status(packet);
        say("HID service: status 0x%02x", status);
        if (status != ERROR_CODE_SUCCESS) { g_state = "Could not open the controller"; gap_disconnect(g_con); break; }
        memcpy(g_saved.addr, g_target.addr, 6);
        g_saved.type = g_target.type;
        g_saved.valid = 1;
        g_tlv->store_tag(&g_tlvContext, TAG_SAVED, (const uint8_t *)&g_saved, sizeof(g_saved));
        g_state = "CONNECTED";
        notify(TR("Mando BT conectado", "BT controller connected"));
        g_battery = -1;
        g_batteryWarned = g_batteryShown = 0;
        btstack_run_loop_remove_timer(&g_batteryTimer);
        btstack_run_loop_set_timer(&g_batteryTimer, 4000);
        btstack_run_loop_set_timer_handler(&g_batteryTimer, batteryTimeout);
        btstack_run_loop_add_timer(&g_batteryTimer);
        btstack_run_loop_remove_timer(&g_padTimer);
        btstack_run_loop_set_timer(&g_padTimer, 500);
        btstack_run_loop_set_timer_handler(&g_padTimer, createTimeout);
        btstack_run_loop_add_timer(&g_padTimer);
        break;
    }
    case GATTSERVICE_SUBEVENT_HID_REPORT_WRITTEN:
        g_rumbleBusy = g_rumbleStuck = 0;
        break;
    case GATTSERVICE_SUBEVENT_HID_REPORT: {
        const uint8_t *r = gattservice_subevent_hid_report_get_report(packet);
        int n = gattservice_subevent_hid_report_get_report_len(packet);
        char *p = g_report;
        for (int i = 0; i < n && p < g_report + sizeof(g_report) - 4; i++) p += sprintf(p, "%02x ", r[i]);
        if (g_reports++ < 5) say("report: %s", g_report);
        padFromXbox(r, n);
        break;
    }
    }
}

static void hciHandler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size)
{
    (void)channel; (void)size;
    if (type != HCI_EVENT_PACKET) return;
    switch (hci_event_packet_get_type(packet)) {
    case BTSTACK_EVENT_STATE:
        if (btstack_event_state_get_state(packet) != HCI_STATE_WORKING) break;
        say("Bluetooth ready");
        g_working = 1;
        scan();
        notify(TR("btxbox listo. Enciende el mando.", "btxbox ready. Turn the controller on."));
        break;
    case GAP_EVENT_ADVERTISING_REPORT:
        if (!g_connecting) advert(packet);
        break;
    case HCI_EVENT_META_GAP:
        if (hci_event_gap_meta_get_subevent_code(packet) != GAP_SUBEVENT_LE_CONNECTION_COMPLETE) break;
        btstack_run_loop_remove_timer(&g_connTimer);
        if (gap_subevent_le_connection_complete_get_status(packet) != ERROR_CODE_SUCCESS) { scan(); break; }
        g_con = gap_subevent_le_connection_complete_get_connection_handle(packet);
        g_state = "Pairing...";
        say("connected, requesting pairing");
        sm_request_pairing(g_con);
        break;
    case HCI_EVENT_DISCONNECTION_COMPLETE:
        say("disconnected, reason 0x%02x", hci_event_disconnection_complete_get_reason(packet));
        btstack_run_loop_remove_timer(&g_padTimer);
        btstack_run_loop_remove_timer(&g_batteryTimer);
        g_battery = -1;
        if (g_reports || g_padReady) notify(TR("Mando BT desconectado", "BT controller disconnected"));
        g_con = HCI_CON_HANDLE_INVALID;
        g_report[0] = 0;
        g_reports = 0;
        memset(g_rumbleSent, 0, sizeof(g_rumbleSent));
        g_rumbleBusy = g_rumbleStuck = 0;
        c4fPadDataNeutral(&g_data);
        g_shareDown = g_motion = g_viewDown = 0;
        g_viewClickUntil = 0;
        padSend();
        /* quitarlo, para que la PS4 y el juego noten la desconexion */
        if (g_padReady) {
            c4fVirtualPadRemove(&g_pad);
            g_padReady = 0;
            g_padState = "disconnected";
        }
        /* reanudar la busqueda cuando BTstack haya terminado de limpiar */
        btstack_run_loop_remove_timer(&g_scanTimer);
        btstack_run_loop_set_timer(&g_scanTimer, 500);
        btstack_run_loop_set_timer_handler(&g_scanTimer, scanLater);
        btstack_run_loop_add_timer(&g_scanTimer);
        break;
    }
}

static void smHandler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size)
{
    (void)channel; (void)size;
    int ready = 0;
    if (type != HCI_EVENT_PACKET) return;
    switch (hci_event_packet_get_type(packet)) {
    case SM_EVENT_JUST_WORKS_REQUEST:
        sm_just_works_confirm(sm_event_just_works_request_get_handle(packet));
        break;
    case SM_EVENT_PAIRING_COMPLETE:
        say("pairing: status 0x%02x reason 0x%02x",
            sm_event_pairing_complete_get_status(packet), sm_event_pairing_complete_get_reason(packet));
        if (sm_event_pairing_complete_get_status(packet) == ERROR_CODE_SUCCESS) ready = 1;
        else gap_disconnect(g_con);
        break;
    case SM_EVENT_REENCRYPTION_COMPLETE:
        say("encrypted reconnect: status 0x%02x", sm_event_reencryption_complete_get_status(packet));
        if (sm_event_reencryption_complete_get_status(packet) == ERROR_CODE_SUCCESS) ready = 1;
        else gap_disconnect(g_con);
        break;
    }
    if (ready) {
        g_state = "Opening the controller...";
        uint8_t ret = hids_host_connect(g_con, hidsHandler, HID_PROTOCOL_MODE_REPORT, &g_hids);
        say("hids_host_connect = 0x%02x", ret);
    }
}

/* ---------- web ---------- */
static const char PAGE[] =
"<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width'>\n"
"<title>PS4 Bluetooth Controller</title><style>\n"
"body{font:16px sans-serif;background:#111;color:#eee;max-width:720px;margin:auto;padding:12px}\n"
"button{padding:8px 14px;margin:3px}pre{background:#222;padding:8px;white-space:pre-wrap;word-break:break-all}\n"
".h{color:#6f6}.g{display:flex;flex-wrap:wrap;gap:6px}\n"
".b{border:1px solid #555;border-radius:6px;padding:8px;min-width:74px;text-align:center}.on{background:#2a7;color:#000}\n"
".st{width:120px;height:120px;border:1px solid #555;border-radius:50%;position:relative}\n"
".dot{width:16px;height:16px;border-radius:50%;background:#2a7;position:absolute}\n"
".tr{width:200px;height:14px;border:1px solid #555}.tr div{height:100%;background:#2a7;width:0}\n"
"</style>\n"
"<h2>Bluetooth controller on PS4</h2><p id=s></p>\n"
"<h3>Tester</h3><div class=g id=bt></div>\n"
"<div class=g style='margin-top:10px'><div class=st><div class=dot id=L></div></div><div class=st><div class=dot id=R></div></div>\n"
"<div>L2 <span id=v2></span><div class=tr><div id=t2></div></div>R2 <span id=w2></span><div class=tr><div id=u2></div></div></div></div>\n"
"<h3>Rumble</h3><button onclick=\"v(2)\">Strong motor</button><button onclick=\"v(3)\">Weak motor</button>\n"
"<button onclick=\"v(0)\">Left trigger</button><button onclick=\"v(1)\">Right trigger</button><p id=gm></p>\n"
"<p>Strength in games: <b id=gv></b><br><input type=range id=gr min=0 max=400 step=10 style='width:100%'\n"
"oninput=\"gv.textContent=this.value+' %'\" onchange=\"fetch('/gain?g='+this.value)\"></p>\n"
"<p>Controller battery: <b id=bat>-</b></p>\n"
"<h3>Motion (the Xbox controller has no gyro)</h3>\n"
"<p>Hold <b>Share</b> to turn motion on or off. While on: left stick tilts the controller, right stick aims, <b>RB</b> shakes it. A short tap is still PS4 Share. <b id=mo></b></p>\n"
"<p>Pointer speed <input type=range id=am min=20 max=300 step=10\n"
"oninput=\"av.textContent=this.value+' %'\" onchange=\"fetch('/aim?a='+this.value)\"> <b id=av></b></p>\n"
"<h3>Touchpad</h3><p><b>View</b> touches and clicks it. Hold <b>View</b> and move the right stick to swipe.</p>\n"
"<h3>PS4 notices</h3><select id=lg onchange=\"fetch('/lang?l='+this.value)\">\n"
"<option value=0>Console language</option><option value=1>Español</option><option value=2>English</option></select>\n"
"<h3>Pairing</h3><div id=l></div>\n"
"<button onclick=\"fetch('/forget')\">Forget controller</button><button onclick=\"fetch('/stop')\">Stop program</button>\n"
"<h3>Log</h3><pre id=g></pre><script>\n"
"const N=[[16384,'A / Cross'],[8192,'B / Circle'],[32768,'X / Square'],[4096,'Y / Triangle'],[1024,'LB / L1'],[2048,'RB / R1'],\n"
"[256,'LT / L2'],[512,'RT / R2'],[2,'L3'],[4,'R3'],[16,'Up'],[64,'Down'],[128,'Left'],[32,'Right'],\n"
"[8,'Menu / Options'],[1048576,'View / Touchpad'],[1,'Share'],[65536,'Xbox / PS']];\n"
"bt.innerHTML=N.map((x,i)=>`<div class=b id=b${i}>${x[1]}</div>`).join('');\n"
"const v=m=>fetch('/rumble?m='+m);\n"
"function dot(e,x,y){e.style.left=x/255*104+'px';e.style.top=y/255*104+'px'}\n"
"let last='';async function t(){try{let j=await(await fetch('/status')).json(),p=j.pad;\n"
"s.textContent=j.state;g.textContent=j.log;\n"
"N.forEach((x,i)=>document.getElementById('b'+i).classList.toggle('on',!!(p.b&x[0])));\n"
"dot(L,p.lx,p.ly);dot(R,p.rx,p.ry);v2.textContent=p.l2;w2.textContent=p.r2;t2.style.width=p.l2/2.55+'%';u2.style.width=p.r2/2.55+'%';\n"
"if(document.activeElement!==gr){gr.value=j.gain;gv.textContent=j.gain+' %'}\n"
"if(document.activeElement!==am){am.value=j.aim;av.textContent=j.aim+' %'}\n"
"bat.textContent=j.battery<0?'-':j.battery+' %';\n"
"mo.textContent=j.motion?'MOTION ON':'';if(document.activeElement!==lg)lg.value=j.lang;\n"
"gm.textContent='The game is asking for: strong '+j.game[0]+', weak '+j.game[1];\n"
"let h=j.devices.sort((a,b)=>b.hid-a.hid).map(d=>`<div class=${d.hid?'h':''}><button onclick=\"fetch('/pair?i=${d.i}')\">Pair</button> ${d.name||'(no name)'} ${d.addr} ${d.rssi} dBm</div>`).join('');\n"
"if(h!=last){l.innerHTML=h;last=h}}catch(e){s.textContent='No connection to the PS4'}setTimeout(t,120)}t()</script>\n";

static void quit(btstack_timer_source_t *t)
{
    (void)t;
    btstack_run_loop_trigger_exit();
}

static void reply(int fd, const char *type, const char *body, size_t len)
{
    char head[160];
    int n = snprintf(head, sizeof(head), "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n", type, len);
    if (!writeAll(fd, head, n)) writeAll(fd, body, len);
}

static void status(int fd)
{
    static char out[16384];
    int n = snprintf(out, sizeof(out), "{\"state\":\"%s. Virtual controller: %s\",\"report\":\"%s\",\"count\":%u,\"devices\":[",
                     g_state, g_padState, g_report, g_reports);
    for (int i = 0; i < g_nFound; i++)
        n += snprintf(out + n, sizeof(out) - n, "%s{\"i\":%d,\"name\":\"%s\",\"addr\":\"%s\",\"hid\":%d,\"rssi\":%d}",
                      i ? "," : "", i, g_found[i].name, bd_addr_to_str(g_found[i].addr), g_found[i].hid, g_found[i].rssi);
    n += snprintf(out + n, sizeof(out) - n,
                  "],\"pad\":{\"b\":%u,\"lx\":%d,\"ly\":%d,\"rx\":%d,\"ry\":%d,\"l2\":%d,\"r2\":%d},"
                  "\"game\":[%d,%d],\"gain\":%d,\"lang\":%d,\"motion\":%d,\"aim\":%d,\"battery\":%d,\"log\":\"",
                  g_data.buttons, g_data.lx, g_data.ly, g_data.rx, g_data.ry, g_data.l2, g_data.r2,
                  g_gameLarge, g_gameSmall, g_gain, g_langChoice, g_motion, g_aimSpeed, g_battery);
    for (const char *p = g_tail; *p && n < (int)sizeof(out) - 8; p++) {
        if (*p == '\n') { out[n++] = '\\'; out[n++] = 'n'; }
        else if ((unsigned char)*p >= 32 && *p != '"' && *p != '\\') out[n++] = *p;
    }
    n += snprintf(out + n, sizeof(out) - n, "\"}");
    reply(fd, "application/json", out, n);
}

static void webReady(btstack_data_source_t *ds, btstack_data_source_callback_type_t type)
{
    (void)type;
    int fd = accept(btstack_run_loop_get_data_source_fd(ds), NULL, NULL);
    if (fd < 0) return;
    struct timeval tv = { 0, 300000 };
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    char req[1024];
    ssize_t n = recv(fd, req, sizeof(req) - 1, 0);
    if (n > 0) {
        req[n] = 0;
        if (!strncmp(req, "GET /status", 11)) status(fd);
        else if (!strncmp(req, "GET /pair?i=", 12)) {
            int i = atoi(req + 12);
            if (g_working && !g_connecting && g_con == HCI_CON_HANDLE_INVALID && i >= 0 && i < g_nFound)
                connectTo(&g_found[i]);
            reply(fd, "text/plain", "ok", 2);
        } else if (!strncmp(req, "GET /rumble?m=", 14)) {
            int m = atoi(req + 14);
            if (m >= 0 && m < 4) { g_test = m; g_testUntil = nowMs() + 700; }
            reply(fd, "text/plain", "ok", 2);
        } else if (!strncmp(req, "GET /gain?g=", 12)) {
            int g = atoi(req + 12);
            if (g >= 0 && g <= 400) {
                g_gain = g;
                g_tlv->store_tag(&g_tlvContext, TAG_GAIN, (const uint8_t *)&g_gain, sizeof(g_gain));
            }
            reply(fd, "text/plain", "ok", 2);
        } else if (!strncmp(req, "GET /aim?a=", 11)) {
            int v = atoi(req + 11);
            if (v >= 20 && v <= 300) {
                g_aimSpeed = v;
                g_tlv->store_tag(&g_tlvContext, TAG_AIM, (const uint8_t *)&g_aimSpeed, sizeof(g_aimSpeed));
            }
            reply(fd, "text/plain", "ok", 2);
        } else if (!strncmp(req, "GET /lang?l=", 12)) {
            int l = atoi(req + 12);
            if (l >= 0 && l <= 2) {
                g_langChoice = l;
                g_tlv->store_tag(&g_tlvContext, TAG_LANG, (const uint8_t *)&g_langChoice, sizeof(g_langChoice));
                notify(TR("Avisos en espa\u00f1ol", "Notices in English"));
            }
            reply(fd, "text/plain", "ok", 2);
        } else if (!strncmp(req, "GET /forget", 11)) {
            if (g_saved.valid) gap_delete_bonding(g_saved.type, g_saved.addr);
            g_saved.valid = 0;
            g_tlv->delete_tag(&g_tlvContext, TAG_SAVED);
            if (g_con != HCI_CON_HANDLE_INVALID) gap_disconnect(g_con);
            reply(fd, "text/plain", "ok", 2);
        } else if (!strncmp(req, "GET /stop", 9)) {
            g_state = "Program stopped";
            reply(fd, "text/plain", "ok", 2);
            hci_power_control(HCI_POWER_OFF);
            btstack_run_loop_set_timer(&g_exitTimer, 1500);
            btstack_run_loop_set_timer_handler(&g_exitTimer, quit);
            btstack_run_loop_add_timer(&g_exitTimer);
        } else reply(fd, "text/html", PAGE, sizeof(PAGE) - 1);
    }
    close(fd);
}

static int webStart(void)
{
    static btstack_data_source_t ds;
    struct sockaddr_in a;
    int one = 1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&a, 0, sizeof(a));
    a.sin_len = sizeof(a);
    a.sin_family = AF_INET;
    a.sin_port = htons(PORT);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) || listen(fd, 4)) { close(fd); return -1; }
    btstack_run_loop_set_data_source_fd(&ds, fd);
    btstack_run_loop_set_data_source_handler(&ds, webReady);
    btstack_run_loop_enable_data_source_callbacks(&ds, DATA_SOURCE_CALLBACK_READ);
    btstack_run_loop_add_data_source(&ds);
    return fd;
}

static void run(void);

/* Hilo propio: pila grande y otra aparte para anotar un desbordamiento. */
static void *runThread(void *arg)
{
    static uint8_t altStack[64 * 1024];
    stack_t ss;
    (void)arg;
    memset(&ss, 0, sizeof(ss));
    ss.ss_sp = (void *)altStack;
    ss.ss_size = sizeof(altStack);
    sigaltstack(&ss, NULL);
    run();
    return NULL;
}

static void run(void)
{
    static btstack_data_source_t pipeSource;

    btstack_memory_init();
    btstack_run_loop_init(btstack_run_loop_posix_get_instance());

    if (pipe(g_pipe)) { notify("btxbox: cannot create the pipe"); return; }
    btstack_run_loop_set_data_source_fd(&pipeSource, g_pipe[0]);
    btstack_run_loop_set_data_source_handler(&pipeSource, pipeReady);
    btstack_run_loop_enable_data_source_callbacks(&pipeSource, DATA_SOURCE_CALLBACK_READ);
    btstack_run_loop_add_data_source(&pipeSource);

    int web = webStart();
    if (web < 0) { notify("btxbox: port 4265 is busy"); return; }

    hci_dump_init(&g_dump);
    hci_init(&g_transport, NULL);
    g_tlv = btstack_tlv_posix_init_instance(&g_tlvContext, DIR_PATH "/claves.tlv");
    btstack_tlv_set_instance(g_tlv, &g_tlvContext);
    le_device_db_tlv_configure(g_tlv, &g_tlvContext);
    if (g_tlv->get_tag(&g_tlvContext, TAG_SAVED, (uint8_t *)&g_saved, sizeof(g_saved)) != sizeof(g_saved))
        g_saved.valid = 0;
    int gain;
    if (g_tlv->get_tag(&g_tlvContext, TAG_GAIN, (uint8_t *)&gain, sizeof(gain)) == sizeof(gain) &&
        gain >= 0 && gain <= 400)
        g_gain = gain;
    int aim;
    if (g_tlv->get_tag(&g_tlvContext, TAG_AIM, (uint8_t *)&aim, sizeof(aim)) == sizeof(aim) &&
        aim >= 20 && aim <= 300)
        g_aimSpeed = aim;
    int lang;
    if (g_tlv->get_tag(&g_tlvContext, TAG_LANG, (uint8_t *)&lang, sizeof(lang)) == sizeof(lang) &&
        lang >= 0 && lang <= 2)
        g_langChoice = lang;

    l2cap_init();
    sm_init();
    sm_set_io_capabilities(IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
    sm_set_authentication_requirements(SM_AUTHREQ_SECURE_CONNECTION | SM_AUTHREQ_BONDING);
    gatt_client_init();
    att_db_util_init();
    att_db_util_add_service_uuid16(0x1800);
    att_db_util_add_characteristic_uuid16(0x2a00, ATT_PROPERTY_READ, ATT_SECURITY_NONE,
                                          ATT_SECURITY_NONE, (uint8_t *)"PS4", 3);
    att_server_init(att_db_util_get_address(), NULL, NULL);
    hids_host_init(g_descriptors, sizeof(g_descriptors));

    g_hciCb.callback = hciHandler;
    hci_add_event_handler(&g_hciCb);
    g_smCb.callback = smHandler;
    sm_add_event_handler(&g_smCb);

    c4fPadDataNeutral(&g_data);
    g_tickTimer.process = tick;
    btstack_run_loop_set_timer(&g_tickTimer, 16);
    btstack_run_loop_add_timer(&g_tickTimer);

    hci_power_control(HCI_POWER_ON);
    btstack_run_loop_execute();

    say("stopping");
    tClose();
    close(web);
}

int main(void)
{
    pid_t pid = getpid();
    uint8_t oldCaps[16], allCaps[16];
    uint64_t oldAuth;

    (void)mkdir(DIR_PATH, 0777);
    int lock = open(DIR_PATH "/lock", O_WRONLY | O_CREAT, 0666);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) {
        notify("btxbox is already running (port 4265)");
        if (lock >= 0) close(lock);
        return 1;
    }
    (void)rename(DIR_PATH "/btxbox.log", DIR_PATH "/btxbox.prev.log");
    g_log = open(DIR_PATH "/btxbox.log", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    say("btxbox: pid=%d firmware=0x%08x", pid, kernel_get_fw_version());

    oldAuth = kernel_get_ucred_authid(pid);
    if (!oldAuth || kernel_get_ucred_caps(pid, oldCaps) != 0) {
        notify("btxbox: cannot read permissions; nothing changed");
    } else {
        memset(allCaps, 0xff, sizeof(allCaps));
        kernel_set_ucred_authid(pid, 0x3800000000010003L);
        kernel_set_ucred_caps(pid, allCaps);
        if (usbLoad() || usbInit()) {
            notify("btxbox: cannot use USB");
        } else {
            if (usbFind()) notify("btxbox: Bluetooth adapter not found");
            else {
                sceUserServiceInitialize(NULL);
                detectLanguage();
                if (c4fMbusInit() || c4fPadInit()) {
                    g_padFailed = 1;
                    g_padState = "not available";
                    notify("btxbox: cannot use PS4 controllers");
                }
                pthread_attr_t attr;
                pthread_t thread;
                crashHandlers(1);
                pthread_attr_init(&attr);
                pthread_attr_setstacksize(&attr, 2 * 1024 * 1024);
                if (pthread_create(&thread, &attr, runThread, NULL) == 0) pthread_join(thread, NULL);
                else notify("btxbox: cannot start");
                pthread_attr_destroy(&attr);
                crashHandlers(0);
                if (g_padReady) c4fVirtualPadRemove(&g_pad);
                usbRelease(g_usb, 0);
                usbClose(g_usb);
            }
            usbExit();
        }
        kernel_set_ucred_authid(pid, oldAuth);
        kernel_set_ucred_caps(pid, oldCaps);
    }
    say("end");
    if (g_log >= 0) close(g_log);
    close(lock);
    return 0;
}
