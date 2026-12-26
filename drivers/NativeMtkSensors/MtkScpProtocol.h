/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Coolpad CPDAY11 (MediaTek MT6789) SCP RV55 Sensorhub 2.0 protocol, shared-memory
 * ring reader, coordinate/unit math, orientation state machine, and Apple iPadOS 17
 * (21H461 / J120AP) HID sensor descriptors & report packers.
 *
 * Pure C11 / C++20 header with zero kernel dependencies and zero floating-point
 * arithmetic (-mgeneral-regs-only safe) so host ASan/UBSan tests exercise every path.
 *
 * Hardware ABI verified against:
 *   - nura/mtk_g99-mainline/drivers/iio/common/mtk_scp_sensors/mtk_scp_sensorhub.c
 *   - nura/mtk_g99-mainline/arch/arm64/boot/dts/mediatek/mt6789.dtsi
 *   - nura/mtk_g99-mainline/arch/arm64/boot/dts/mediatek/mt6789-coolpad-cpday11.dts
 *   - nura/mtk_g99-mainline/drivers/pinctrl/mediatek/pinctrl-mt6789.c
 *   - UniXNU/QcomQshSensors (SensorsHid.c, SensorsOrient.c, FuxiSensorsHidLog.c)
 */
#ifndef MTK_SCP_PROTOCOL_H
#define MTK_SCP_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__cplusplus)
#define MTK_SCP_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define MTK_SCP_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

/* ---- MT6789 SCP RV55 MMIO & reserved DRAM addresses ---- */
#define MTK_SCP_CFG_PHYS            0x10724000ULL
#define MTK_SCP_CFG_SIZE            0x00001000ULL
#define MTK_SCP_MBOX1_PHYS          0x107FC000ULL
#define MTK_SCP_MBOX2_PHYS          0x107FD000ULL
#define MTK_SCP_MBOX3_PHYS          0x107FE000ULL
#define MTK_SCP_MBOX_SIZE           0x00001000ULL
#define MTK_SCP_INFRACFG_PHYS       0x10001000ULL
#define MTK_SCP_INFRACFG_SIZE       0x00001000ULL
#define MTK_SCP_TOPCKGEN_PHYS       0x10000000ULL
#define MTK_SCP_TOPCKGEN_SIZE       0x00001000ULL
#define MTK_SCP_PIO_PHYS            0x10005000ULL
#define MTK_SCP_PIO_SIZE            0x00001000ULL
#define MTK_SCP_IOCFG_BL_PHYS       0x11E60000ULL
#define MTK_SCP_IOCFG_RT_PHYS       0x11EA0000ULL
#define MTK_SCP_IOCFG_SIZE          0x00001000ULL

/* LK preloaded & EDK2 EfiReservedMemoryType scp_share_mem (mblock-19) */
#define MTK_SCP_SHARE_PHYS          0x8F000000ULL
#define MTK_SCP_SHARE_SIZE          0x006B0000ULL

/* SCP RV55 core0 L1 SRAM circular boot/printf log window (0x10500000 + 0x75000,
 * MPU region 6 uncached; log text lives at +0x0008..+0x0BFF = 3064 B). */
#define MTK_SCP_SRAM_LOG_PHYS       0x10575000ULL
#define MTK_SCP_SRAM_LOG_SIZE       0x00001000ULL
#define MTK_SCP_SRAM_LOG_BUF_OFF    0x0008u
#define MTK_SCP_SRAM_LOG_BUF_LEN    0x0BF8u

/* MT6358/MT6366 PMIC sensor LDO registers (include/linux/mfd/mt6358/registers.h) */
#define MTK_PMIC_REG_SWCID          0x000Au
#define MTK_PMIC_REG_VIO28_CON0     0x1AD8u
#define MTK_PMIC_REG_VIO18_CON0     0x1AECu
#define MTK_PMIC_REG_VLDO28_CON0    0x1D32u
#define MTK_PMIC_REG_VLDO28_ANA     0x1E3Cu
#define MTK_PMIC_LDO_EN_BIT         0x0001u
#define MTK_PMIC_VLDO28_VOSEL_MASK  0x0300u
#define MTK_PMIC_VLDO28_VOSEL_2V8   0x0100u

/* EL3 BL31 SiP SMC function IDs (ARM_SMCCC_FAST_CALL | SMC_64 | SIP) */
#define MTK_SIP_SCP_DVFS_CONTROL        0xC2000232ULL
#define MTK_SCP_DVFS_RESOURCE_REQ       1ULL
#define MTK_SCP_REQ_RELEASE             0ULL
#define MTK_SCP_REQ_26M                 1ULL

#define MTK_SIP_TINYSYS_SCP_CONTROL     0xC2000528ULL
#define MTK_SCP_KERNEL_OP_RESET_RELEASE 3ULL

/* SCP config, topckgen, infracfg_ao awake-lock, and mailbox register offsets */
#define MTK_SCP_TO_SPM_REG          0x0094u
#define MTK_INFRACFG_SCP_IRQ_SET    0x0B14u
#define MTK_INFRACFG_SCP_IRQ_CLEAR  0x0B18u
#define MTK_SCP_AWAKE_KEY           0x00A0u
#define MTK_SCP_AWAKE_LOCK_BIT      (1u << 0)
#define MTK_SCP_AWAKE_UNLOCK_BIT    (1u << 1)
#define MTK_SCP_AWAKE_TIMEOUT_US    100000u

/* topckgen CLK_TOP_SCP_SEL: CLK_CFG_0 (+0x10/+0x14/+0x18), PDN b23, UPD0 (+0x04) b2 */
#define MTK_TOP_CLK_CFG_UPDATE0     0x0004u
#define MTK_TOP_CLK_CFG_0           0x0010u
#define MTK_TOP_CLK_CFG_0_CLR       0x0018u
#define MTK_TOP_CLK_SCP_PDN_BIT     (1u << 23)
#define MTK_TOP_CLK_SCP_UPD_BIT     (1u << 2)

/* Pinmux & GPIO2 (stk833x EINT2) + SCP_SCL0/SDA0 (GPIO132/133, func 2) & SCP_SCL2/SDA2 (GPIO148/149, func 2) */
#define MTK_PIO_DIR0_CLR            0x0008u
#define MTK_PIO_DIR4                0x0040u
#define MTK_PIO_DIR4_CLR            0x0048u
#define MTK_PIO_DIN0                0x0200u
#define MTK_PIO_DIN4                0x0240u
#define MTK_PIO_MODE0_CLR           0x0308u
#define MTK_PIO_MODE16              0x0400u
#define MTK_PIO_MODE16_SET          0x0404u
#define MTK_PIO_MODE16_CLR          0x0408u
#define MTK_PIO_MODE18_SET          0x0424u
#define MTK_PIO_MODE18_CLR          0x0428u
#define MTK_PIO_GPIO2_BIT           (1u << 2)
#define MTK_PIO_GPIO2_MODE_MASK     (0xFu << 8)
#define MTK_PIO_GPIO132_133_BITS    ((1u << 4) | (1u << 5))
#define MTK_PIO_GPIO148_149_BITS    ((1u << 20) | (1u << 21))
#define MTK_PIO_SCP_I2C_MASK        0x00FF0000u /* pins +4,+5 in MODE16 (132/133) & MODE18 (148/149) */
#define MTK_PIO_SCP_I2C_FUNC2       0x00220000u /* func 2 on both pins */

/* iocfg_bl (base 5, 0x11E60000) fields for GPIO132/133 (pinctrl-mt6789.c) */
#define MTK_IOCFG_BL_IES_OFF        0x0050u
#define MTK_IOCFG_BL_IES_132_133    ((1u << 24) | (1u << 25))
#define MTK_IOCFG_BL_PD_OFF         0x0060u
#define MTK_IOCFG_BL_PU_OFF         0x0080u
#define MTK_IOCFG_BL_PUPD_132_133   ((1u << 20) | (1u << 21))
#define MTK_IOCFG_BL_RSEL_OFF       0x00C0u
#define MTK_IOCFG_BL_RSEL_MASK      0x0000003Fu
#define MTK_IOCFG_BL_RSEL_011       ((3u << 0) | (3u << 3))
#define MTK_IOCFG_BL_SMT_OFF        0x00D0u
#define MTK_IOCFG_BL_SMT_132_133    ((1u << 7) | (1u << 8))

