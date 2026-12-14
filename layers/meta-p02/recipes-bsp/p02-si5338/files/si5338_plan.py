#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ANADOLOGIC
"""
si5338_plan.py - frequency plan and register map for the Si5338 clock generator
on the Enclustra Mercury+ ST1 base board (SFP+ reference clock).

The script follows the Skyworks reference manual step by step, computes every
divider and PLL parameter with exact fractions, checks the result, prints a
human-readable table and writes si5338_regs.h for the Linux tool p02-si5338.

References (page numbers are the PDF page numbers of these revisions):
  [RM]  Si5338 Reference Manual "Configuring the Si5338 without ClockBuilder Pro",
        Si5338-RM Rev 1.4 (Skyworks / Silicon Labs)
  [DS]  Si5338 data sheet Rev 1.6, August 29, 2021
  [ST1] Enclustra Mercury+ ST1 User Manual, Version 03 (16.02.2021), section 6.10

Default plan (both nodes, XU8-ST1 and XU1-ST1):
  IN3 = 100 MHz (oscillator Y801) -> P1 = 4 -> fPFD = 25 MHz
  MSN = 100 -> fVCO = 2500 MHz
  MS2 = MS3 = 16, R2 = R3 = 1 -> CLK2 = CLK3 = 156.25 MHz, LVDS
  CLK0, CLK1: powered down and disabled

Usage:
  python3 si5338_plan.py                    # default plan, writes si5338_regs.h here
  python3 si5338_plan.py --vddo 2.5         # LVDS from a 2.5 V VDDO (see SI5338.md)
  python3 si5338_plan.py --no-header        # compute and print only

Standard library only (Python 3.6+).
"""

import argparse
import math
import os
import sys
from fractions import Fraction as F

MHZ = 1000000

# ---------------------------------------------------------------------------------
# Device limits (all from the manuals, see the reference after each value)
# ---------------------------------------------------------------------------------
FPFD_MIN = 5 * MHZ          # [RM] Figure 3, p. 8: 5 MHz <= fpfd <= 40 MHz
FPFD_MAX = 40 * MHZ         # [RM] Figure 3, p. 8 and section 3.1 step 1, p. 6
FVCO_MIN = 2200 * MHZ       # [RM] Figure 3, p. 8 and section 3.1.1, p. 6
FVCO_MAX = 2840 * MHZ
FVCO_TARGET = 2500 * MHZ    # [RM] 3.1.2 rule 3, p. 7: prefer fvco close to 2.5 GHz
MS_OUT_MIN = 5 * MHZ        # [RM] 3.1 step 2, p. 6: MultiSynth output >= 5 MHz
MS_A_MIN, MS_A_MAX = 8, 567  # [RM] Equation 1, p. 9 (a = 4, 6 only in MSx_HS mode, unused)
P1_MAX = (1 << 18) - 1      # 18-bit field, [RM] Figures 4/5, pp. 10-11
P23_MAX = (1 << 30) - 1     # 30-bit fields, [RM] Equation 1, p. 9
FOUT_MAX_PART = 350 * MHZ   # Si5338B: 0.16 to 350 MHz, [DS] ordering guide p. 42
FOUT_MAX_HCSL = 250 * MHZ   # [DS] Table 6, p. 8

# Input pins: frequency range, P1DIV_IN code and which LOS bit of reg 218 watches it
INPUTS = {
    # name: (fmin, fmax, P1DIV_IN[4:0], description)
    # IN3 single-ended, DC coupled: 5..200 MHz [DS] Table 6 p. 8; P1DIV_IN = 01010b [RM] Fig. 7 p. 13
    "in3": (5 * MHZ, 200 * MHZ, 0b01010, "IN3 single-ended"),
    # IN1/IN2 differential, AC coupled: 5..710 MHz [DS] Table 6 p. 8; P1DIV_IN = 00000b
    "in12": (5 * MHZ, 710 * MHZ, 0b00000, "IN1/IN2 differential"),
}

P_DIVIDERS = [1, 2, 4, 8, 16, 32]   # P1DIV / RxDIV codes 000..101 [RM] Fig. 7 p. 13, Fig. 18 p. 27

# Output driver formats: DRVx_FMT code [RM] Fig. 11 p. 22 and allowed VDDO with
# DRVx_TRIM [RM] Fig. 13 p. 23 (VDDO restrictions: [RM] Register 35 p. 65)
FORMATS = {
    "lvds":   (0b110, {"3.3": 0b00011, "2.5": 0b00100, "1.8": 0b00100}),
    "lvpecl": (0b100, {"3.3": 0b01111, "2.5": 0b10000}),            # not 1.8 V
    "hcsl":   (0b111, {"3.3": 0b00111, "2.5": 0b00111, "1.8": 0b00111}),
    "cml":    (0b101, {"3.3": 0b01000, "2.5": 0b01001}),            # [RM] 9.1 p. 22
}
VDDO_CODE = {"3.3": 0b00, "2.5": 0b01, "1.8": 0b10}   # [RM] Fig. 12 p. 23, Register 35
DISST_CODE = {"hiz": 0b00, "low": 0b01, "high": 0b10}  # [RM] Fig. 15 p. 24 (11 = always on: not offered)

