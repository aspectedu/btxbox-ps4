/* Prueba de si o no: puede un payload manejar un adaptador Bluetooth USB en la PS4?
 *
 * Abre el primer adaptador Bluetooth USB, le manda HCI Reset y Read BD_ADDR y
 * lee las respuestas. No empareja nada ni crea mandos. Lo anota en
 * /data/btprueba.log y avisa en pantalla.
 *
 * libSceUsbd es libusb con otro prefijo; se carga con dlopen porque el SDK no
 * trae su stub. */
#include <dlfcn.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <ps4/kernel.h>

int sceKernelSendNotificationRequest(int unk0, void *req, size_t size, int unk1);

typedef struct {
    uint8_t  bLength, bDescriptorType;
    uint16_t bcdUSB;
    uint8_t  bDeviceClass, bDeviceSubClass, bDeviceProtocol, bMaxPacketSize0;
    uint16_t idVendor, idProduct, bcdDevice;
    uint8_t  iManufacturer, iProduct, iSerialNumber, bNumConfigurations;
} UsbDesc;

static int g_log = -1;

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
    if (g_log >= 0) { (void)write(g_log, line, n); fsync(g_log); }
}

static void notify(const char *text)
{
    struct { char unused[45]; char message[3075]; } req;
    memset(&req, 0, sizeof(req));
    snprintf(req.message, sizeof(req.message), "%s", text);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
    say("aviso: %s", text);
}

static int  (*usbInit)(void);
static void (*usbExit)(void);
static long (*usbList)(void ***);
static void (*usbFreeList)(void **, int);
static int  (*usbDesc)(void *, UsbDesc *);
static int  (*usbOpen)(void *, void **);
static void (*usbClose)(void *);
static int  (*usbDriverActive)(void *, int);
static int  (*usbDetach)(void *, int);
static int  (*usbAttach)(void *, int);
static int  (*usbClaim)(void *, int);
static int  (*usbRelease)(void *, int);
static int  (*usbControl)(void *, uint8_t, uint8_t, uint16_t, uint16_t, unsigned char *, uint16_t, unsigned int);
static int  (*usbInterrupt)(void *, unsigned char, unsigned char *, int, int *, unsigned int);

static int load(void)
{
    void *lib = dlopen("/system/common/lib/libSceUsbd.sprx", 2 | 0x100);
    say("dlopen libSceUsbd = %p", lib);
    if (!lib) return -1;
#define SYM(var, name) do { *(void **)&var = dlsym(lib, name); \
        say("%s = %p", name, *(void **)&var); if (!var) return -1; } while (0)
    SYM(usbInit, "sceUsbdInit");
    SYM(usbExit, "sceUsbdExit");
    SYM(usbList, "sceUsbdGetDeviceList");
    SYM(usbFreeList, "sceUsbdFreeDeviceList");
    SYM(usbDesc, "sceUsbdGetDeviceDescriptor");
    SYM(usbOpen, "sceUsbdOpen");
    SYM(usbClose, "sceUsbdClose");
    SYM(usbDriverActive, "sceUsbdKernelDriverActive");
    SYM(usbDetach, "sceUsbdDetachKernelDriver");
    SYM(usbAttach, "sceUsbdAttachKernelDriver");
    SYM(usbClaim, "sceUsbdClaimInterface");
    SYM(usbRelease, "sceUsbdReleaseInterface");
    SYM(usbControl, "sceUsbdControlTransfer");
    SYM(usbInterrupt, "sceUsbdInterruptTransfer");
    return 0;
}

/* Manda un comando HCI y espera su "Command Complete". */
static int hci(void *h, uint16_t opcode, uint8_t *out, int outSize)
{
    uint8_t cmd[3] = { (uint8_t)opcode, (uint8_t)(opcode >> 8), 0 };
    int ret = usbControl(h, 0x20, 0, 0, 0, cmd, sizeof(cmd), 2000);
    say("comando 0x%04x enviado = %d", opcode, ret);
    if (ret < 0) return -1;
    for (int tries = 0; tries < 8; tries++) {
        int got = 0;
        memset(out, 0, outSize);
        ret = usbInterrupt(h, 0x81, out, outSize, &got, 1000);
        say("evento: ret=%d bytes=%d code=0x%02x", ret, got, out[0]);
        if (got >= 6 && out[0] == 0x0e && (out[3] | (out[4] << 8)) == opcode)
            return out[5] == 0 ? 0 : -1;
    }
    return -1;
}

