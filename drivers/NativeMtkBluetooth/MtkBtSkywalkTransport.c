/*
 * iPadOS 17.7.11 (21H461) Native Bluetooth H4 Kernel Transport:
 *   com.apple.uart.sk.bluetooth (kern_control stream socket) +
 *   Skywalk NEXUS_TYPE_KERNEL_PIPE (com.apple.kpipe.uart.bluetooth).
 *
 * Verified directly against 21H461 com.apple.driver.AppleOnboardSerial:
 *   - Control name:   com.apple.uart.sk.bluetooth
 *   - Nexus provider: com.apple.kpipe.uart.bluetooth
 *   - Sockopt IDs:
 *       0x40105412 (getopt, 16 B) -> Skywalk nexus instance uuid_t
 *       0x400C5413 (getopt, 12 B) -> channel spec {buf_size, tx_slots, rx_slots}
 *       0x800C5414 (setopt, 12 B) -> create/bind kernel pipe nexus for caller PID
 *       0x40487413 (getopt, 72 B) -> termios64 (TIOCGETA)
 *       0x80487414 (setopt, 72 B) -> termios64 (TIOCSETA)
 *
 * Zero external Apple kexts required: all Skywalk, kern_control, mbuf, lock,
 * and sysctl symbols are built directly into 21H461 XNU mach.a.
 * Zero __DATA,__mod_init_func constructors.
 */

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <sys/kpi_mbuf.h>
#include <sys/kern_control.h>
#include <kern/locks.h>
#include <uuid/uuid.h>
#include <string.h>

#include <skywalk/os_skywalk.h>
#include <skywalk/os_nexus.h>
#include <skywalk/os_channel.h>
#include <skywalk/os_packet.h>

#include "MtkBtTransport.h"

#define MTK_BT_RX_RING_SIZE       16384U
#define MTK_BT_RX_RING_MASK       (MTK_BT_RX_RING_SIZE - 1U)
#define MTK_BT_DEFAULT_BUF_SIZE   2048U
#define MTK_BT_DEFAULT_SLOTS      32U
#define MTK_BT_MIN_BUF_SIZE       256U
#define MTK_BT_MAX_BUF_SIZE       4096U
#define MTK_BT_MIN_SLOTS          8U
#define MTK_BT_MAX_SLOTS          256U
#define MTK_BT_TX_CHUNK_MAX       512U
#define MTK_BT_DEFAULT_BAUD       3000000ULL

struct mtk_bt_channel_spec {
    uint32_t buf_size;
    uint32_t tx_slots;
    uint32_t rx_slots;
};

struct mtk_bt_termios64 {
    uint64_t c_iflag;
    uint64_t c_oflag;
    uint64_t c_cflag;
    uint64_t c_lflag;
    uint8_t  c_cc[20];
    uint8_t  _pad[4];
    uint64_t c_ispeed;
    uint64_t c_ospeed;
};

_Static_assert(sizeof(struct mtk_bt_channel_spec) == 12U, "channel spec must be 12 bytes");
_Static_assert(sizeof(struct mtk_bt_termios64) == 72U, "termios64 must be 72 bytes");

struct mtk_bt_sk_state {
    lck_grp_t *lck_grp;
    lck_mtx_t *lock;

    struct mtk_bt_transport_ops ops;
    void *ops_ctx;
    bool registered;
    bool sysctls_registered;

    /* kern_control registration & active client */
    kern_ctl_ref kctl_ref;
    bool client_connected;
    uint32_t client_unit;

    /* Skywalk kernel pipe state */
    bool dom_prov_valid;
    bool dom_prov_owned;
    uuid_t dom_prov_uuid;
    nexus_controller_t nx_ctl;
    bool nx_prov_registered;
    uuid_t nx_prov_uuid;
    bool nx_inst_allocated;
    uuid_t nx_uuid;
    bool nx_port_bound;
    nexus_port_t nx_port;
    kern_pbufpool_t pbufpool;
    kern_channel_ring_t tx_ring;
    kern_channel_ring_t rx_ring;
    bool channel_connected;

    struct mtk_bt_channel_spec spec;
    struct mtk_bt_termios64 termios;

    /* Controller -> Userspace RX byte FIFO */
    uint8_t rx_fifo[MTK_BT_RX_RING_SIZE];
    uint32_t rx_head;
    uint32_t rx_tail;

    /* BlueTool / diagnostic status */
    int boot_result;
    bool power_in_progress;
    char firmware_label[64];

    /* Counters exported via mtk_bt_transport_get_stats() */
    uint64_t stat_connects;
    uint64_t stat_disconnects;
    uint64_t stat_tx_bytes;
    uint64_t stat_rx_bytes;
    uint64_t stat_rx_drops;
    uint64_t stat_tx_pkts;
    uint64_t stat_rx_pkts;
    uint64_t stat_nexus_setups;
};

static struct mtk_bt_sk_state g_bt_sk;

/*
 * BlueTool-compatible sysctls (mirrors UniXNU QcaBluetooth BlueTool contract):
 *   - kern.mtk_bt_boot     (RD int):    0 when controller ready, ENETDOWN/errno otherwise
 *   - kern.mtk_bt_power_on (RD proc):   reading triggers controller power-on & returns errno
 *   - kern.mtk_bt_firmware (RD string): live controller / firmware build label
 */
static int
mtk_bt_sysctl_boot_handler(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
    struct mtk_bt_sk_state *st = &g_bt_sk;
    int (*query_cb)(void *) = NULL;
    void *cb_ctx = NULL;
    int result = ENETDOWN;

    (void)oidp;
    (void)arg1;
    (void)arg2;
    if (req->newptr != USER_ADDR_NULL) {
        return EPERM;
    }

    if (st->registered && st->lock != NULL) {
        lck_mtx_lock(st->lock);
        result = st->boot_result;
        query_cb = st->ops.on_query_boot;
        cb_ctx = st->ops_ctx;
        lck_mtx_unlock(st->lock);
        if (query_cb != NULL) {
            result = query_cb(cb_ctx);
        }
    }
    return SYSCTL_OUT(req, &result, sizeof(result));
}

