# ZCU102 2019.2 DFX demo: PMUFW -> FSBL -> full 2mm -> DDR partials -> R5F
set root /home/hazem/dpr_experiment
set vitis "$root/dpr_vitis_2"
set vivado "$root/dpr_vivado/dpr_vivado.runs"

# Find the rebuilt application ELF in the NEW Vitis workspace.
set candidates [concat \
    [glob -nocomplain "$vitis/*/Debug/dpr_demo.elf"] \
    [glob -nocomplain "$vitis/*/Debug/*.elf"]]
set candidates [lsort -unique $candidates]
if {[llength $candidates] == 0} {
    error "No application ELF found in $vitis/*/Debug/. Build the R5F app first."
}
set preferred [lsearch -glob $candidates "*/dpr_demo.elf"]
if {$preferred >= 0} {
    set elf [lindex $candidates $preferred]
} elseif {[llength $candidates] == 1} {
    set elf [lindex $candidates 0]
} else {
    error "Multiple ELF files found; set 'elf' explicitly: $candidates"
}

# Prefer the NEW platform boot images; use the previously working boot images
# if the new workspace does not contain its own FSBL / PMUFW.
set boot_candidates [concat \
    [glob -nocomplain "$vitis/*/export/*/sw/*/boot"] \
    [list "$root/dpr_platform/system_top/export/system_top/sw/system_top/boot"]]
set boot ""
foreach dir $boot_candidates {
    if {[file exists "$dir/pmufw.elf"] && [file exists "$dir/fsbl.elf"]} {
        set boot $dir
        break
    }
}
if {$boot eq ""} { error "Could not find FSBL and PMUFW ELFs in either Vitis workspace" }
set pmufw "$boot/pmufw.elf"
set fsbl "$boot/fsbl.elf"
set ps_init "$root/dpr_platform/system_top/hw/psu_init.tcl"

set full_bit "$vivado/impl_1/system_top.bit"
set mm_bit "$vivado/impl_1/u_reconfig_rm_mm_partial.bit"
set mmm_bit "$vivado/child_0_impl_1/u_reconfig_rm_mmm_partial.bit"
set mm_addr 0x30000000
set mmm_addr 0x34000000
set gpio_base 0xA0010000

foreach path [list $elf $pmufw $fsbl $ps_init $full_bit $mm_bit $mmm_bit] {
    if {![file exists $path]} { error "Missing file: $path" }
}
if {[file size $mm_bit] != 5588168 || [file size $mmm_bit] != 5588168} {
    error "Partial bitstream size changed. Update MM_PARTIAL_BYTES and MMM_PARTIAL_BYTES in main.c"
}
puts "R5F ELF: $elf"
puts "Boot firmware: $boot"
puts "Initial full bitstream: $full_bit"
puts "2mm partial: [file size $mm_bit] bytes"
puts "3mm partial: [file size $mmm_bit] bytes"

connect

# 1. Start PMU firmware on PMU MicroBlaze.
targets -set -filter {name =~ "PSU"}
mwr 0xffca0038 0x1ff
after 500
targets -set -filter {name =~ "MicroBlaze PMU"}
dow $pmufw
con
after 1000
puts "PMUFW started"

# 2. Initialize PS and DDR; run FSBL on A53-0.
targets -set -filter {name =~ "PSU"}
source $ps_init
psu_init
psu_post_config
targets -set -filter {name =~ "Cortex-A53 #0"}
rst -processor
dow $fsbl
con
after 2000
stop
puts "FSBL executed"

# 3. Program updated initial full configuration with GPIO and Decoupler.
targets -set -filter {name =~ "PSU"}
fpga -file $full_bit
psu_ps_pl_isolation_removal
after 1000
psu_ps_pl_reset_config
puts "Full 2mm FPGA configuration programmed"

# 4. Prepare R5F; stage both new partials in DDR.
targets -set -filter {name =~ "Cortex-R5 #0"}
rst -processor
mrd $mm_addr 1
mrd $mmm_addr 1
puts "Loading 2mm partial into DDR"
dow -data $mm_bit $mm_addr
puts "Loading 3mm partial into DDR"
dow -data $mmm_bit $mmm_addr

# 5. Download the rebuilt R5F ELF and run it.
puts "Loading R5F application"
dow $elf
puts "PMUFW + FSBL + full PL + partials ready"
puts "Starting R5F application: 2mm -> 3mm -> 2mm"
con
after 1000
puts "R5F target status:"
targets