static void probe(void)
{
    void **list = NULL, *h = NULL;
    UsbDesc d;
    uint8_t ev[64];
    char text[200];
    int found = 0, detached = 0, ret;

    long count = usbList(&list);
    say("dispositivos USB: %ld", count);
    for (long i = 0; i < count && !found; i++) {
        if (usbDesc(list[i], &d) != 0) continue;
        say("  %04x:%04x clase %02x/%02x/%02x", d.idVendor, d.idProduct,
            d.bDeviceClass, d.bDeviceSubClass, d.bDeviceProtocol);
        /* clase Bluetooth, o el CSR8510 (0a12:0001) */
        if ((d.bDeviceClass == 0xe0 && d.bDeviceSubClass == 1 && d.bDeviceProtocol == 1) ||
            (d.idVendor == 0x0a12 && d.idProduct == 0x0001)) {
            found = 1;
            ret = usbOpen(list[i], &h);
            say("open = %d", ret);
            if (ret != 0) h = NULL;
        }
    }
    if (count >= 0) usbFreeList(list, 1);

    if (!found) { notify("Prueba BT: NO veo el adaptador. Conectalo al USB y repite."); return; }
    if (!h) { notify("Prueba BT: veo el adaptador pero NO se puede abrir."); return; }

    ret = usbDriverActive(h, 0);
    say("driver del sistema activo = %d", ret);
    if (ret == 1) {
        ret = usbDetach(h, 0);
        say("detach = %d", ret);
        detached = ret == 0;
    }
    ret = usbClaim(h, 0);
    say("claim = %d", ret);

    if (ret != 0) {
        notify("Prueba BT: NO. La PS4 no suelta el adaptador.");
    } else if (hci(h, 0x0c03, ev, sizeof(ev)) != 0) {       /* Reset */
        notify("Prueba BT: se abre, pero el adaptador no responde.");
    } else if (hci(h, 0x1009, ev, sizeof(ev)) != 0) {       /* Read BD_ADDR */
        notify("Prueba BT: responde al reset, pero no da su direccion.");
    } else {
        snprintf(text, sizeof(text), "Prueba BT: SI. Adaptador %02X:%02X:%02X:%02X:%02X:%02X controlado.",
                 ev[11], ev[10], ev[9], ev[8], ev[7], ev[6]);
        notify(text);
    }
    usbRelease(h, 0);
    if (detached) say("attach = %d", usbAttach(h, 0));
    usbClose(h);
}

int main(void)
{
    pid_t pid = getpid();
    uint8_t oldCaps[16], allCaps[16];
    uint64_t oldAuth;

    g_log = open("/data/btprueba.log", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    say("btprueba: pid=%d firmware=0x%08x", pid, kernel_get_fw_version());
    notify("Prueba BT: empezando...");

    /* El payload vive dentro de un proceso del sistema: guardar y devolver. */
    oldAuth = kernel_get_ucred_authid(pid);
    if (!oldAuth || kernel_get_ucred_caps(pid, oldCaps) != 0) {
        notify("Prueba BT: no puedo leer los permisos; no toco nada.");
    } else {
        memset(allCaps, 0xff, sizeof(allCaps));
        kernel_set_ucred_authid(pid, 0x3800000000010003L);
        kernel_set_ucred_caps(pid, allCaps);
        if (load() != 0) {
            notify("Prueba BT: NO. No se puede usar libSceUsbd.");
        } else {
            int ret = usbInit();
            say("sceUsbdInit = 0x%08x", (uint32_t)ret);
            if (ret != 0) notify("Prueba BT: NO. sceUsbdInit falla.");
            else { probe(); usbExit(); }
        }
        kernel_set_ucred_authid(pid, oldAuth);
        kernel_set_ucred_caps(pid, oldCaps);
    }
    say("fin");
    if (g_log >= 0) close(g_log);
    return 0;
}
