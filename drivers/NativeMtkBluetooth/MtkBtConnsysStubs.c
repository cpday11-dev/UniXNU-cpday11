/*
 * Weak default fallback hooks for the shared NativeMtkConnsys C ABI
 * (signatures match drivers/NativeMtkConnsys/MtkConnsys.h verbatim).
 *
 * When libNativeMtkBluetooth.a is audited/linked standalone, these weak
 * definitions satisfy every mtk_connsys_* reference cleanly with zero
 * unresolved symbols. When libNativeMtkConnsys.a is also linked in Stage 9+,
 * its strong definitions automatically override these weak stubs.
 */

#include "MtkBtTransport.h"

#define MTK_BT_ENODEV (-19)

__attribute__((weak))
bool
mtk_connsys_available(void)
{
    return false;
}

__attribute__((weak))
int
mtk_connsys_power_on(void)
{
    return MTK_BT_ENODEV;
}

__attribute__((weak))
int
mtk_connsys_power_off(void)
{
    return MTK_BT_ENODEV;
}

__attribute__((weak))
int
mtk_connsys_subsys_on(uint32_t subsys)
{
    (void)subsys;
    return MTK_BT_ENODEV;
}

__attribute__((weak))
int
mtk_connsys_subsys_off(uint32_t subsys)
{
    (void)subsys;
    return MTK_BT_ENODEV;
}

__attribute__((weak))
uint32_t
mtk_connsys_subsys_mask(void)
{
    return 0U;
}

__attribute__((weak))
uint32_t
mtk_connsys_adie_id(void)
{
    return 0U;
}

__attribute__((weak))
char
mtk_connsys_fw_flavor(void)
{
    return '\0';
}

__attribute__((weak))
uint64_t
mtk_connsys_emi_phys(uint32_t *out_size)
{
    if (out_size != NULL) {
        *out_size = 0U;
    }
    return 0ULL;
}

__attribute__((weak))
int
mtk_connsys_stp_send(uint8_t ch, const void *buf, uint32_t len)
{
    (void)ch;
    (void)buf;
    (void)len;
    return MTK_BT_ENODEV;
}

__attribute__((weak))
int
mtk_connsys_stp_register_rx(uint8_t ch, mtk_connsys_stp_rx_cb_t cb, void *ctx)
{
    (void)ch;
    (void)cb;
    (void)ctx;
    return MTK_BT_ENODEV;
}

__attribute__((weak))
void
mtk_connsys_stp_unregister_rx(uint8_t ch)
{
    (void)ch;
}

__attribute__((weak))
void
mtk_connsys_attach_btif_transport(mtk_connsys_btif_tx_fn_t tx_fn, void *ctx)
{
    (void)tx_fn;
    (void)ctx;
}

__attribute__((weak))
void
mtk_connsys_btif_rx_bytes(const uint8_t *buf, uint32_t len)
{
    (void)buf;
    (void)len;
}

__attribute__((weak))
int
mtk_connsys_read_firmware_file(const char *filename, uint8_t **out_buf, uint32_t *out_len)
{
    (void)filename;
    if (out_buf != NULL) {
        *out_buf = NULL;
    }
    if (out_len != NULL) {
        *out_len = 0U;
    }
    return -2; /* -ENOENT */
}

__attribute__((weak))
void
mtk_connsys_free_firmware_file(uint8_t *buf, uint32_t len)
{
    (void)buf;
    (void)len;
}
