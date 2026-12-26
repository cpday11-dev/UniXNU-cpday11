/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Coolpad CPDAY11 (MediaTek MT6789) Camera Subsystem Hardware Layer.
 *
 * Pure C11 / C++20 header with zero XNU dependencies and zero floating-point
 * arithmetic (-mgeneral-regs-only safe) covering:
 *   - QEMU dead-bus guard before touching any MMIO
 *   - SPM MT6789_POWER_DOMAIN_CAM / CAM_RAWA / CAM_RAWB + infra bus protection
 *   - TOPCKGEN CAM/SENINF/CAMTG (24 MHz MCLK) & CAMSYS_MAIN clock gates
 *   - PIO GPIO / CMMCLK pinmux (Rear GPIO20/17/128, Front GPIO16/126, Aux GPIO15/129,
 *     ET5907 reset GPIO159)
 *   - MT6789 I2C v3 PIO controller (I2C5 ET5907, I2C8 Rear, I2C4 Front, I2C2 Aux)
 *   - ETEK ET5907 7-channel camera PMIC (@0x35 on I2C5) LDO voltage & power sequencing
 *   - CPDAY11 camera sensor probe & streaming control:
 *       Slot 0 (Rear, I2C8): HI-1337 (0x1337) / SC5000CS (0xEE2C)
 *       Slot 1 (Front, I2C4): OV8856 (0x885A) / S5K5E2YA (0x5E20)
 *       Slot 2 (Aux, I2C2):  BF20A6 (0x20A6 @0x6E)
 *   - SENINF MIPI CSI-2 D-PHY lane setup & CAMSV 4-buffer DMA ring capture
 *
 * Verified empirically against Coolpad CPDAY11 stock_dtbo.dts, stock_base.dts,
 * mt6789.dtsi, mt6789-pm-domains.h, clk-mt6789-{topckgen,cam,imp_iic_wrap}.c,
 * and Linux ov8856.c.
 */
#ifndef MTK_CAM_HW_H
#define MTK_CAM_HW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__cplusplus)
#define MTK_CAM_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define MTK_CAM_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

/* =========================================================================
 * MT6789 Camera MMIO Physical Windows & GIC SPIs
 * ========================================================================= */
#define MTK_CAM_TOPCKGEN_PHYS           0x10000000ULL
#define MTK_CAM_INFRACFG_PHYS           0x10001000ULL
#define MTK_CAM_PIO_PHYS                0x10005000ULL
#define MTK_CAM_SPM_PHYS                0x10006000ULL
#define MTK_CAM_APDMA_PHYS              0x10217000ULL

#define MTK_CAM_I2C5_PHYS               0x11017000ULL /* ET5907 PMIC @0x35 */
#define MTK_CAM_IMP_IIC_C_PHYS          0x1101B000ULL /* CG bit 1 = I2C5 */
#define MTK_CAM_I2C2_PHYS               0x11EB0000ULL /* Aux BF20A6 @0x6E */
#define MTK_CAM_I2C4_PHYS               0x11EB1000ULL /* Front OV8856/S5K5E2YA */
#define MTK_CAM_I2C8_PHYS               0x11EB2000ULL /* Rear HI1337/SC5000CS */
#define MTK_CAM_IMP_IIC_EN_PHYS         0x11EB4000ULL /* CG b0=I2C2, b1=I2C4, b2=I2C8 */

#define MTK_CAM_CAMSYS_PHYS             0x1A000000ULL /* CAMSYS_MAIN CG */
#define MTK_CAM_SENINF_TOP_PHYS         0x1A004000ULL /* SENINF1..6 + TOP */
#define MTK_CAM_SENINF2_PHYS            0x1A005000ULL
#define MTK_CAM_RAWA_CG_PHYS            0x1A04F000ULL
#define MTK_CAM_RAWB_CG_PHYS            0x1A06F000ULL
#define MTK_CAM_CAMSV2_PHYS             0x1A092000ULL /* GIC SPI 359 (0x167) */
#define MTK_CAM_CAMSV3_PHYS             0x1A093000ULL /* GIC SPI 360 (0x168) */
#define MTK_CAM_PAGE_SIZE               0x00001000ULL

#define MTK_CAM_SPI_SENINF              351U
#define MTK_CAM_SPI_CAMSV2              359U
#define MTK_CAM_SPI_CAMSV3              360U

/* APDMA channel offsets inside 0x10217000 (verified in mt6789.dtsi) */
#define MTK_CAM_APDMA_I2C2_OFF          0x180U
#define MTK_CAM_APDMA_I2C4_OFF          0x300U
#define MTK_CAM_APDMA_I2C5_OFF          0x400U
#define MTK_CAM_APDMA_I2C8_OFF          0x600U
#define MTK_CAM_APDMA_REG_RST           0x00CU

/* SPM (0x10006000) — MT6789_POWER_DOMAIN_CAM / CAM_RAWA / CAM_RAWB */
#define MTK_CAM_SPM_PWRON_CFG_EN        0x000U
#define MTK_CAM_SPM_PWRON_CFG_KEY       0x0B160001U
#define MTK_CAM_SPM_PWRON_CFG_MASK      0xFFFF0001U
#define MTK_CAM_SPM_PWR_STATUS          0x16CU
#define MTK_CAM_SPM_PWR_STATUS_2ND      0x170U
#define MTK_CAM_SPM_CAM_PWR_CON         0x35CU
#define MTK_CAM_SPM_CAM_RAWA_PWR_CON    0x360U
#define MTK_CAM_SPM_CAM_RAWB_PWR_CON    0x364U

#define MTK_CAM_SPM_STA_CAM             (1U << 23)
#define MTK_CAM_SPM_STA_RAWA            (1U << 24)
#define MTK_CAM_SPM_STA_RAWB            (1U << 25)
#define MTK_CAM_SPM_PWR_RST_B           (1U << 0)
#define MTK_CAM_SPM_PWR_ISO             (1U << 1)
#define MTK_CAM_SPM_PWR_ON              (1U << 2)
#define MTK_CAM_SPM_PWR_ON_2ND          (1U << 3)
#define MTK_CAM_SPM_PWR_CLK_DIS         (1U << 4)
#define MTK_CAM_SPM_SRAM_PDN            (1U << 8)
#define MTK_CAM_SPM_SRAM_PDN_ACK        (1U << 12)

/* INFRACFG_AO (0x10001000) — CAM domain bus protection & I2C/APDMA CGs */
#define MTK_CAM_INFRA_CG0_CLR           0x084U
#define MTK_CAM_INFRA_CG0_I2C_PSDO      (1U << 11)
#define MTK_CAM_INFRA_CG0_APDMA_PSDO    (1U << 12)
#define MTK_CAM_INFRA_CG5_CLR           0x0D4U
#define MTK_CAM_INFRA_CG5_AP_DMA        (1U << 31)
#define MTK_CAM_INFRA_BP_SET            0x2D4U
#define MTK_CAM_INFRA_BP_CLR            0x2D8U
#define MTK_CAM_INFRA_BP_STA            0x2ECU
#define MTK_CAM_INFRA_BP_STEP1          0x00000005U
#define MTK_CAM_INFRA_BP_STEP2          0x0000000AU

/* TOPCKGEN (0x10000000) — CAM, CAMTG (MCLK), SENINF mux/gate/upd */
#define MTK_CAM_TOP_CLK_CFG_UPD0        0x004U
#define MTK_CAM_TOP_CLK_CFG_UPD1        0x008U
#define MTK_CAM_TOP_CLK_CFG_2_SET       0x034U /* CAM_SEL: [19:16], PDN b23, UPD0 b10 */
#define MTK_CAM_TOP_CLK_CFG_2_CLR       0x038U
#define MTK_CAM_TOP_CLK_CFG_4_SET       0x054U /* CAMTG_SEL: [26:24], PDN b31, UPD0 b19 */
#define MTK_CAM_TOP_CLK_CFG_4_CLR       0x058U
#define MTK_CAM_TOP_CLK_CFG_5_SET       0x064U /* CAMTG2..5: [2:0],[10:8],[18:16],[26:24] */
#define MTK_CAM_TOP_CLK_CFG_5_CLR       0x068U
#define MTK_CAM_TOP_CLK_CFG_10_SET      0x0B4U /* SENINF0/1: [18:16] b23, [26:24] b31 */
#define MTK_CAM_TOP_CLK_CFG_10_CLR      0x0B8U
#define MTK_CAM_TOP_CLK_CFG_11_SET      0x0C4U /* SENINF2/3: [2:0] b7, [10:8] b15 */
#define MTK_CAM_TOP_CLK_CFG_11_CLR      0x0C8U