static int
mtk_bt_sysctl_power_on_handler(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
    struct mtk_bt_sk_state *st = &g_bt_sk;
    int (*power_cb)(void *) = NULL;
    void *cb_ctx = NULL;
    int result = ENODEV;

    (void)oidp;
    (void)arg1;
    (void)arg2;
    if (req->newptr != USER_ADDR_NULL) {
        return EPERM;
    }
    if (req->oldptr == USER_ADDR_NULL) {
        return SYSCTL_OUT(req, &result, sizeof(result));
    }

    if (!st->registered || st->lock == NULL) {
        return SYSCTL_OUT(req, &result, sizeof(result));
    }

    lck_mtx_lock(st->lock);
    if (st->power_in_progress) {
        lck_mtx_unlock(st->lock);
        return EBUSY;
    }
    power_cb = st->ops.on_power_on;
    cb_ctx = st->ops_ctx;
    if (power_cb != NULL) {
        st->power_in_progress = true;
    }
    lck_mtx_unlock(st->lock);

    if (power_cb != NULL) {
        result = power_cb(cb_ctx);
        lck_mtx_lock(st->lock);
        st->power_in_progress = false;
        st->boot_result = result;
        lck_mtx_unlock(st->lock);
    }

    return SYSCTL_OUT(req, &result, sizeof(result));
}

static int
mtk_bt_sysctl_firmware_handler(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
    struct mtk_bt_sk_state *st = &g_bt_sk;
    char label[64];

    (void)oidp;
    (void)arg1;
    (void)arg2;
    if (req->newptr != USER_ADDR_NULL) {
        return EPERM;
    }

    memset(label, 0, sizeof(label));
    if (st->registered && st->lock != NULL) {
        lck_mtx_lock(st->lock);
        strlcpy(label, st->firmware_label, sizeof(label));
        lck_mtx_unlock(st->lock);
    } else {
        strlcpy(label, "MT6789-MT6631-uninit", sizeof(label));
    }
    return sysctl_handle_string(oidp, label, sizeof(label), req);
}

static struct sysctl_oid g_oid_mtk_bt_boot = {
    .oid_parent   = &sysctl__kern_children,
    .oid_link     = { NULL },
    .oid_number   = OID_AUTO,
    .oid_kind     = CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    .oid_arg1     = NULL,
    .oid_arg2     = 0,
    .oid_name     = "mtk_bt_boot",
    .oid_handler  = mtk_bt_sysctl_boot_handler,
    .oid_fmt      = "I",
    .oid_descr    = "MT6789 Bluetooth bring-up errno (0=ready)",
    .oid_version  = SYSCTL_OID_VERSION,
    .oid_refcnt   = 0,
};

static struct sysctl_oid g_oid_mtk_bt_power_on = {
    .oid_parent   = &sysctl__kern_children,
    .oid_link     = { NULL },
    .oid_number   = OID_AUTO,
    .oid_kind     = CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    .oid_arg1     = NULL,
    .oid_arg2     = 0,
    .oid_name     = "mtk_bt_power_on",
    .oid_handler  = mtk_bt_sysctl_power_on_handler,
    .oid_fmt      = "I",
    .oid_descr    = "MT6789 Bluetooth on-demand startup request",
    .oid_version  = SYSCTL_OID_VERSION,
    .oid_refcnt   = 0,
};

static struct sysctl_oid g_oid_mtk_bt_firmware = {
    .oid_parent   = &sysctl__kern_children,
    .oid_link     = { NULL },
    .oid_number   = OID_AUTO,
    .oid_kind     = CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    .oid_arg1     = NULL,
    .oid_arg2     = 0,
    .oid_name     = "mtk_bt_firmware",
    .oid_handler  = mtk_bt_sysctl_firmware_handler,
    .oid_fmt      = "A",
    .oid_descr    = "MT6789 Bluetooth CONNSYS firmware label",
    .oid_version  = SYSCTL_OID_VERSION,
    .oid_refcnt   = 0,
};

static void
mtk_bt_termios_init_defaults(struct mtk_bt_termios64 *t)
{
    memset(t, 0, sizeof(*t));
    /* CS8 | CREAD | CLOCAL | CRTSCTS (standard Darwin H4 UART defaults) */
    t->c_cflag = 0x0000000000038B00ULL;
    t->c_ispeed = MTK_BT_DEFAULT_BAUD;
    t->c_ospeed = MTK_BT_DEFAULT_BAUD;
}

static uint32_t
mtk_bt_fifo_used_locked(const struct mtk_bt_sk_state *st)
{
    return (st->rx_head - st->rx_tail) & MTK_BT_RX_RING_MASK;
}

static uint32_t
mtk_bt_fifo_space_locked(const struct mtk_bt_sk_state *st)
{
    return (MTK_BT_RX_RING_SIZE - 1U) - mtk_bt_fifo_used_locked(st);
}

static uint32_t
mtk_bt_fifo_push_locked(struct mtk_bt_sk_state *st, const uint8_t *data, size_t len)
{
    uint32_t space = mtk_bt_fifo_space_locked(st);
    uint32_t to_copy = (len < (size_t)space) ? (uint32_t)len : space;
    uint32_t head = st->rx_head & MTK_BT_RX_RING_MASK;
    uint32_t first;

    if (to_copy == 0U) {
        return 0U;
    }

    first = MTK_BT_RX_RING_SIZE - head;
    if (first > to_copy) {
        first = to_copy;
    }
    memcpy(st->rx_fifo + head, data, first);
    if (to_copy > first) {
        memcpy(st->rx_fifo, data + first, to_copy - first);
    }
    st->rx_head = (st->rx_head + to_copy) & MTK_BT_RX_RING_MASK;
    return to_copy;
}