# Status bits of register 218 [RM] Register 218 p. 139, [DS] Figure 10 p. 24
ST_PLL_LOL, ST_LOS_FDBK, ST_LOS_CLKIN, ST_SYS_CAL = 0x10, 0x08, 0x04, 0x01


def table1_masks():
    """Write-allowed masks of [RM] Table 1, pp. 30-41 (address 0..350)."""
    m = {a: 0xFF for a in range(351)}

    def zero(lo, hi):
        for a in range(lo, hi + 1):
            m[a] = 0x00

    zero(0, 5)
    m[6] = 0x1D
    zero(7, 26)
    m[27] = 0x80
    for a in range(36, 40):
        m[a] = 0x1F
    m[41], m[42] = 0x7F, 0x3F
    zero(43, 44)
    m[52], m[62], m[63], m[73] = 0x7F, 0x3F, 0x7F, 0x3F
    m[74], m[84], m[85], m[95] = 0x7F, 0x3F, 0x7F, 0x3F
    m[96] = 0x00
    m[106], m[108], m[112] = 0xBF, 0x7F, 0x7F
    m[129] = m[130] = 0x0F
    zero(145, 151)
    m[158] = m[159] = m[181] = m[203] = 0x0F
    zero(218, 225)
    m[226] = 0x04
    zero(227, 229)
    zero(231, 240)
    m[242] = 0x02
    zero(243, 245)
    zero(247, 254)
    zero(256, 286)
    m[299] = 0x0F
    zero(300, 302)
    m[315] = 0x0F
    zero(316, 318)
    m[331] = 0x0F
    zero(332, 334)
    m[347] = 0x0F
    zero(348, 350)
    return m


TABLE1 = table1_masks()

# Bits that [RM] 10.2 "Miscellaneous Register Writes" (p. 28) requires to be written
# even though Table 1 does not list them as write-allowed.
MISC_EXTRA_BITS = {6: 0xE2}   # 6[7:5] = 000b and 6[1] = 0b

# Registers the tool must never write (Table 1 mask 0x00: device ID / NVM code,
# reserved, status, FCAL read-back, factory/test space) plus register 27 (I2C
# address; "writing them is not supported", [RM] Register 27 p. 57).
BLOCKED = sorted([a for a in range(351) if TABLE1[a] == 0x00] + [27])


def round_half_up(x):
    """ROUND() of the manual for a positive Fraction."""
    assert x >= 0
    return math.floor(x + F(1, 2))


def fmt_hz(f):
    return "%.6f MHz" % (float(f) / MHZ)


class MultiSynth:
    """a + b/c divider and its P1/P2/P3 encoding, [RM] Equation 1, p. 9."""

    def __init__(self, name, ratio):
        self.name = name
        self.ratio = F(ratio)
        a = self.ratio.numerator // self.ratio.denominator
        frac = self.ratio - a
        b, c = frac.numerator, frac.denominator          # integer: b = 0, c = 1 (note in Eq. 1)
        assert MS_A_MIN <= a <= MS_A_MAX, "%s: a = %d outside %d..%d" % (name, a, MS_A_MIN, MS_A_MAX)
        assert b <= P23_MAX and 1 <= c <= P23_MAX, "%s: b/c does not fit 30 bits" % name
        self.a, self.b, self.c = a, b, c
        self.p1 = ((a * c + b) * 128) // c - 512
        self.p2 = (b * 128) % c
        self.p3 = c
        assert 0 <= self.p1 <= P1_MAX, "%s: P1 does not fit 18 bits" % name
        assert 0 <= self.p2 <= P23_MAX and 1 <= self.p3 <= P23_MAX
        # decode back: ((P1 + 512) + P2/P3) / 128 must give the ratio exactly
        assert (F(self.p1 + 512) + F(self.p2, self.p3)) / 128 == self.ratio, name

    def regbytes(self):
        """10 register bytes in the layout of [RM] Figures 4/5 (base+0 .. base+9)."""
        p1, p2, p3 = self.p1, self.p2, self.p3
        return [p1 & 0xFF, (p1 >> 8) & 0xFF, ((p2 & 0x3F) << 2) | ((p1 >> 16) & 0x03),
                (p2 >> 6) & 0xFF, (p2 >> 14) & 0xFF, (p2 >> 22) & 0xFF,
                p3 & 0xFF, (p3 >> 8) & 0xFF, (p3 >> 16) & 0xFF, (p3 >> 24) & 0x3F]

    def describe(self):
        if self.b == 0:
            return "%d" % self.a
        return "%d + %d/%d" % (self.a, self.b, self.c)


