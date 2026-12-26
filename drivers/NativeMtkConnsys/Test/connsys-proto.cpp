// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan/UBSan unit tests for Coolpad CPDAY11 NativeMtkConnsys (MtkConnsys.h).

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

#include "MtkConnsys.h"

namespace {

static void testEmiOverlapGuard() {
    // QEMU 4 GiB virt RAM at 0x40000000..0x140000000 overlaps BOTH 0x7F000000 and 0xBE000000!
    assert(!mtk_connsys_emi_disjoint_from_ram(0x40000000ULL, 0x100000000ULL));
    // Partial overlap with only 0x7F000000 (5M) or only 0xBE000000 (6M) must reject
    assert(!mtk_connsys_emi_disjoint_from_ram(0x7F400000ULL, 0x200000ULL));
    assert(!mtk_connsys_emi_disjoint_from_ram(0xBE500000ULL, 0x200000ULL));
    // Real CPDAY11 high-bank 2.5 GiB window (0x1C0000000..0x260000000) is completely disjoint!
    assert(mtk_connsys_emi_disjoint_from_ram(0x1C0000000ULL, 0xA0000000ULL));
    // Low window ending right at 0x7F000000 is disjoint
    assert(mtk_connsys_emi_disjoint_from_ram(0x40000000ULL, 0x3F000000ULL));
    // Overflow & zero-size edge cases
    assert(!mtk_connsys_emi_disjoint_from_ram(0x40000000ULL, 0ULL));
    assert(!mtk_connsys_emi_disjoint_from_ram(UINT64_MAX - 0x100ULL, 0x1000ULL));
}

static void testCrc16ArcAndStpFraming() {
    // Standard CRC-16/ARC ("123456789" -> 0xBB3D)
    const uint8_t check[] = {'1','2','3','4','5','6','7','8','9'};
    assert(mtk_connsys_crc16_arc(check, sizeof(check)) == 0xBB3DU);
    assert(mtk_connsys_crc16_arc(nullptr, 0U) == 0x0000U);

    // 1. Mandatory mode encode & parse (WMT channel 4)
    uint8_t wmtCmd[16];
    const uint8_t setFull[5] = {0x03U, 0xDBU, 0x0EU, 0x68U, 0x01U};
    const size_t wlen = mtk_wmt_build_cmd(wmtCmd, sizeof(wmtCmd), MTK_WMT_OP_HIF, setFull, 5U);
    assert(wlen == 9U);
    assert(wmtCmd[0] == MTK_WMT_PKT_TYPE_CMD && wmtCmd[1] == MTK_WMT_OP_HIF);
    assert(wmtCmd[2] == 5U && wmtCmd[3] == 0U);

    uint8_t frame[64];
    const size_t mlen = mtk_stp_encode_frame(frame, sizeof(frame), MTK_STP_MODE_MANDATORY,
                                             MTK_STP_CH_WMT, 0U, 0U, wmtCmd, wlen);
    assert(mlen == 4U + wlen);
    assert(frame[0] == 0x80U && frame[1] == 0x40U && frame[2] == 9U && frame[3] == 0x00U);

    struct RxCap {
        uint32_t count = 0;
        uint8_t ch = 0xFF;
        uint8_t seq = 0;
        uint8_t ack = 0;
        uint16_t len = 0;
        uint8_t data[64]{};
    } cap;

    auto cb = [](void *ctx, uint8_t ch, uint8_t seq, uint8_t ack,
                 const uint8_t *payload, uint16_t len) {
        auto *c = static_cast<RxCap *>(ctx);
        c->count++;
        c->ch = ch;
        c->seq = seq;
        c->ack = ack;
        c->len = len;
        if (payload && len <= sizeof(c->data)) memcpy(c->data, payload, len);
    };

    MtkStpParser parser;
    mtk_stp_parser_init(&parser, MTK_STP_MODE_MANDATORY);
    mtk_stp_parser_feed(&parser, frame, mlen, cb, &cap);
    assert(cap.count == 1U && cap.ch == MTK_STP_CH_WMT && cap.len == 9U);
    assert(memcmp(cap.data, wmtCmd, wlen) == 0);

    // 2. Full mode encode (BT HCI channel 0, seq=3, ack=5) + resync + corrupted CRC rejection
    const uint8_t hciReset[4] = {0x01U, 0x03U, 0x0CU, 0x00U};
    const size_t flen = mtk_stp_encode_frame(frame, sizeof(frame), MTK_STP_MODE_FULL,
                                             MTK_STP_CH_BT, 3U, 5U, hciReset, sizeof(hciReset));
    assert(flen == 4U + 4U + 2U);
    assert(frame[0] == (0x80U | (3U << 3) | 5U));
    assert(frame[3] == ((frame[0] + frame[1] + frame[2]) & 0xFFU));

    mtk_stp_parser_init(&parser, MTK_STP_MODE_FULL);
    cap = RxCap{};
    // Feed 0x7F x4 resync followed by valid frame byte-by-byte
    const uint8_t resync[4] = {0x7FU, 0x7FU, 0x7FU, 0x7FU};
    mtk_stp_parser_feed(&parser, resync, sizeof(resync), cb, &cap);
    assert(parser.resyncs == 1U && cap.count == 0U);
    for (size_t i = 0; i < flen; ++i) {
        mtk_stp_parser_feed(&parser, &frame[i], 1U, cb, &cap);
    }
    assert(cap.count == 1U && cap.ch == MTK_STP_CH_BT && cap.seq == 3U && cap.ack == 5U);
    assert(cap.len == 4U && memcmp(cap.data, hciReset, 4U) == 0);
    assert(parser.crc_errors == 0U && parser.csum_errors == 0U);

    // Flip 1 bit in CRC -> rejected
    frame[flen - 1U] ^= 0x01U;
    mtk_stp_parser_feed(&parser, frame, flen, cb, &cap);
    assert(cap.count == 1U && parser.crc_errors == 1U);

    // Pure 4-byte ACK frame
    uint8_t ackPkt[4];
    assert(mtk_stp_encode_ack(ackPkt, 6U) == 4U);
    mtk_stp_parser_feed(&parser, ackPkt, sizeof(ackPkt), cb, &cap);
    assert(cap.count == 2U && cap.ack == 6U && cap.len == 0U);
}

static void testWmtEventAndRomPatchValidation() {
    // Parse WMT_OP_FUNC_CTRL success event: 02 06 01 00 00
    const uint8_t okEvt[5] = {0x02U, MTK_WMT_OP_FUNC_CTRL, 0x01U, 0x00U, 0x00U};
    uint8_t st = 0xFFU;
    const uint8_t *body = nullptr;
    uint16_t blen = 0U;
    assert(mtk_wmt_parse_evt(okEvt, sizeof(okEvt), MTK_WMT_OP_FUNC_CTRL, &st, &body, &blen) == 0);
    assert(st == 0U && blen == 1U && body == &okEvt[4]);
    assert(mtk_wmt_parse_evt(okEvt, sizeof(okEvt), MTK_WMT_OP_HIF, &st, nullptr, nullptr) != 0);

    // 48-byte ROM patch header stripping & EMI bounds guard
    std::vector<uint8_t> patch(sizeof(MtkConnsysRomPatchHdr) + 64U, 0xA5U);
    const uint8_t *pbody = nullptr;
    size_t plen = 0U;
    assert(mtk_connsys_validate_rom_patch(patch.data(), patch.size(),
                                          MTK_CONNSYS_EMI_MCU_PATCH_OFF,
                                          MTK_CONNSYS_EMI_SIZE, &pbody, &plen) == 0);
    assert(pbody == patch.data() + 48U && plen == 64U);
    // Too small (<= 48 bytes) rejected
    assert(mtk_connsys_validate_rom_patch(patch.data(), 48U, 0U, MTK_CONNSYS_EMI_SIZE, &pbody, &plen) < 0);
    // Overflow past 5 MiB EMI rejected
    assert(mtk_connsys_validate_rom_patch(patch.data(), patch.size(),
                                          MTK_CONNSYS_EMI_SIZE - 32U,
                                          MTK_CONNSYS_EMI_SIZE, &pbody, &plen) < 0);
}

static void testHardwareBootSequenceSimulation() {
    alignas(16) uint8_t mcu[0x1000]{};
    alignas(16) uint8_t hifPdma[0x1000]{};
    alignas(16) uint8_t hifOn[0x1000]{};
    alignas(16) uint8_t topMiscOff[0x1000]{};
    alignas(16) uint8_t rguOn[0x1000]{};
    alignas(16) uint8_t topMiscOn[0x1000]{};
    alignas(16) uint8_t rfSpi[0x1000]{};
    alignas(16) uint8_t infracfg[0x1000]{};
    alignas(16) uint8_t gpio[0x1000]{};
    alignas(16) uint8_t spm[0x1000]{};
    alignas(16) uint8_t toprgu[0x1000]{};
    alignas(16) uint8_t pccif4[0x1000]{};
    alignas(16) uint8_t iocfgRt[0x1000]{};
    std::vector<uint8_t> emi(MTK_CONNSYS_EMI_SIZE, 0U);

    // Simulate MT6789 silicon ready responses:
    //   SPM PWR_STATUS/2ND bit 1 = 1, CONNSYS VER = 0x100C0000, MCU idle = 0x1D1E
    mtk_connsys_wr32(spm, MTK_SPM_PWR_STATUS, MTK_SPM_CONN_STA_BIT);
    mtk_connsys_wr32(spm, MTK_SPM_PWR_STATUS_2ND, MTK_SPM_CONN_STA_BIT);
    mtk_connsys_wr32(topMiscOff, MTK_TOP_MISC_OFF_CONNSYS_VER, MTK_CONNSYS_HW_VER_EXPECTED);
    mtk_connsys_wr32(mcu, MTK_MCU_HW_VER, 0x00018A00U);
    mtk_connsys_wr32(mcu, MTK_MCU_FW_VER, 0x00010200U);
    mtk_connsys_wr32(mcu, MTK_MCU_COM_REG0, MTK_MCU_COM_REG0_IDLE_MAGIC);
    mtk_connsys_wr32(rfSpi, MTK_RF_SPI_TOP_RDAT, MTK_CONNSYS_ADIE_MT6631 << 16);

    struct SimCtx {
        uint32_t pmicWrites = 0;
        uint16_t vcn18En = 0;
        uint16_t vcn33En = 0;
    } sim;

    MtkConnsysHw hw{};
    hw.mcu          = mcu;
    hw.hif_pdma     = hifPdma;
    hw.hif_on       = hifOn;
    hw.top_misc_off = topMiscOff;
    hw.rgu_on       = rguOn;
    hw.top_misc_on  = topMiscOn;
    hw.rf_spi       = rfSpi;
    hw.infracfg     = infracfg;
    hw.gpio         = gpio;
    hw.spm          = spm;
    hw.toprgu       = toprgu;
    hw.ap_pccif4    = pccif4;
    hw.iocfg_rt     = iocfgRt;
    hw.emi_virt     = emi.data();
    hw.emi_phys     = MTK_CONNSYS_EMI_PHYS;
    hw.emi_size     = MTK_CONNSYS_EMI_SIZE;
    hw.adie_id      = MTK_CONNSYS_ADIE_MT6631;
    mtk_connsys_wmt_cfg_defaults(&hw.cfg);
    hw.ctx = &sim;
    hw.pmic_write16 = [](void *c, uint16_t reg, uint16_t val) -> bool {
        auto *s = static_cast<SimCtx *>(c);
        s->pmicWrites++;
        if (reg == MTK_PMIC_VCN18_EN) s->vcn18En = val;
        if (reg == MTK_PMIC_VCN33_EN_0) s->vcn33En = val;
        return true;
    };

    // Probe A-die over RF SPI
    assert(mtk_connsys_hw_probe_adie_spi(&hw, MTK_CONNSYS_ADIE_MT6631) == MTK_CONNSYS_ADIE_MT6631);
    assert(mtk_connsys_rd32(rfSpi, MTK_RF_SPI_TOP_ADDR) == MTK_RF_SPI_ADIE_6631_ADDR);

    // Boot MCU with fake 48B-header MCU patch
    std::vector<uint8_t> mcuPatch(48U + 32U, 0x5AU);
    assert(mtk_connsys_hw_boot_mcu(&hw, mcuPatch.data(), mcuPatch.size(),
                                   nullptr, 0U, nullptr, 0U) == 0);
    assert(hw.powered == 1U);
    assert(sim.vcn18En == 1U && sim.vcn33En == 1U && sim.pmicWrites >= 10U);
    // Verify EMI remap programmed (0x7F000000 >> 16 = 0x7F00)
    assert((mtk_connsys_rd32(infracfg, MTK_INFRA_EMI_MAPPING) & MTK_INFRA_EMI_REMAP_MASK) == 0x7F00U);
    // Verify CCIF4_AP & BTIF clocks unmasked before power-on
    assert((mtk_connsys_rd32(infracfg, MTK_INFRA_CG3_CLR) & MTK_INFRA_CG3_CCIF4_AP_BIT) != 0U);
    assert((mtk_connsys_rd32(infracfg, MTK_INFRA_CG0_CLR) & MTK_INFRA_CG0_BTIF_BIT) != 0U);
    // Verify BT & Wi-Fi EMI entry addresses written to CONN_MCU_CONFIG
    assert(mtk_connsys_rd32(mcu, MTK_MCU_BT_EMI_ENTRY_ADDR) == 0xF0170000U);
    assert(mtk_connsys_rd32(mcu, MTK_MCU_WF_EMI_ENTRY_ADDR) == 0xF02A0000U);
    // Verify MCU patch body landed at EMI + 0
    assert(emi[0] == 0x5AU && emi[31] == 0x5AU && emi[32] == 0x00U);
    // Verify CPU reset released & MT6631 flag set
    assert((mtk_connsys_rd32(hifOn, MTK_HIF_ON_CFG_RSV) & MTK_HIF_ON_CFG_RSV_CPU_RST_B) != 0U);
    assert((mtk_connsys_rd32(topMiscOn, MTK_TOP_MISC_ON_RSV) & MTK_TOP_MISC_ON_RSV_ADIE_6631) != 0U);

    // Power-off clears powered flag and re-asserts infra bus protection
    mtk_connsys_wr32(infracfg, MTK_INFRA_TOPAXI_PROT0_STA1,
                     MTK_INFRA_CONN_PROT0_STEP1 | MTK_INFRA_CONN_PROT0_STEP2);
    mtk_connsys_wr32(infracfg, MTK_INFRA_TOPAXI_PROT1_STA1, MTK_INFRA_CONN_PROT1_STEP3);
    assert(mtk_connsys_spm_conn_power_off(&hw) == 0);
    assert(hw.powered == 0U);
    assert(mtk_connsys_rd32(pccif4, MTK_AP_PCCIF4_ACK) == 0xFFU);
}

static std::vector<uint8_t> buildSyntheticFwPack(
    const std::vector<std::pair<const char *, std::vector<uint8_t>>> &files) {
    const size_t tableEnd = sizeof(MtkFwPackHeader) + files.size() * sizeof(MtkFwPackEntry);
    std::vector<uint8_t> blob(tableEnd, 0U);

    for (size_t i = 0U; i < files.size(); ++i) {
        MtkFwPackEntry ent{};
        strncpy(ent.name, files[i].first, sizeof(ent.name) - 1U);
        ent.data_offset = static_cast<uint32_t>(blob.size());
        ent.data_size = static_cast<uint32_t>(files[i].second.size());
        ent.crc32 = mtk_connsys_crc32(files[i].second.data(), files[i].second.size());
        ent.reserved = 0U;
        memcpy(blob.data() + sizeof(MtkFwPackHeader) + i * sizeof(MtkFwPackEntry), &ent, sizeof(ent));
        blob.insert(blob.end(), files[i].second.begin(), files[i].second.end());
        while ((blob.size() & 3U) != 0U) blob.push_back(0U);
    }

    MtkFwPackHeader hdr{};
    memcpy(hdr.magic, "MTKFWPK1", 8U);
    hdr.version = MTK_FWPK_VERSION;
    hdr.file_count = static_cast<uint32_t>(files.size());
    hdr.total_size = static_cast<uint32_t>(blob.size());
    memcpy(blob.data(), &hdr, sizeof(hdr));
    uint32_t hc = 0xFFFFFFFFU;
    hc = mtk_connsys_crc32_update(hc, blob.data(), 20U);
    hc = mtk_connsys_crc32_update(hc, blob.data() + sizeof(MtkFwPackHeader),
                                  files.size() * sizeof(MtkFwPackEntry));
    hdr.header_crc32 = hc ^ 0xFFFFFFFFU;
    memcpy(blob.data(), &hdr, sizeof(hdr));
    return blob;
}

static void testFwPackBundle(const char *realBundlePath) {
    // IEEE 802.3 CRC-32 standard check vector ("123456789" -> 0xCBF43926)
    const uint8_t check[] = {'1','2','3','4','5','6','7','8','9'};
    assert(mtk_connsys_crc32(check, sizeof(check)) == 0xCBF43926U);

    const std::vector<uint8_t> d1 = {0x11U, 0x22U, 0x33U, 0x44U, 0x55U};
    const std::vector<uint8_t> d2 = {'m','t','6','6','3','1'};
    const std::vector<uint8_t> d3(128U, 0xA5U);
    std::vector<uint8_t> pack = buildSyntheticFwPack({
        {"WMT_SOC.cfg", d1},
        {"BT_FW.cfg", d2},
        {"soc2_2_ram_mcu_1d_1_hdr.bin", d3},
    });

    assert(mtk_connsys_fwpk_validate(pack.data(), pack.size()) == 0);

    const uint8_t *ptr = nullptr;
    uint32_t sz = 0U;
    assert(mtk_connsys_fwpk_find(pack.data(), pack.size(), "BT_FW.cfg", &ptr, &sz) == 0);
    assert(sz == d2.size() && memcmp(ptr, d2.data(), sz) == 0);
    assert(mtk_connsys_fwpk_find(pack.data(), pack.size(), "soc2_2_ram_mcu_1d_1_hdr.bin", &ptr, &sz) == 0);
    assert(sz == d3.size() && memcmp(ptr, d3.data(), sz) == 0);
    assert(mtk_connsys_fwpk_find(pack.data(), pack.size(), "missing.bin", &ptr, &sz) == -2);

    // 1-bit payload corruption rejected with -74 (-EBADMSG)
    std::vector<uint8_t> badPayload = pack;
    badPayload[badPayload.size() - 5U] ^= 0x01U;
    assert(mtk_connsys_fwpk_validate(badPayload.data(), badPayload.size()) == -74);
    assert(mtk_connsys_fwpk_find(badPayload.data(), badPayload.size(),
                                 "soc2_2_ram_mcu_1d_1_hdr.bin", &ptr, &sz) == -74);

    // 1-bit header/table corruption rejected with -74
    std::vector<uint8_t> badHdr = pack;
    badHdr[24U] ^= 0x01U;
    assert(mtk_connsys_fwpk_validate(badHdr.data(), badHdr.size()) == -74);

    // Truncated archive rejected with -22
    assert(mtk_connsys_fwpk_validate(pack.data(), pack.size() - 1U) == -22);

    // Path traversal entry rejected even with valid CRC-32
    std::vector<uint8_t> evilPack = buildSyntheticFwPack({{"../etc/passwd", d1}});
    assert(mtk_connsys_fwpk_validate(evilPack.data(), evilPack.size()) == -22);

    // Optional round-trip verification against real Python-packed connsys-fw.bin
    if (realBundlePath && realBundlePath[0] != '\0') {
        FILE *fp = std::fopen(realBundlePath, "rb");
        assert(fp != nullptr);
        assert(std::fseek(fp, 0, SEEK_END) == 0);
        const long fsz = std::ftell(fp);
        assert(fsz > 24);
        assert(std::fseek(fp, 0, SEEK_SET) == 0);
        std::vector<uint8_t> realBlob(static_cast<size_t>(fsz));
        assert(std::fread(realBlob.data(), 1U, realBlob.size(), fp) == realBlob.size());
        std::fclose(fp);

        assert(mtk_connsys_fwpk_validate(realBlob.data(), realBlob.size()) == 0);
        assert(mtk_connsys_fwpk_find(realBlob.data(), realBlob.size(), "WMT_SOC.cfg", &ptr, &sz) == 0 && sz == 195U);
        assert(mtk_connsys_fwpk_find(realBlob.data(), realBlob.size(), "BT_FW.cfg", &ptr, &sz) == 0 && sz == 999U);
        assert(mtk_connsys_fwpk_find(realBlob.data(), realBlob.size(), "soc2_2_ram_mcu_1d_1_hdr.bin", &ptr, &sz) == 0 && sz == 198032U);
        assert(mtk_connsys_fwpk_find(realBlob.data(), realBlob.size(), "soc2_2_ram_bt_1d_1_hdr.bin", &ptr, &sz) == 0 && sz == 692004U);
        assert(mtk_connsys_fwpk_find(realBlob.data(), realBlob.size(), "soc2_2_ram_wifi_1d_1_hdr.bin", &ptr, &sz) == 0 && sz == 241680U);
        assert(mtk_connsys_fwpk_find(realBlob.data(), realBlob.size(), "WIFI_RAM_CODE_soc2_2_1d_1.bin", &ptr, &sz) == 0 && sz == 713460U);
    }
}

} // namespace

int main(int argc, char **argv) {
    testEmiOverlapGuard();
    testCrc16ArcAndStpFraming();
    testWmtEventAndRomPatchValidation();
    testHardwareBootSequenceSimulation();
    testFwPackBundle(argc > 1 ? argv[1] : nullptr);
    std::printf("PASS connsys-proto: EMI RAM guard, CRC-16/ARC, STP mandatory+full+resync, WMT cmd/evt, 48B ROM patch, MT6789 SPM/PMIC/A-die/MCU sim, MTKFWPK1 CRC-32 bundle\n");
    return 0;
}