static uint32_t
mtk_bt_fifo_pop_locked(struct mtk_bt_sk_state *st, uint8_t *out, uint32_t max_len)
{
    uint32_t used = mtk_bt_fifo_used_locked(st);
    uint32_t to_copy = (max_len < used) ? max_len : used;
    uint32_t tail = st->rx_tail & MTK_BT_RX_RING_MASK;
    uint32_t first;

    if (to_copy == 0U) {
        return 0U;
    }

    first = MTK_BT_RX_RING_SIZE - tail;
    if (first > to_copy) {
        first = to_copy;
    }
    memcpy(out, st->rx_fifo + tail, first);
    if (to_copy > first) {
        memcpy(out + first, st->rx_fifo, to_copy - first);
    }
    st->rx_tail = (st->rx_tail + to_copy) & MTK_BT_RX_RING_MASK;
    return to_copy;
}

/* =========================================================================
 * Skywalk NEXUS_TYPE_KERNEL_PIPE Callbacks
 * ========================================================================= */

static errno_t
mtk_bt_dom_prov_init(kern_nexus_domain_provider_t domprov)
{
    (void)domprov;
    return 0;
}

static void
mtk_bt_dom_prov_fini(kern_nexus_domain_provider_t domprov)
{
    (void)domprov;
}

static errno_t
mtk_bt_nx_pre_connect(kern_nexus_provider_t nexus_prov, proc_t proc,
                      kern_nexus_t nexus, nexus_port_t port,
                      kern_channel_t channel, void **channel_context)
{
    (void)nexus_prov;
    (void)proc;
    (void)port;
    (void)channel;
    if (channel_context != NULL) {
        *channel_context = kern_nexus_get_context(nexus);
    }
    return 0;
}

static errno_t
mtk_bt_nx_connected(kern_nexus_provider_t nexus_prov, kern_nexus_t nexus,
                    kern_channel_t channel)
{
    struct mtk_bt_sk_state *st = (struct mtk_bt_sk_state *)kern_nexus_get_context(nexus);
    kern_channel_ring_t rx_ring = NULL;
    bool has_rx = false;

    (void)nexus_prov;
    (void)channel;
    if (st == NULL) {
        return EINVAL;
    }

    lck_mtx_lock(st->lock);
    st->channel_connected = true;
    rx_ring = st->rx_ring;
    has_rx = (mtk_bt_fifo_used_locked(st) > 0U);
    lck_mtx_unlock(st->lock);

    if (rx_ring != NULL && has_rx) {
        (void)kern_channel_notify(rx_ring, 0U);
    }
    return 0;
}

static void
mtk_bt_nx_pre_disconnect(kern_nexus_provider_t nexus_prov, kern_nexus_t nexus,
                         kern_channel_t channel)
{
    struct mtk_bt_sk_state *st = (struct mtk_bt_sk_state *)kern_nexus_get_context(nexus);

    (void)nexus_prov;
    (void)channel;
    if (st == NULL) {
        return;
    }

    lck_mtx_lock(st->lock);
    st->channel_connected = false;
    lck_mtx_unlock(st->lock);
}

static void
mtk_bt_nx_disconnected(kern_nexus_provider_t nexus_prov, kern_nexus_t nexus,
                       kern_channel_t channel)
{
    struct mtk_bt_sk_state *st = (struct mtk_bt_sk_state *)kern_nexus_get_context(nexus);

    (void)nexus_prov;
    (void)channel;
    if (st == NULL) {
        return;
    }

    lck_mtx_lock(st->lock);
    st->channel_connected = false;
    st->tx_ring = NULL;
    st->rx_ring = NULL;
    lck_mtx_unlock(st->lock);
}

static errno_t
mtk_bt_nx_ring_init(kern_nexus_provider_t nexus_prov, kern_nexus_t nexus,
                    kern_channel_t channel, kern_channel_ring_t ring,
                    boolean_t is_tx_ring, void **ring_context)
{
    struct mtk_bt_sk_state *st = (struct mtk_bt_sk_state *)kern_nexus_get_context(nexus);

    (void)nexus_prov;
    (void)channel;
    if (st == NULL) {
        return EINVAL;
    }

    if (ring_context != NULL) {
        *ring_context = st;
    }

    lck_mtx_lock(st->lock);
    if (is_tx_ring) {
        st->tx_ring = ring;
    } else {
        st->rx_ring = ring;
    }
    lck_mtx_unlock(st->lock);
    return 0;
}

static void
mtk_bt_nx_ring_fini(kern_nexus_provider_t nexus_prov, kern_nexus_t nexus,
                    kern_channel_ring_t ring)
{
    struct mtk_bt_sk_state *st = (struct mtk_bt_sk_state *)kern_nexus_get_context(nexus);

    (void)nexus_prov;
    if (st == NULL) {
        return;
    }

    lck_mtx_lock(st->lock);
    if (st->tx_ring == ring) {
        st->tx_ring = NULL;
    }
    if (st->rx_ring == ring) {
        st->rx_ring = NULL;
    }
    lck_mtx_unlock(st->lock);
}