/* iocfg_rt (base 6, 0x11EA0000) fields for GPIO148/149 & GPIO2 (stk833x EINT2) (pinctrl-mt6789.c) */
#define MTK_IOCFG_RT_IES_OFF        0x0070u
#define MTK_IOCFG_RT_PD_OFF         0x0090u
#define MTK_IOCFG_RT_PU_OFF         0x00C0u
#define MTK_IOCFG_RT_SMT_OFF        0x0140u
#define MTK_IOCFG_RT_148_149_BITS   ((1u << 6) | (1u << 10))
#define MTK_IOCFG_RT_GPIO2_BIT      (1u << 25)
#define MTK_IOCFG_RT_RSEL_OFF       0x0130u
#define MTK_IOCFG_RT_RSEL_MASK      ((7u << 9) | (7u << 21))
#define MTK_IOCFG_RT_RSEL_011       ((3u << 9) | (3u << 21))

/* Mailbox SRAM & IRQ registers (64-slot / 256 B window) */
#define MTK_MBOX_SET_IRQ_OFF        0x0100u
#define MTK_MBOX_CLR_IRQ_OFF        0x010Cu

#define MTK_MBOX1_RECV_READY0_BIT   (1u << 15)
#define MTK_MBOX1_RECV_READY0_OFF   0x0078u
#define MTK_MBOX2_SEND_CTRL_BIT     (1u << 0)
#define MTK_MBOX2_SEND_CTRL_OFF     0x0000u
#define MTK_MBOX2_SEND_CTRL_MAX     64u
#define MTK_MBOX2_SEND_NOTIFY_BIT   (1u << 8)
#define MTK_MBOX2_SEND_NOTIFY_OFF   0x0040u
#define MTK_MBOX2_SEND_NOTIFY_BYTES 28u
#define MTK_MBOX2_RECV_CTRL_BIT     (1u << 13)
#define MTK_MBOX2_RECV_CTRL_OFF     0x0068u
#define MTK_MBOX2_RECV_NOTIFY_BIT   (1u << 14)
#define MTK_MBOX2_RECV_NOTIFY_OFF   0x0070u
#define MTK_MBOX3_RECV_READY1_BIT   (1u << 15)

/* Default CPDAY11 sub-region layout inside 0x6B0000 scp_share_mem (live_lk_fdt.dts) */
#define MTK_SCP_DEF_DATA_OFF        0x0CA700u
#define MTK_SCP_DEF_DATA_SIZE       0x100000u
#define MTK_SCP_DEF_SUPER_OFF       0x56D800u
#define MTK_SCP_DEF_SUPER_SIZE      0x010000u
#define MTK_SCP_DEF_LIST_OFF        0x57D800u
#define MTK_SCP_DEF_LIST_SIZE       0x001000u
#define MTK_SCP_DEF_DEBUG_OFF       0x57E800u
#define MTK_SCP_DEF_DEBUG_SIZE      0x002000u
#define MTK_SCP_DEF_CUSTOM_W_OFF    0x580800u
#define MTK_SCP_DEF_CUSTOM_W_SIZE   0x000100u
#define MTK_SCP_DEF_CUSTOM_R_OFF    0x580900u
#define MTK_SCP_DEF_CUSTOM_R_SIZE   0x000100u

/* Sensorhub 2.0 protocol commands */
enum {
    MTK_SENS_CTRL_DISABLE_CMD       = 0u,
    MTK_SENS_CTRL_ENABLE_CMD        = 1u,
    MTK_SENS_CTRL_ENABLE_RAW_CMD    = 6u,
    MTK_SENS_CTRL_DISABLE_RAW_CMD   = 7u,
    MTK_SENS_CTRL_MASK_NOTIFY_CMD   = 8u,
    MTK_SENS_CTRL_UNMASK_NOTIFY_CMD = 9u,
    MTK_SENS_CTRL_SHARE_MEMORY_CMD  = 11u,
};

enum {
    MTK_SENS_NOTIFY_DATA_CMD        = 0u,
    MTK_SENS_NOTIFY_FULL_CMD        = 1u,
    MTK_SENS_NOTIFY_READY_CMD       = 4u,
    MTK_SENS_NOTIFY_LIST_CMD        = 5u,
};

enum {
    MTK_SHM_TYPE_DATA               = 0u,
    MTK_SHM_TYPE_SUPER_DATA         = 1u,
    MTK_SHM_TYPE_LIST               = 2u,
    MTK_SHM_TYPE_DEBUG              = 3u,
    MTK_SHM_TYPE_CUSTOM_W           = 4u,
    MTK_SHM_TYPE_CUSTOM_R           = 5u,
    MTK_SHM_TYPE_COUNT              = 6u,
};

/* Android / HF sensor types exposed by MT6789 SCP RV55 */
enum {
    MTK_SCP_SENSOR_INVALID          = 0u,
    MTK_SCP_SENSOR_ACCEL            = 1u,
    MTK_SCP_SENSOR_MAGN             = 2u,
    MTK_SCP_SENSOR_GYRO             = 4u,
    MTK_SCP_SENSOR_LIGHT            = 5u,
    MTK_SCP_SENSOR_PROXIMITY        = 8u,
    MTK_SCP_SENSOR_MAX_TYPE         = 72u,
};

#define MTK_SCP_ACTION_DATA         0u

/* ---- Wire-format structs matching MT6789 SCP sensorhub 2.0 ABI ---- */
typedef struct __attribute__((packed, aligned(4))) {
    int64_t delay_ns;
    int64_t latency_ns;
} MtkScpSensBatch;

typedef struct __attribute__((packed)) {
    uint8_t  payload_type;
    uint8_t  pad[3];
    uint32_t payload_base;
} MtkScpSensShmEntry;

typedef struct __attribute__((packed, aligned(4))) {
    uint8_t            available_num;
    MtkScpSensShmEntry base_info[4];
    uint8_t            tail_pad[3];
} MtkScpSensShareMem;

typedef struct __attribute__((packed, aligned(4))) {
    uint8_t sequence;
    uint8_t sensor_type;
    uint8_t command;
    uint8_t length;
    uint8_t crc8;
    uint8_t pad[3];
} MtkScpSensCtrlHdr;

typedef struct __attribute__((packed, aligned(4))) {
    uint8_t sequence;
    uint8_t sensor_type;
    uint8_t command;
    int8_t  ret_val;
    uint8_t crc8;
    uint8_t pad[3];
} MtkScpSensAck;

typedef struct __attribute__((packed, aligned(4))) {
    uint8_t sequence;
    uint8_t sensor_type;
    uint8_t command;
    uint8_t length;
    uint8_t crc8;
    uint8_t pad[3];
    int32_t value[5];
} MtkScpSensNotify;

typedef struct __attribute__((packed, aligned(4))) {
    uint32_t rp;
    uint32_t wp;
    uint32_t buffer_size;
    uint32_t item_size;
} MtkScpShmBase;

/* Split 64-bit timestamp into 2x uint32_t at offset 4 so every access is
 * naturally 4-byte aligned on ARM64 WC memory and host UBSan. */
typedef struct __attribute__((packed, aligned(4))) {
    uint8_t  sensor_type;
    uint8_t  action;
    uint8_t  accuracy;
    uint8_t  pad;
    uint32_t timestamp_lo;
    uint32_t timestamp_hi;
    int32_t  value[6];
} MtkScpShmData;

typedef struct __attribute__((packed, aligned(4))) {
    uint8_t  sensor_type;
    uint8_t  pad[3];
    uint32_t gain;
    char     name[16];
    char     vendor[16];
} MtkScpShmInfo;