/* CAMSYS_MAIN (0x1A000000) & CAMSYS_RAW{A,B} CG (0x0=STA, 0x4=SET, 0x8=CLR) */
#define MTK_CAM_CG_STA                  0x000U
#define MTK_CAM_CG_SET                  0x004U
#define MTK_CAM_CG_CLR                  0x008U
#define MTK_CAM_CG_MAIN_ALL             ((1U << 0) | (1U << 2) | (1U << 6) | (1U << 7) | \
                                         (1U << 8) | (1U << 10) | (1U << 11) | (1U << 12) | \
                                         (1U << 19))
#define MTK_CAM_CG_RAW_ALL              ((1U << 0) | (1U << 1) | (1U << 2))

/* IMP_IIC_WRAP CG registers (0xE00=STA, 0xE04=CLR [enable], 0xE08=SET [disable]) */
#define MTK_CAM_IIC_CG_STA              0xE00U
#define MTK_CAM_IIC_CG_CLR              0xE04U
#define MTK_CAM_IIC_CG_SET              0xE08U

/* MT6789 PIO (0x10005000) — generic GPIO DIR/DOUT/MODE helpers (SET=+4, CLR=+8) */
#define MTK_CAM_PIO_DIR_BASE            0x000U /* bank*0x10, 32 GPIOs/bank */
#define MTK_CAM_PIO_DOUT_BASE           0x100U
#define MTK_CAM_PIO_MODE_BASE           0x300U /* (pin/8)*0x10, 4 bits/pin */

/* CPDAY11 Camera GPIO pin numbers (verified in stock_dtbo.dts & stock_base.dts) */
#define MTK_CAM_GPIO_BF20A6_PDN         15U  /* 0x0F */
#define MTK_CAM_GPIO_CAM1_RST           16U  /* 0x10 */
#define MTK_CAM_GPIO_CAM0_PDN           17U  /* 0x11 */
#define MTK_CAM_GPIO_CAM0_RST           20U  /* 0x14 */
#define MTK_CAM_GPIO_CAM1_MCLK          126U /* 0x7E -> mode 1 CMMCLK0 (CAMTG) */
#define MTK_CAM_GPIO_CAM0_MCLK          128U /* 0x80 -> mode 1 CMMCLK2 (CAMTG3) */
#define MTK_CAM_GPIO_BF20A6_MCLK        129U /* 0x81 -> mode 1 CMMCLK3 (CAMTG4) */
#define MTK_CAM_GPIO_ET5907_RST         159U /* 0x9F */

/* MT6789 I2C v3 PIO Register Offsets (proven on real CPDAY11 silicon in NativeMtkAudio) */
#define MTK_CAM_I2C_DATA_PORT           0x000U
#define MTK_CAM_I2C_INTR_MASK           0x008U
#define MTK_CAM_I2C_INTR_STAT           0x00CU
#define MTK_CAM_I2C_CONTROL             0x010U
#define MTK_CAM_I2C_TRANSFER_LEN        0x014U
#define MTK_CAM_I2C_TRANSAC_LEN         0x018U
#define MTK_CAM_I2C_DELAY_LEN           0x01CU
#define MTK_CAM_I2C_TIMING              0x020U
#define MTK_CAM_I2C_START               0x024U
#define MTK_CAM_I2C_EXT_CONF            0x028U
#define MTK_CAM_I2C_LTIMING             0x02CU
#define MTK_CAM_I2C_HS                  0x030U
#define MTK_CAM_I2C_IO_CONFIG           0x034U
#define MTK_CAM_I2C_FIFO_ADDR_CLR       0x038U
#define MTK_CAM_I2C_SDA_TIMING          0x03CU
#define MTK_CAM_I2C_TRANSFER_LEN_AUX    0x044U
#define MTK_CAM_I2C_CLOCK_DIV           0x048U
#define MTK_CAM_I2C_SOFT_RESET          0x050U
#define MTK_CAM_I2C_SCL_MIS_COMP        0x090U
#define MTK_CAM_I2C_SLAVE_ADDR          0x094U

#define MTK_CAM_I2C_INTR_COMP           (1U << 0)
#define MTK_CAM_I2C_INTR_ACKERR         (1U << 1)
#define MTK_CAM_I2C_INTR_HS_NACK        (1U << 2)
#define MTK_CAM_I2C_INTR_ARB_LOST       (1U << 3)
#define MTK_CAM_I2C_INTR_ALL            0x001FU
#define MTK_CAM_I2C_CTRL_RS             (1U << 1)
#define MTK_CAM_I2C_CTRL_CLK_EXT        (1U << 3)
#define MTK_CAM_I2C_CTRL_DIR_CHG        (1U << 4)
#define MTK_CAM_I2C_CTRL_ACKERR         (1U << 5)

/* ETEK ET5907 7-Channel Camera PMIC (I2C5 @ 0x35) */
#define MTK_ET5907_I2C_ADDR             0x35U
#define MTK_ET5907_REG_CHIP_ID          0x00U
#define MTK_ET5907_REG_LDO_EN           0x03U
#define MTK_ET5907_REG_LDO1_VOUT        0x04U /* DVDD 600 + N*6 mV */
#define MTK_ET5907_REG_LDO2_VOUT        0x05U /* DVDD 600 + N*6 mV */
#define MTK_ET5907_REG_LDO3_VOUT        0x06U /* IOVDD 1200 + N*10 mV */
#define MTK_ET5907_REG_LDO5_VOUT        0x08U /* AF 1200 + N*10 mV */
#define MTK_ET5907_REG_LDO6_VOUT        0x09U /* CAM0 AVDD 1200 + N*10 mV */
#define MTK_ET5907_REG_LDO7_VOUT        0x0AU /* CAM1/AUX AVDD 1200 + N*10 mV */

/* SENINF_TOP (0x1A004000) & SENINF CSI-2 Digital Interface */
#define MTK_SENINF_TOP_CTRL             0x000U
#define MTK_SENINF_TOP_CMODEL_PAR       0x004U
#define MTK_SENINF_TOP_MUX_CTRL_0       0x010U
#define MTK_SENINF_TOP_CAM_MUX_CTRL     0x018U
#define MTK_SENINF_CTRL                 0x200U
#define MTK_SENINF_CTRL_EXT             0x204U
#define MTK_SENINF_CSI2_CTL             0x210U
#define MTK_SENINF_CSI2_LNRD_TIMING     0x214U
#define MTK_SENINF_CSI2_DPCM            0x218U
#define MTK_SENINF_CSI2_INT_EN          0x220U
#define MTK_SENINF_CSI2_INT_STA         0x224U
#define MTK_SENINF_MUX_CTRL             0xD00U
#define MTK_SENINF_MUX_OPT              0xD04U

/* CAMSV (0x1A092000 / 0x1A093000) — Raw/YUV Direct-to-DRAM Capture Engine */
#define MTK_CAMSV_MODULE_EN             0x000U
#define MTK_CAMSV_FMT_SEL               0x004U
#define MTK_CAMSV_INT_EN                0x008U
#define MTK_CAMSV_INT_STATUS            0x00CU
#define MTK_CAMSV_SW_CTL                0x010U
#define MTK_CAMSV_TG_SEN_MODE           0x100U
#define MTK_CAMSV_TG_VF_CON             0x104U
#define MTK_CAMSV_TG_SEN_GRAB_PXL       0x108U
#define MTK_CAMSV_TG_SEN_GRAB_LIN       0x10CU
#define MTK_CAMSV_IMGO_BASE_ADDR        0x200U
#define MTK_CAMSV_IMGO_OFST_ADDR        0x208U
#define MTK_CAMSV_IMGO_XSIZE            0x210U
#define MTK_CAMSV_IMGO_YSIZE            0x214U
#define MTK_CAMSV_IMGO_STRIDE           0x218U
#define MTK_CAMSV_IMGO_FH_BASE_MSB      0x220U

#define MTK_CAMSV_INT_PASS1_DON         (1U << 10)
#define MTK_CAMSV_MOD_TG_EN             (1U << 0)
#define MTK_CAMSV_MOD_IMGO_EN           (1U << 4)
#define MTK_CAMSV_SW_CTL_RST            (1U << 0)