static errno_t
mtk_bt_nx_sync_tx(kern_nexus_provider_t nexus_prov, kern_nexus_t nexus,
                  kern_channel_ring_t ring, uint32_t flags)
{
    struct mtk_bt_sk_state *st = (struct mtk_bt_sk_state *)kern_nexus_get_context(nexus);
    kern_pbufpool_t pp = NULL;
    kern_channel_slot_t slot;
    kern_channel_slot_t last = NULL;
    void (*tx_cb)(void *, const uint8_t *, size_t) = NULL;
    void *tx_ctx = NULL;
    uint8_t bounce[MTK_BT_TX_CHUNK_MAX];

    (void)nexus_prov;
    (void)flags;
    if (st == NULL) {
        return EINVAL;
    }

    lck_mtx_lock(st->lock);
    pp = st->pbufpool;
    tx_cb = st->ops.on_tx_bytes;
    tx_ctx = st->ops_ctx;
    lck_mtx_unlock(st->lock);

    if (pp == NULL) {
        return 0;
    }

    slot = kern_channel_get_next_slot(ring, NULL, NULL);
    while (slot != NULL) {
        kern_packet_t pkt = kern_channel_slot_get_packet(ring, slot);
        if (pkt != 0ULL) {
            kern_buflet_t bft = kern_packet_get_next_buflet(pkt, NULL);
            while (bft != NULL) {
                uint8_t *base = (uint8_t *)kern_buflet_get_data_address(bft);
                uint32_t off = kern_buflet_get_data_offset(bft);
                uint32_t dlen = kern_buflet_get_data_length(bft);
                uint32_t pos = 0U;

                while (base != NULL && pos < dlen) {
                    uint32_t chunk = dlen - pos;
                    if (chunk > MTK_BT_TX_CHUNK_MAX) {
                        chunk = MTK_BT_TX_CHUNK_MAX;
                    }
                    memcpy(bounce, base + off + pos, chunk);
                    if (tx_cb != NULL) {
                        tx_cb(tx_ctx, bounce, chunk);
                    }
                    lck_mtx_lock(st->lock);
                    st->stat_tx_bytes += chunk;
                    lck_mtx_unlock(st->lock);
                    pos += chunk;
                }
                bft = kern_packet_get_next_buflet(pkt, bft);
            }

            lck_mtx_lock(st->lock);
            st->stat_tx_pkts++;
            lck_mtx_unlock(st->lock);

            (void)kern_channel_slot_detach_packet(ring, slot, pkt);
            kern_pbufpool_free(pp, pkt);
        }
        last = slot;
        slot = kern_channel_get_next_slot(ring, slot, NULL);
    }

    if (last != NULL) {
        kern_channel_advance_slot(ring, last);
        (void)kern_channel_reclaim(ring);
    }
    return 0;
}

static errno_t
mtk_bt_nx_sync_rx(kern_nexus_provider_t nexus_prov, kern_nexus_t nexus,
                  kern_channel_ring_t ring, uint32_t flags)
{
    struct mtk_bt_sk_state *st = (struct mtk_bt_sk_state *)kern_nexus_get_context(nexus);
    kern_pbufpool_t pp = NULL;
    kern_channel_slot_t slot;
    kern_channel_slot_t last = NULL;

    (void)nexus_prov;
    (void)flags;
    if (st == NULL) {
        return EINVAL;
    }

    (void)kern_channel_reclaim(ring);

    lck_mtx_lock(st->lock);
    pp = st->pbufpool;
    lck_mtx_unlock(st->lock);

    if (pp == NULL) {
        return 0;
    }

    for (;;) {
        kern_packet_t pkt = 0ULL;
        kern_buflet_t bft;
        uint8_t *dst;
        uint32_t limit;
        uint32_t got;
        errno_t err;

        lck_mtx_lock(st->lock);
        if (mtk_bt_fifo_used_locked(st) == 0U) {
            lck_mtx_unlock(st->lock);
            break;
        }
        lck_mtx_unlock(st->lock);

        slot = kern_channel_get_next_slot(ring, last, NULL);
        if (slot == NULL) {
            break;
        }

        err = kern_pbufpool_alloc_nosleep(pp, 1U, &pkt);
        if (err != 0 || pkt == 0ULL) {
            break;
        }

        bft = kern_packet_get_next_buflet(pkt, NULL);
        if (bft == NULL) {
            kern_pbufpool_free(pp, pkt);
            break;
        }

        dst = (uint8_t *)kern_buflet_get_data_address(bft);
        limit = kern_buflet_get_data_limit(bft);
        if (dst == NULL || limit == 0U) {
            kern_pbufpool_free(pp, pkt);
            break;
        }

        lck_mtx_lock(st->lock);
        got = mtk_bt_fifo_pop_locked(st, dst, limit);
        lck_mtx_unlock(st->lock);

        if (got == 0U) {
            kern_pbufpool_free(pp, pkt);
            break;
        }

        (void)kern_buflet_set_data_offset(bft, 0U);
        (void)kern_buflet_set_data_length(bft, got);
        err = kern_packet_finalize(pkt);
        if (err != 0) {
            kern_pbufpool_free(pp, pkt);
            lck_mtx_lock(st->lock);
            st->stat_rx_drops += got;
            lck_mtx_unlock(st->lock);
            break;
        }

        err = kern_channel_slot_attach_packet(ring, slot, pkt);
        if (err != 0) {
            kern_pbufpool_free(pp, pkt);
            lck_mtx_lock(st->lock);
            st->stat_rx_drops += got;
            lck_mtx_unlock(st->lock);
            break;
        }

        lck_mtx_lock(st->lock);
        st->stat_rx_pkts++;
        lck_mtx_unlock(st->lock);
        last = slot;
    }

    if (last != NULL) {
        kern_channel_advance_slot(ring, last);
    }
    return 0;
}

static void
mtk_bt_teardown_nexus_unlocked(struct mtk_bt_sk_state *st)
{
    nexus_controller_t ctl;
    kern_pbufpool_t pp;
    uuid_t nx_uuid;
    uuid_t prov_uuid;
    nexus_port_t port;
    bool port_bound;
    bool inst_alloc;
    bool prov_reg;

    lck_mtx_lock(st->lock);
    ctl = st->nx_ctl;
    pp = st->pbufpool;
    memcpy(nx_uuid, st->nx_uuid, sizeof(uuid_t));
    memcpy(prov_uuid, st->nx_prov_uuid, sizeof(uuid_t));
    port = st->nx_port;
    port_bound = st->nx_port_bound;
    inst_alloc = st->nx_inst_allocated;
    prov_reg = st->nx_prov_registered;

    st->channel_connected = false;
    st->tx_ring = NULL;
    st->rx_ring = NULL;
    st->nx_port_bound = false;
    st->nx_inst_allocated = false;
    st->nx_prov_registered = false;
    st->pbufpool = NULL;
    memset(st->nx_uuid, 0, sizeof(uuid_t));
    memset(st->nx_prov_uuid, 0, sizeof(uuid_t));
    lck_mtx_unlock(st->lock);

    if (ctl != NULL) {
        if (port_bound && inst_alloc) {
            (void)kern_nexus_controller_unbind_provider_instance(ctl, nx_uuid, port);
        }
        if (inst_alloc) {
            (void)kern_nexus_controller_free_provider_instance(ctl, nx_uuid);
        }
        if (prov_reg) {
            (void)kern_nexus_controller_deregister_provider(ctl, prov_uuid);
        }
    }
    if (pp != NULL) {
        kern_pbufpool_destroy(pp);
    }
}