def decode_ms(regs, base):
    """Independent decoder: P1/P2/P3 from register bytes back to the ratio."""
    r = [regs[base + i][0] for i in range(10)]
    p1 = r[0] | (r[1] << 8) | ((r[2] & 0x03) << 16)
    p2 = (r[2] >> 2) | (r[3] << 6) | (r[4] << 14) | (r[5] << 22)
    p3 = r[6] | (r[7] << 8) | (r[8] << 16) | ((r[9] & 0x3F) << 24)
    return (F(p1 + 512) + F(p2, p3)) / 128


class Plan:
    def __init__(self, args):
        self.args = args
        self.notes = []
        self.fin = F(args.fin)
        self.input = args.input
        self.outputs = parse_outputs(args.out)                  # {clk: Fraction Hz}
        self.vddo = parse_vddo(args.vddo, args.vddo_clk)        # {clk: "3.3"/...}
        self.fmt = args.format
        self.disst = args.disst
        self.compute()
        self.build_registers()
        self.check()

    # -- frequency plan ---------------------------------------------------------
    def compute(self):
        fmin, fmax, _, desc = INPUTS[self.input]
        assert fmin <= self.fin <= fmax, "input %s out of range for %s" % (fmt_hz(self.fin), desc)

        # [RM] 3.1 step 1, p. 6: lowest P1 that brings the input to 40 MHz or less
        self.p1div = next(p for p in P_DIVIDERS if self.fin / p <= FPFD_MAX)
        self.fpfd = self.fin / self.p1div
        assert FPFD_MIN <= self.fpfd <= FPFD_MAX, "fPFD %s out of range" % fmt_hz(self.fpfd)

        fmt_code, trims = FORMATS[self.fmt]
        for clk, f in self.outputs.items():
            assert 0 < f <= FOUT_MAX_PART, "CLK%d: %s above the Si5338B limit" % (clk, fmt_hz(f))
            if self.fmt == "hcsl":
                assert f <= FOUT_MAX_HCSL, "CLK%d: HCSL limited to 250 MHz" % clk
        for clk in range(4):
            assert self.vddo[clk] in trims, \
                "format %s is not allowed at VDDO %s V (CLK%d)" % (self.fmt, self.vddo[clk], clk)

        # [RM] 3.1 step 2, p. 6: R divider so that the MultiSynth output is >= 5 MHz
        self.rdiv = {}
        for clk, f in self.outputs.items():
            self.rdiv[clk] = next(r for r in P_DIVIDERS if f * r >= MS_OUT_MIN)

        if not self.outputs:
            raise SystemExit("no output enabled")
        ref = self.args.ref if self.args.ref is not None else min(self.outputs)
        assert ref in self.outputs, "reference output CLK%d is not enabled" % ref
        f_ms_ref = self.outputs[ref] * self.rdiv[ref]

        if self.args.fvco is not None:
            candidates = [F(self.args.fvco)]
        else:
            # [RM] 3.1 step 4, p. 6: even integer dividers 4..568 for the highest
            # performance output, keep the fvco values that are in range
            candidates = [f_ms_ref * d for d in range(4, 569, 2)
                          if FVCO_MIN <= f_ms_ref * d <= FVCO_MAX]
        plans = []
        for fvco in candidates:
            try:
                msn = MultiSynth("MSN", fvco / self.fpfd)
                ms = {clk: MultiSynth("MS%d" % clk, fvco / (f * self.rdiv[clk]))
                      for clk, f in self.outputs.items()}
            except AssertionError:
                continue
            # [RM] 3.1.2, p. 7: integer MSn, integer MSx, fvco close to 2.5 GHz
            key = (msn.b != 0, sum(1 for m in ms.values() if m.b != 0), abs(fvco - FVCO_TARGET))
            plans.append((key, fvco, msn, ms))
        assert plans, "no valid VCO frequency found"
        plans.sort(key=lambda p: p[0])
        _, self.fvco, self.msn, self.ms = plans[0]
        self.candidates = [(float(p[1]) / MHZ, p[2].describe()) for p in plans]
        self.ref = ref

        # Unused MultiSynths are powered down; they still get a valid divider
        # (the reference output's) so that every byte is written ([RM] p. 9).
        for clk in range(4):
            if clk not in self.ms:
                self.ms[clk] = MultiSynth("MS%d" % clk, self.ms[ref].ratio)

        # -- PLL parameters, [RM] section 5 "Configuring PLL Parameters", Figure 9, p. 15
        if self.fpfd >= 15 * MHZ:
            self.K, self.rsel, self.bwsel = 925, 0b00, 0b00
        elif self.fpfd >= 8 * MHZ:
            self.K, self.rsel, self.bwsel = 325, 0b01, 0b01
        else:
            self.K, self.rsel, self.bwsel = 185, 0b11, 0b10
        # The figure gives "fvco > 2.425 GHz" and "fvco < 2.425 GHz"; exactly
        # 2.425 GHz is not defined, so refuse it instead of guessing.
        assert self.fvco != 2425 * MHZ, "fvco = 2.425 GHz is not covered by RM Figure 9"
        if self.fvco > 2425 * MHZ:
            self.Q, self.vco_gain = 3, 0b000
        else:
            self.Q, self.vco_gain = 4, 0b001
        fvco_mhz = self.fvco / MHZ
        fpfd_mhz = self.fpfd / MHZ
        self.kphi_exact = F(self.K, 533 * self.Q) * (fvco_mhz / fpfd_mhz) * (F(2500) / fvco_mhz) ** 3
        self.kphi = round_half_up(self.kphi_exact)
        assert 1 <= self.kphi <= 127, "PLL_KPHI %d outside 1..127" % self.kphi
        self.mscal_exact = F(-667, 100) * (fvco_mhz / 1000) + F(2067, 100)
        self.mscal = round_half_up(self.mscal_exact)
        assert 0 <= self.mscal <= 63, "MSCAL %d does not fit 6 bits" % self.mscal
        self.ms_pec = 0b111                                    # [RM] Fig. 9 / Register 51

        # Exact output frequencies (Figure 3: fout = fin / P1 * MSn / MSx / Rx)
        self.fout_calc = {clk: self.fin / self.p1div * self.msn.ratio / self.ms[clk].ratio / self.rdiv[clk]
                          for clk in self.outputs}

    # -- register map -------------------------------------------------------------
    def put(self, addr, value, why, mask=None):
        if mask is None:
            mask = TABLE1[addr] | MISC_EXTRA_BITS.get(addr, 0)
        assert addr not in self.regs, "register %d set twice" % addr
        assert 0 <= value <= 0xFF and 0 < mask <= 0xFF
        self.regs[addr] = (value, mask, why)

    def build_registers(self):
        self.regs = {}
        fmt_code, trims = FORMATS[self.fmt]
        en = self.outputs

        # Interrupt masks: mask LOS_FDBK (no feedback input), keep LOL / LOS_CLKIN /
        # SYS_CAL; bits 7:5 and 1 = 0 ([RM] 10.2 p. 28, Register 6 p. 56)
        self.put(6, ST_LOS_FDBK, "INT masks: LOS_FDBK masked; 6[7:5]=000, 6[1]=0 (RM 10.2)")

        # Input muxes, [RM] 4.1/4.2 Figures 7/8 pp. 13-14, Registers 28-30 pp. 58-60
        p1div_in = INPUTS[self.input][2]
        p1div_code = P_DIVIDERS.index(self.p1div)
        p2div_in = 0b100                       # no clock to P2 (no feedback input)
        pfd_in_ref = 0b010                     # p1div_out
        pfd_in_fb = 0b101                      # noclk (internal feedback, 48[7] = 0)
        self.put(28, ((p2div_in & 1) << 5) | ((p1div_in & 0x7) << 2) | 0b00,
                 "28[7:6]=00, P2DIV_IN[0]=0, P1DIV_IN[2:0]=%s, XTAL_FREQ=00 (unused)"
                 % format(p1div_in & 7, "03b"))
        self.put(29, (pfd_in_ref << 5) | ((p1div_in >> 3) << 3) | p1div_code,
                 "PFD_IN_REF=p1div_out, P1DIV_IN[4:3]=%s, P1DIV=/%d"
                 % (format(p1div_in >> 3, "02b"), self.p1div))
        self.put(30, (pfd_in_fb << 5) | ((p2div_in >> 1) << 3) | 0b000,
                 "PFD_IN_FB=noclk, P2DIV_IN[2:1]=10 (no clock), P2DIV=/1")

        # R divider input, R divider, power-down, [RM] 9.4/9.8/9.9, Registers 31-34
        for clk in range(4):
            if clk in en:
                rcode = P_DIVIDERS.index(self.rdiv[clk])
                self.put(31 + clk, (0b110 << 5) | (rcode << 2) | 0b00,
                         "CLK%d: R%dDIV_IN=MS%d, R%d=/%d, MS%d_PDN=0, DRV%d_PDN=0"
                         % (clk, clk, clk, clk, self.rdiv[clk], clk, clk))
            else:
                self.put(31 + clk, (0b111 << 5) | (0b000 << 2) | 0b11,
                         "CLK%d: R%dDIV_IN=no clock, MS%d_PDN=1, DRV%d_PDN=1 (unused)"
                         % (clk, clk, clk, clk))

        # VDDO setting, [RM] 9.2 Figure 12 p. 23, Register 35 p. 65
        v = 0
        for clk in range(4):
            v |= VDDO_CODE[self.vddo[clk]] << (2 * clk)
        self.put(35, v, "DRVx_VDDO: " + ", ".join("CLK%d %s V" % (c, self.vddo[c]) for c in range(4)))

        # Output format, no inversion, [RM] 9.1/9.7, Registers 36-39
        for clk in range(4):
            self.put(36 + clk, (0b00 << 3) | fmt_code,
                     "DRV%d_INV=00, DRV%d_FMT=%s" % (clk, clk, self.fmt.upper()))

        # Driver trim, [RM] 9.3 Figure 13 p. 23, Registers 40-42
        t = [trims[self.vddo[clk]] for clk in range(4)]
        self.put(40, ((t[1] & 0x7) << 5) | t[0], "DRV1_TRIM[2:0], DRV0_TRIM=%s" % format(t[0], "05b"))
        self.put(41, (t[2] << 2) | (t[1] >> 3), "DRV2_TRIM=%s, DRV1_TRIM[4:3]" % format(t[2], "05b"))
        self.put(42, 0x20 | t[3], "42[5]=1 (RM 10.2), DRV3_TRIM=%s" % format(t[3], "05b"))

        # FCAL override registers: cleared here, filled from 235-237 after lock
        # (DS Figure 9). 47[7:2] = 000101b ([RM] 10.2, Register 47 p. 71)
        self.put(45, 0x00, "FCAL_OVRD[7:0] (overwritten after lock)")
        self.put(46, 0x00, "FCAL_OVRD[15:8] (overwritten after lock)")
        self.put(47, 0x14, "47[7:2]=000101b (RM 10.2), FCAL_OVRD[17:16]=0")

        # PLL, [RM] 5 Figure 9 p. 15, Registers 48-51
        self.put(48, (0 << 7) | self.kphi, "PFD_EXTFB=0 (internal FB), PLL_KPHI=%d" % self.kphi)
        self.put(49, (0 << 7) | (self.vco_gain << 4) | (self.rsel << 2) | self.bwsel,
                 "FCAL_OVRD_EN=0, VCO_GAIN=%s, RSEL=%s, BWSEL=%s"
                 % (format(self.vco_gain, "03b"), format(self.rsel, "02b"), format(self.bwsel, "02b")))
        self.put(50, (0b11 << 6) | self.mscal, "PLL_ENABLE=11, MSCAL=%d" % self.mscal)
        self.put(51, (0b0000 << 4) | self.ms_pec, "MSx_HS=0 (no /4, /6), MS_PEC=111")

        # MultiSynth 0..3: control register + P1/P2/P3, [RM] Figures 4/5, Registers 52-95
        ctrl = {0: 52, 1: 63, 2: 74, 3: 85}
        base = {0: 53, 1: 64, 2: 75, 3: 86}
        for clk in range(4):
            self.put(ctrl[clk], 0x10, "MS%d: FIDCT=00, FIDDIS=1, SSMODE=00, PHIDCT=00" % clk)
            ms = self.ms[clk]
            names = ["P1[7:0]", "P1[15:8]", "P2[5:0],P1[17:16]", "P2[13:6]", "P2[21:14]",
                     "P2[29:22]", "P3[7:0]", "P3[15:8]", "P3[23:16]", "P3[29:24]"]
            for i, b in enumerate(ms.regbytes()):
                self.put(base[clk] + i, b, "MS%d_%s (MS%d = %s)" % (clk, names[i], clk, ms.describe()))

        # Feedback MultiSynth MSN, registers 97-106; 106[7] = 1 ([RM] 10.2)
        names = ["P1[7:0]", "P1[15:8]", "P2[5:0],P1[17:16]", "P2[13:6]", "P2[21:14]",
                 "P2[29:22]", "P3[7:0]", "P3[15:8]", "P3[23:16]", "P3[29:24]"]
        for i, b in enumerate(self.msn.regbytes()):
            extra = 0x80 if i == 9 else 0
            self.put(97 + i, b | extra, "MSN_%s (MSN = %s)%s"
                     % (names[i], self.msn.describe(), ", 106[7]=1 (RM 10.2)" if i == 9 else ""))

        # Phase offset / step = 0, output state when disabled, [RM] 7, 9.6, Registers 107-122
        dis = DISST_CODE[self.disst]
        for clk in range(4):
            b = 107 + 4 * clk
            self.put(b + 0, 0x00, "MS%d_PHOFF[7:0] = 0" % clk)
            self.put(b + 1, 0x80 if clk == 2 else 0x00,
                     "MS%d_PHOFF[14:8] = 0%s" % (clk, ", 116[7]=1 (RM 10.2)" if clk == 2 else ""))
            self.put(b + 2, 0x00, "MS%d_PHSTEP[7:0] = 0" % clk)
            self.put(b + 3, dis << 6, "CLK%d_DISST=%s, MS%d_PHSTEP[13:8] = 0" % (clk, self.disst, clk))

        # Frequency inc/dec parameters (unused, FIDDIS = 1): all zero. Register 144[7]
        # is MS0_ALL ("use MultiSynth0 for all outputs", [RM] Register 144 p. 116),
        # whose reset value is undefined: it must be written 0.
        fid_blocks = [(0, 123, 144), (1, 152, 173), (2, 174, 195), (3, 196, 217)]
        for ms_i, lo, hi in fid_blocks:
            for a in range(lo, hi + 1):
                why = "MS%d_FIDPx = 0 (inc/dec not used)" % ms_i
                if a == 144:
                    why = "MS0_ALL=0, MS0_FIDP3[62:56] = 0"
                self.put(a, 0x00, why)

        # Clock of the inc/dec state machine off ([RM] Register 242 p. 142)
        self.put(242, 0x02, "DCLK_DIS=1 (frequency inc/dec not used)")

        # Spread spectrum parameters, page 1 (registers 287-347). Spread spectrum is
        # off (MSx_SSMODE = 00 above); write the documented reset values of
        # [RM] Registers 287-347 (pp. 144-161): SSUPP2=0, SSUPP3=1, SSUPP1=0,
        # SSUDP1=0x319, SSDNP2=0, SSDNP3=1, SSDNP1=0 (see SI5338.md about reg 299).
        ss = [0x00, 0x00, 0x01, 0x00, 0x00, 0x90, 0x31, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00]
        ss_names = ["SSUPP2[7:0]", "SSUPP2[14:8]", "SSUPP3[7:0]", "SSUPP3[14:8]", "SSUPP1[7:0]",
                    "SSUDP1[3:0],SSUPP1[11:8]", "SSUDP1[11:4]", "SSDNP2[7:0]", "SSDNP2[14:8]",
                    "SSDNP3[7:0]", "SSDNP3[14:8]", "SSDNP1[7:0]", "SSDNP1[11:8]"]
        for ms_i, lo in enumerate([287, 303, 319, 335]):
            for i, b in enumerate(ss):
                self.put(lo + i, b, "MS%d_%s (SSC off, reset value)" % (ms_i, ss_names[i]))

        # Registers used by the programming procedure (not part of the map)
        unused_oeb = sum(1 << clk for clk in range(4) if clk not in en)
        self.reg230_program = 0x10 | unused_oeb     # OEB_ALL = 1 ([DS] Figure 9)
        self.reg230_final = unused_oeb              # OEB_ALL = 0, unused outputs disabled
        self.los_mask = ST_LOS_CLKIN                # input on IN1/2/3 -> LOS_CLKIN
        self.lock_mask = ST_PLL_LOL | ST_LOS_CLKIN | ST_SYS_CAL

    # -- self-checks ------------------------------------------------------------
    def check(self):
        assert FPFD_MIN <= self.fpfd <= FPFD_MAX
        assert FVCO_MIN <= self.fvco <= FVCO_MAX, "VCO %s out of range" % fmt_hz(self.fvco)
        assert self.fvco == self.fpfd * self.msn.ratio
        for clk, f in self.outputs.items():
            assert self.fout_calc[clk] == f, "CLK%d not exact" % clk
            f_ms = self.fvco / self.ms[clk].ratio
            assert MS_OUT_MIN <= f_ms <= self.fvco / 8, "CLK%d: MultiSynth output out of range" % clk
        for addr, (val, mask, _) in self.regs.items():
            assert addr not in BLOCKED, "blocked register %d in the map" % addr
            allowed = TABLE1[addr] | MISC_EXTRA_BITS.get(addr, 0)
            assert mask & ~allowed == 0, "register %d: mask 0x%02X not allowed" % (addr, mask)
            assert val & ~mask == 0, "register %d: value 0x%02X outside mask 0x%02X" % (addr, val, mask)
        # Required bit values of [RM] 10.2 p. 28
        r = self.regs
        assert (r[47][0] >> 2) == 0b000101
        assert r[106][0] & 0x80 and r[116][0] & 0x80 and r[42][0] & 0x20
        assert r[6][0] & 0xE2 == 0 and r[6][1] & 0xE2 == 0xE2
        assert r[28][0] & 0xC0 == 0
        assert r[144][0] & 0x80 == 0
        # Independent decode of the register bytes back to frequencies
        p1div = P_DIVIDERS[r[29][0] & 0x7]
        msn = decode_ms(r, 97)
        for clk, f in self.outputs.items():
            msx = decode_ms(r, {0: 53, 1: 64, 2: 75, 3: 86}[clk])
            rdiv = P_DIVIDERS[(r[31 + clk][0] >> 2) & 0x7]
            assert (r[31 + clk][0] >> 5) == 0b110 and (r[31 + clk][0] & 0x3) == 0
            assert self.fin / p1div * msn / msx / rdiv == f, "decoded CLK%d mismatch" % clk
        for clk in range(4):
            if clk not in self.outputs:
                assert r[31 + clk][0] & 0x3 == 0x3
        # Fields of the PLL registers decode back to the computed parameters
        assert r[48][0] & 0x7F == self.kphi and r[50][0] & 0x3F == self.mscal
        assert (r[49][0] >> 4) & 0x7 == self.vco_gain and r[51][0] & 0x7 == 0b111

    # -- output -----------------------------------------------------------------
    def summary_lines(self):
        L = []
        L.append("Si5338 frequency plan (Enclustra Mercury+ ST1, Si5338B-B-GMR at I2C 0x70)")
        L.append("  input        : %s, %s" % (INPUTS[self.input][3], fmt_hz(self.fin)))
        L.append("  P1           : /%d  -> fPFD = %s   (5..40 MHz, RM Fig. 3 p. 8)"
                 % (self.p1div, fmt_hz(self.fpfd)))
        L.append("  MSN          : %s (P1=%d P2=%d P3=%d) -> fVCO = %s   (2200..2840 MHz)"
                 % (self.msn.describe(), self.msn.p1, self.msn.p2, self.msn.p3, fmt_hz(self.fvco)))
        for clk in range(4):
            ms = self.ms[clk]
            if clk in self.outputs:
                L.append("  CLK%d         : MS%d = %s (P1=%d P2=%d P3=%d), R%d = /%d -> %s, %s, VDDO %s V"
                         % (clk, clk, ms.describe(), ms.p1, ms.p2, ms.p3, clk, self.rdiv[clk],
                            fmt_hz(self.fout_calc[clk]), self.fmt.upper(), self.vddo[clk]))
            else:
                L.append("  CLK%d         : powered down and disabled (MS%d = %s, unused)"
                         % (clk, clk, ms.describe()))
        L.append("  PLL          : K=%d Q=%d -> PLL_KPHI = round(%.4f) = %d, VCO_GAIN=%s, RSEL=%s, BWSEL=%s"
                 % (self.K, self.Q, float(self.kphi_exact), self.kphi, format(self.vco_gain, "03b"),
                    format(self.rsel, "02b"), format(self.bwsel, "02b")))
        L.append("                 MSCAL = round(%.4f) = %d, MS_PEC = 111"
                 % (float(self.mscal_exact), self.mscal))
        L.append("  disabled state of enabled outputs: %s" % self.disst)
        L.append("  reg 230      : %s during programming, %s after programming"
                 % ("0x%02X" % self.reg230_program, "0x%02X" % self.reg230_final))
        L.append("  lock check   : reg 218 & 0x%02X == 0 (input LOS: reg 218 & 0x%02X)"
                 % (self.lock_mask, self.los_mask))
        if len(self.candidates) > 1:
            L.append("  other valid VCO values (MHz, MSN): " +
                     ", ".join("%.3f (%s)" % c for c in self.candidates[1:6]))
        return L

    def print_table(self):
        for line in self.summary_lines():
            print(line)
        print()
        print("  addr  value  mask  write  meaning")
        for addr in sorted(self.regs):
            val, mask, why = self.regs[addr]
            mode = "W" if mask == 0xFF else "RMW"
            print("  %4d   0x%02X  0x%02X  %-5s  %s" % (addr, val, mask, mode, why))
        print("  %d registers (%d on page 1); blocked registers: %s"
              % (len(self.regs), sum(1 for a in self.regs if a >= 256), compress_ranges(BLOCKED)))

    def header_text(self, argv):
        out = []
        out.append("// SPDX-License-Identifier: MIT")
        out.append("// Copyright (c) 2026 ANADOLOGIC")
        out.append("/*")
        out.append(" * si5338_regs.h - generated by si5338_plan.py, do not edit by hand.")
        out.append(" * Command: %s" % " ".join(["si5338_plan.py"] + argv))
        out.append(" *")
        for line in self.summary_lines():
            out.append(" * " + line)
        out.append(" *")
        out.append(" * Entries are {address, value, mask} in write order. mask = write-allowed bits")
        out.append(" * (Si5338-RM Table 1, plus the bits required by Si5338-RM 10.2): 0xFF = plain")
        out.append(" * write, anything else = read-modify-write. Addresses >= 256 are on page 1")
        out.append(" * (PAGE_SEL, register 255). Registers 230, 241, 246, 45-47 and 49[7] are")
        out.append(" * handled by the programming procedure (Si5338 data sheet Figure 9).")
        out.append(" */")
        out.append("#ifndef SI5338_REGS_H")
        out.append("#define SI5338_REGS_H")
        out.append("")
        out.append("#include <stdint.h>")
        out.append("")
        out.append("#define SI5338_PLAN_FIN_HZ       %dULL" % int(self.fin))
        out.append("#define SI5338_PLAN_FPFD_HZ      %dULL" % int(self.fpfd))
        out.append("#define SI5338_PLAN_FVCO_HZ      %dULL" % int(self.fvco))
        out.append("#define SI5338_REG230_PROGRAM    0x%02X  /* OEB_ALL=1 while programming */" % self.reg230_program)
        out.append("#define SI5338_REG230_FINAL      0x%02X  /* OEB_ALL=0, unused outputs disabled */" % self.reg230_final)
        out.append("#define SI5338_LOS_MASK          0x%02X  /* reg 218 bits that must clear: input LOS */" % self.los_mask)
        out.append("#define SI5338_LOCK_MASK         0x%02X  /* reg 218: PLL_LOL | LOS_CLKIN | SYS_CAL */" % self.lock_mask)
        out.append("#define SI5338_USES_DOWNSPREAD   0     /* no MS_RESET step needed (DS Figure 9) */")
        out.append("")
        out.append("/* Planned output frequencies in Hz (0 = output powered down) */")
        fl = ", ".join("%dULL" % (int(self.fout_calc[c]) if c in self.outputs else 0) for c in range(4))
        out.append("static const unsigned long long si5338_plan_fout_hz[4] = { %s };" % fl)
        out.append("")
        out.append("struct si5338_reg {")
        out.append("    uint16_t addr;")
        out.append("    uint8_t  value;")
        out.append("    uint8_t  mask;")
        out.append("};")
        out.append("")
        out.append("#define SI5338_NUM_REGS %d" % len(self.regs))
        out.append("")
        out.append("static const struct si5338_reg si5338_regs[SI5338_NUM_REGS] = {")
        for addr in sorted(self.regs):
            val, mask, why = self.regs[addr]
            out.append("    { %3d, 0x%02X, 0x%02X },  /* %s */" % (addr, val, mask, why))
        out.append("};")
        out.append("")
        out.append("#endif /* SI5338_REGS_H */")
        return "\n".join(out) + "\n"