/* Camera Slots, Sensor Models & CSI-2 Data Types */
enum {
    MTK_CAM_SLOT_REAR  = 0U,
    MTK_CAM_SLOT_FRONT = 1U,
    MTK_CAM_SLOT_AUX   = 2U,
    MTK_CAM_SLOT_MAX   = 3U,
};

enum {
    MTK_CAM_SENSOR_NONE     = 0U,
    MTK_CAM_SENSOR_HI1337   = 1U, /* Rear candidate 1: 13MP 4208x3120 RAW10, 4-lane */
    MTK_CAM_SENSOR_SC5000CS = 2U, /* Rear candidate 2:  5MP 2592x1944 RAW10, 2-lane */
    MTK_CAM_SENSOR_OV8856   = 3U, /* Front candidate 1: 8MP 3264x2448 RAW10, 4-lane */
    MTK_CAM_SENSOR_S5K5E2YA = 4U, /* Front candidate 2: 5MP 2560x1920 RAW10, 2-lane */
    MTK_CAM_SENSOR_BF20A6   = 5U, /* Aux:              VGA  640x480   YUV422, 1-lane */
};

#define MTK_CSI2_DT_YUV422_8            0x1EU
#define MTK_CSI2_DT_RAW10               0x2BU
#define MTK_CAM_RING_BUFS               4U

typedef struct {
    uint32_t model;
    uint16_t chip_id;
    uint8_t  i2c_addr;
    uint8_t  csi_lanes;
    uint8_t  csi_dt;
    uint8_t  streaming;
    uint16_t max_width;
    uint16_t max_height;
    uint16_t cur_width;
    uint16_t cur_height;
} MtkCamSensorInfo;

typedef struct {
    uint64_t buf_phys[MTK_CAM_RING_BUFS];
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t frame_bytes;
    uint32_t write_idx;
    uint32_t read_idx;
    uint32_t completed_frames;
    uint32_t dropped_frames;
    uint8_t  active;
} MtkCamRing;

typedef struct {
    volatile uint8_t *topckgen;
    volatile uint8_t *infracfg;
    volatile uint8_t *pio;
    volatile uint8_t *spm;
    volatile uint8_t *apdma;
    volatile uint8_t *imp_iic_c;
    volatile uint8_t *imp_iic_en;
    volatile uint8_t *i2c_pmic; /* I2C5 @ 0x11017000 */
    volatile uint8_t *i2c_rear; /* I2C8 @ 0x11EB2000 */
    volatile uint8_t *i2c_front;/* I2C4 @ 0x11EB1000 */
    volatile uint8_t *i2c_aux;  /* I2C2 @ 0x11EB0000 */
    volatile uint8_t *camsys;   /* 0x1A000000 */
    volatile uint8_t *seninf;   /* 0x1A004000 */
    volatile uint8_t *camsv;    /* 0x1A092000 */

    uint8_t           et5907_en_mask;
    uint8_t           camsys_powered;
    MtkCamSensorInfo  sensors[MTK_CAM_SLOT_MAX];
    MtkCamRing        ring;
    void            (*delay_us)(uint32_t us);
    /* Optional serialized I2C5 bus hooks (routed to NativeMtkCharger gChgLock
     * when present so ET5907@0x35 never races UPM6922@0x6B or UPM7610@0x60). */
    int             (*i2c5_read_reg8)(uint8_t addr7, uint8_t reg, uint8_t *out);
    int             (*i2c5_write_reg8)(uint8_t addr7, uint8_t reg, uint8_t val);
} MtkCamHw;

/* =========================================================================
 * MMIO Accessors & QEMU Dead-Bus Guard
 * ========================================================================= */
#if defined(MTK_CAM_HOST_MMIO_HOOKS)
uint32_t mtk_cam_host_rd32(volatile uint8_t *base, uint32_t off);
void     mtk_cam_host_wr32(volatile uint8_t *base, uint32_t off, uint32_t val);
uint16_t mtk_cam_host_rd16(volatile uint8_t *base, uint32_t off);
void     mtk_cam_host_wr16(volatile uint8_t *base, uint32_t off, uint16_t val);