static errno_t
mtk_bt_setup_nexus_for_spec(struct mtk_bt_sk_state *st,
                            const struct mtk_bt_channel_spec *req)
{
    struct mtk_bt_channel_spec clamped = *req;
    struct kern_pbufpool_init pp_init;
    struct kern_nexus_provider_init prov_init;
    struct kern_nexus_init nx_init;
    nexus_attr_t nxa = NULL;
    kern_pbufpool_t pp = NULL;
    uuid_t prov_uuid;
    uuid_t nx_uuid;
    uuid_t zero_uuid;
    nexus_port_t port = NEXUS_PORT_KERNEL_PIPE_CLIENT;
    nexus_name_t prov_name;
    errno_t err;

    if (clamped.buf_size < MTK_BT_MIN_BUF_SIZE) {
        clamped.buf_size = MTK_BT_DEFAULT_BUF_SIZE;
    } else if (clamped.buf_size > MTK_BT_MAX_BUF_SIZE) {
        clamped.buf_size = MTK_BT_MAX_BUF_SIZE;
    }
    if (clamped.tx_slots < MTK_BT_MIN_SLOTS) {
        clamped.tx_slots = MTK_BT_DEFAULT_SLOTS;
    } else if (clamped.tx_slots > MTK_BT_MAX_SLOTS) {
        clamped.tx_slots = MTK_BT_MAX_SLOTS;
    }
    if (clamped.rx_slots < MTK_BT_MIN_SLOTS) {
        clamped.rx_slots = MTK_BT_DEFAULT_SLOTS;
    } else if (clamped.rx_slots > MTK_BT_MAX_SLOTS) {
        clamped.rx_slots = MTK_BT_MAX_SLOTS;
    }

    mtk_bt_teardown_nexus_unlocked(st);

    if (!st->dom_prov_valid || st->nx_ctl == NULL) {
        return ENXIO;
    }

    memset(&pp_init, 0, sizeof(pp_init));
    pp_init.kbi_version = KERN_PBUFPOOL_CURRENT_VERSION;
    strlcpy((char *)pp_init.kbi_name, MTK_BT_NEXUS_PROVIDER_NAME, sizeof(pp_init.kbi_name));
    pp_init.kbi_flags = KBIF_QUANTUM | KBIF_USER_ACCESS |
                        KBIF_VIRTUAL_DEVICE | KBIF_PERSISTENT;
    pp_init.kbi_packets = clamped.tx_slots + clamped.rx_slots + 32U;
    pp_init.kbi_max_frags = 1U;
    pp_init.kbi_bufsize = clamped.buf_size;

    err = kern_pbufpool_create(&pp_init, &pp, NULL);
    if (err != 0) {
        return err;
    }

    err = kern_nexus_attr_create(&nxa);
    if (err != 0) {
        kern_pbufpool_destroy(pp);
        return err;
    }

    (void)kern_nexus_attr_set(nxa, NEXUS_ATTR_TX_RINGS, 1ULL);
    (void)kern_nexus_attr_set(nxa, NEXUS_ATTR_RX_RINGS, 1ULL);
    (void)kern_nexus_attr_set(nxa, NEXUS_ATTR_TX_SLOTS, clamped.tx_slots);
    (void)kern_nexus_attr_set(nxa, NEXUS_ATTR_RX_SLOTS, clamped.rx_slots);
    (void)kern_nexus_attr_set(nxa, NEXUS_ATTR_SLOT_BUF_SIZE, clamped.buf_size);
    (void)kern_nexus_attr_set(nxa, NEXUS_ATTR_USER_CHANNEL, 1ULL);

    memset(&prov_init, 0, sizeof(prov_init));
    prov_init.nxpi_version = KERN_NEXUS_PROVIDER_CURRENT_VERSION;
    prov_init.nxpi_flags = NXPIF_VIRTUAL_DEVICE;
    prov_init.nxpi_pre_connect = mtk_bt_nx_pre_connect;
    prov_init.nxpi_connected = mtk_bt_nx_connected;
    prov_init.nxpi_pre_disconnect = mtk_bt_nx_pre_disconnect;
    prov_init.nxpi_disconnected = mtk_bt_nx_disconnected;
    prov_init.nxpi_ring_init = mtk_bt_nx_ring_init;
    prov_init.nxpi_ring_fini = mtk_bt_nx_ring_fini;
    prov_init.nxpi_sync_tx = mtk_bt_nx_sync_tx;
    prov_init.nxpi_sync_rx = mtk_bt_nx_sync_rx;

    memset(prov_name, 0, sizeof(prov_name));
    strlcpy((char *)prov_name, MTK_BT_NEXUS_PROVIDER_NAME, sizeof(prov_name));
    memset(prov_uuid, 0, sizeof(prov_uuid));

    err = kern_nexus_controller_register_provider(
        st->nx_ctl, st->dom_prov_uuid, prov_name,
        &prov_init, (uint32_t)sizeof(prov_init), nxa, &prov_uuid);
    kern_nexus_attr_destroy(nxa);
    if (err != 0) {
        kern_pbufpool_destroy(pp);
        return err;
    }

    memset(&nx_init, 0, sizeof(nx_init));
    nx_init.nxi_version = KERN_NEXUS_CURRENT_VERSION;
    nx_init.nxi_flags = 0U;
    nx_init.nxi_tx_pbufpool = pp;
    nx_init.nxi_rx_pbufpool = pp;
    memset(nx_uuid, 0, sizeof(nx_uuid));

    err = kern_nexus_controller_alloc_provider_instance(
        st->nx_ctl, prov_uuid, st, NULL, &nx_uuid, &nx_init);
    if (err != 0) {
        (void)kern_nexus_controller_deregister_provider(st->nx_ctl, prov_uuid);
        kern_pbufpool_destroy(pp);
        return err;
    }

    memset(zero_uuid, 0, sizeof(zero_uuid));
    err = kern_nexus_controller_bind_provider_instance(
        st->nx_ctl, nx_uuid, &port, proc_pid(current_proc()),
        zero_uuid, NULL, 0U, NEXUS_BIND_PID);
    if (err != 0) {
        (void)kern_nexus_controller_free_provider_instance(st->nx_ctl, nx_uuid);
        (void)kern_nexus_controller_deregister_provider(st->nx_ctl, prov_uuid);
        kern_pbufpool_destroy(pp);
        return err;
    }

    lck_mtx_lock(st->lock);
    st->pbufpool = pp;
    memcpy(st->nx_prov_uuid, prov_uuid, sizeof(uuid_t));
    st->nx_prov_registered = true;
    memcpy(st->nx_uuid, nx_uuid, sizeof(uuid_t));
    st->nx_inst_allocated = true;
    st->nx_port = port;
    st->nx_port_bound = true;
    st->spec = clamped;
    st->stat_nexus_setups++;
    lck_mtx_unlock(st->lock);
    return 0;
}

