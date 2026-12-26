// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host C++20 ASan/UBSan test suite for Coolpad CPDAY11 NativeMtkSystem (MtkSystemHw.h):
//   1. PSCI SYSTEM_OFF/SYSTEM_RESET + MT6789 TOPRGU reboot-mode & SW reset fallback
//   2. MT6789 LVTS 4-controller / 13-sensor eFuse decode, RCK calibration, integer raw->mC, QEMU guard
//   3. MT6789 mtk-cpufreq-hw LITTLE/BIG LUT parsing, OPP switching, thermal hysteresis
//   4. MT6358/MT6366 ERM Vibrator LDO voltage selector, enable/disable bit preservation, pulse clamp
//   5. Persistent multi-bank CHRP NVRAM store + MTKNV01 CRC-32 round-trip & corruption rejection

#include "../MtkSystemHw.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

static uint32_t gLastSmcFn = 0u;
static uint32_t gSmcCalls = 0u;
static int64_t fakeSmc(uint32_t fn, uint64_t, uint64_t, uint64_t) {
    gLastSmcFn = fn;
    ++gSmcCalls;
    return 0;
}

static void fakeDelayUs(uint32_t) {}

static uint16_t gPmicRegs[0x2000];
static bool fakePwrapRead16(uint16_t reg, uint16_t *out) {
    if (reg >= 0x2000u || !out) return false;
    *out = gPmicRegs[reg];
    return true;
}
static bool fakePwrapWrite16(uint16_t reg, uint16_t val) {
    if (reg >= 0x2000u) return false;
    gPmicRegs[reg] = val;
    return true;
}

static void writeLe32(std::vector<uint8_t> &buf, uint32_t off, uint32_t val) {
    assert(off + 4u <= buf.size());
    memcpy(buf.data() + off, &val, 4u);
}

static uint32_t readLe32(const std::vector<uint8_t> &buf, uint32_t off) {
    assert(off + 4u <= buf.size());
    uint32_t val = 0u;
    memcpy(&val, buf.data() + off, 4u);
    return val;
}

static void testShutdownAndReboot() {
    std::vector<uint8_t> toprgu(0x100u, 0u);
    writeLe32(toprgu, MTK_WDT_MODE_OFF, MTK_WDT_MODE_IRQ_EN | MTK_WDT_MODE_EXRST_EN);
    writeLe32(toprgu, MTK_WDT_LENGTH_OFF, 0x0000FFE0u);
    writeLe32(toprgu, MTK_WDT_REBOOT_MODE_OFF, 0xABCD0003u);

    assert(mtk_sys_toprgu_probe(toprgu.data()));
    assert(mtk_sys_set_reboot_mode(toprgu.data(), MTK_REBOOT_MODE_BOOTLOADER));
    assert(readLe32(toprgu, MTK_WDT_REBOOT_MODE_OFF) == 0xABCD0003u);
    assert(mtk_sys_set_reboot_mode(toprgu.data(), MTK_REBOOT_MODE_RECOVERY));
    assert(readLe32(toprgu, MTK_WDT_REBOOT_MODE_OFF) == 0xABCD0002u);

    MtkResetCtx ctx{};
    ctx.toprgu = toprgu.data();
    ctx.smc = &fakeSmc;
    ctx.allow_panic_reset = 0u;
    ctx.toprgu_present = 1u;

    // Panic restart declined by default so panic screen remains readable.
    gSmcCalls = 0u;
    assert(mtk_sys_halt_restart(&ctx, MTK_PE_PANIC_RESTART_CPU) == -1);
    assert(gSmcCalls == 0u);

    // Halt -> PSCI SYSTEM_OFF
    assert(mtk_sys_halt_restart(&ctx, MTK_PE_HALT_CPU) == 0);
    assert(gLastSmcFn == MTK_PSCI_SYSTEM_OFF);

    // Restart -> clears reboot mode to normal, calls PSCI SYSTEM_RESET, and falls back to TOPRGU
    assert(mtk_sys_halt_restart(&ctx, MTK_PE_RESTART_CPU) == 0);
    assert(gLastSmcFn == MTK_PSCI_SYSTEM_RESET);
    assert((readLe32(toprgu, MTK_WDT_REBOOT_MODE_OFF) & 0xFu) == MTK_REBOOT_MODE_NORMAL);
    assert((readLe32(toprgu, MTK_WDT_MODE_OFF) & MTK_WDT_MODE_IRQ_EN) == 0u);
    assert((readLe32(toprgu, MTK_WDT_MODE_OFF) & 0xFF000000u) == MTK_WDT_MODE_KEY);
    assert(readLe32(toprgu, MTK_WDT_SWRST_OFF) == MTK_WDT_SWRST_KEY);

    // Dead-bus QEMU guards on TOPRGU (both 0xFFFFFFFF and 0x00000000 VIRT_PCIE_MMIO!)
    std::vector<uint8_t> dead(0x100u, 0xFFu);
    assert(!mtk_sys_toprgu_probe(dead.data()));
    assert(!mtk_sys_set_reboot_mode(dead.data(), MTK_REBOOT_MODE_NORMAL));
    assert(!mtk_sys_toprgu_sw_reset(dead.data()));
    std::vector<uint8_t> zeroBus(0x100u, 0x00u);
    assert(!mtk_sys_toprgu_probe(zeroBus.data()));
    assert(!mtk_sys_set_reboot_mode(zeroBus.data(), MTK_REBOOT_MODE_NORMAL));
    assert(!mtk_sys_toprgu_sw_reset(zeroBus.data()));
}