static inline uint32_t mtk_cam_rd32(volatile uint8_t *base, uint32_t off) {
    return mtk_cam_host_rd32(base, off);
}
static inline void mtk_cam_wr32(volatile uint8_t *base, uint32_t off, uint32_t val) {
    mtk_cam_host_wr32(base, off, val);
}
static inline uint16_t mtk_cam_rd16(volatile uint8_t *base, uint32_t off) {
    return mtk_cam_host_rd16(base, off);
}
static inline void mtk_cam_wr16(volatile uint8_t *base, uint32_t off, uint16_t val) {
    mtk_cam_host_wr16(base, off, val);
}
#else
static inline uint32_t mtk_cam_rd32(volatile uint8_t *base, uint32_t off) {
    const uint32_t v = *(const volatile uint32_t *)(base + off);
#if defined(__aarch64__)
    __asm__ volatile("dsb ld" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

static inline void mtk_cam_wr32(volatile uint8_t *base, uint32_t off, uint32_t val) {
#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
    *(volatile uint32_t *)(base + off) = val;
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static inline uint16_t mtk_cam_rd16(volatile uint8_t *base, uint32_t off) {
    const uint16_t v = *(const volatile uint16_t *)(base + off);
#if defined(__aarch64__)
    __asm__ volatile("dsb ld" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

static inline void mtk_cam_wr16(volatile uint8_t *base, uint32_t off, uint16_t val) {
#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
    *(volatile uint16_t *)(base + off) = val;
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}
#endif

static inline void mtk_cam_rmw32(volatile uint8_t *base, uint32_t off,
                                 uint32_t mask, uint32_t val) {
    const uint32_t cur = mtk_cam_rd32(base, off);
    mtk_cam_wr32(base, off, (cur & ~mask) | (val & mask));
}

static inline void mtk_cam_delay(const MtkCamHw *hw, uint32_t us) {
    if (hw && hw->delay_us && us > 0U) hw->delay_us(us);
}

static inline bool mtk_cam_hw_bus_alive(const MtkCamHw *hw) {
    if (!hw || !hw->spm || !hw->topckgen) return false;
    const uint32_t pwr = mtk_cam_rd32(hw->spm, MTK_CAM_SPM_PWR_STATUS);
    const uint32_t pwr2 = mtk_cam_rd32(hw->spm, MTK_CAM_SPM_PWR_STATUS_2ND);
    if (pwr == 0xFFFFFFFFU || pwr2 == 0xFFFFFFFFU || (pwr == 0U && pwr2 == 0U)) {
        return false;
    }
    return true;
}

/* =========================================================================
 * PIO GPIO & CMMCLK Pinmux Helpers
 * ========================================================================= */
static inline void mtk_cam_gpio_set_mode(const MtkCamHw *hw, uint32_t pin, uint32_t mode) {
    if (!hw || !hw->pio) return;
    const uint32_t reg = MTK_CAM_PIO_MODE_BASE + (pin / 8U) * 0x10U;
    const uint32_t shift = (pin % 8U) * 4U;
    mtk_cam_wr32(hw->pio, reg + 8U, (0x7U << shift));
    if (mode != 0U) {
        mtk_cam_wr32(hw->pio, reg + 4U, ((mode & 0x7U) << shift));
    }
}

static inline void mtk_cam_gpio_set_output(const MtkCamHw *hw, uint32_t pin, bool high) {
    if (!hw || !hw->pio) return;
    const uint32_t bank = (pin / 32U) * 0x10U;
    const uint32_t bit = (1U << (pin % 32U));
    mtk_cam_gpio_set_mode(hw, pin, 0U);
    /* Set DOUT latch BEFORE switching DIR=1 to avoid output glitches. */
    mtk_cam_wr32(hw->pio, MTK_CAM_PIO_DOUT_BASE + bank + (high ? 4U : 8U), bit);
    mtk_cam_wr32(hw->pio, MTK_CAM_PIO_DIR_BASE + bank + 4U, bit);
}

/* =========================================================================
 * SPM MT6789_POWER_DOMAIN_CAM + TOPCKGEN 24 MHz CAMTG & CAMSYS Clocks
 * ========================================================================= */
static inline int mtk_cam_poll_eq(volatile uint8_t *base, uint32_t off,
                                  uint32_t mask, uint32_t expect,
                                  const MtkCamHw *hw, uint32_t tries) {
    for (uint32_t i = 0U; i < tries; ++i) {
        const uint32_t v = mtk_cam_rd32(base, off);
        if (v == 0xFFFFFFFFU) return -19;
        if ((v & mask) == expect) return 0;
        mtk_cam_delay(hw, 10U);
    }
    return -110;
}

static inline int mtk_cam_spm_power_on(MtkCamHw *hw) {
    if (!mtk_cam_hw_bus_alive(hw) || !hw->infracfg || !hw->camsys) return -19;

    /* 1. Enable CAM + SENINF top clocks (parent 1 / ungate) before MTCMOS */
    mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_2_CLR, (1U << 23));
    mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_UPD0, (1U << 10));
    mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_10_CLR, (1U << 23) | (1U << 31));
    mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_UPD1, (1U << 11) | (1U << 12));

    /* 2. Power on MT6789_POWER_DOMAIN_CAM (ctl 0x35C, BIT(23)) */
    mtk_cam_rmw32(hw->spm, MTK_CAM_SPM_PWRON_CFG_EN,
                  MTK_CAM_SPM_PWRON_CFG_MASK, MTK_CAM_SPM_PWRON_CFG_KEY);
    mtk_cam_rmw32(hw->spm, MTK_CAM_SPM_CAM_PWR_CON, MTK_CAM_SPM_PWR_ON, MTK_CAM_SPM_PWR_ON);
    mtk_cam_rmw32(hw->spm, MTK_CAM_SPM_CAM_PWR_CON, MTK_CAM_SPM_PWR_ON_2ND, MTK_CAM_SPM_PWR_ON_2ND);

    if (mtk_cam_poll_eq(hw->spm, MTK_CAM_SPM_PWR_STATUS, MTK_CAM_SPM_STA_CAM,
                        MTK_CAM_SPM_STA_CAM, hw, 1000U) != 0 ||
        mtk_cam_poll_eq(hw->spm, MTK_CAM_SPM_PWR_STATUS_2ND, MTK_CAM_SPM_STA_CAM,
                        MTK_CAM_SPM_STA_CAM, hw, 1000U) != 0) {
        return -110;
    }

    mtk_cam_rmw32(hw->spm, MTK_CAM_SPM_CAM_PWR_CON, MTK_CAM_SPM_PWR_CLK_DIS, 0U);
    mtk_cam_rmw32(hw->spm, MTK_CAM_SPM_CAM_PWR_CON, MTK_CAM_SPM_PWR_ISO, 0U);
    mtk_cam_rmw32(hw->spm, MTK_CAM_SPM_CAM_PWR_CON, MTK_CAM_SPM_PWR_RST_B, MTK_CAM_SPM_PWR_RST_B);
    mtk_cam_rmw32(hw->spm, MTK_CAM_SPM_CAM_PWR_CON, MTK_CAM_SPM_SRAM_PDN, 0U);
    if (mtk_cam_poll_eq(hw->spm, MTK_CAM_SPM_CAM_PWR_CON, MTK_CAM_SPM_SRAM_PDN_ACK, 0U,
                        hw, 1000U) != 0) {
        return -110;
    }

    /* 3. Release infra bus protection in exact reverse order (step2 0xA -> step1 0x5) */
    mtk_cam_wr32(hw->infracfg, MTK_CAM_INFRA_BP_CLR, MTK_CAM_INFRA_BP_STEP2);
    mtk_cam_wr32(hw->infracfg, MTK_CAM_INFRA_BP_CLR, MTK_CAM_INFRA_BP_STEP1);

    /* 4. Ungate CAMSYS_MAIN clocks (LARB13/14, CAM, CAMTG, SENINF, CAMSV1..3, GALS) */
    mtk_cam_wr32(hw->camsys, MTK_CAM_CG_CLR, MTK_CAM_CG_MAIN_ALL);
    hw->camsys_powered = 1U;
    return 0;
}

static inline int mtk_cam_spm_power_off(MtkCamHw *hw) {
    if (!mtk_cam_hw_bus_alive(hw) || !hw->infracfg) return -19;
    hw->camsys_powered = 0U;
    if (hw->camsys) mtk_cam_wr32(hw->camsys, MTK_CAM_CG_SET, MTK_CAM_CG_MAIN_ALL);

    /* Assert infra bus protection in forward order (step1 0x5 -> step2 0xA) */
    mtk_cam_wr32(hw->infracfg, MTK_CAM_INFRA_BP_SET, MTK_CAM_INFRA_BP_STEP1);
    (void)mtk_cam_poll_eq(hw->infracfg, MTK_CAM_INFRA_BP_STA,
                          MTK_CAM_INFRA_BP_STEP1, MTK_CAM_INFRA_BP_STEP1, hw, 500U);
    mtk_cam_wr32(hw->infracfg, MTK_CAM_INFRA_BP_SET, MTK_CAM_INFRA_BP_STEP2);
    (void)mtk_cam_poll_eq(hw->infracfg, MTK_CAM_INFRA_BP_STA,
                          MTK_CAM_INFRA_BP_STEP2, MTK_CAM_INFRA_BP_STEP2, hw, 500U);

    mtk_cam_rmw32(hw->spm, MTK_CAM_SPM_CAM_PWR_CON, MTK_CAM_SPM_SRAM_PDN, MTK_CAM_SPM_SRAM_PDN);
    (void)mtk_cam_poll_eq(hw->spm, MTK_CAM_SPM_CAM_PWR_CON,
                          MTK_CAM_SPM_SRAM_PDN_ACK, MTK_CAM_SPM_SRAM_PDN_ACK, hw, 500U);
    mtk_cam_rmw32(hw->spm, MTK_CAM_SPM_CAM_PWR_CON, MTK_CAM_SPM_PWR_ISO, MTK_CAM_SPM_PWR_ISO);
    mtk_cam_rmw32(hw->spm, MTK_CAM_SPM_CAM_PWR_CON, MTK_CAM_SPM_PWR_CLK_DIS, MTK_CAM_SPM_PWR_CLK_DIS);
    mtk_cam_rmw32(hw->spm, MTK_CAM_SPM_CAM_PWR_CON, MTK_CAM_SPM_PWR_RST_B, 0U);
    mtk_cam_rmw32(hw->spm, MTK_CAM_SPM_CAM_PWR_CON, MTK_CAM_SPM_PWR_ON, 0U);
    mtk_cam_rmw32(hw->spm, MTK_CAM_SPM_CAM_PWR_CON, MTK_CAM_SPM_PWR_ON_2ND, 0U);
    return 0;
}

/* Enable/disable 24 MHz MCLK (parent 1 = univpll_192m_d8) and CMMCLK pinmux for slot */
static inline void mtk_cam_mclk_set(const MtkCamHw *hw, uint32_t slot, bool enable) {
    if (!hw || !hw->topckgen) return;
    if (slot == MTK_CAM_SLOT_REAR) {
        /* CAMTG3 (CLK_CFG_5 [15:8], UPD0 b21) + GPIO128 CMMCLK2 */
        if (enable) {
            mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_5_CLR, (0x7U << 8) | (1U << 15));
            mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_5_SET, (1U << 8)); /* 24 MHz */
            mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_UPD0, (1U << 21));
            mtk_cam_gpio_set_mode(hw, MTK_CAM_GPIO_CAM0_MCLK, 1U);
        } else {
            mtk_cam_gpio_set_mode(hw, MTK_CAM_GPIO_CAM0_MCLK, 0U);
            mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_5_SET, (1U << 15));
            mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_UPD0, (1U << 21));
        }
    } else if (slot == MTK_CAM_SLOT_FRONT) {
        /* CAMTG (CLK_CFG_4 [31:24], UPD0 b19) + GPIO126 CMMCLK0 */
        if (enable) {
            mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_4_CLR, (0x7U << 24) | (1U << 31));
            mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_4_SET, (1U << 24)); /* 24 MHz */
            mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_UPD0, (1U << 19));
            mtk_cam_gpio_set_mode(hw, MTK_CAM_GPIO_CAM1_MCLK, 1U);
        } else {
            mtk_cam_gpio_set_mode(hw, MTK_CAM_GPIO_CAM1_MCLK, 0U);
            mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_4_SET, (1U << 31));
            mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_UPD0, (1U << 19));
        }
    } else if (slot == MTK_CAM_SLOT_AUX) {
        /* CAMTG4 (CLK_CFG_5 [23:16], UPD0 b22) + GPIO129 CMMCLK3 */
        if (enable) {
            mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_5_CLR, (0x7U << 16) | (1U << 23));
            mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_5_SET, (1U << 16));
            mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_UPD0, (1U << 22));
            mtk_cam_gpio_set_mode(hw, MTK_CAM_GPIO_BF20A6_MCLK, 1U);
        } else {
            mtk_cam_gpio_set_mode(hw, MTK_CAM_GPIO_BF20A6_MCLK, 0U);
            mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_5_SET, (1U << 23));
            mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_UPD0, (1U << 22));
        }
    }
}

