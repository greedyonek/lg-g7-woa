"""Patch LG G7 (judyln) DSDT.dsl:
1. Fix MsPlatformDevicesLib UpdateNameAslCode AML header placeholder lengths
2. Add Device (SPI6) (QCOM021E, _UID 6, 0x00894000, IRQ 0x027E, QGP0) + PEP0 DFS1/DFS2
3. Fix Device (AUDD): SpiSerialBus v1 on SPI9 + CHLD QCOM0277/QCOM0262 + ES9218P 3.5mm bypass in PEP0
4. Add Device (IC11) (qupv3_se10_i2c, 0x00A88000, IRQ 0x0183, GPIO 55/56) + Device (AMP0) (GTFA9872 @ 0x34) + QUAD MI2S Rx in PEP0 AUDD COMPONENT 0x0D
5. Update cust_touch.asl to bind TSC1 (LGSW1234) to \_SB.SPI6 (CS0, 6MHz, Mode 0) + GPIO 31 IRQ + GPIO 32 Reset
6. Update cust_touch_resources.asl post-reset delay to 90ms
7. Compile with iasl -ve and assert all fields + SPI6 + SPI9/AUDD + IC11 + AMP0 + TSC1 + UFS0
"""
import glob
import os
import re
import shutil
import subprocess
import sys

def find_matching_brace(s: str, open_pos: int) -> int:
    depth = 0
    for i in range(open_pos, len(s)):
        if s[i] == "{":
            depth += 1
        elif s[i] == "}":
            depth -= 1
            if depth == 0:
                return i
    raise RuntimeError("Unmatched brace")

def make_spi6_pep(pkg_text: str) -> str:
    s = pkg_text
    for a, b in [
        ('"\\\\_SB.SPI9"', '"\\\\_SB.SPI6"'),
        ('"gcc_qupv3_wrap1_s0_clk"', '"gcc_qupv3_wrap0_s5_clk"'),
        ('"gcc_qupv3_wrap_1_m_ahb_clk"', '"gcc_qupv3_wrap_0_m_ahb_clk"'),
        ('"gcc_qupv3_wrap_1_s_ahb_clk"', '"gcc_qupv3_wrap_0_s_ahb_clk"'),
        ('"gcc_qupv3_wrap1_core_2x_clk"', '"gcc_qupv3_wrap0_core_2x_clk"'),
        ('"gcc_qupv3_wrap1_core_clk"', '"gcc_qupv3_wrap0_core_clk"'),
        ('"ICBID_MASTER_BLSP_2"', '"ICBID_MASTER_BLSP_1"'),
        ('"ICBID_SLAVE_BLSP_2"', '"ICBID_SLAVE_BLSP_1"'),
    ]:
        s = s.replace(a, b)
    for old_p, new_p in [("0x41", "0x55"), ("0x42", "0x56"), ("0x43", "0x57"), ("0x44", "0x58")]:
        s = re.sub(rf"{old_p}(\s*,\s*(?:One|Zero)\s*,\s*)0x02", rf"{new_p}\1One", s)
    assert "0x55" in s and "0x58" in s and "gcc_qupv3_wrap0_s5_clk" in s, "SPI6 PEP substitution failed!"
    return s