/* =========================================================================
 * BSD kern_control (com.apple.uart.sk.bluetooth) Callbacks
 * ========================================================================= */

static errno_t
mtk_bt_ctl_connect(kern_ctl_ref kctlref, struct sockaddr_ctl *sac, void **unitinfo)
{
    struct mtk_bt_sk_state *st = &g_bt_sk;
    void (*state_cb)(void *, bool) = NULL;
    int (*power_cb)(void *) = NULL;
    void *cb_ctx = NULL;

    (void)kctlref;
    if (sac == NULL) {
        return EINVAL;
    }

    lck_mtx_lock(st->lock);
    if (st->client_connected) {
        lck_mtx_unlock(st->lock);
        return EBUSY;
    }
    st->client_connected = true;
    st->client_unit = sac->sc_unit;
    st->rx_head = 0U;
    st->rx_tail = 0U;
    st->stat_connects++;
    state_cb = st->ops.on_client_state;
    power_cb = st->ops.on_power_on;
    cb_ctx = st->ops_ctx;
    lck_mtx_unlock(st->lock);

    if (unitinfo != NULL) {
        *unitinfo = st;
    }
    /* Connecting to UART.SK also powers on the controller if not yet awake */
    if (power_cb != NULL) {
        int prc = power_cb(cb_ctx);
        lck_mtx_lock(st->lock);
        st->boot_result = prc;
        lck_mtx_unlock(st->lock);
    }
    if (state_cb != NULL) {
        state_cb(cb_ctx, true);
    }
    return 0;
}

static errno_t
mtk_bt_ctl_disconnect(kern_ctl_ref kctlref, u_int32_t unit, void *unitinfo)
{
    struct mtk_bt_sk_state *st = (unitinfo != NULL)
        ? (struct mtk_bt_sk_state *)unitinfo : &g_bt_sk;
    void (*state_cb)(void *, bool) = NULL;
    void *cb_ctx = NULL;

    (void)kctlref;
    (void)unit;

    mtk_bt_teardown_nexus_unlocked(st);

    lck_mtx_lock(st->lock);
    st->client_connected = false;
    st->client_unit = 0U;
    st->stat_disconnects++;
    state_cb = st->ops.on_client_state;
    cb_ctx = st->ops_ctx;
    lck_mtx_unlock(st->lock);

    if (state_cb != NULL) {
        state_cb(cb_ctx, false);
    }
    return 0;
}

static errno_t
mtk_bt_ctl_send(kern_ctl_ref kctlref, u_int32_t unit, void *unitinfo,
                mbuf_t m, int flags)
{
    struct mtk_bt_sk_state *st = (unitinfo != NULL)
        ? (struct mtk_bt_sk_state *)unitinfo : &g_bt_sk;
    void (*tx_cb)(void *, const uint8_t *, size_t) = NULL;
    void *tx_ctx = NULL;
    mbuf_t cur;

    (void)kctlref;
    (void)unit;
    (void)flags;

    lck_mtx_lock(st->lock);
    tx_cb = st->ops.on_tx_bytes;
    tx_ctx = st->ops_ctx;
    lck_mtx_unlock(st->lock);

    for (cur = m; cur != NULL; cur = mbuf_next(cur)) {
        size_t len = mbuf_len(cur);
        const uint8_t *ptr = (const uint8_t *)mbuf_data(cur);
        if (ptr != NULL && len > 0U) {
            if (tx_cb != NULL) {
                tx_cb(tx_ctx, ptr, len);
            }
            lck_mtx_lock(st->lock);
            st->stat_tx_bytes += len;
            st->stat_tx_pkts++;
            lck_mtx_unlock(st->lock);
        }
    }

    if (m != NULL) {
        mbuf_freem(m);
    }
    return 0;
}

static errno_t
mtk_bt_ctl_setopt(kern_ctl_ref kctlref, u_int32_t unit, void *unitinfo,
                  int opt, void *data, size_t len)
{
    struct mtk_bt_sk_state *st = (unitinfo != NULL)
        ? (struct mtk_bt_sk_state *)unitinfo : &g_bt_sk;
    uint32_t uopt = (uint32_t)opt;

    (void)kctlref;
    (void)unit;

    if (uopt == MTK_BT_SOCKOPT_SET_CHANNEL_SPEC) {
        struct mtk_bt_channel_spec req;
        if (data == NULL || len < sizeof(req)) {
            return EINVAL;
        }
        memcpy(&req, data, sizeof(req));
        return mtk_bt_setup_nexus_for_spec(st, &req);
    }

    if (uopt == MTK_BT_SOCKOPT_SET_TERMIOS) {
        struct mtk_bt_termios64 t;
        if (data == NULL || len < sizeof(t)) {
            return EINVAL;
        }
        memcpy(&t, data, sizeof(t));
        lck_mtx_lock(st->lock);
        st->termios = t;
        lck_mtx_unlock(st->lock);
        return 0;
    }

    return ENOPROTOOPT;
}