/* =========================================================================
 * Generalized MT6789 I2C v3 PIO Engine (8-bit & 16-bit register addressing)
 * ========================================================================= */
static inline void mtk_cam_i2c_enable_clocks(const MtkCamHw *hw) {
    if (!hw) return;
    if (hw->topckgen) {
        /* Force CLK_TOP_I2C_SEL = 0 (26 MHz XO) & clear PDN (CLK_CFG_10 [9:8], b15, UPD1 b10). */
        mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_10_CLR, (0x3U << 8) | (1U << 15));
        mtk_cam_wr32(hw->topckgen, MTK_CAM_TOP_CLK_CFG_UPD1, (1U << 10));
    }
    if (hw->infracfg) {
        mtk_cam_wr32(hw->infracfg, MTK_CAM_INFRA_CG0_CLR,
                     MTK_CAM_INFRA_CG0_I2C_PSDO | MTK_CAM_INFRA_CG0_APDMA_PSDO);
        mtk_cam_wr32(hw->infracfg, MTK_CAM_INFRA_CG5_CLR, MTK_CAM_INFRA_CG5_AP_DMA);
    }
    if (hw->imp_iic_c && !hw->i2c5_write_reg8) {
        mtk_cam_wr32(hw->imp_iic_c, MTK_CAM_IIC_CG_CLR, (1U << 1)); /* I2C5 standalone */
    }
    if (hw->imp_iic_en) {
        mtk_cam_wr32(hw->imp_iic_en, MTK_CAM_IIC_CG_CLR, (1U << 0) | (1U << 1) | (1U << 2));
    }
}

static inline void mtk_cam_i2c_reset(const MtkCamHw *hw, volatile uint8_t *i2c,
                                     uint32_t apdma_off) {
    if (!hw || !i2c) return;
    mtk_cam_wr16(i2c, MTK_CAM_I2C_START, 0U);
    const uint16_t st = mtk_cam_rd16(i2c, MTK_CAM_I2C_INTR_STAT);
    mtk_cam_wr16(i2c, MTK_CAM_I2C_INTR_STAT, st);
    if (hw->apdma) {
        mtk_cam_wr32(hw->apdma, apdma_off + MTK_CAM_APDMA_REG_RST, 0x06U);
        mtk_cam_wr16(i2c, MTK_CAM_I2C_SOFT_RESET, 0x21U);
        mtk_cam_delay(hw, 10U);
        mtk_cam_wr32(hw->apdma, apdma_off + MTK_CAM_APDMA_REG_RST, 0U);
        mtk_cam_wr16(i2c, MTK_CAM_I2C_SOFT_RESET, 0U);
    } else {
        mtk_cam_wr16(i2c, MTK_CAM_I2C_SOFT_RESET, 0x01U);
        mtk_cam_delay(hw, 10U);
        mtk_cam_wr16(i2c, MTK_CAM_I2C_SOFT_RESET, 0U);
    }
    mtk_cam_wr16(i2c, MTK_CAM_I2C_IO_CONFIG, 0x0003U);
    mtk_cam_wr16(i2c, MTK_CAM_I2C_CLOCK_DIV, 0x0001U);
    mtk_cam_wr16(i2c, MTK_CAM_I2C_SCL_MIS_COMP, 0U);
    mtk_cam_wr16(i2c, MTK_CAM_I2C_TIMING, 0x0212U);  /* ~400 kHz safe timing */
    mtk_cam_wr16(i2c, MTK_CAM_I2C_LTIMING, 0x0212U);
    mtk_cam_wr16(i2c, MTK_CAM_I2C_EXT_CONF, 0x1800U);
    mtk_cam_wr16(i2c, MTK_CAM_I2C_CONTROL,
                 (uint16_t)(MTK_CAM_I2C_CTRL_ACKERR | MTK_CAM_I2C_CTRL_CLK_EXT));
    mtk_cam_wr16(i2c, MTK_CAM_I2C_DELAY_LEN, 0x0002U);
}

static inline int mtk_cam_i2c_poll(const MtkCamHw *hw, volatile uint8_t *i2c,
                                   uint32_t apdma_off) {
    const uint16_t done_mask = (uint16_t)(MTK_CAM_I2C_INTR_COMP | MTK_CAM_I2C_INTR_ACKERR |
                                          MTK_CAM_I2C_INTR_HS_NACK | MTK_CAM_I2C_INTR_ARB_LOST);
    for (uint32_t i = 0U; i < 250U; ++i) {
        const uint16_t st = mtk_cam_rd16(i2c, MTK_CAM_I2C_INTR_STAT);
        if (st == 0xFFFFU) return -19;
        if ((st & done_mask) != 0U) {
            mtk_cam_wr16(i2c, MTK_CAM_I2C_INTR_MASK, 0U);
            mtk_cam_wr16(i2c, MTK_CAM_I2C_INTR_STAT, st);
            if (st & (MTK_CAM_I2C_INTR_ACKERR | MTK_CAM_I2C_INTR_HS_NACK |
                      MTK_CAM_I2C_INTR_ARB_LOST)) {
                mtk_cam_i2c_reset(hw, i2c, apdma_off);
                return -6; /* -ENXIO (NACK) */
            }
            return 0;
        }
        mtk_cam_delay(hw, 20U);
    }
    mtk_cam_i2c_reset(hw, i2c, apdma_off);
    return -110;
}

static inline int mtk_cam_i2c_write(const MtkCamHw *hw, volatile uint8_t *i2c,
                                    uint32_t apdma_off, uint8_t addr7,
                                    const uint8_t *tx, uint16_t tx_len) {
    if (!hw || !i2c || !tx || tx_len == 0U || tx_len > 8U) return -22;
    mtk_cam_wr16(i2c, MTK_CAM_I2C_CONTROL,
                 (uint16_t)(MTK_CAM_I2C_CTRL_ACKERR | MTK_CAM_I2C_CTRL_CLK_EXT));
    mtk_cam_wr16(i2c, MTK_CAM_I2C_SLAVE_ADDR, (uint16_t)((uint16_t)addr7 << 1));
    mtk_cam_wr16(i2c, MTK_CAM_I2C_INTR_STAT, MTK_CAM_I2C_INTR_ALL);
    mtk_cam_wr16(i2c, MTK_CAM_I2C_FIFO_ADDR_CLR, 0x0001U);
    mtk_cam_wr16(i2c, MTK_CAM_I2C_INTR_MASK, MTK_CAM_I2C_INTR_ALL);
    mtk_cam_wr16(i2c, MTK_CAM_I2C_TRANSFER_LEN, tx_len);
    mtk_cam_wr16(i2c, MTK_CAM_I2C_TRANSAC_LEN, 1U);
    for (uint16_t i = 0U; i < tx_len; ++i) {
        mtk_cam_wr16(i2c, MTK_CAM_I2C_DATA_PORT, tx[i]);
    }
    mtk_cam_wr16(i2c, MTK_CAM_I2C_START, 0x4001U);
    return mtk_cam_i2c_poll(hw, i2c, apdma_off);
}