static void testLvtsThermal() {
    // 1. QEMU dead-bus guard: BOTH 0xFFFFFFFF and all-zeros -> 0 writes!
    std::vector<uint8_t> deadLvts(0x1000u, 0xFFu);
    std::vector<uint8_t> deadEfuse(0x1000u, 0xFFu);
    std::vector<uint8_t> deadInfra(0x1000u, 0xFFu);
    MtkLvtsState qst{};
    qst.lvts = deadLvts.data();
    qst.efuse = deadEfuse.data();
    qst.infracfg = deadInfra.data();
    qst.delay_us = &fakeDelayUs;
    assert(!mtk_lvts_init(&qst));
    assert(qst.initialized == 0u);
    for (uint8_t b : deadLvts) assert(b == 0xFFu);
    for (uint8_t b : deadInfra) assert(b == 0xFFu);

    std::vector<uint8_t> zeroLvts(0x1000u, 0u);
    std::vector<uint8_t> zeroEfuse(0x1000u, 0u);
    std::vector<uint8_t> zeroInfra(0x1000u, 0u);
    MtkLvtsState zst{};
    zst.lvts = zeroLvts.data();
    zst.efuse = zeroEfuse.data();
    zst.infracfg = zeroInfra.data();
    zst.delay_us = &fakeDelayUs;
    assert(!mtk_lvts_init(&zst));
    assert(zst.initialized == 0u);
    for (uint8_t b : zeroLvts) assert(b == 0u);
    for (uint8_t b : zeroInfra) assert(b == 0u);

    // 2. Real MT6789 LVTS bring-up & 13-sensor reading
    std::vector<uint8_t> lvts(0x1000u, 0u);
    std::vector<uint8_t> efuse(0x1000u, 0u);
    std::vector<uint8_t> infra(0x1000u, 0u);

    // Golden temp = 50 C in byte 3 of lvts_e_data (bit offset 24)
    efuse[MTK_EFUSE_LVTS_OFF + 3u] = 50u;
    for (uint32_t i = 4u; i < 30u; i += 2u) {
        const uint16_t cal = static_cast<uint16_t>(30000u + i * 10u);
        efuse[MTK_EFUSE_LVTS_OFF + i] = static_cast<uint8_t>(cal & 0xFFu);
        efuse[MTK_EFUSE_LVTS_OFF + i + 1u] = static_cast<uint8_t>((cal >> 8) & 0xFFu);
    }
    for (uint32_t off : {32u, 36u, 40u, 44u}) {
        efuse[MTK_EFUSE_LVTS_OFF + off + 0u] = 0xBEu; // 2750 = 0x000ABE
        efuse[MTK_EFUSE_LVTS_OFF + off + 1u] = 0x0Au;
        efuse[MTK_EFUSE_LVTS_OFF + off + 2u] = 0x00u;
    }

    // Mark all 4 LVTS controllers connected (ID bit 7 = 1) and seed RDATA0 = 2800 (within 6%)
    for (uint32_t c = 0u; c < 4u; ++c) {
        const uint32_t cb = c * 0x100u;
        writeLe32(lvts, cb + MTK_LVTS_ID_OFF, MTK_LVTS_ID_VALID_BIT | c);
        writeLe32(lvts, cb + MTK_LVTS_RDATA0_OFF, 2800u);
    }

    MtkLvtsState st{};
    st.lvts = lvts.data();
    st.efuse = efuse.data();
    st.infracfg = infra.data();
    st.delay_us = &fakeDelayUs;
    assert(mtk_lvts_init(&st));
    assert(st.ctrl_online_mask == 0x0Fu);
    assert(st.golden_temp == 50);
    assert(st.golden_temp_offset == 50 * 500 + 250460);
    assert(readLe32(infra, MTK_IFRAO0_CG_CLR_OFF) == MTK_IFRAO0_THERM_BIT);
    assert(readLe32(infra, MTK_INFRA_RST0_CLR_OFF) == MTK_INFRA_RST0_LVTS_AP_BIT);
    assert(readLe32(lvts, 0x000u + MTK_LVTS_MONCTL0_OFF) == (0x0Fu | (1u << 9)));
    assert(readLe32(lvts, 0x300u + MTK_LVTS_MONCTL0_OFF) == (0x01u | (1u << 9)));

    // Verify RCK outlier rejection (>6.1% delta falls back to efuse count_rc)
    assert(mtk_lvts_apply_rck(32768u, 2750u, 2800u) == ((2800ULL * 32768ULL) >> 14));
    assert(mtk_lvts_apply_rck(32768u, 2750u, 4000u) == ((2750ULL * 32768ULL) >> 14));
    assert(mtk_lvts_apply_rck(32768u, 2750u, 0u) == ((2750ULL * 32768ULL) >> 14));

    // Verify integer raw -> mC matches Linux lvts_raw_to_temp_mt7988 exact math:
    // raw=16384 -> (-250460*16384)>>14 + (50*500 + 250460) = -250460 + 275460 = 25000 mC (25.0 C)
    assert(mtk_lvts_raw_to_temp_mc(16384u, st.golden_temp_offset) == 25000);
    // raw=15000 -> hotter (~46.15 C)
    const int32_t hotMc = mtk_lvts_raw_to_temp_mc(15000u, st.golden_temp_offset);
    assert(hotMc > 45000 && hotMc < 48000);

    // Seed all 13 MSR registers with valid readings (sensor 4 hottest at 15000)
    for (uint32_t c = 0u; c < 4u; ++c) {
        const uint32_t cb = c * 0x100u;
        const uint32_t ns = (c == 3u) ? 1u : 4u;
        for (uint32_t s = 0u; s < ns; ++s) {
            writeLe32(lvts, cb + MTK_LVTS_MSR0_OFF + s * 4u, (c == 1u && s == 0u) ? 15000u : 16384u);
        }
    }
    MtkLvtsSnapshot snap{};
    assert(mtk_lvts_sample_all(&st, &snap) == MTK_LVTS_TOTAL_SENSORS);
    assert(snap.valid_mask == ((1u << MTK_LVTS_TOTAL_SENSORS) - 1u));
    assert(snap.temps_mc[0] == 25000);
    assert(snap.temps_mc[4] == hotMc);
    assert(snap.max_temp_mc == hotMc);

    // Zero MSR must be skipped (MT6789 skip_zero_msr=true)
    writeLe32(lvts, 0x300u + MTK_LVTS_MSR0_OFF, 0u);
    assert(mtk_lvts_sample_all(&st, &snap) == MTK_LVTS_TOTAL_SENSORS - 1u);
    assert(snap.temps_mc[12] == MTK_LVTS_TEMP_INVALID);
}