MTK_SCP_STATIC_ASSERT(sizeof(MtkScpSensBatch) == 16u, "MtkScpSensBatch must be 16 B");
MTK_SCP_STATIC_ASSERT(sizeof(MtkScpSensShmEntry) == 8u, "MtkScpSensShmEntry must be 8 B");
MTK_SCP_STATIC_ASSERT(sizeof(MtkScpSensShareMem) == 36u, "MtkScpSensShareMem must be 36 B");
MTK_SCP_STATIC_ASSERT(offsetof(MtkScpSensShareMem, base_info) == 1u, "base_info offset == 1");
MTK_SCP_STATIC_ASSERT(sizeof(MtkScpSensCtrlHdr) == 8u, "MtkScpSensCtrlHdr must be 8 B");
MTK_SCP_STATIC_ASSERT(offsetof(MtkScpSensCtrlHdr, crc8) == 4u, "ctrl crc8 offset == 4");
MTK_SCP_STATIC_ASSERT(sizeof(MtkScpSensAck) == 8u, "MtkScpSensAck must be 8 B");
MTK_SCP_STATIC_ASSERT(offsetof(MtkScpSensAck, crc8) == 4u, "ack crc8 offset == 4");
MTK_SCP_STATIC_ASSERT(sizeof(MtkScpSensNotify) == 28u, "MtkScpSensNotify must be 28 B");
MTK_SCP_STATIC_ASSERT(offsetof(MtkScpSensNotify, crc8) == 4u, "notify crc8 offset == 4");
MTK_SCP_STATIC_ASSERT(offsetof(MtkScpSensNotify, value) == 8u, "notify value offset == 8");
MTK_SCP_STATIC_ASSERT(sizeof(MtkScpShmBase) == 16u, "MtkScpShmBase must be 16 B");
MTK_SCP_STATIC_ASSERT(sizeof(MtkScpShmData) == 36u, "MtkScpShmData must be 36 B");
MTK_SCP_STATIC_ASSERT(offsetof(MtkScpShmData, timestamp_lo) == 4u, "timestamp offset == 4");
MTK_SCP_STATIC_ASSERT(offsetof(MtkScpShmData, value) == 12u, "value offset == 12");
MTK_SCP_STATIC_ASSERT(sizeof(MtkScpShmInfo) == 40u, "MtkScpShmInfo must be 40 B");

static inline uint64_t mtk_scp_shm_data_timestamp(const MtkScpShmData *d) {
    return ((uint64_t)d->timestamp_hi << 32) | (uint64_t)d->timestamp_lo;
}

/* ---- MediaTek sensorhub 2.0 reflected CRC-8 (poly 0x8C, init 0) ---- */
static inline uint8_t mtk_scp_crc8(const void *buf, size_t len) {
    static const uint8_t kTable[32] = {
        0x00u, 0x5Eu, 0xBCu, 0xE2u, 0x61u, 0x3Fu, 0xDDu, 0x83u,
        0xC2u, 0x9Cu, 0x7Eu, 0x20u, 0xA3u, 0xFDu, 0x1Fu, 0x41u,
        0x00u, 0x9Du, 0x23u, 0xBEu, 0x46u, 0xDBu, 0x65u, 0xF8u,
        0x8Cu, 0x11u, 0xAFu, 0x32u, 0xCAu, 0x57u, 0xE9u, 0x74u,
    };
    const uint8_t *p = (const uint8_t *)buf;
    uint8_t crc = 0u;
    while (len--) {
        crc ^= *p++;
        crc = (uint8_t)(kTable[crc & 0x0Fu] ^ kTable[16u + ((crc >> 4) & 0x0Fu)]);
    }
    return crc;
}

/* ---- SHM region layout & overlap safety ---- */
typedef struct {
    uint8_t  type;
    uint32_t off;
    uint32_t size;
    uint32_t item_size;
} MtkScpShmRegionCfg;

static inline void mtk_scp_default_shm_regions(MtkScpShmRegionCfg out[MTK_SHM_TYPE_COUNT]) {
    out[MTK_SHM_TYPE_DATA].type       = MTK_SHM_TYPE_DATA;
    out[MTK_SHM_TYPE_DATA].off        = MTK_SCP_DEF_DATA_OFF;
    out[MTK_SHM_TYPE_DATA].size       = MTK_SCP_DEF_DATA_SIZE;
    out[MTK_SHM_TYPE_DATA].item_size  = sizeof(MtkScpShmData);

    out[MTK_SHM_TYPE_SUPER_DATA].type      = MTK_SHM_TYPE_SUPER_DATA;
    out[MTK_SHM_TYPE_SUPER_DATA].off       = MTK_SCP_DEF_SUPER_OFF;
    out[MTK_SHM_TYPE_SUPER_DATA].size      = MTK_SCP_DEF_SUPER_SIZE;
    out[MTK_SHM_TYPE_SUPER_DATA].item_size = 76u;

    out[MTK_SHM_TYPE_LIST].type       = MTK_SHM_TYPE_LIST;
    out[MTK_SHM_TYPE_LIST].off        = MTK_SCP_DEF_LIST_OFF;
    out[MTK_SHM_TYPE_LIST].size       = MTK_SCP_DEF_LIST_SIZE;
    out[MTK_SHM_TYPE_LIST].item_size  = sizeof(MtkScpShmInfo);

    out[MTK_SHM_TYPE_DEBUG].type      = MTK_SHM_TYPE_DEBUG;
    out[MTK_SHM_TYPE_DEBUG].off       = MTK_SCP_DEF_DEBUG_OFF;
    out[MTK_SHM_TYPE_DEBUG].size      = MTK_SCP_DEF_DEBUG_SIZE;
    out[MTK_SHM_TYPE_DEBUG].item_size = 4040u;

    out[MTK_SHM_TYPE_CUSTOM_W].type      = MTK_SHM_TYPE_CUSTOM_W;
    out[MTK_SHM_TYPE_CUSTOM_W].off       = MTK_SCP_DEF_CUSTOM_W_OFF;
    out[MTK_SHM_TYPE_CUSTOM_W].size      = MTK_SCP_DEF_CUSTOM_W_SIZE;
    out[MTK_SHM_TYPE_CUSTOM_W].item_size = 64u;

    out[MTK_SHM_TYPE_CUSTOM_R].type      = MTK_SHM_TYPE_CUSTOM_R;
    out[MTK_SHM_TYPE_CUSTOM_R].off       = MTK_SCP_DEF_CUSTOM_R_OFF;
    out[MTK_SHM_TYPE_CUSTOM_R].size      = MTK_SCP_DEF_CUSTOM_R_SIZE;
    out[MTK_SHM_TYPE_CUSTOM_R].item_size = 64u;
}

/* Verify [shm_base, shm_base + shm_size) does not overlap XNU's owned DRAM
 * [ram_base, ram_base + ram_size). Rejects QEMU virt where 0x8F000000 sits
 * inside XNU RAM, while allowing CPDAY11 (XNU in 0x100000000+ or 0x1C0000000+). */
static inline int mtk_scp_shm_disjoint_from_ram(uint64_t shm_base, uint64_t shm_size,
                                                uint64_t ram_base, uint64_t ram_size) {
    if (shm_size == 0u || ram_size == 0u) return 0;
    if (shm_base > UINT64_MAX - shm_size || ram_base > UINT64_MAX - ram_size) return 0;
    const uint64_t shm_end = shm_base + shm_size;
    const uint64_t ram_end = ram_base + ram_size;
    return (shm_end <= ram_base || ram_end <= shm_base) ? 1 : 0;
}