static inline int mtk_cam_i2c_wrrd(const MtkCamHw *hw, volatile uint8_t *i2c,
                                   uint32_t apdma_off, uint8_t addr7,
                                   const uint8_t *tx, uint16_t tx_len,
                                   uint8_t *rx, uint16_t rx_len) {
    if (!hw || !i2c || !tx || !rx || tx_len == 0U || tx_len > 4U ||
        rx_len == 0U || rx_len > 4U) {
        return -22;
    }
    mtk_cam_wr16(i2c, MTK_CAM_I2C_CONTROL,
                 (uint16_t)(MTK_CAM_I2C_CTRL_ACKERR | MTK_CAM_I2C_CTRL_CLK_EXT |
                            MTK_CAM_I2C_CTRL_DIR_CHG | MTK_CAM_I2C_CTRL_RS));
    mtk_cam_wr16(i2c, MTK_CAM_I2C_SLAVE_ADDR, (uint16_t)((uint16_t)addr7 << 1));
    mtk_cam_wr16(i2c, MTK_CAM_I2C_INTR_STAT, MTK_CAM_I2C_INTR_ALL);
    mtk_cam_wr16(i2c, MTK_CAM_I2C_FIFO_ADDR_CLR, 0x0001U);
    mtk_cam_wr16(i2c, MTK_CAM_I2C_INTR_MASK, MTK_CAM_I2C_INTR_ALL);
    mtk_cam_wr16(i2c, MTK_CAM_I2C_TRANSFER_LEN, tx_len);
    mtk_cam_wr16(i2c, MTK_CAM_I2C_TRANSFER_LEN_AUX, rx_len);
    mtk_cam_wr16(i2c, MTK_CAM_I2C_TRANSAC_LEN, 2U);
    for (uint16_t i = 0U; i < tx_len; ++i) {
        mtk_cam_wr16(i2c, MTK_CAM_I2C_DATA_PORT, tx[i]);
    }
    mtk_cam_wr16(i2c, MTK_CAM_I2C_START, 0x4001U);
    const int rc = mtk_cam_i2c_poll(hw, i2c, apdma_off);
    if (rc != 0) return rc;
    for (uint16_t i = 0U; i < rx_len; ++i) {
        rx[i] = (uint8_t)(mtk_cam_rd16(i2c, MTK_CAM_I2C_DATA_PORT) & 0xFFU);
    }
    return 0;
}

/* =========================================================================
 * ET5907 Camera PMIC (I2C5 @ 0x35) & Per-Slot Power Sequencing
 * ========================================================================= */
static inline uint8_t mtk_et5907_mv_to_code(uint8_t ldo_idx, uint32_t mv) {
    /* LDO1..2: 600 mV + code * 6 mV; LDO3..7: 1200 mV + code * 10 mV */
    if (ldo_idx <= 2U) {
        if (mv <= 600U) return 0U;
        const uint32_t c = (mv - 600U) / 6U;
        return (uint8_t)((c > 200U) ? 200U : c);
    }
    if (mv <= 1200U) return 0U;
    const uint32_t c = (mv - 1200U) / 10U;
    return (uint8_t)((c > 255U) ? 255U : c);
}

static inline int mtk_et5907_write_reg8(const MtkCamHw *hw, uint8_t reg, uint8_t val) {
    if (!hw) return -22;
    if (hw->i2c5_write_reg8) {
        return hw->i2c5_write_reg8(MTK_ET5907_I2C_ADDR, reg, val);
    }
    if (!hw->i2c_pmic) return -22;
    const uint8_t tx[2] = { reg, val };
    return mtk_cam_i2c_write(hw, hw->i2c_pmic, MTK_CAM_APDMA_I2C5_OFF,
                             MTK_ET5907_I2C_ADDR, tx, 2U);
}

static inline int mtk_et5907_set_ldo(MtkCamHw *hw, uint8_t ldo_idx, uint32_t mv, bool enable) {
    if (!hw || (!hw->i2c5_write_reg8 && !hw->i2c_pmic) || ldo_idx < 1U || ldo_idx > 7U) return -22;
    const uint8_t reg = (uint8_t)(MTK_ET5907_REG_LDO1_VOUT + (ldo_idx - 1U));
    if (enable) {
        const int rc = mtk_et5907_write_reg8(hw, reg, mtk_et5907_mv_to_code(ldo_idx, mv));
        if (rc != 0) return rc;
        hw->et5907_en_mask |= (uint8_t)(1U << (ldo_idx - 1U));
    } else {
        hw->et5907_en_mask &= (uint8_t)(~(1U << (ldo_idx - 1U)));
    }
    return mtk_et5907_write_reg8(hw, MTK_ET5907_REG_LDO_EN, hw->et5907_en_mask);
}

static inline int mtk_et5907_power_down(MtkCamHw *hw) {
    if (!hw || (!hw->i2c5_write_reg8 && !hw->i2c_pmic)) return -22;
    hw->et5907_en_mask = 0U;
    const int rc = mtk_et5907_write_reg8(hw, MTK_ET5907_REG_LDO_EN, 0x00U);
    mtk_cam_gpio_set_output(hw, MTK_CAM_GPIO_ET5907_RST, false);
    return rc;
}

static inline int mtk_cam_power_slot(MtkCamHw *hw, uint32_t slot, bool on) {
    if (!hw || slot >= MTK_CAM_SLOT_MAX) return -22;
    if (on) {
        mtk_cam_gpio_set_output(hw, MTK_CAM_GPIO_ET5907_RST, true);
        mtk_cam_delay(hw, 1000U);
        if (slot == MTK_CAM_SLOT_REAR) {
            mtk_cam_gpio_set_output(hw, MTK_CAM_GPIO_CAM0_RST, false);
            mtk_cam_gpio_set_output(hw, MTK_CAM_GPIO_CAM0_PDN, false);
            (void)mtk_et5907_set_ldo(hw, 3U, 1800U, true); /* VCAMIO */
            (void)mtk_et5907_set_ldo(hw, 6U, 2800U, true); /* VCAMA */
            (void)mtk_et5907_set_ldo(hw, 1U, 1200U, true); /* VCAMD */
            (void)mtk_et5907_set_ldo(hw, 5U, 2800U, true); /* AF VCM (GT9772) */
            mtk_cam_delay(hw, 2000U);
            mtk_cam_mclk_set(hw, slot, true);
            mtk_cam_delay(hw, 1000U);
            mtk_cam_gpio_set_output(hw, MTK_CAM_GPIO_CAM0_PDN, true);
            mtk_cam_gpio_set_output(hw, MTK_CAM_GPIO_CAM0_RST, true);
            mtk_cam_delay(hw, 5000U);
        } else if (slot == MTK_CAM_SLOT_FRONT) {
            mtk_cam_gpio_set_output(hw, MTK_CAM_GPIO_CAM1_RST, false);
            (void)mtk_et5907_set_ldo(hw, 3U, 1800U, true); /* VCAMIO */
            (void)mtk_et5907_set_ldo(hw, 7U, 2800U, true); /* VCAMA */
            (void)mtk_et5907_set_ldo(hw, 2U, 1200U, true); /* VCAMD */
            mtk_cam_delay(hw, 2000U);
            mtk_cam_mclk_set(hw, slot, true);
            mtk_cam_delay(hw, 1000U);
            mtk_cam_gpio_set_output(hw, MTK_CAM_GPIO_CAM1_RST, true);
            mtk_cam_delay(hw, 5000U);
        } else {
            mtk_cam_gpio_set_output(hw, MTK_CAM_GPIO_BF20A6_PDN, true);
            (void)mtk_et5907_set_ldo(hw, 3U, 1800U, true);
            (void)mtk_et5907_set_ldo(hw, 7U, 2800U, true);
            mtk_cam_mclk_set(hw, slot, true);
            mtk_cam_delay(hw, 2000U);
            mtk_cam_gpio_set_output(hw, MTK_CAM_GPIO_BF20A6_PDN, false);
            mtk_cam_delay(hw, 3000U);
        }
        return 0;
    }

    /* Power-off sequence (reverse order) */
    mtk_cam_mclk_set(hw, slot, false);
    if (slot == MTK_CAM_SLOT_REAR) {
        mtk_cam_gpio_set_output(hw, MTK_CAM_GPIO_CAM0_RST, false);
        mtk_cam_gpio_set_output(hw, MTK_CAM_GPIO_CAM0_PDN, false);
        (void)mtk_et5907_set_ldo(hw, 5U, 0U, false);
        (void)mtk_et5907_set_ldo(hw, 1U, 0U, false);
        (void)mtk_et5907_set_ldo(hw, 6U, 0U, false);
    } else if (slot == MTK_CAM_SLOT_FRONT) {
        mtk_cam_gpio_set_output(hw, MTK_CAM_GPIO_CAM1_RST, false);
        (void)mtk_et5907_set_ldo(hw, 2U, 0U, false);
        (void)mtk_et5907_set_ldo(hw, 7U, 0U, false);
    } else {
        mtk_cam_gpio_set_output(hw, MTK_CAM_GPIO_BF20A6_PDN, true);
        (void)mtk_et5907_set_ldo(hw, 7U, 0U, false);
    }
    return 0;
}