def compress_ranges(values):
    values = sorted(values)
    parts, start, prev = [], None, None
    for v in values:
        if start is None:
            start = prev = v
        elif v == prev + 1:
            prev = v
        else:
            parts.append("%d" % start if start == prev else "%d-%d" % (start, prev))
            start = prev = v
    if start is not None:
        parts.append("%d" % start if start == prev else "%d-%d" % (start, prev))
    return ", ".join(parts)


def parse_outputs(items):
    outs = {}
    for it in items:
        name, _, val = it.partition("=")
        name = name.strip().upper()
        assert name in ("CLK0", "CLK1", "CLK2", "CLK3") and val, "bad --out %r (use CLKn=HZ)" % it
        clk = int(name[3])
        assert clk not in outs, "CLK%d given twice" % clk
        outs[clk] = F(val.strip())
    return outs


def parse_vddo(default, overrides):
    v = {clk: default for clk in range(4)}
    for it in overrides or []:
        name, _, val = it.partition("=")
        name = name.strip().upper()
        assert name in ("CLK0", "CLK1", "CLK2", "CLK3") and val.strip() in VDDO_CODE, \
            "bad --vddo-clk %r (use CLKn=3.3|2.5|1.8)" % it
        v[int(name[3])] = val.strip()
    return v


def main(argv):
    if not __debug__:
        print("error: the self-checks use assert; run without python -O", file=sys.stderr)
        return 1
    ap = argparse.ArgumentParser(description="Si5338 frequency plan / register map generator (Mercury+ ST1)")
    ap.add_argument("--fin", default="100e6", help="input frequency in Hz (default 100e6, oscillator Y801)")
    ap.add_argument("--input", choices=sorted(INPUTS), default="in3", help="input pin (default in3)")
    ap.add_argument("--out", action="append", metavar="CLKn=HZ",
                    help="enabled output and frequency, repeatable (default CLK2=156.25e6 CLK3=156.25e6)")
    ap.add_argument("--ref", type=int, choices=range(4), default=None,
                    help="highest-performance output used to choose the VCO (default: lowest enabled)")
    ap.add_argument("--fvco", default=None, help="force the VCO frequency in Hz (default: automatic)")
    ap.add_argument("--format", choices=sorted(FORMATS), default="lvds", help="driver format (default lvds)")
    ap.add_argument("--vddo", choices=sorted(VDDO_CODE), default="3.3",
                    help="VDDO of all outputs in V (default 3.3; MUST match the ST1 schematic)")
    ap.add_argument("--vddo-clk", action="append", metavar="CLKn=V", help="per-output VDDO override")
    ap.add_argument("--disst", choices=sorted(DISST_CODE), default="low",
                    help="state of an enabled output while disabled (default low)")
    ap.add_argument("-o", "--header", default=os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                           "si5338_regs.h"),
                    help="output header (default: si5338_regs.h next to this script)")
    ap.add_argument("--no-header", action="store_true", help="print only, do not write the header")
    args = ap.parse_args(argv)
    if args.out is None:
        args.out = ["CLK2=156.25e6", "CLK3=156.25e6"]
    try:
        plan = Plan(args)
    except AssertionError as e:
        print("error: %s" % e, file=sys.stderr)
        return 1
    plan.print_table()
    if not args.no_header:
        with open(args.header, "w") as f:
            f.write(plan.header_text(argv))
        print("\nwrote %s" % args.header)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