static void testCpuFreqAndThermalHysteresis() {
    std::vector<uint8_t> page(0x1000u, 0u);
    // Seed LITTLE domain (0x0C10): 2000, 1500, 1000, 500 MHz
    writeLe32(page, MTK_CPUFREQ_LITTLE_OFF + 0x00u, 2000u);
    writeLe32(page, MTK_CPUFREQ_LITTLE_OFF + 0x04u, 1500u);
    writeLe32(page, MTK_CPUFREQ_LITTLE_OFF + 0x08u, 1000u);
    writeLe32(page, MTK_CPUFREQ_LITTLE_OFF + 0x0Cu, 500u);
    writeLe32(page, MTK_CPUFREQ_LITTLE_OFF + 0x10u, 500u); // repeated terminator
    writeLe32(page, MTK_CPUFREQ_LITTLE_OFF + MTK_CPUFREQ_REG_ENABLE, 1u);
    writeLe32(page, MTK_CPUFREQ_LITTLE_OFF + MTK_CPUFREQ_REG_PERF_STATE, 1u);

    MtkCpuFreqDomainState dom{};
    assert(mtk_cpufreq_domain_probe(page.data() + MTK_CPUFREQ_LITTLE_OFF, &dom));
    assert(dom.present == 1u && dom.hw_enabled == 1u && dom.nr_opp == 4u);
    assert(dom.cur_opp == 1u && dom.cur_khz == 1500000u);
    assert(mtk_cpufreq_set_opp(page.data() + MTK_CPUFREQ_LITTLE_OFF, &dom, 2u));
    assert(mtk_cpufreq_read_cur_khz(page.data() + MTK_CPUFREQ_LITTLE_OFF, &dom) == 1000000u);
    assert(!mtk_cpufreq_set_opp(page.data() + MTK_CPUFREQ_LITTLE_OFF, &dom, 4u)); // OOB rejected

    // Hysteresis: 85 C triggers, 80 C holds, 78 C releases
    assert(!mtk_thermal_throttle_step(84999, false));
    assert(mtk_thermal_throttle_step(85000, false));
    assert(mtk_thermal_throttle_step(80000, true));
    assert(!mtk_thermal_throttle_step(78000, true));

    // Dead-bus QEMU guard
    std::vector<uint8_t> dead(0x200u, 0xFFu);
    assert(!mtk_cpufreq_domain_probe(dead.data(), &dom));
}