/* =========================================================================
 * CPDAY11 Camera Sensor I2C Chip-ID Probe & Stream On/Off
 * ========================================================================= */
static inline int mtk_cam_probe_slot(MtkCamHw *hw, uint32_t slot) {
    if (!hw || slot >= MTK_CAM_SLOT_MAX) return -22;
    MtkCamSensorInfo *s = &hw->sensors[slot];
    memset(s, 0, sizeof(*s));

    if (slot == MTK_CAM_SLOT_REAR && hw->i2c_rear) {
        /* 1. SK Hynix HI-1337: 16-bit reg 0x0F16 -> 0x1337 */
        static const uint8_t kHiAddrs[3] = { 0x20U, 0x21U, 0x22U };
        const uint8_t reg_hi[2] = { 0x0FU, 0x16U };
        for (unsigned i = 0U; i < 3U; ++i) {
            uint8_t rx[2] = { 0 };
            if (mtk_cam_i2c_wrrd(hw, hw->i2c_rear, MTK_CAM_APDMA_I2C8_OFF,
                                 kHiAddrs[i], reg_hi, 2U, rx, 2U) == 0) {
                const uint16_t id = (uint16_t)(((uint16_t)rx[0] << 8) | rx[1]);
                if (id == 0x1337U) {
                    s->model = MTK_CAM_SENSOR_HI1337;
                    s->chip_id = id;
                    s->i2c_addr = kHiAddrs[i];
                    s->csi_lanes = 4U;
                    s->csi_dt = MTK_CSI2_DT_RAW10;
                    s->max_width = 4208U; s->max_height = 3120U;
                    s->cur_width = 2104U; s->cur_height = 1560U;
                    return 0;
                }
            }
        }
        /* 2. SmartSens SC5000CS (CPDAY11 primary rear @0x10, 4-lane -> seninf_in0): 0x3107 */
        static const uint8_t kScAddrs[2] = { 0x10U, 0x36U };
        const uint8_t reg_sc[2] = { 0x31U, 0x07U };
        for (unsigned i = 0U; i < 2U; ++i) {
            uint8_t rx[2] = { 0 };
            if (mtk_cam_i2c_wrrd(hw, hw->i2c_rear, MTK_CAM_APDMA_I2C8_OFF,
                                 kScAddrs[i], reg_sc, 2U, rx, 2U) == 0) {
                const uint16_t id = (uint16_t)(((uint16_t)rx[0] << 8) | rx[1]);
                if (id == 0xEE2CU || id == 0x5000U) {
                    s->model = MTK_CAM_SENSOR_SC5000CS;
                    s->chip_id = id;
                    s->i2c_addr = kScAddrs[i];
                    s->csi_lanes = 4U;
                    s->csi_dt = MTK_CSI2_DT_RAW10;
                    s->max_width = 2592U; s->max_height = 1944U;
                    s->cur_width = 1296U; s->cur_height = 972U;
                    return 0;
                }
            }
        }
        return -19;
    }

    if (slot == MTK_CAM_SLOT_FRONT && hw->i2c_front) {
        /* 1. OmniVision OV8856: 16-bit reg 0x300A..0x300C -> 0x00, 0x88, 0x5A */
        static const uint8_t kOvAddrs[3] = { 0x36U, 0x10U, 0x21U };
        const uint8_t reg_ov[2] = { 0x30U, 0x0AU };
        for (unsigned i = 0U; i < 3U; ++i) {
            uint8_t rx[3] = { 0 };
            if (mtk_cam_i2c_wrrd(hw, hw->i2c_front, MTK_CAM_APDMA_I2C4_OFF,
                                 kOvAddrs[i], reg_ov, 2U, rx, 3U) == 0) {
                const uint16_t id = (uint16_t)(((uint16_t)rx[1] << 8) | rx[2]);
                if (id == 0x885AU) {
                    s->model = MTK_CAM_SENSOR_OV8856;
                    s->chip_id = id;
                    s->i2c_addr = kOvAddrs[i];
                    s->csi_lanes = 2U; /* CPDAY11 PCB: 2 data lanes -> seninf_in2 */
                    s->csi_dt = MTK_CSI2_DT_RAW10;
                    s->max_width = 3264U; s->max_height = 2448U;
                    s->cur_width = 1632U; s->cur_height = 1224U;
                    return 0;
                }
            }
        }
        /* 2. Samsung S5K5E2YA: 16-bit reg 0x0000 -> 0x5E20 */
        static const uint8_t kSkAddrs[2] = { 0x10U, 0x2DU };
        const uint8_t reg_sk[2] = { 0x00U, 0x00U };
        for (unsigned i = 0U; i < 2U; ++i) {
            uint8_t rx[2] = { 0 };
            if (mtk_cam_i2c_wrrd(hw, hw->i2c_front, MTK_CAM_APDMA_I2C4_OFF,
                                 kSkAddrs[i], reg_sk, 2U, rx, 2U) == 0) {
                const uint16_t id = (uint16_t)(((uint16_t)rx[0] << 8) | rx[1]);
                if (id == 0x5E20U) {
                    s->model = MTK_CAM_SENSOR_S5K5E2YA;
                    s->chip_id = id;
                    s->i2c_addr = kSkAddrs[i];
                    s->csi_lanes = 2U;
                    s->csi_dt = MTK_CSI2_DT_RAW10;
                    s->max_width = 2560U; s->max_height = 1920U;
                    s->cur_width = 1280U; s->cur_height = 960U;
                    return 0;
                }
            }
        }
        return -19;
    }

    if (slot == MTK_CAM_SLOT_AUX && hw->i2c_aux) {
        /* BYD BF20A6 YUV: 8-bit reg 0xFC/0xFD -> 0x20A6 @ 0x6E */
        const uint8_t reg_bf = 0xFCU;
        uint8_t rx[2] = { 0 };
        if (mtk_cam_i2c_wrrd(hw, hw->i2c_aux, MTK_CAM_APDMA_I2C2_OFF,
                             0x6EU, &reg_bf, 1U, rx, 2U) == 0) {
            const uint16_t id = (uint16_t)(((uint16_t)rx[0] << 8) | rx[1]);
            if (id == 0x20A6U) {
                s->model = MTK_CAM_SENSOR_BF20A6;
                s->chip_id = id;
                s->i2c_addr = 0x6EU;
                s->csi_lanes = 1U;
                s->csi_dt = MTK_CSI2_DT_YUV422_8;
                s->max_width = 640U; s->max_height = 480U;
                s->cur_width = 640U; s->cur_height = 480U;
                return 0;
            }
        }
        return -19;
    }
    return -22;
}