/* ---- 32-bit aligned MMIO / WC SHM ring helpers ---- */
static inline uint32_t mtk_scp_read32(volatile uint8_t *base, uint32_t off) {
    uint32_t v = *(volatile uint32_t *)(base + off);
#if defined(__aarch64__)
    __asm__ volatile("dsb ld" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

static inline void mtk_scp_write32(volatile uint8_t *base, uint32_t off, uint32_t v) {
#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
    *(volatile uint32_t *)(base + off) = v;
}

static inline void mtk_scp_rmw32(volatile uint8_t *base, uint32_t off,
                                 uint32_t clear_mask, uint32_t set_mask) {
    uint32_t v = mtk_scp_read32(base, off);
    v = (v & ~clear_mask) | set_mask;
    mtk_scp_write32(base, off, v);
}

static inline void mtk_scp_write_words(volatile uint8_t *dst, const void *src, size_t bytes) {
    const uint8_t *s = (const uint8_t *)src;
    size_t i = 0u;
    for (; i < bytes; i += 4u) {
        uint32_t w = 0u;
        size_t rem = bytes - i;
        if (rem > 4u) rem = 4u;
        memcpy(&w, s + i, rem);
        mtk_scp_write32(dst, (uint32_t)i, w);
    }
}

static inline void mtk_scp_read_words(void *dst, volatile uint8_t *src, size_t bytes) {
    uint8_t *d = (uint8_t *)dst;
    size_t i = 0u;
    for (; i < bytes; i += 4u) {
        uint32_t w = mtk_scp_read32(src, (uint32_t)i);
        size_t rem = bytes - i;
        if (rem > 4u) rem = 4u;
        memcpy(d + i, &w, rem);
    }
}

static inline uint32_t mtk_scp_shm_ring_init(volatile uint8_t *ring_base,
                                             uint32_t total_bytes, uint32_t item_size) {
    if (!ring_base || item_size == 0u || (item_size & 3u) != 0u ||
        total_bytes <= sizeof(MtkScpShmBase) + item_size) {
        return 0u;
    }
    const uint32_t usable = ((total_bytes - (uint32_t)sizeof(MtkScpShmBase)) / item_size) * item_size;
    mtk_scp_write32(ring_base, 0u, 0u);       /* rp */
    mtk_scp_write32(ring_base, 4u, 0u);       /* wp */
    mtk_scp_write32(ring_base, 8u, usable);   /* buffer_size */
    mtk_scp_write32(ring_base, 12u, item_size);
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
    return usable;
}

/* Drains up to max_bytes (whole items of expected_item size) from a shared ring up
 * to producer wp, then advances rp. Returns bytes copied (>= 0) or -1 on corrupt ring. */
static inline int32_t mtk_scp_shm_ring_read(volatile uint8_t *ring_base, uint32_t wp,
                                            void *dst, uint32_t max_bytes,
                                            uint32_t expected_item) {
    if (!ring_base || !dst || expected_item == 0u || (expected_item & 3u) != 0u) return -1;
    const uint32_t rp        = mtk_scp_read32(ring_base, 0u);
    const uint32_t buf_size  = mtk_scp_read32(ring_base, 8u);
    const uint32_t item_size = mtk_scp_read32(ring_base, 12u);

    if (buf_size == 0u || item_size != expected_item ||
        (buf_size % item_size) != 0u || wp >= buf_size || rp >= buf_size ||
        (rp % item_size) != 0u || (wp % item_size) != 0u) {
        return -1;
    }
    if (wp == rp) return 0;

    uint32_t first = 0u, second = 0u;
    if (wp > rp) {
        first = wp - rp;
        second = 0u;
    } else {
        first = buf_size - rp;
        second = wp;
    }
    if (first > max_bytes) first = max_bytes;
    first -= first % item_size;
    if (second > max_bytes - first) second = max_bytes - first;
    second -= second % item_size;

    volatile uint8_t *data = ring_base + sizeof(MtkScpShmBase);
    if (first > 0u) {
        mtk_scp_read_words(dst, data + rp, first);
    }
    if (second > 0u) {
        mtk_scp_read_words((uint8_t *)dst + first, data, second);
    }
    const uint32_t count = first + second;
    const uint32_t next_rp = (rp + count) % buf_size;
    mtk_scp_write32(ring_base, 0u, next_rp);
    return (int32_t)count;
}

/* ---- Message packet builders ---- */
static inline void mtk_scp_build_notify(MtkScpSensNotify *n, uint8_t seq,
                                        uint8_t sensor_type, uint8_t cmd,
                                        uint8_t length) {
    memset(n, 0, sizeof(*n));
    n->sequence    = seq;
    n->sensor_type = sensor_type;
    n->command     = cmd;
    n->length      = length;
    n->crc8        = mtk_scp_crc8(n, offsetof(MtkScpSensNotify, crc8));
}

static inline size_t mtk_scp_build_ctrl(uint8_t out_buf[MTK_MBOX2_SEND_CTRL_MAX],
                                        uint8_t seq, uint8_t sensor_type,
                                        uint8_t cmd, const void *payload, uint8_t len) {
    const size_t raw_len = sizeof(MtkScpSensCtrlHdr) + (size_t)len;
    const size_t tx_len  = (raw_len + 3u) & ~(size_t)3u;
    if (tx_len > MTK_MBOX2_SEND_CTRL_MAX) return 0u;
    memset(out_buf, 0, tx_len);
    MtkScpSensCtrlHdr hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.sequence    = seq;
    hdr.sensor_type = sensor_type;
    hdr.command     = cmd;
    hdr.length      = len;
    hdr.crc8        = mtk_scp_crc8(&hdr, offsetof(MtkScpSensCtrlHdr, crc8));
    memcpy(out_buf, &hdr, sizeof(hdr));
    if (len > 0u && payload) {
        memcpy(out_buf + sizeof(MtkScpSensCtrlHdr), payload, len);
    }
    return tx_len;
}

static inline int mtk_scp_ack_matches(const MtkScpSensAck *ack, uint8_t seq,
                                      uint8_t sensor_type, uint8_t cmd) {
    if (!ack) return 0;
    if (ack->crc8 != mtk_scp_crc8(ack, offsetof(MtkScpSensAck, crc8))) return 0;
    if (ack->sequence != seq || ack->sensor_type != sensor_type || ack->command != cmd) return 0;
    return ack->ret_val >= 0 ? 1 : -1;
}

static inline int mtk_scp_notify_valid(const MtkScpSensNotify *n) {
    if (!n) return 0;
    return n->crc8 == mtk_scp_crc8(n, offsetof(MtkScpSensNotify, crc8)) ? 1 : 0;
}

/* Pack up to 4 SHM regions into one SENS_COMM_CTRL_SHARE_MEMORY_CMD payload (36 B). */
static inline uint8_t mtk_scp_pack_share_mem_batch(
    MtkScpSensShareMem *msg, uint64_t shm_phys,
    const MtkScpShmRegionCfg *regions, uint32_t start_idx, uint32_t total_count) {
    memset(msg, 0, sizeof(*msg));
    uint8_t n = 0u;
    for (uint32_t i = start_idx; i < total_count && n < 4u; ++i) {
        msg->base_info[n].payload_type = regions[i].type;
        msg->base_info[n].payload_base = (uint32_t)(shm_phys + regions[i].off);
        n++;
    }
    msg->available_num = n;
    return n;
}

/* ---- CPDAY11 mount matrix & pure-integer iPadOS unit conversions ---- */
/* CPDAY11 mount-matrix = (-1, 0, 0; 0, -1, 0; 0, 0, +1) (cpday11.dts:1226) */
static inline int32_t mtk_scp_neg_sat32(int32_t v) {
    return (v == INT32_MIN) ? INT32_MAX : -v;
}

static inline void mtk_scp_apply_cpday11_mount(const int32_t raw[3], int32_t dev[3]) {
    dev[0] = mtk_scp_neg_sat32(raw[0]);
    dev[1] = mtk_scp_neg_sat32(raw[1]);
    dev[2] = raw[2];
}

static inline int32_t mtk_scp_clamp_i32(int64_t v) {
    if (v > INT32_MAX) return INT32_MAX;
    if (v < INT32_MIN) return INT32_MIN;
    return (int32_t)v;
}

/* Convert Android/IIO device-frame accel (m/s^2 * gain) to iOS CoreMotion 16.16 g.
 * iOS convention (SensorsFixed.c:73, SensorsOrient.h:7): gravity vector negated vs
 * Android (at rest upright portrait -> y = -1.0 g = -65536; face-up -> z = -65536).
 * Exact factor: -(dev * 100000 * 65536) / (gain * 980665)
 *             = -(dev * 1310720000) / (gain * 196133).
 * |INT32_MIN| * 1310720000 = 2.81e18 < INT64_MAX (9.22e18): overflow-free! */
static inline int32_t mtk_scp_accel_to_ios_q16(int32_t dev_val, uint32_t gain) {
    if (gain == 0u) return 0;
    const int64_t num = -(int64_t)dev_val * 1310720000LL;
    const int64_t den = (int64_t)gain * 196133LL;
    const int64_t round = (num >= 0) ? (den / 2) : -(den / 2);
    return mtk_scp_clamp_i32((num + round) / den);
}

/* Convert Android/IIO device-frame gyro (rad/s * gain) to iOS 16.16 rad/s. */
static inline int32_t mtk_scp_gyro_to_ios_q16(int32_t dev_val, uint32_t gain) {
    if (gain == 0u) return 0;
    const int64_t num = (int64_t)dev_val * 65536LL;
    const int64_t den = (int64_t)gain;
    const int64_t round = (num >= 0) ? (den / 2) : -(den / 2);
    return mtk_scp_clamp_i32((num + round) / den);
}

/* Convert iOS 16.16 fixed-point to HID Unit Exponent -4 (10^-4 units per LSB). */
static inline int32_t mtk_scp_q16_to_hid_e4(int32_t q16) {
    return (int32_t)(((int64_t)q16 * 10000LL) / 65536LL);
}

/* Convert SCP ALS (lux * gain) to clamped unsigned 31-bit lux (0..0x7FFFFFFF). */
static inline uint32_t mtk_scp_light_to_lux(int32_t raw_val, uint32_t gain) {
    if (raw_val <= 0 || gain == 0u) return 0u;
    const uint64_t lux = ((uint64_t)(uint32_t)raw_val + ((uint64_t)gain / 2u)) / (uint64_t)gain;
    return lux > 0x7FFFFFFFULL ? 0x7FFFFFFFu : (uint32_t)lux;
}

/* ---- Integer-only Orientation state machine (J120AP / CLOrientationNotifier) ----
 * Matches UniXNU QcomQshSensors SensorsOrient.{h,c}: UIDeviceOrientation order
 * (HID usage 0xFF0C / (0x64 + state)). */
enum {
    MTK_ORIENT_UNKNOWN         = 0,
    MTK_ORIENT_PORTRAIT        = 1,
    MTK_ORIENT_UPSIDE_DOWN     = 2,
    MTK_ORIENT_LANDSCAPE_LEFT  = 3,
    MTK_ORIENT_LANDSCAPE_RIGHT = 4,
    MTK_ORIENT_FACE_UP         = 5,
    MTK_ORIENT_FACE_DOWN       = 6,
    MTK_ORIENT_STATES          = 7,
};

#define MTK_ORIENT_HOLD_MS 250u

typedef struct {
    int      state;
    int      candidate;
    uint64_t since_ms;
} MtkOrientState;

static inline void mtk_orient_init(MtkOrientState *s) {
    s->state = MTK_ORIENT_UNKNOWN;
    s->candidate = MTK_ORIENT_UNKNOWN;
    s->since_ms = 0u;
}

static inline int64_t mtk_orient_abs64(int64_t v) {
    return v < 0 ? -v : v;
}

static inline int mtk_orient_classify(const MtkOrientState *s,
                                      int64_t x, int64_t y, int64_t z) {
    const int64_t kG = 1LL << 16;
    const int64_t kTop = 8LL * kG;
    const int64_t ax = mtk_orient_abs64(x);
    const int64_t ay = mtk_orient_abs64(y);
    const int64_t az = mtk_orient_abs64(z);
    if (ax > kTop || ay > kTop || az > kTop) return s->state;
    const int64_t len2 = x * x + y * y + z * z;
    if (len2 * 100LL < 36LL * (kG * kG) || len2 * 100LL > 196LL * (kG * kG)) {
        return s->state;
    }
    if (az * az * 100LL >= 72LL * len2) {
        return z < 0 ? MTK_ORIENT_FACE_UP : MTK_ORIENT_FACE_DOWN;
    }
    if ((ax * ax + ay * ay) * 100LL < 16LL * len2) {
        return s->state;
    }
    const int portrait  = (y < 0) ? MTK_ORIENT_PORTRAIT : MTK_ORIENT_UPSIDE_DOWN;
    const int landscape = (x < 0) ? MTK_ORIENT_LANDSCAPE_LEFT : MTK_ORIENT_LANDSCAPE_RIGHT;
    const int leading   = (ay >= ax) ? portrait : landscape;
    if (leading == s->state ||
        (ay >= ax ? (ay * 10LL >= ax * 13LL) : (ax * 10LL >= ay * 13LL))) {
        return leading;
    }
    return s->state;
}

/* Feed one iOS 16.16 g accelerometer sample. Returns new state (1..6) on change, else -1. */
static inline int mtk_orient_update(MtkOrientState *s,
                                    int32_t x, int32_t y, int32_t z,
                                    uint64_t now_ms) {
    const int shown = mtk_orient_classify(s, x, y, z);
    if (shown == s->state) {
        s->candidate = shown;
        return -1;
    }
    if (shown != s->candidate) {
        s->candidate = shown;
        s->since_ms = now_ms;
        return -1;
    }
    if (now_ms < s->since_ms || (now_ms - s->since_ms) < MTK_ORIENT_HOLD_MS) {
        return -1;
    }
    s->state = shown;
    return shown;
}

/* ---- Apple iPadOS 17 (21H461) HID Sensor Kinds, Descriptors & Packers ---- */
enum {
    MTK_HID_KIND_ACCEL  = 0u,
    MTK_HID_KIND_ORIENT = 1u,
    MTK_HID_KIND_GYRO   = 2u,
    MTK_HID_KIND_ALS    = 3u,
    MTK_HID_KIND_COUNT  = 4u,
};

/* AppleSPULib user client constants for 0x0020/0x8A Orientation service */
#define MTK_SPU_CLIENT_TYPE     0x61736864u /* 'ashd' */
#define MTK_SPU_PLUGIN_UUID     "7ACF5332-1A35-4893-87CB-BA64E1887FAE"
#define MTK_SPU_PLUGIN_PATH     "AppleSPU.kext/PlugIns/AppleSPULib.plugin"
#define MTK_SPU_SEL_OPEN        4u
#define MTK_SPU_SEL_CLOSE       5u
#define MTK_SPU_SEL_COMMAND     6u

typedef struct {
    uint16_t    page;
    uint16_t    usage;
    const char *product;
} MtkHidSensorSpec;

static inline const MtkHidSensorSpec *mtk_hid_sensor_spec(uint32_t kind) {
    static const MtkHidSensorSpec kSpecs[MTK_HID_KIND_COUNT] = {
        {0xFF00u, 0x0003u, "CPDAY11 Accelerometer"},
        {0x0020u, 0x008Au, "CPDAY11 Orientation"},
        {0xFF00u, 0x0009u, "CPDAY11 Gyroscope"},
        {0xFF00u, 0x0004u, "CPDAY11 Ambient Light"},
    };
    return (kind < MTK_HID_KIND_COUNT) ? &kSpecs[kind] : NULL;
}

/* HID report descriptors aligned 1:1 with UniXNU QcomQshSensors FuxiSensorsHidLog.c */
#define MTK_HID_FEATURE_INTERVAL \
    0x85u, 0x02u, 0x05u, 0x20u, 0x0Au, 0x0Eu, 0x03u, 0x0Au, 0x1Bu, 0x03u, \
    0x15u, 0x00u, 0x27u, 0xFFu, 0xFFu, 0xFFu, 0x7Fu, 0x55u, 0x00u, 0x75u, 0x20u, \
    0x95u, 0x02u, 0xB1u, 0x02u

#define MTK_HID_3AXIS_DESC(page_usage, axis_x) \
    0x06u, 0x00u, 0xFFu, 0x09u, (page_usage), 0xA1u, 0x01u, \
    MTK_HID_FEATURE_INTERVAL, \
    0x85u, 0x01u, 0x05u, 0x20u, \
    0x0Au, (uint8_t)((axis_x) & 0xFFu), (uint8_t)((axis_x) >> 8), \
    0x0Au, (uint8_t)(((axis_x) + 1u) & 0xFFu), (uint8_t)(((axis_x) + 1u) >> 8), \
    0x0Au, (uint8_t)(((axis_x) + 2u) & 0xFFu), (uint8_t)(((axis_x) + 2u) >> 8), \
    0x17u, 0x00u, 0x00u, 0x00u, 0x80u, 0x27u, 0xFFu, 0xFFu, 0xFFu, 0x7Fu, \
    0x55u, 0x0Cu, 0x75u, 0x20u, 0x95u, 0x03u, 0x81u, 0x02u, 0xC0u

static inline const uint8_t *mtk_hid_sensor_descriptor(uint32_t kind, uint32_t *out_len) {
    static const uint8_t kAccelDesc[] = { MTK_HID_3AXIS_DESC(0x03u, 0x0453u) };
    static const uint8_t kGyroDesc[]  = { MTK_HID_3AXIS_DESC(0x09u, 0x0457u) };
    static const uint8_t kAlsDesc[]   = {
        0x06u, 0x00u, 0xFFu, 0x09u, 0x04u, 0xA1u, 0x01u,
        MTK_HID_FEATURE_INTERVAL,
        0x85u, 0x01u, 0x05u, 0x20u, 0x0Au, 0xD1u, 0x04u,
        0x15u, 0x00u, 0x27u, 0xFFu, 0xFFu, 0xFFu, 0x7Fu,
        0x75u, 0x20u, 0x95u, 0x01u, 0x81u, 0x02u, 0xC0u
    };
    static const uint8_t kOrientDesc[] = {
        0x05u, 0x20u, 0x09u, 0x8Au, 0xA1u, 0x01u,
        0x85u, 0x01u, 0x06u, 0x0Cu, 0xFFu, 0x19u, 0x64u, 0x29u, 0x6Au,
        0x15u, 0x00u, 0x25u, 0x01u, 0x75u, 0x01u, 0x95u, 0x07u, 0x81u, 0x02u,
        0x75u, 0x01u, 0x95u, 0x01u, 0x81u, 0x03u,
        0x06u, 0x00u, 0xFFu, 0x09u, 0x23u, 0xA1u, 0x00u,
        0x15u, 0x00u, 0x26u, 0xFFu, 0x00u, 0x06u, 0x15u, 0xFFu, 0x09u, 0x02u,
        0x95u, 0x08u, 0x75u, 0x08u, 0x81u, 0x02u, 0xC0u, 0xC0u
    };

    switch (kind) {
        case MTK_HID_KIND_ACCEL:
            if (out_len) *out_len = (uint32_t)sizeof(kAccelDesc);
            return kAccelDesc;
        case MTK_HID_KIND_ORIENT:
            if (out_len) *out_len = (uint32_t)sizeof(kOrientDesc);
            return kOrientDesc;
        case MTK_HID_KIND_GYRO:
            if (out_len) *out_len = (uint32_t)sizeof(kGyroDesc);
            return kGyroDesc;
        case MTK_HID_KIND_ALS:
            if (out_len) *out_len = (uint32_t)sizeof(kAlsDesc);
            return kAlsDesc;
        default:
            if (out_len) *out_len = 0u;
            return NULL;
    }
}

#undef MTK_HID_3AXIS_DESC
#undef MTK_HID_FEATURE_INTERVAL

/* Pack 13-byte 3-axis HID report (Accel or Gyro): {ReportID=1, x_e4, y_e4, z_e4}. */
static inline uint32_t mtk_hid_pack_3axis_report(uint8_t out[13],
                                                 int32_t x_q16, int32_t y_q16, int32_t z_q16) {
    const int32_t a[3] = {
        mtk_scp_q16_to_hid_e4(x_q16),
        mtk_scp_q16_to_hid_e4(y_q16),
        mtk_scp_q16_to_hid_e4(z_q16),
    };
    out[0] = 1u;
    for (unsigned i = 0u; i < 3u; ++i) {
        const uint32_t u = (uint32_t)a[i];
        out[1u + 4u * i + 0u] = (uint8_t)(u & 0xFFu);
        out[1u + 4u * i + 1u] = (uint8_t)((u >> 8) & 0xFFu);
        out[1u + 4u * i + 2u] = (uint8_t)((u >> 16) & 0xFFu);
        out[1u + 4u * i + 3u] = (uint8_t)((u >> 24) & 0xFFu);
    }
    return 13u;
}

/* Pack 5-byte ALS HID report: {ReportID=1, lux_u32_le}. */
static inline uint32_t mtk_hid_pack_als_report(uint8_t out[5], uint32_t lux) {
    const uint32_t clamped = (lux > 0x7FFFFFFFu) ? 0x7FFFFFFFu : lux;
    out[0] = 1u;
    out[1] = (uint8_t)(clamped & 0xFFu);
    out[2] = (uint8_t)((clamped >> 8) & 0xFFu);
    out[3] = (uint8_t)((clamped >> 16) & 0xFFu);
    out[4] = (uint8_t)((clamped >> 24) & 0xFFu);
    return 5u;
}

/* Pack 10-byte Orientation HID report: {ReportID=1, bits, mach_absolute_time_ticks_le64}.
 * iPadOS 17 locationd/CoreMotion expects raw mach_absolute_time() ticks (13 MHz on CPDAY11). */
static inline uint32_t mtk_hid_pack_orient_report(uint8_t out[10], uint8_t bits,
                                                  uint64_t timestamp_ticks) {
    out[0] = 1u;
    out[1] = bits;
    for (unsigned b = 0u; b < 8u; ++b) {
        out[2u + b] = (uint8_t)((timestamp_ticks >> (8u * b)) & 0xFFu);
    }
    return 10u;
}

/* Pack 10-byte AppleSPULib selector-6 orientation reply: {cmd_byte, state, mach_abs_ticks_le64}. */
static inline uint32_t mtk_hid_pack_spu_orient_reply(uint8_t out[10], uint8_t cmd_byte,
                                                     int state, uint64_t timestamp_ticks) {
    if (state < 0 || state >= MTK_ORIENT_STATES) return 0u;
    out[0] = cmd_byte;
    out[1] = (uint8_t)state;
    for (unsigned b = 0u; b < 8u; ++b) {
        out[2u + b] = (uint8_t)((timestamp_ticks >> (8u * b)) & 0xFFu);
    }
    return 10u;
}

/* ---- Bare-metal SCP mailbox/awake-lock transport (host-testable!) ---- */
typedef struct {
    volatile uint8_t *cfg;
    volatile uint8_t *mbox1;
    volatile uint8_t *mbox2;
    volatile uint8_t *mbox3;
    volatile uint8_t *infracfg;
    volatile uint8_t *topckgen;
    volatile uint8_t *pio;
    volatile uint8_t *iocfg_bl;
    volatile uint8_t *iocfg_rt;
    volatile uint8_t *shm_virt;
    uint64_t          shm_phys;
    uint32_t          shm_size;

    MtkScpShmRegionCfg regions[MTK_SHM_TYPE_COUNT];
    volatile uint8_t  *data_shm;
    volatile uint8_t  *list_shm;

    uint8_t           tx_seq;
    uint8_t           have_ack;
    uint8_t           sens_ready;
    uint8_t           have_list_wp;
    MtkScpSensAck     last_ack;
    uint32_t          list_wp;
    uint32_t          data_wp;
    uint8_t           have_data_wp;

    void     (*delay_us)(uint32_t us);
    void     (*sleep_ms)(uint32_t ms);
    uint64_t (*now_us)(void);
} MtkScpTransport;

static inline void mtk_scp_configure_pins_and_clock(MtkScpTransport *t) {
    if (!t) return;
    /* Ensure CLK_TOP_SCP_SEL is unmasked (LK normally leaves it enabled). */
    if (t->topckgen) {
        mtk_scp_write32(t->topckgen, MTK_TOP_CLK_CFG_0_CLR, MTK_TOP_CLK_SCP_PDN_BIT);
        mtk_scp_write32(t->topckgen, MTK_TOP_CLK_CFG_UPDATE0, MTK_TOP_CLK_SCP_UPD_BIT);
    }
    /* Pinmux GPIO132/133 -> SCP_SCL0/SDA0 (func 2), GPIO148/149 -> SCP_SCL2/SDA2 (func 2),
     * and GPIO2 -> GPIO input (stk833x EINT2 level-HIGH FIFO/DRI IRQ). */
    if (t->pio) {
        mtk_scp_write32(t->pio, MTK_PIO_DIR4_CLR,
                        MTK_PIO_GPIO132_133_BITS | MTK_PIO_GPIO148_149_BITS);
        mtk_scp_write32(t->pio, MTK_PIO_MODE16_CLR, MTK_PIO_SCP_I2C_MASK);
        mtk_scp_write32(t->pio, MTK_PIO_MODE16_SET, MTK_PIO_SCP_I2C_FUNC2);
        mtk_scp_write32(t->pio, MTK_PIO_MODE18_CLR, MTK_PIO_SCP_I2C_MASK);
        mtk_scp_write32(t->pio, MTK_PIO_MODE18_SET, MTK_PIO_SCP_I2C_FUNC2);
        mtk_scp_write32(t->pio, MTK_PIO_MODE0_CLR, MTK_PIO_GPIO2_MODE_MASK);
        mtk_scp_write32(t->pio, MTK_PIO_DIR0_CLR, MTK_PIO_GPIO2_BIT);
    }
    if (t->iocfg_bl) {
        /* Match Linux cpday11.dts:1508 & stock_dtbo.dts (MODE=2, IES=1, PU=1, PD=0, RSEL=011, SMT=0). */
        mtk_scp_rmw32(t->iocfg_bl, MTK_IOCFG_BL_IES_OFF, 0u, MTK_IOCFG_BL_IES_132_133);
        mtk_scp_rmw32(t->iocfg_bl, MTK_IOCFG_BL_SMT_OFF, MTK_IOCFG_BL_SMT_132_133, 0u);
        mtk_scp_rmw32(t->iocfg_bl, MTK_IOCFG_BL_PD_OFF, MTK_IOCFG_BL_PUPD_132_133, 0u);
        mtk_scp_rmw32(t->iocfg_bl, MTK_IOCFG_BL_PU_OFF, 0u, MTK_IOCFG_BL_PUPD_132_133);
        mtk_scp_rmw32(t->iocfg_bl, MTK_IOCFG_BL_RSEL_OFF, MTK_IOCFG_BL_RSEL_MASK, MTK_IOCFG_BL_RSEL_011);
    }
    if (t->iocfg_rt) {
        mtk_scp_rmw32(t->iocfg_rt, MTK_IOCFG_RT_IES_OFF, 0u,
                      MTK_IOCFG_RT_148_149_BITS | MTK_IOCFG_RT_GPIO2_BIT);
        mtk_scp_rmw32(t->iocfg_rt, MTK_IOCFG_RT_SMT_OFF, 0u,
                      MTK_IOCFG_RT_148_149_BITS | MTK_IOCFG_RT_GPIO2_BIT);
        mtk_scp_rmw32(t->iocfg_rt, MTK_IOCFG_RT_PD_OFF, MTK_IOCFG_RT_148_149_BITS, 0u);
        mtk_scp_rmw32(t->iocfg_rt, MTK_IOCFG_RT_PU_OFF, 0u, MTK_IOCFG_RT_148_149_BITS);
        mtk_scp_rmw32(t->iocfg_rt, MTK_IOCFG_RT_RSEL_OFF, MTK_IOCFG_RT_RSEL_MASK, MTK_IOCFG_RT_RSEL_011);
    }
    if (t->delay_us) t->delay_us(50u);
}

static inline int mtk_scp_awake_ipc(MtkScpTransport *t, uint32_t bit) {
    if (!t || !t->infracfg || !t->now_us) return -22;
    mtk_scp_write32(t->infracfg, MTK_INFRACFG_SCP_IRQ_SET, MTK_SCP_AWAKE_KEY | bit);
    const uint64_t deadline = t->now_us() + (uint64_t)MTK_SCP_AWAKE_TIMEOUT_US;
    int ret = -110; /* -ETIMEDOUT */
    for (;;) {
        const uint32_t val = mtk_scp_read32(t->infracfg, MTK_INFRACFG_SCP_IRQ_SET);
        if ((val & MTK_SCP_AWAKE_KEY) != MTK_SCP_AWAKE_KEY) break;
        if ((val & bit) == 0u) {
            ret = 0;
            break;
        }
        if (t->now_us() >= deadline) break;
        if (t->delay_us) t->delay_us(10u);
    }
    mtk_scp_write32(t->infracfg, MTK_INFRACFG_SCP_IRQ_CLEAR, MTK_SCP_AWAKE_KEY | bit);
    return ret;
}

/* Poll and W1C mbox2 incoming ACK (BIT 13) and NOTIFY (BIT 14). Returns status bits seen. */
static inline uint32_t mtk_scp_poll_mbox2(MtkScpTransport *t) {
    if (!t || !t->mbox2) return 0u;
    const uint32_t status = mtk_scp_read32(t->mbox2, MTK_MBOX_CLR_IRQ_OFF);
    if (status == 0u || status == 0xFFFFFFFFu) return 0u;

    if (status & MTK_MBOX2_RECV_CTRL_BIT) {
        MtkScpSensAck ack;
        mtk_scp_read_words(&ack, t->mbox2 + MTK_MBOX2_RECV_CTRL_OFF, sizeof(ack));
        t->last_ack = ack;
        t->have_ack = 1u;
    }
    if (status & MTK_MBOX2_RECV_NOTIFY_BIT) {
        MtkScpSensNotify n;
        mtk_scp_read_words(&n, t->mbox2 + MTK_MBOX2_RECV_NOTIFY_OFF, sizeof(n));
        if (mtk_scp_notify_valid(&n)) {
            switch (n.command) {
                case MTK_SENS_NOTIFY_READY_CMD:
                    t->sens_ready = 1u;
                    break;
                case MTK_SENS_NOTIFY_LIST_CMD:
                    t->list_wp = (uint32_t)n.value[0];
                    t->have_list_wp = 1u;
                    break;
                case MTK_SENS_NOTIFY_DATA_CMD:
                case MTK_SENS_NOTIFY_FULL_CMD:
                    t->data_wp = (uint32_t)n.value[0];
                    t->have_data_wp = 1u;
                    break;
                default:
                    break;
            }
        }
    }
    if (t->cfg) {
        mtk_scp_write32(t->cfg, MTK_SCP_TO_SPM_REG, 1u);
    }
    mtk_scp_write32(t->mbox2, MTK_MBOX_CLR_IRQ_OFF, status);
    return status;
}

static inline int mtk_scp_mbox2_send(MtkScpTransport *t, uint32_t offset,
                                     uint32_t irq_bit, const void *buf, size_t len) {
    if (!t || !t->mbox2 || !t->infracfg || !t->now_us || !buf || len == 0u) return -22;
    const int lock_rc = mtk_scp_awake_ipc(t, MTK_SCP_AWAKE_LOCK_BIT);
    if (lock_rc != 0) return lock_rc;

    const uint64_t deadline = t->now_us() + 200000ULL;
    while ((mtk_scp_read32(t->mbox2, MTK_MBOX_SET_IRQ_OFF) & irq_bit) != 0u) {
        if (t->now_us() >= deadline) {
            (void)mtk_scp_awake_ipc(t, MTK_SCP_AWAKE_UNLOCK_BIT);
            return -16; /* -EBUSY */
        }
        if (t->delay_us) t->delay_us(500u);
    }
    mtk_scp_write_words(t->mbox2 + offset, buf, len);
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
    mtk_scp_write32(t->mbox2, MTK_MBOX_SET_IRQ_OFF, irq_bit);
    (void)mtk_scp_awake_ipc(t, MTK_SCP_AWAKE_UNLOCK_BIT);
    return 0;
}

static inline int mtk_scp_send_notify(MtkScpTransport *t, uint8_t sensor_type, uint8_t cmd) {
    MtkScpSensNotify n;
    mtk_scp_build_notify(&n, t->tx_seq, sensor_type, cmd, 0u);
    const int rc = mtk_scp_mbox2_send(t, MTK_MBOX2_SEND_NOTIFY_OFF,
                                      MTK_MBOX2_SEND_NOTIFY_BIT, &n, sizeof(n));
    if (rc == 0) t->tx_seq++;
    return rc;
}

static inline int mtk_scp_send_ctrl(MtkScpTransport *t, uint8_t sensor_type, uint8_t cmd,
                                    const void *payload, uint8_t len) {
    uint8_t buf[MTK_MBOX2_SEND_CTRL_MAX];
    int last_err = -110;
    for (unsigned attempt = 0u; attempt < 5u; ++attempt) {
        const uint8_t seq = t->tx_seq;
        const size_t tx_len = mtk_scp_build_ctrl(buf, seq, sensor_type, cmd, payload, len);
        if (tx_len == 0u) return -22;

        t->have_ack = 0u;
        const int tx_rc = mtk_scp_mbox2_send(t, MTK_MBOX2_SEND_CTRL_OFF,
                                             MTK_MBOX2_SEND_CTRL_BIT, buf, tx_len);
        if (tx_rc != 0) {
            last_err = tx_rc;
            continue;
        }
        t->tx_seq++;

        const uint64_t deadline = t->now_us() + 250000ULL;
        while (!t->have_ack) {
            (void)mtk_scp_poll_mbox2(t);
            if (t->have_ack || t->now_us() >= deadline) break;
            if (t->sleep_ms) t->sleep_ms(1u);
            else if (t->delay_us) t->delay_us(500u);
        }
        if (!t->have_ack) {
            last_err = -110;
            continue;
        }
        const int match = mtk_scp_ack_matches(&t->last_ack, seq, sensor_type, cmd);
        if (match > 0) return 0;
        if (match < 0) return -121; /* -EREMOTEIO */
        last_err = -71; /* -EPROTO */
    }
    return last_err;
}

static inline int mtk_scp_configure_share_mem(MtkScpTransport *t) {
    if (!t || !t->shm_virt || t->shm_size == 0u) return -22;
    mtk_scp_default_shm_regions(t->regions);
    for (uint32_t i = 0u; i < MTK_SHM_TYPE_COUNT; ++i) {
        const MtkScpShmRegionCfg *r = &t->regions[i];
        if (r->size <= sizeof(MtkScpShmBase) || (uint64_t)r->off + r->size > (uint64_t)t->shm_size) {
            return -22;
        }
        volatile uint8_t *ring = t->shm_virt + r->off;
        if (mtk_scp_shm_ring_init(ring, r->size, r->item_size) == 0u) return -22;
        if (r->type == MTK_SHM_TYPE_DATA) t->data_shm = ring;
        else if (r->type == MTK_SHM_TYPE_LIST) t->list_shm = ring;
    }
    /* Send in batches of 4 (4 + 2 = 6 regions, matching mtk_scp_sensorhub.c:1043). */
    for (uint32_t idx = 0u; idx < MTK_SHM_TYPE_COUNT; idx += 4u) {
        MtkScpSensShareMem msg;
        (void)mtk_scp_pack_share_mem_batch(&msg, t->shm_phys, t->regions, idx, MTK_SHM_TYPE_COUNT);
        const int rc = mtk_scp_send_ctrl(t, MTK_SCP_SENSOR_INVALID,
                                         MTK_SENS_CTRL_SHARE_MEMORY_CMD,
                                         &msg, (uint8_t)sizeof(msg));
        if (rc != 0) return rc;
    }
    return 0;
}

/* ---- PMIC sensor power-rail bring-up (VIO18, VIO28, VLDO28 @ 2.8 V) ---- */
typedef int (*MtkScpPmicRead16Fn)(void *ctx, uint16_t reg, uint16_t *out_val);
typedef int (*MtkScpPmicWrite16Fn)(void *ctx, uint16_t reg, uint16_t val);

typedef struct {
    uint16_t swcid;
    uint16_t vio18_pre;
    uint16_t vio28_pre;
    uint16_t vldo28_pre;
    uint16_t vldo28_ana_pre;
    uint16_t vio18_post;
    uint16_t vio28_post;
    uint16_t vldo28_post;
    uint8_t  valid;
    uint8_t  enabled_count;
    uint8_t  reserved[2];
} MtkScpPmicSnapshot;

/* Ensure sensor LDOs (VIO18, VIO28, VLDO28 @ 2.8 V) are enabled before releasing
 * SCP Core 0 reset. Idempotent; preserves VLDO28 voltage selector if already non-zero
 * (e.g. 2.8 V or 3.0 V). Returns count of rails newly transitioned 0 -> 1. */
static inline uint8_t mtk_scp_enable_sensor_rails(MtkScpPmicRead16Fn rd,
                                                  MtkScpPmicWrite16Fn wr,
                                                  void *ctx,
                                                  MtkScpPmicSnapshot *snap) {
    MtkScpPmicSnapshot local;
    memset(&local, 0, sizeof(local));
    if (!rd || !wr) {
        if (snap) *snap = local;
        return 0u;
    }

    uint16_t v = 0u;
    if (!rd(ctx, MTK_PMIC_REG_SWCID, &v)) {
        if (snap) *snap = local;
        return 0u;
    }
    local.swcid = v;
    local.valid = 1u;

    const int ok18  = rd(ctx, MTK_PMIC_REG_VIO18_CON0, &local.vio18_pre);
    const int ok28  = rd(ctx, MTK_PMIC_REG_VIO28_CON0, &local.vio28_pre);
    const int okLdo = rd(ctx, MTK_PMIC_REG_VLDO28_CON0, &local.vldo28_pre);
    const int okAna = rd(ctx, MTK_PMIC_REG_VLDO28_ANA, &local.vldo28_ana_pre);
    local.vio18_post  = local.vio18_pre;
    local.vio28_post  = local.vio28_pre;
    local.vldo28_post = local.vldo28_pre;

    if (ok18 && (local.vio18_pre & MTK_PMIC_LDO_EN_BIT) == 0u) {
        if (wr(ctx, MTK_PMIC_REG_VIO18_CON0, (uint16_t)(local.vio18_pre | MTK_PMIC_LDO_EN_BIT))) {
            local.enabled_count++;
            (void)rd(ctx, MTK_PMIC_REG_VIO18_CON0, &local.vio18_post);
        }
    }
    if (ok28 && (local.vio28_pre & MTK_PMIC_LDO_EN_BIT) == 0u) {
        if (wr(ctx, MTK_PMIC_REG_VIO28_CON0, (uint16_t)(local.vio28_pre | MTK_PMIC_LDO_EN_BIT))) {
            local.enabled_count++;
            (void)rd(ctx, MTK_PMIC_REG_VIO28_CON0, &local.vio28_post);
        }
    }
    if (okAna && (local.vldo28_ana_pre & MTK_PMIC_VLDO28_VOSEL_MASK) == 0u) {
        const uint16_t anaNext = (uint16_t)((local.vldo28_ana_pre & ~MTK_PMIC_VLDO28_VOSEL_MASK) |
                                            MTK_PMIC_VLDO28_VOSEL_2V8);
        (void)wr(ctx, MTK_PMIC_REG_VLDO28_ANA, anaNext);
    }
    if (okLdo && (local.vldo28_pre & MTK_PMIC_LDO_EN_BIT) == 0u) {
        if (wr(ctx, MTK_PMIC_REG_VLDO28_CON0, (uint16_t)(local.vldo28_pre | MTK_PMIC_LDO_EN_BIT))) {
            local.enabled_count++;
            (void)rd(ctx, MTK_PMIC_REG_VLDO28_CON0, &local.vldo28_post);
        }
    }

    if (snap) *snap = local;
    return local.enabled_count;
}

/* ---- SCP RV55 SRAM circular boot-log ASCII filter/extractor (host-testable) ---- */
#define MTK_SCP_LOG_LINE_MAX 120u

static inline int mtk_scp_ascii_contains_ci(const char *haystack, const char *needle) {
    if (!haystack || !needle || !*needle) return 0;
    for (const char *h = haystack; *h != '\0'; ++h) {
        const char *a = h;
        const char *b = needle;
        while (*a != '\0' && *b != '\0') {
            char ca = *a;
            char cb = *b;
            if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + ('a' - 'A'));
            if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + ('a' - 'A'));
            if (ca != cb) break;
            ++a;
            ++b;
        }
        if (*b == '\0') return 1;
    }
    return 0;
}

