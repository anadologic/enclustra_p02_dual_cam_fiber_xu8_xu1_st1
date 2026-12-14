# ----------------------------------------------------------------------------------------------------
# ME_XU8_4CG_ST1 - board settings (Vivado 2024.1)
#
# Module   : Enclustra Mercury+ ME-XU8-4CG-1I-D11E-R3.0
# Carrier  : Enclustra Mercury+ ST1 (ME-ST1)
#
# Part number: XCZU4CG-1FBVB900I (Mercury+ XU8 user manual: EN102720 = ME-XU8-4CG-1I-D11E)
# PS DDR4    : D11E = 5x 4 Gbit (256M x16) DDR4-2400, 64-bit + ECC = 2 GB (Enclustra preset PS_D11E)
# PL DDR4    : 1 GB, 2x 4 Gbit x16 = 32-bit (MIG not part of this PS-only base design)
# ----------------------------------------------------------------------------------------------------

set board_name   ME_XU8_4CG_ST1
set module_code  ME-XU8-4CG-1I-D11E-R3.0
set baseboard    ME-ST1
set part         xczu4cg-fbvb900-1-i
set ps_ddr       PS_D11E

set bd_name      ${board_name}_bd
set top_name     ${board_name}_top
set ps_cell_name zynq_ultra_ps_e_0

set vivado_required 2024.1
if {![string match "${vivado_required}*" [version -short]]} {
  error "${board_name}: Vivado ${vivado_required} is required, running [version -short]"
}