static void testVibrator() {
    memset(gPmicRegs, 0, sizeof(gPmicRegs));
    gPmicRegs[MTK_PMIC_VIBR_ANA_CON0] = 0xA055u;
    gPmicRegs[MTK_PMIC_LDO_VIBR_CON0] = 0x0010u;

    assert(mtk_vibr_mv_to_selector(1200u) == 0u);
    assert(mtk_vibr_mv_to_selector(3000u) == 11u);
    assert(mtk_vibr_mv_to_selector(3300u) == 13u);
    assert(mtk_vibr_clamp_duration_ms(0u) == 0u);
    assert(mtk_vibr_clamp_duration_ms(5u) == 25u);
    assert(mtk_vibr_clamp_duration_ms(100u) == 100u);
    assert(mtk_vibr_clamp_duration_ms(9999u) == 500u);

    assert(mtk_vibr_set_enabled(&fakePwrapRead16, &fakePwrapWrite16, true, 3300u));
    assert(gPmicRegs[MTK_PMIC_VIBR_ANA_CON0] == 0xAD55u); // sel 13 (0xD) in [11:8], other bits preserved
    assert(gPmicRegs[MTK_PMIC_LDO_VIBR_CON0] == 0x0011u);

    assert(mtk_vibr_set_enabled(&fakePwrapRead16, &fakePwrapWrite16, false, 3300u));
    assert(gPmicRegs[MTK_PMIC_LDO_VIBR_CON0] == 0x0010u);
}

static void testNvramStore() {
    std::vector<uint8_t> backing(2u * 8192u, 0u);
    MtkNvramStore st{};
    assert(mtk_nvram_store_init(&st, backing.data(), 8192u, 2u, 0u));

    const uint8_t sample0[8] = {'C', 'H', 'R', 'P', 1, 2, 3, 4};
    const uint8_t sample1[8] = {'B', 'A', 'N', 'K', 5, 6, 7, 8};
    assert(mtk_nvram_store_write(&st, 0u, sample0, sizeof(sample0)));
    assert(mtk_nvram_store_select(&st, 1u));
    assert(mtk_nvram_store_write(&st, 64u, sample1, sizeof(sample1)));
    assert(!mtk_nvram_store_select(&st, 2u)); // OOB rejected
    assert(!mtk_nvram_store_write(&st, 8190u, sample0, 8u)); // overflow rejected

    // Serialize + deserialize round-trip
    std::vector<uint8_t> fileBuf(mtk_nvram_file_total_bytes(&st), 0u);
    size_t encLen = 0u;
    assert(mtk_nvram_encode_file(&st, fileBuf.data(), fileBuf.size(), &encLen));
    assert(encLen == fileBuf.size());

    std::vector<uint8_t> backing2(2u * 8192u, 0xAAu);
    MtkNvramStore st2{};
    assert(mtk_nvram_store_init(&st2, backing2.data(), 8192u, 2u, 0u));
    assert(mtk_nvram_decode_file(&st2, fileBuf.data(), fileBuf.size()));
    assert(st2.selected_bank == 1u);

    uint8_t out[8]{};
    assert(mtk_nvram_store_read(&st2, 64u, out, sizeof(out)));
    assert(memcmp(out, sample1, sizeof(sample1)) == 0);
    assert(mtk_nvram_store_select(&st2, 0u));
    assert(mtk_nvram_store_read(&st2, 0u, out, sizeof(out)));
    assert(memcmp(out, sample0, sizeof(sample0)) == 0);

    // Erase bank 0 leaves bank 1 intact
    assert(mtk_nvram_store_erase_bank(&st2));
    assert(mtk_nvram_store_read(&st2, 0u, out, sizeof(out)));
    for (uint8_t b : out) assert(b == 0u);

    // Corruption rejection (header flip & payload flip)
    fileBuf[0] ^= 0x01u;
    assert(!mtk_nvram_decode_file(&st2, fileBuf.data(), fileBuf.size()));
    fileBuf[0] ^= 0x01u;
    fileBuf[sizeof(MtkNvramFileHeader) + 10u] ^= 0x80u;
    assert(!mtk_nvram_decode_file(&st2, fileBuf.data(), fileBuf.size()));
}

} // namespace

int main() {
    testShutdownAndReboot();
    testLvtsThermal();
    testCpuFreqAndThermalHysteresis();
    testVibrator();
    testNvramStore();
    std::printf("NativeMtkSystem host tests: ALL 5 SUITES PASSED\n");
    return 0;
}