static errno_t
mtk_bt_ctl_getopt(kern_ctl_ref kctlref, u_int32_t unit, void *unitinfo,
                  int opt, void *data, size_t *len)
{
    struct mtk_bt_sk_state *st = (unitinfo != NULL)
        ? (struct mtk_bt_sk_state *)unitinfo : &g_bt_sk;
    uint32_t uopt = (uint32_t)opt;

    (void)kctlref;
    (void)unit;
    if (len == NULL) {
        return EINVAL;
    }

    if (uopt == MTK_BT_SOCKOPT_GET_UUID) {
        if (data == NULL) {
            *len = sizeof(uuid_t);
            return 0;
        }
        if (*len < sizeof(uuid_t)) {
            return EINVAL;
        }
        lck_mtx_lock(st->lock);
        if (!st->nx_inst_allocated) {
            lck_mtx_unlock(st->lock);
            return ENOENT;
        }
        memcpy(data, st->nx_uuid, sizeof(uuid_t));
        lck_mtx_unlock(st->lock);
        *len = sizeof(uuid_t);
        return 0;
    }

    if (uopt == MTK_BT_SOCKOPT_GET_CHANNEL_SPEC) {
        if (data == NULL) {
            *len = sizeof(struct mtk_bt_channel_spec);
            return 0;
        }
        if (*len < sizeof(struct mtk_bt_channel_spec)) {
            return EINVAL;
        }
        lck_mtx_lock(st->lock);
        memcpy(data, &st->spec, sizeof(st->spec));
        lck_mtx_unlock(st->lock);
        *len = sizeof(struct mtk_bt_channel_spec);
        return 0;
    }

    if (uopt == MTK_BT_SOCKOPT_GET_TERMIOS) {
        if (data == NULL) {
            *len = sizeof(struct mtk_bt_termios64);
            return 0;
        }
        if (*len < sizeof(struct mtk_bt_termios64)) {
            return EINVAL;
        }
        lck_mtx_lock(st->lock);
        memcpy(data, &st->termios, sizeof(st->termios));
        lck_mtx_unlock(st->lock);
        *len = sizeof(struct mtk_bt_termios64);
        return 0;
    }

    return ENOPROTOOPT;
}

/* =========================================================================
 * Public Transport API (called from NativeMtkBluetooth.cpp)
 * ========================================================================= */

int
mtk_bt_transport_register(const struct mtk_bt_transport_ops *ops, void *ctx)
{
    struct mtk_bt_sk_state *st = &g_bt_sk;
    struct kern_nexus_domain_provider_init dp_init;
    nexus_domain_provider_name_t dom_name;
    struct kern_ctl_reg kreg;
    errno_t err;

    if (st->registered) {
        return 0;
    }

    memset(st, 0, sizeof(*st));
    st->lck_grp = lck_grp_alloc_init("NativeMtkBluetooth", LCK_GRP_ATTR_NULL);
    if (st->lck_grp == NULL) {
        return ENOMEM;
    }
    st->lock = lck_mtx_alloc_init(st->lck_grp, LCK_ATTR_NULL);
    if (st->lock == NULL) {
        lck_grp_free(st->lck_grp);
        st->lck_grp = NULL;
        return ENOMEM;
    }

    if (ops != NULL) {
        st->ops = *ops;
    }
    st->ops_ctx = ctx;
    st->spec.buf_size = MTK_BT_DEFAULT_BUF_SIZE;
    st->spec.tx_slots = MTK_BT_DEFAULT_SLOTS;
    st->spec.rx_slots = MTK_BT_DEFAULT_SLOTS;
    st->boot_result = ENETDOWN;
    strlcpy(st->firmware_label, "MT6789-MT6631-soc2_2", sizeof(st->firmware_label));
    mtk_bt_termios_init_defaults(&st->termios);

    /* Register Skywalk NEXUS_TYPE_KERNEL_PIPE domain provider & controller */
    memset(&dp_init, 0, sizeof(dp_init));
    dp_init.nxdpi_version = KERN_NEXUS_DOMAIN_PROVIDER_CURRENT_VERSION;
    dp_init.nxdpi_flags = 0U;
    dp_init.nxdpi_init = mtk_bt_dom_prov_init;
    dp_init.nxdpi_fini = mtk_bt_dom_prov_fini;

    memset(dom_name, 0, sizeof(dom_name));
    strlcpy((char *)dom_name, MTK_BT_DOMAIN_PROVIDER_NAME, sizeof(dom_name));

    err = kern_nexus_register_domain_provider(
        NEXUS_TYPE_KERNEL_PIPE, dom_name, &dp_init,
        (uint32_t)sizeof(dp_init), &st->dom_prov_uuid);
    if (err != 0) {
        /* Fall back to default built-in kpipe domain provider if already registered */
        err = kern_nexus_get_default_domain_provider(
            NEXUS_TYPE_KERNEL_PIPE, &st->dom_prov_uuid);
        if (err != 0) {
            goto fail;
        }
        st->dom_prov_valid = true;
        st->dom_prov_owned = false;
    } else {
        st->dom_prov_valid = true;
        st->dom_prov_owned = true;
    }

    err = kern_nexus_controller_create(&st->nx_ctl);
    if (err != 0) {
        goto fail;
    }

    /* Register com.apple.uart.sk.bluetooth BSD kern_control stream socket */
    memset(&kreg, 0, sizeof(kreg));
    strlcpy(kreg.ctl_name, MTK_BT_KCTL_NAME, sizeof(kreg.ctl_name));
    kreg.ctl_flags = CTL_FLAG_REG_SOCK_STREAM;
    kreg.ctl_sendsize = 16384U;
    kreg.ctl_recvsize = 16384U;
    kreg.ctl_connect = mtk_bt_ctl_connect;
    kreg.ctl_disconnect = mtk_bt_ctl_disconnect;
    kreg.ctl_send = mtk_bt_ctl_send;
    kreg.ctl_setopt = mtk_bt_ctl_setopt;
    kreg.ctl_getopt = mtk_bt_ctl_getopt;

    err = ctl_register(&kreg, &st->kctl_ref);
    if (err != 0) {
        goto fail;
    }

    /* Register kern.mtk_bt_{boot,power_on,firmware} diagnostic sysctls */
    sysctl_register_oid(&g_oid_mtk_bt_boot);
    sysctl_register_oid(&g_oid_mtk_bt_power_on);
    sysctl_register_oid(&g_oid_mtk_bt_firmware);
    st->sysctls_registered = true;
    st->registered = true;
    return 0;

fail:
    if (st->nx_ctl != NULL) {
        kern_nexus_controller_destroy(st->nx_ctl);
        st->nx_ctl = NULL;
    }
    if (st->dom_prov_owned) {
        (void)kern_nexus_deregister_domain_provider(st->dom_prov_uuid);
        st->dom_prov_owned = false;
    }
    st->dom_prov_valid = false;
    lck_mtx_free(st->lock, st->lck_grp);
    lck_grp_free(st->lck_grp);
    st->lock = NULL;
    st->lck_grp = NULL;
    return err;
}

