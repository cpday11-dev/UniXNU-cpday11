#ifndef MTK_BT_TRANSPORT_H
#define MTK_BT_TRANSPORT_H

/*
 * Internal C ABI bridging:
 *   1. MtkBtSkywalkTransport.c (XNU BSD kern_control + Skywalk NEXUS_TYPE_KERNEL_PIPE)
 *   2. NativeMtkBluetooth.cpp  (IOKit IOService + MT6789 BTIF/APDMA/STP/H4 controller)
 *   3. Shared NativeMtkConnsys C ABI (exact signatures from NativeMtkConnsys/MtkConnsys.h;
 *      weak fallback stubs live in MtkBtConnsysStubs.c and are overridden automatically
 *      when libNativeMtkConnsys.a is linked).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Verified 21H461 AppleOnboardSerialBSDClient kernel control & Skywalk contract */
#define MTK_BT_KCTL_NAME                "com.apple.uart.sk.bluetooth"
#define MTK_BT_NEXUS_PROVIDER_NAME      "com.apple.kpipe.uart.bluetooth"
#define MTK_BT_DOMAIN_PROVIDER_NAME     "com.apple.kpipe.uart"

#define MTK_BT_SOCKOPT_GET_UUID         0x40105412U /* 16 B uuid_t */
#define MTK_BT_SOCKOPT_GET_CHANNEL_SPEC 0x400C5413U /* 12 B {buf_size, tx, rx} */
#define MTK_BT_SOCKOPT_SET_CHANNEL_SPEC 0x800C5414U /* 12 B {buf_size, tx, rx} */
#define MTK_BT_SOCKOPT_GET_TERMIOS      0x40487413U /* 72 B termios64 */
#define MTK_BT_SOCKOPT_SET_TERMIOS      0x80487414U /* 72 B termios64 */

/* Shared CONNSYS subsystem IDs (matching NativeMtkConnsys/MtkConnsys.h) */
#define MTK_CONNSYS_SUBSYS_BT           0U
#define MTK_CONNSYS_SUBSYS_WIFI         3U

struct mtk_bt_transport_ops {
    void (*on_tx_bytes)(void *ctx, const uint8_t *data, size_t len);
    void (*on_client_state)(void *ctx, bool connected);
    int  (*on_power_on)(void *ctx);    /* Returns 0 on success or positive Darwin errno */
    int  (*on_query_boot)(void *ctx);  /* Returns 0 when ready, ENETDOWN/errno otherwise */
};

/* Skywalk + kern_control + BlueTool sysctl transport lifecycle */
int    mtk_bt_transport_register(const struct mtk_bt_transport_ops *ops, void *ctx);
void   mtk_bt_transport_unregister(void);
size_t mtk_bt_transport_deliver_rx(const uint8_t *data, size_t len);
void   mtk_bt_transport_set_boot_result(int darwin_errno);
void   mtk_bt_transport_set_firmware_label(const char *label);
void   mtk_bt_transport_get_stats(uint64_t out_stats[8]);

/*
 * Shared NativeMtkConnsys C ABI (matches NativeMtkConnsys/MtkConnsys.h verbatim).
 * Weak stubs in MtkBtConnsysStubs.c provide clean standalone defaults.
 */
typedef void (*mtk_connsys_stp_rx_cb_t)(void *ctx, const uint8_t *buf, uint32_t len);
typedef int  (*mtk_connsys_btif_tx_fn_t)(void *ctx, const uint8_t *buf, uint32_t len);

bool     mtk_connsys_available(void);
int      mtk_connsys_power_on(void);
int      mtk_connsys_power_off(void);
int      mtk_connsys_subsys_on(uint32_t subsys);
int      mtk_connsys_subsys_off(uint32_t subsys);
uint32_t mtk_connsys_subsys_mask(void);

uint32_t mtk_connsys_adie_id(void);
char     mtk_connsys_fw_flavor(void);
uint64_t mtk_connsys_emi_phys(uint32_t *out_size);
int      mtk_connsys_stp_send(uint8_t ch, const void *buf, uint32_t len);
int      mtk_connsys_stp_register_rx(uint8_t ch, mtk_connsys_stp_rx_cb_t cb, void *ctx);
void     mtk_connsys_stp_unregister_rx(uint8_t ch);
void     mtk_connsys_attach_btif_transport(mtk_connsys_btif_tx_fn_t tx_fn, void *ctx);
void     mtk_connsys_btif_rx_bytes(const uint8_t *buf, uint32_t len);
int      mtk_connsys_read_firmware_file(const char *filename, uint8_t **out_buf, uint32_t *out_len);
void     mtk_connsys_free_firmware_file(uint8_t *buf, uint32_t len);

#ifdef __cplusplus
}
#endif

#endif /* MTK_BT_TRANSPORT_H */