static inline int mtk_cam_sensor_set_stream(MtkCamHw *hw, uint32_t slot,
                                            bool on, bool test_pattern) {
    if (!hw || slot >= MTK_CAM_SLOT_MAX) return -22;
    MtkCamSensorInfo *s = &hw->sensors[slot];
    if (s->model == MTK_CAM_SENSOR_NONE) return -19;

    if (s->model == MTK_CAM_SENSOR_HI1337 && hw->i2c_rear) {
        const uint8_t tx[4] = { 0x0AU, 0x00U, (uint8_t)(on ? 0x01U : 0x00U), 0x00U };
        const int rc = mtk_cam_i2c_write(hw, hw->i2c_rear, MTK_CAM_APDMA_I2C8_OFF,
                                         s->i2c_addr, tx, 4U);
        if (rc == 0) s->streaming = on ? 1U : 0U;
        return rc;
    }
    if (s->model == MTK_CAM_SENSOR_SC5000CS && hw->i2c_rear) {
        const uint8_t tx[3] = { 0x01U, 0x00U, (uint8_t)(on ? 0x01U : 0x00U) };
        const int rc = mtk_cam_i2c_write(hw, hw->i2c_rear, MTK_CAM_APDMA_I2C8_OFF,
                                         s->i2c_addr, tx, 3U);
        if (rc == 0) s->streaming = on ? 1U : 0U;
        return rc;
    }
    if (s->model == MTK_CAM_SENSOR_OV8856 && hw->i2c_front) {
        if (on && test_pattern) {
            const uint8_t tp[3] = { 0x5EU, 0x00U, 0x80U }; /* Color bar test pattern */
            (void)mtk_cam_i2c_write(hw, hw->i2c_front, MTK_CAM_APDMA_I2C4_OFF,
                                    s->i2c_addr, tp, 3U);
        }
        const uint8_t tx[3] = { 0x01U, 0x00U, (uint8_t)(on ? 0x01U : 0x00U) };
        const int rc = mtk_cam_i2c_write(hw, hw->i2c_front, MTK_CAM_APDMA_I2C4_OFF,
                                         s->i2c_addr, tx, 3U);
        if (rc == 0) s->streaming = on ? 1U : 0U;
        return rc;
    }
    if (s->model == MTK_CAM_SENSOR_S5K5E2YA && hw->i2c_front) {
        const uint8_t tx[3] = { 0x01U, 0x00U, (uint8_t)(on ? 0x01U : 0x00U) };
        const int rc = mtk_cam_i2c_write(hw, hw->i2c_front, MTK_CAM_APDMA_I2C4_OFF,
                                         s->i2c_addr, tx, 3U);
        if (rc == 0) s->streaming = on ? 1U : 0U;
        return rc;
    }
    if (s->model == MTK_CAM_SENSOR_BF20A6 && hw->i2c_aux) {
        const uint8_t tx[2] = { 0xF3U, (uint8_t)(on ? 0x00U : 0x01U) };
        const int rc = mtk_cam_i2c_write(hw, hw->i2c_aux, MTK_CAM_APDMA_I2C2_OFF,
                                         s->i2c_addr, tx, 2U);
        if (rc == 0) s->streaming = on ? 1U : 0U;
        return rc;
    }
    return -19;
}

/* GT9772 VCM AF lens actuator on I2C8 @ 0x0C (powered by ET5907 LDO5 2.8V) */
#define MTK_GT9772_I2C_ADDR             0x0CU

static inline int mtk_cam_gt9772_set_pos(MtkCamHw *hw, uint16_t pos10) {
    if (!hw || !hw->i2c_rear || pos10 > 1023U) return -22;
    const uint8_t tx[3] = {
        0x03U, /* DAC_MSB register */
        (uint8_t)((pos10 >> 8) & 0x03U),
        (uint8_t)(pos10 & 0xFFU),
    };
    return mtk_cam_i2c_write(hw, hw->i2c_rear, MTK_CAM_APDMA_I2C8_OFF,
                             MTK_GT9772_I2C_ADDR, tx, 3U);
}

/* =========================================================================
 * SENINF MIPI CSI-2 D-PHY Setup & CAMSV 4-Buffer DMA Capture Ring
 * ========================================================================= */
static inline int mtk_cam_seninf_configure(MtkCamHw *hw, uint8_t lanes, uint8_t csi_dt,
                                           uint32_t mux_src) {
    if (!hw || !hw->seninf || lanes == 0U || lanes > 4U) return -22;
    const uint32_t lane_mask = ((1U << lanes) - 1U) | (1U << 4); /* Data lanes + CLK lane */
    mtk_cam_wr32(hw->seninf, MTK_SENINF_TOP_CTRL, 0x00010001U);
    mtk_cam_wr32(hw->seninf, MTK_SENINF_TOP_MUX_CTRL_0, mux_src & 0x0FU);
    mtk_cam_wr32(hw->seninf, MTK_SENINF_CTRL, 0x00000001U);
    mtk_cam_wr32(hw->seninf, MTK_SENINF_CSI2_CTL,
                 lane_mask | (1U << 16) | (((uint32_t)csi_dt & 0x3FU) << 24));
    mtk_cam_wr32(hw->seninf, MTK_SENINF_CSI2_LNRD_TIMING, 0x00000008U);
    mtk_cam_wr32(hw->seninf, MTK_SENINF_MUX_CTRL, 0x00000001U);
    mtk_cam_wr32(hw->seninf, MTK_SENINF_CSI2_INT_EN, 0x00000000U);
    return 0;
}

static inline int mtk_cam_camsv_ring_init(MtkCamHw *hw, uint32_t width, uint32_t height,
                                          uint8_t csi_dt, const uint64_t phys[MTK_CAM_RING_BUFS]) {
    if (!hw || !hw->camsv || !phys || width == 0U || height == 0U ||
        width > 4208U || height > 3120U) {
        return -22;
    }
    /* Bytes per line: RAW10 packed (width * 10 / 8) or YUV422 (width * 2), 16B aligned */
    const uint32_t raw_bpl = (csi_dt == MTK_CSI2_DT_YUV422_8)
                                 ? (width * 2U)
                                 : ((width * 10U + 7U) / 8U);
    const uint32_t stride = (raw_bpl + 15U) & ~15U;
    memset(&hw->ring, 0, sizeof(hw->ring));
    for (uint32_t i = 0U; i < MTK_CAM_RING_BUFS; ++i) {
        if (phys[i] == 0ULL) return -22;
        hw->ring.buf_phys[i] = phys[i];
    }
    hw->ring.width = width;
    hw->ring.height = height;
    hw->ring.stride = stride;
    hw->ring.frame_bytes = stride * height;

    /* Reset CAMSV and program IMGO geometry + initial buffer 0 */
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_SW_CTL, MTK_CAMSV_SW_CTL_RST);
    mtk_cam_delay(hw, 10U);
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_SW_CTL, 0U);

    mtk_cam_wr32(hw->camsv, MTK_CAMSV_FMT_SEL,
                 (csi_dt == MTK_CSI2_DT_YUV422_8) ? 0x00000003U : 0x00000001U);
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_TG_SEN_GRAB_PXL, (width << 16));
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_TG_SEN_GRAB_LIN, (height << 16));
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_IMGO_BASE_ADDR, (uint32_t)(phys[0] & 0xFFFFFFFFULL));
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_IMGO_FH_BASE_MSB, (uint32_t)((phys[0] >> 32) & 0xFULL));
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_IMGO_OFST_ADDR, 0U);
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_IMGO_XSIZE, stride - 1U);
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_IMGO_YSIZE, height - 1U);
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_IMGO_STRIDE, stride);
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_INT_STATUS, 0xFFFFFFFFU);
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_INT_EN, MTK_CAMSV_INT_PASS1_DON);
    return 0;
}

static inline void mtk_cam_camsv_start(MtkCamHw *hw) {
    if (!hw || !hw->camsv) return;
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_MODULE_EN, MTK_CAMSV_MOD_TG_EN | MTK_CAMSV_MOD_IMGO_EN);
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_TG_SEN_MODE, 0x00000001U);
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_TG_VF_CON, 0x00000001U);
    hw->ring.active = 1U;
}

static inline void mtk_cam_camsv_stop(MtkCamHw *hw) {
    if (!hw || !hw->camsv) return;
    hw->ring.active = 0U;
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_TG_VF_CON, 0U);
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_MODULE_EN, 0U);
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_INT_EN, 0U);
}

/* Poll CAMSV PASS1_DON, W1C status, rotate next DMA buffer, return 1 if frame completed */
static inline int mtk_cam_camsv_poll_frame(MtkCamHw *hw, uint32_t *out_buf_idx) {
    if (!hw || !hw->camsv || !hw->ring.active) return 0;
    const uint32_t sta = mtk_cam_rd32(hw->camsv, MTK_CAMSV_INT_STATUS);
    if (sta == 0xFFFFFFFFU || !(sta & MTK_CAMSV_INT_PASS1_DON)) return 0;

    mtk_cam_wr32(hw->camsv, MTK_CAMSV_INT_STATUS, sta);
    const uint32_t done_idx = hw->ring.write_idx;
    const uint32_t next_idx = (done_idx + 1U) % MTK_CAM_RING_BUFS;
    hw->ring.write_idx = next_idx;
    hw->ring.completed_frames++;
    if (out_buf_idx) *out_buf_idx = done_idx;

    const uint64_t next_pa = hw->ring.buf_phys[next_idx];
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_IMGO_BASE_ADDR, (uint32_t)(next_pa & 0xFFFFFFFFULL));
    mtk_cam_wr32(hw->camsv, MTK_CAMSV_IMGO_FH_BASE_MSB, (uint32_t)((next_pa >> 32) & 0xFULL));
    return 1;
}

#ifdef __cplusplus
}
#endif

#endif /* MTK_CAM_HW_H */