static inline int mtk_scp_log_line_interesting(const char *line) {
    return mtk_scp_ascii_contains_ci(line, "stk833") ||
           mtk_scp_ascii_contains_ci(line, "msa321") ||
           mtk_scp_ascii_contains_ci(line, "af6133") ||
           mtk_scp_ascii_contains_ci(line, "stk6a7") ||
           mtk_scp_ascii_contains_ci(line, "accel")  ||
           mtk_scp_ascii_contains_ci(line, "i2c-scp") ||
           mtk_scp_ascii_contains_ci(line, "i2c0")   ||
           mtk_scp_ascii_contains_ci(line, "eint");
}

/* Scan an SCP SRAM log buffer (0x10575008..0x10575BFF) and extract up to max_lines
 * sanitized, deduplicated ASCII lines matching sensor/I2C keywords. If filter_only == 0,
 * extracts the most recent non-empty printable lines (length >= 6) instead. */
static inline uint32_t mtk_scp_extract_sram_log_lines(
    const uint8_t *buf, size_t len,
    char out_lines[][MTK_SCP_LOG_LINE_MAX], uint32_t max_lines,
    int filter_only) {
    if (!buf || len == 0u || !out_lines || max_lines == 0u) return 0u;

    uint32_t emitted = 0u;
    char cur[MTK_SCP_LOG_LINE_MAX];
    size_t cur_len = 0u;

    for (size_t i = 0u; i <= len; ++i) {
        const uint8_t ch = (i < len) ? buf[i] : 0u;
        if (ch == '\n' || ch == '\r' || ch == '\0') {
            while (cur_len > 0u && cur[cur_len - 1u] == ' ') cur_len--;
            cur[cur_len] = '\0';
            if (cur_len >= 6u) {
                const int keep = filter_only ? mtk_scp_log_line_interesting(cur) : 1;
                if (keep) {
                    const int dup = (emitted > 0u) &&
                                    (strcmp(out_lines[(emitted - 1u) % max_lines], cur) == 0);
                    if (!dup) {
                        if (filter_only) {
                            if (emitted < max_lines) {
                                memcpy(out_lines[emitted], cur, cur_len + 1u);
                                emitted++;
                            }
                        } else {
                            /* Keep last max_lines in chronological order */
                            if (emitted < max_lines) {
                                memcpy(out_lines[emitted], cur, cur_len + 1u);
                                emitted++;
                            } else {
                                for (uint32_t k = 1u; k < max_lines; ++k) {
                                    memcpy(out_lines[k - 1u], out_lines[k], MTK_SCP_LOG_LINE_MAX);
                                }
                                memcpy(out_lines[max_lines - 1u], cur, cur_len + 1u);
                            }
                        }
                    }
                }
            }
            cur_len = 0u;
        } else if (ch >= 0x20u && ch <= 0x7Eu) {
            if (cur_len == 0u && ch == ' ') continue;
            if (cur_len + 1u < MTK_SCP_LOG_LINE_MAX) {
                cur[cur_len++] = (char)ch;
            }
        }
    }
    return emitted;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_SCP_PROTOCOL_H */