def main():
    edk2_dir = sys.argv[1] if len(sys.argv) > 1 else "edk2-msm"
    work = os.path.join(edk2_dir, "Build_DSDT_judyln")
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)

    for src_dir in [
        "Silicon/Qualcomm/sdm845/AcpiTables",
        "Platform/LG/sdm845/AcpiTables",
        "Platform/LG/sdm845/AcpiTables/judyln",
    ]:
        full = os.path.join(edk2_dir, src_dir)
        for f in glob.glob(os.path.join(full, "*.asl")) + glob.glob(os.path.join(full, "*.dsl")):
            shutil.copy2(f, work)

    dsl_path = os.path.join(work, "DSDT.dsl")
    dsl = open(dsl_path, encoding="utf-8", errors="replace").read()

    # 1. Header placeholders
    assert 'Name (SIDS, "SDM850")' in dsl, "SIDS not found"
    dsl = dsl.replace('Name (SIDS, "SDM850")', 'Name (SIDS, "899800000000000")', 1)
    dsl = dsl.replace("Name (SIDM, 0xfffffffff)", "Name (SIDM, 0xffff)", 1)
    if "Name (PLST," not in dsl:
        dsl = dsl.replace(
            "Name (SOSN, 0xaaaaaaaabbbbbbbb)",
            "Name (SOSN, 0xaaaaaaaabbbbbbbb)\n        Name (PLST, 0xffffffff)",
            1,
        )
    if "Name (TPMA," not in dsl:
        dsl = dsl.replace(
            "Name (TCMA, 0xDEADBEEF)",
            "Name (TPMA, 0x11111111)\n        Name (TDTV, 0x6654504D)\n        Name (TCMA, 0xDEADBEEF)",
            1,
        )
    if "Name (SOSI," not in dsl:
        dsl = dsl.replace(
            "Name (TCML, 0xBEEFDEAD)",
            "Name (TCML, 0xBEEFDEAD)\n        Name (SOSI, 0xdeadbeefffffffff)",
            1,
        )

    # 2. Add Device (SPI6) right after Device (SPI9)
    spi9_pos = dsl.find("Device (SPI9)")
    assert spi9_pos != -1, "Device (SPI9) not found"
    spi9_open = dsl.find("{", spi9_pos)
    spi9_close = find_matching_brace(dsl, spi9_open)

    spi6_dev = """

        Device (SPI6)
        {
            Name (_HID, "QCOM021E")  // _HID: Hardware ID
            Alias (PSUB, _SUB)
            Name (_UID, 0x06)  // _UID: Unique ID
            Name (_DEP, Package (0x02)  // _DEP: Dependencies
            {
                PEP0,
                QGP0
            })
            Name (_CCA, Zero)  // _CCA: Cache Coherency Attribute
            Method (_CRS, 0, NotSerialized)  // _CRS: Current Resource Settings
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite,
                        0x00894000,         // Address Base
                        0x00004000,         // Address Length
                        )
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, )
                    {
                        0x0000027E,
                    }
                })
                Return (RBUF) /* \\_SB_.SPI6._CRS.RBUF */
            }
        }"""
    dsl = dsl[: spi9_close + 1] + spi6_dev + dsl[spi9_close + 1 :]

    # 3. Clone SPI9 PEP0 entry to SPI6 in both DFS1 and DFS2
    for dfs_name in ("DFS1", "DFS2"):
        hdr = f"Name ({dfs_name}, Package (0x01)"
        pos = dsl.find(hdr)
        assert pos != -1, f"{hdr} not found"
        outer_open = dsl.find("{", pos)
        inner_pkg_start = dsl.find("Package (", outer_open + 1)
        inner_open = dsl.find("{", inner_pkg_start)
        inner_close = find_matching_brace(dsl, inner_open)
        spi9_pkg = dsl[inner_pkg_start : inner_close + 1]
        spi6_pkg = make_spi6_pep(spi9_pkg)
        dsl = dsl[: inner_close + 1] + ",\n                " + spi6_pkg + dsl[inner_close + 1 :]
        dsl = dsl[:pos] + f"Name ({dfs_name}, Package (0x02)" + dsl[pos + len(hdr) :]
        print(f"Added \\_SB.SPI6 PEP0 entry to {dfs_name}")

    # 3b. Fix Device (AUDD) for Qualcomm SDM845 Audio drivers:
    # - Replace SpiSerialBusV2 (RevId=2, rejected by qcspi850.sys) with SpiSerialBus (RevId=1) on \_SB.SPI9
    # - Replace Samsung CHLD IDs (SAMM0803/SAMM0801) with Qualcomm IDs (QCOM0277/QCOM0262)
    audd_pos = dsl.find("Device (AUDD)")
    assert audd_pos != -1, "Device (AUDD) not found"
    audd_open = dsl.find("{", audd_pos)
    audd_close = find_matching_brace(dsl, audd_open)
    audd_blk = dsl[audd_pos : audd_close + 1]
    assert "SpiSerialBusV2" in audd_blk and '"\\\\_SB.SPI9"' in audd_blk, "AUDD SpiSerialBusV2 on SPI9 not found"
    assert '"AUDD\\\\SAMM0803"' in audd_blk and '"AUDD\\\\SAMM0801"' in audd_blk, "AUDD SAMM0803/SAMM0801 not found"
    audd_new = re.sub(
        r'SpiSerialBusV2\s*\(\s*0x0000,\s*PolarityLow,\s*FourWireMode,\s*0x08,\s*'
        r'ControllerInitiated,\s*0x016E3600,\s*ClockPolarityLow,\s*'
        r'ClockPhaseFirst,\s*"\\\\_SB\.SPI9",\s*'
        r'0x00,\s*ResourceConsumer,\s*,\s*Exclusive,',
        lambda _m: (
            'SpiSerialBus (0x0000, PolarityLow, FourWireMode, 0x08,\n'
            '                                    ControllerInitiated, 0x016E3600, ClockPolarityLow,\n'
            '                                    ClockPhaseFirst, "\\\\_SB.SPI9",\n'
            '                                    0x00, ResourceConsumer, ,'
        ),
        audd_blk,
        count=1,
    )
    assert audd_new != audd_blk and '"\\\\_SB.SPI9"' in audd_new, "Failed to replace AUDD SpiSerialBusV2!"
    audd_new = audd_new.replace('"AUDD\\\\SAMM0803"', '"AUDD\\\\QCOM0277"')
    audd_new = audd_new.replace('"AUDD\\\\SAMM0801"', '"AUDD\\\\QCOM0262"')
    dsl = dsl[:audd_pos] + audd_new + dsl[audd_close + 1 :]
    print("Patched Device (AUDD): SpiSerialBus v1 on SPI9 + AUDD\\QCOM0277 & AUDD\\QCOM0262")

    # 3c. Enable LG G7 ES9218P Low Power Bypass (WCD9341 HPH -> 3.5mm headphone jack) in PEP0 AUDD FSTATE 0:
    # - LDO19A = 3.3V (3300000 uV)
    # - PMI8998 GPIO 2 (idx 1, HIFI_RESET_N) = LOW
    # - TLMM GPIO 40 (0x28, power-gpio) = HIGH
    # - PM8998 GPIO 12 (idx 0x0B, HIFI_MODE2 / hph-sw) = HIGH
    pep_audd_anchor = (
        '"\\\\_SB.ADSP.SLM1.ADCM.AUDD", \n'
        '                    Package (0x05)\n'
        '                    {\n'
        '                        "COMPONENT", \n'
        '                        Zero, \n'
        '                        Package (0x03)\n'
        '                        {\n'
        '                            "FSTATE", \n'
        '                            Zero, \n'
        '                            Package (0x02)\n'
        '                            {\n'
        '                                "PMICVREGVOTE", \n'
        '                                Package (0x03)\n'
        '                                {\n'
        '                                    "PPP_RESOURCE_ID_CXO_BUFFERS_BBCLK2_A", \n'
        '                                    0x06, \n'
        '                                    One\n'
        '                                }\n'
        '                            }\n'
        '                        },'
    )
    pep_audd_new = (
        '"\\\\_SB.ADSP.SLM1.ADCM.AUDD", \n'
        '                    Package (0x05)\n'
        '                    {\n'
        '                        "COMPONENT", \n'
        '                        Zero, \n'
        '                        Package (0x07)\n'
        '                        {\n'
        '                            "FSTATE", \n'
        '                            Zero, \n'
        '                            Package (0x02)\n'
        '                            {\n'
        '                                "PMICVREGVOTE", \n'
        '                                Package (0x03)\n'
        '                                {\n'
        '                                    "PPP_RESOURCE_ID_CXO_BUFFERS_BBCLK2_A", \n'
        '                                    0x06, \n'
        '                                    One\n'
        '                                }\n'
        '                            }, \n'
        '                            Package (0x02)\n'
        '                            {\n'
        '                                "PMICVREGVOTE", \n'
        '                                Package (0x06)\n'
        '                                {\n'
        '                                    "PPP_RESOURCE_ID_LDO19_A", \n'
        '                                    One, \n'
        '                                    0x00325AA0, \n'
        '                                    One, \n'
        '                                    0x07, \n'
        '                                    Zero\n'
        '                                }\n'
        '                            }, \n'
        '                            Package (0x02)\n'
        '                            {\n'
        '                                "PMICGPIO", \n'
        '                                Package (0x08)\n'
        '                                {\n'
        '                                    "IOCTL_PM_GPIO_CONFIG_DIGITAL_OUTPUT", \n'
        '                                    One, \n'
        '                                    One, \n'
        '                                    Zero, \n'
        '                                    One, \n'
        '                                    Zero, \n'
        '                                    One, \n'
        '                                    Zero\n'
        '                                }\n'
        '                            }, \n'
        '                            Package (0x02)\n'
        '                            {\n'
        '                                "TLMMGPIO", \n'
        '                                Package (0x06)\n'
        '                                {\n'
        '                                    0x28, \n'
        '                                    One, \n'
        '                                    Zero, \n'
        '                                    One, \n'
        '                                    Zero, \n'
        '                                    Zero\n'
        '                                }\n'
        '                            }, \n'
        '                            Package (0x02)\n'
        '                            {\n'
        '                                "PMICGPIO", \n'
        '                                Package (0x08)\n'
        '                                {\n'
        '                                    "IOCTL_PM_GPIO_CONFIG_DIGITAL_OUTPUT", \n'
        '                                    Zero, \n'
        '                                    0x0B, \n'
        '                                    Zero, \n'
        '                                    One, \n'
        '                                    One, \n'
        '                                    One, \n'
        '                                    Zero\n'
        '                                }\n'
        '                            }\n'
        '                        },'
    )
    assert pep_audd_anchor in dsl, "PEP0 AUDD FSTATE 0 anchor not found!"
    dsl = dsl.replace(pep_audd_anchor, pep_audd_new, 1)
    print("Patched PEP0 AUDD FSTATE 0: ES9218P Low Power Bypass (LDO19A + PMI8998_GPIO2=L + TLMM_GPIO40=H + PM8998_GPIO12=H)")

    # 3d. Add Device (IC11) (qupv3_se10_i2c, 0x00A88000, IRQ 0x0183) + Device (AMP0) (GTFA9872 @ 0x34)
    ic15_pos = dsl.find("Device (IC15)")
    assert ic15_pos != -1, "Device (IC15) not found"
    ic15_open = dsl.find("{", ic15_pos)
    ic15_close = find_matching_brace(dsl, ic15_open)
    ic11_and_amp0 = """

        Device (IC11)
        {
            Name (_HID, "QCOM0220")  // _HID: Hardware ID
            Alias (PSUB, _SUB)
            Name (_UID, 0x0B)  // _UID: Unique ID
            Name (_DEP, Package (0x02)  // _DEP: Dependencies
            {
                PEP0,
                QGP1
            })
            Name (_CCA, Zero)  // _CCA: Cache Coherency Attribute
            Method (_CRS, 0, NotSerialized)  // _CRS: Current Resource Settings
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite,
                        0x00A88000,         // Address Base
                        0x00004000,         // Address Length
                        )
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, )
                    {
                        0x00000183,
                    }
                })
                Return (RBUF) /* \\_SB_.IC11._CRS.RBUF */
            }
        }

        Device (AMP0)
        {
            Name (_HID, "GTFA9872")  // NXP TFA9872 Boombox Smart Amp (LG G7)
            Alias (PSUB, _SUB)
            Name (_UID, Zero)
            Name (_DEP, Package (0x02)
            {
                IC11,
                PEP0
            })
            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    I2cSerialBus (0x0034, ControllerInitiated, 0x00061A80,
                        AddressingMode7Bit, "\\\\_SB.IC11",
                        0x00, ResourceConsumer, , )
                })
                Return (RBUF)
            }
        }"""
    dsl = dsl[: ic15_close + 1] + ic11_and_amp0 + dsl[ic15_close + 1 :]
    print("Added Device (IC11) (QUPV3 SE10 I2C) + Device (AMP0) (GTFA9872 @ 0x34)")

    # 3e. Clone \_SB.IC15 PEP0 entry in BSRC -> \_SB.IC11 (wrap1_s2_clk, GPIO 55/56 func 1)
    ic15_pep_idx = dsl.find('"\\\\_SB.IC15"')
    assert ic15_pep_idx != -1, "PEP0 \\_SB.IC15 not found"
    ic15_pkg_start = dsl.rfind("Package", 0, ic15_pep_idx)
    ic15_pkg_open = dsl.find("{", ic15_pkg_start)
    ic15_pkg_close = find_matching_brace(dsl, ic15_pkg_open)
    ic15_pkg = dsl[ic15_pkg_start : ic15_pkg_close + 1]
    ic11_pkg = ic15_pkg.replace('"\\\\_SB.IC15"', '"\\\\_SB.IC11"')
    ic11_pkg = ic11_pkg.replace('"gcc_qupv3_wrap1_s6_clk"', '"gcc_qupv3_wrap1_s2_clk"')
    # D0 active: GPIO 0x21/0x22 func 0x02 -> GPIO 0x37 (55) / 0x38 (56) func One (qup10), bias-disable (0)
    ic11_pkg = re.sub(r"0x21(\s*,\s*One\s*,\s*)0x02", r"0x37\1One", ic11_pkg)
    ic11_pkg = re.sub(r"0x22(\s*,\s*One\s*,\s*)0x02", r"0x38\1One", ic11_pkg)
    # D3 sleep: GPIO 0x21/0x22 -> 0x37/0x38
    ic11_pkg = ic11_pkg.replace("0x21,", "0x37,").replace("0x22,", "0x38,")
    assert "0x37" in ic11_pkg and "0x38" in ic11_pkg and "gcc_qupv3_wrap1_s2_clk" in ic11_pkg, "IC11 PEP clone failed!"
    dsl = dsl[: ic15_pkg_close + 1] + ", \n                " + ic11_pkg + dsl[ic15_pkg_close + 1 :]
    bsrc_hdr = "Name (BSRC, Package (0x0B)"
    assert bsrc_hdr in dsl, "BSRC Package (0x0B) not found!"
    dsl = dsl.replace(bsrc_hdr, "Name (BSRC, Package (0x0C)", 1)
    print("Added \\_SB.IC11 PEP0 entry to BSRC (0x0B -> 0x0C)")

    # 3f. Fill PEP0 AUDD COMPONENT 0x0D (QUAD MI2S Rx for DeviceID 0x49 -> TFA9872):
    # GPIO 61 (0x3D SD1), 58 (0x3A SCLK), 59 (0x3B WS), 57 (0x39 MCLK) -> func 1 (qua_mi2s), drive 8mA (0x03)
    comp0d_anchor = (
        '                    Package (0x04)\n'
        '                    {\n'
        '                        "COMPONENT", \n'
        '                        0x0D, \n'
        '                        Package (0x02)\n'
        '                        {\n'
        '                            "FSTATE", \n'
        '                            Zero\n'
        '                        }, \n'
        '\n'
        '                        Package (0x02)\n'
        '                        {\n'
        '                            "FSTATE", \n'
        '                            One\n'
        '                        }\n'
        '                    },'
    )
    comp0d_new = (
        '                    Package (0x04)\n'
        '                    {\n'
        '                        "COMPONENT", \n'
        '                        0x0D, \n'
        '                        Package (0x06)\n'
        '                        {\n'
        '                            "FSTATE", \n'
        '                            Zero, \n'
        '                            Package (0x02) { "TLMMGPIO", Package (0x06) { 0x3D, One, One, One, Zero, 0x03 } }, \n'
        '                            Package (0x02) { "TLMMGPIO", Package (0x06) { 0x3A, One, One, One, Zero, 0x03 } }, \n'
        '                            Package (0x02) { "TLMMGPIO", Package (0x06) { 0x3B, One, One, One, Zero, 0x03 } }, \n'
        '                            Package (0x02) { "TLMMGPIO", Package (0x06) { 0x39, One, One, One, Zero, 0x03 } }\n'
        '                        }, \n'
        '\n'
        '                        Package (0x06)\n'
        '                        {\n'
        '                            "FSTATE", \n'
        '                            One, \n'
        '                            Package (0x02) { "TLMMGPIO", Package (0x06) { 0x3D, Zero, Zero, Zero, One, Zero } }, \n'
        '                            Package (0x02) { "TLMMGPIO", Package (0x06) { 0x3A, Zero, Zero, Zero, One, Zero } }, \n'
        '                            Package (0x02) { "TLMMGPIO", Package (0x06) { 0x3B, Zero, Zero, Zero, One, Zero } }, \n'
        '                            Package (0x02) { "TLMMGPIO", Package (0x06) { 0x39, Zero, Zero, Zero, One, Zero } }\n'
        '                        }\n'
        '                    },'
    )
    # Scope replacement strictly inside AUDD PEP0 block so we don't touch any other device's COMPONENT 0x0D!
    audd_pep_s = dsl.find('"\\\\_SB.ADSP.SLM1.ADCM.AUDD"')
    audd_pep_e = dsl.find('"\\\\_SB.ADSP.SLM1.ADCM.AUDD.MBHC"', audd_pep_s)
    assert audd_pep_s != -1 and audd_pep_e != -1
    audd_pep_blk = dsl[audd_pep_s:audd_pep_e]
    assert comp0d_anchor in audd_pep_blk, "PEP0 AUDD COMPONENT 0x0D anchor not found!"
    audd_pep_blk = audd_pep_blk.replace(comp0d_anchor, comp0d_new, 1)
    dsl = dsl[:audd_pep_s] + audd_pep_blk + dsl[audd_pep_e:]
    print("Patched PEP0 AUDD COMPONENT 0x0D: QUAD MI2S Rx TLMMGPIO (GPIO 61, 58, 59, 57)")

    open(dsl_path, "w", encoding="utf-8").write(dsl)

    # 4. Update cust_touch.asl for SW49410 on SPI6 (CS0, 6MHz, Mode 0) + GPIO 31 IRQ + GPIO 32 Reset
    cust_touch = """//
// LG G7 ThinQ (judyln) SiliconWorks SW49410 SPI Touchscreen
//
Device (TSC1)
{
    Name (_HID, "LGSW1234")
    Alias (\\_SB.PSUB, _SUB)
    Name (_DEP, Package (0x03)
    {
        \\_SB.GIO0,
        \\_SB.SPI6,
        \\_SB.PEP0
    })
    Method (_CRS, 0, NotSerialized)
    {
        Name (RBUF, ResourceTemplate ()
        {
            SpiSerialBus (0x0000, PolarityLow, FourWireMode, 0x08,
                ControllerInitiated, 0x005B8D80, ClockPolarityLow,
                ClockPhaseFirst, "\\\\_SB.SPI6",
                0x00, ResourceConsumer, ,
                RawDataBuffer (0x07)
                {
                    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
                })
            GpioInt (Edge, ActiveLow, Exclusive, PullUp, 0x0000,
                "\\\\_SB.GIO0", 0x00, ResourceConsumer, ,
                )
                {
                    0x001F
                }
            GpioIo (Exclusive, PullNone, 0x0000, 0x0000, IoRestrictionOutputOnly,
                "\\\\_SB.GIO0", 0x00, ResourceConsumer, ,
                )
                {
                    0x0020
                }
        })
        Return (RBUF)
    }

    Name (PGID, Buffer (0x0A)
    {
        "\\\\_SB.TSC1"
    })
    Name (DBUF, Buffer (DBFL){})
    CreateByteField (DBUF, Zero, STAT)
    CreateByteField (DBUF, 0x02, DVAL)
    CreateField (DBUF, 0x18, 0xA0, DEID)
    Method (_S1D, 0, NotSerialized) { Return (0x03) }
    Method (_S2D, 0, NotSerialized) { Return (0x03) }
    Method (_S3D, 0, NotSerialized) { Return (0x03) }
    Method (_PS0, 0, NotSerialized)
    {
        DEID = Buffer (ESNL){}
        DVAL = Zero
        DEID = PGID
        If (\\_SB.ABD.AVBL)
        {
            \\_SB.PEP0.FLD0 = DBUF
        }
    }
    Method (_PS3, 0, NotSerialized)
    {
        DEID = Buffer (ESNL){}
        DVAL = 0x03
        DEID = PGID
        If (\\_SB.ABD.AVBL)
        {
            \\_SB.PEP0.FLD0 = DBUF
        }
    }
}
"""
    open(os.path.join(work, "cust_touch.asl"), "w", encoding="utf-8").write(cust_touch)

    # 5. Bump post-reset delay in cust_touch_resources.asl to 90ms
    ctr_path = os.path.join(work, "cust_touch_resources.asl")
    ctr = open(ctr_path, encoding="utf-8", errors="replace").read()
    ctr = ctr.replace("20000,  // 200 Milsec delay", "90000,  // 90ms SW49410 reset delay")
    open(ctr_path, "w", encoding="utf-8").write(ctr)

    # 6. Compile with iasl
    res = subprocess.run(["iasl", "-ve", "DSDT.dsl"], cwd=work, capture_output=True, text=True)
    print(res.stdout[-3000:])
    print(res.stderr[-2000:])
    if res.returncode != 0:
        raise SystemExit(res.returncode)

    aml_path = os.path.join(work, "DSDT.aml")
    aml = open(aml_path, "rb").read()
    print(f"Compiled DSDT.aml size: {len(aml)} bytes")

    checks = [
        (b"SOID", 4), (b"SIDV", 4), (b"SVMJ", 2), (b"SVMI", 2),
        (b"SDFE", 2), (b"SIDM", 2), (b"SOSN", 8), (b"PLST", 4),
        (b"RMTB", 4), (b"RMTX", 4), (b"RFMB", 4), (b"RFMS", 4),
        (b"RFAB", 4), (b"RFAS", 4), (b"TPMA", 4), (b"TDTV", 4),
        (b"TCMA", 4), (b"TCML", 4), (b"SOSI", 8), (b"SIDS", 16),
    ]
    prefix_len = {0x0A: 1, 0x0B: 2, 0x0C: 4, 0x0E: 8}
    for name, req_len in checks:
        idx = aml.find(b"\x08" + name)
        assert idx != -1, f"Missing Name {name}"
        pfx = aml[idx + 5]
        avail = (aml.find(b"\x00", idx + 6) - (idx + 6) + 1) if pfx == 0x0D else prefix_len.get(pfx, 0)
        assert avail >= req_len, f"OVERFLOW on {name.decode()}: avail={avail} < req={req_len}"
    for tok in (b"UFS0", b"SPI6", b"LGSW1234", b"gcc_qupv3_wrap0_s5_clk", b"AUDD\\QCOM0277", b"AUDD\\QCOM0262", b"IC11", b"GTFA9872", b"gcc_qupv3_wrap1_s2_clk"):
        assert tok in aml, f"Missing {tok} in compiled DSDT.aml!"
    # Verify both TSC1 (\_SB.SPI6) and AUDD (\_SB.SPI9) SpiSerialBus descriptors have RevisionId == 0x01
    for label, target in (("TSC1", b"\\_SB.SPI6\x00"), ("AUDD", b"\\_SB.SPI9\x00")):
        pos = aml.rfind(target)
        assert pos != -1, f"Missing {target!r} resource source string in DSDT.aml"
        chunk = aml[pos - 36 : pos + 12]
        tag_off = chunk.find(b"\x8e")
        assert tag_off != -1, f"Missing 0x8E SpiSerialBus tag before {target!r}: {chunk.hex()}"
        d = chunk[tag_off:]
        rev_id, res_idx, bus_type, type_rev = d[3], d[4], d[5], d[9]
        type_data_len = d[10] | (d[11] << 8)
        print(f"{label} SpiSerialBus: Tag=0x{d[0]:02x} RevId=0x{rev_id:02x} ResSrcIdx=0x{res_idx:02x} BusType=0x{bus_type:02x} TypeRev=0x{type_rev:02x} TypeDataLen=0x{type_data_len:04x}")
        assert (rev_id, res_idx, bus_type, type_rev, type_data_len) == (1, 0, 2, 1, 16), f"{label} SpiSerialBus descriptor mismatch for qcspi850!"
    print("ALL ASSERTIONS PASSED!")

    dst = os.path.join(edk2_dir, "Platform/LG/sdm845/AcpiTables/judyln/DSDT.aml")
    shutil.copy2(aml_path, dst)
    print(f"Copied compiled DSDT.aml -> {dst}")

if __name__ == "__main__":
    main()