void
mtk_bt_transport_unregister(void)
{
    struct mtk_bt_sk_state *st = &g_bt_sk;

    if (!st->registered) {
        return;
    }

    if (st->sysctls_registered) {
        sysctl_unregister_oid(&g_oid_mtk_bt_firmware);
        sysctl_unregister_oid(&g_oid_mtk_bt_power_on);
        sysctl_unregister_oid(&g_oid_mtk_bt_boot);
        st->sysctls_registered = false;
    }

    if (st->kctl_ref != NULL) {
        (void)ctl_deregister(st->kctl_ref);
        st->kctl_ref = NULL;
    }

    mtk_bt_teardown_nexus_unlocked(st);

    if (st->nx_ctl != NULL) {
        kern_nexus_controller_destroy(st->nx_ctl);
        st->nx_ctl = NULL;
    }
    if (st->dom_prov_owned) {
        (void)kern_nexus_deregister_domain_provider(st->dom_prov_uuid);
        st->dom_prov_owned = false;
    }
    st->dom_prov_valid = false;

    st->registered = false;
    if (st->lock != NULL && st->lck_grp != NULL) {
        lck_mtx_free(st->lock, st->lck_grp);
        lck_grp_free(st->lck_grp);
        st->lock = NULL;
        st->lck_grp = NULL;
    }
}

size_t
mtk_bt_transport_deliver_rx(const uint8_t *data, size_t len)
{
    struct mtk_bt_sk_state *st = &g_bt_sk;
    kern_channel_ring_t rx_ring = NULL;
    kern_ctl_ref kctl = NULL;
    uint32_t unit = 0U;
    bool use_kctl_fallback = false;
    uint32_t pushed = 0U;

    if (!st->registered || data == NULL || len == 0U) {
        return 0U;
    }

    lck_mtx_lock(st->lock);
    if (st->channel_connected && st->rx_ring != NULL) {
        pushed = mtk_bt_fifo_push_locked(st, data, len);
        st->stat_rx_bytes += pushed;
        if (pushed < len) {
            st->stat_rx_drops += (uint64_t)(len - pushed);
        }
        rx_ring = st->rx_ring;
    } else if (st->client_connected && st->kctl_ref != NULL) {
        kctl = st->kctl_ref;
        unit = st->client_unit;
        use_kctl_fallback = true;
    }
    lck_mtx_unlock(st->lock);

    if (rx_ring != NULL && pushed > 0U) {
        (void)kern_channel_notify(rx_ring, 0U);
        return (size_t)pushed;
    }

    if (use_kctl_fallback) {
        errno_t err = ctl_enqueuedata(kctl, unit, (void *)(uintptr_t)data, len, 0);
        if (err == 0) {
            lck_mtx_lock(st->lock);
            st->stat_rx_bytes += len;
            st->stat_rx_pkts++;
            lck_mtx_unlock(st->lock);
            return len;
        }
        lck_mtx_lock(st->lock);
        st->stat_rx_drops += len;
        lck_mtx_unlock(st->lock);
    }

    return 0U;
}

void
mtk_bt_transport_set_boot_result(int darwin_errno)
{
    struct mtk_bt_sk_state *st = &g_bt_sk;
    if (!st->registered || st->lock == NULL) {
        return;
    }
    lck_mtx_lock(st->lock);
    st->boot_result = darwin_errno;
    lck_mtx_unlock(st->lock);
}

void
mtk_bt_transport_set_firmware_label(const char *label)
{
    struct mtk_bt_sk_state *st = &g_bt_sk;
    if (!st->registered || st->lock == NULL || label == NULL) {
        return;
    }
    lck_mtx_lock(st->lock);
    strlcpy(st->firmware_label, label, sizeof(st->firmware_label));
    lck_mtx_unlock(st->lock);
}

void
mtk_bt_transport_get_stats(uint64_t out_stats[8])
{
    struct mtk_bt_sk_state *st = &g_bt_sk;

    if (out_stats == NULL) {
        return;
    }
    if (!st->registered || st->lock == NULL) {
        memset(out_stats, 0, 8U * sizeof(uint64_t));
        return;
    }

    lck_mtx_lock(st->lock);
    out_stats[0] = st->stat_connects;
    out_stats[1] = st->stat_disconnects;
    out_stats[2] = st->stat_tx_bytes;
    out_stats[3] = st->stat_rx_bytes;
    out_stats[4] = st->stat_rx_drops;
    out_stats[5] = st->stat_tx_pkts;
    out_stats[6] = st->stat_rx_pkts;
    out_stats[7] = st->stat_nexus_setups;
    lck_mtx_unlock(st->lock);
}
