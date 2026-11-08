# ZCU102 Dynamic Partial Reconfiguration (DFX): 2mm → 3mm → 2mm

> **Personal, step-by-step reproduction notes for Vivado/Vitis 2019.2.** This documents the ZCU102 experiment that successfully replaced a running matrix accelerator with a different one using a **partial bitstream**, without reprogramming the whole FPGA. The guide is deliberately detailed: it explains the purpose of each connection, where to click, what to check before continuing, and what was actually measured.
>
> **Scope and completeness:** The verified top-level RTL, timed Cortex-R5F program, and XSCT launcher are included under `rtl/`, `vitis/`, and `xsct/`. The **original HLS-generated 2mm/3mm Verilog modules, all generated arithmetic submodules, Vivado `.bd`/`.xci`/`.dcp`, and their original HLS C++ sources are not included in this documentation package**; bring them from the original Vivado HLS/Vivado project. Do **not** assume a newly created empty project will synthesize without these files. The original Pblock coordinates, exact generated accelerator module instance names, and the HLS schedules/latencies were not recorded; use the inspection procedures below rather than invented values.

## Contents

1. [What worked, and what DPR actually changes](#1-what-worked-and-what-dpr-actually-changes)
2. [Tools, device, file layout](#2-tools-device-file-layout)
3. [HLS accelerator designs and their common interface](#3-hls-accelerator-designs-and-their-common-interface)
4. [Import all the generated HLS RTL and arithmetic dependencies](#4-import-all-the-generated-hls-rtl-and-arithmetic-dependencies)
5. [Build the static Zynq/AXI-DMA block design](#5-build-the-static-zynqaxi-dma-block-design)
6. [Create the RTL shell and verify hierarchy](#6-create-the-rtl-shell-and-verify-hierarchy)
7. [Enable Vivado 2019.2 Partial Reconfiguration](#7-enable-vivado-20192-partial-reconfiguration)
8. [Define the RP, 2mm/3mm RMs, and configurations](#8-define-the-rp-2mm3mm-rms-and-configurations)
9. [Floorplan the reconfigurable Pblock](#9-floorplan-the-reconfigurable-pblock)
10. [Add AXI GPIO and the PR Decoupler](#10-add-axi-gpio-and-the-pr-decoupler)
11. [Replace `system_top.v` and inspect the generated ports](#11-replace-system_topv-and-inspect-the-generated-ports)
12. [Synthesize, implement both configurations, and PR-verify](#12-synthesize-implement-both-configurations-and-pr-verify)
13. [Generate full and partial bitstreams](#13-generate-full-and-partial-bitstreams)
14. [Export XSA, build the R5F project in Vitis](#14-export-xsa-build-the-r5f-project-in-vitis)
15. [Run JTAG/XSCT with PMUFW, FSBL, FPGA, DDR, and R5F](#15-run-jtagxsct-with-pmufw-fsbl-fpga-ddr-and-r5f)
16. [How the C application and isolation sequence work](#16-how-the-c-application-and-isolation-sequence-work)
17. [CPU reference, expected numerical results, and actual output](#17-cpu-reference-expected-numerical-results-and-actual-output)
18. [How the 17.18 ms switching time was measured](#18-how-the-1718-ms-switching-time-was-measured)
19. [Troubleshooting: problems encountered in this experiment](#19-troubleshooting-problems-encountered-in-this-experiment)
20. [Reproduction checklist and references](#20-reproduction-checklist-and-references)

## 1. What worked, and what DPR actually changes

The hardware **static system** remains loaded while only one defined **reconfigurable partition (RP)** is changed. The two implementations of that RP are **reconfigurable modules (RMs)**:

- **`rm_mm`**: 2mm, computes `(A × B) × C + D`.
- **`rm_mmm`**: 3mm, computes `(A × B) × (C × D)`.

Both RMs have **the same external port names, directions, data widths, clock, reset, and transfer behavior**. This compatibility is essential: DPR changes the circuitry *inside* `u_reconfig`, not the static FPGA-side interface surrounding it.

```text
                              STATIC CONFIGURATION (unchanged)
  Zynq UltraScale+ PS / Cortex-R5F
          |                 |
       AXI control      DDR memory
          |                 |
   AXI GPIO (2 bits)      AXI DMA (simple mode)
          |                 |
          |              AXI4-Stream
          v                 v
   control signals   Partial Reconfiguration Decoupler
                            |
                fixed partition boundary / partition pins
                            |
                     u_reconfig  <--- only RP
                     +---------+
                     |  2mm    |   OR   |  3mm |
                     +---------+
```

The real datapath has **two AXI streams**: DMA MM2S → accelerator input, and accelerator output → DMA S2MM. Both pass through the same configured Decoupler. The accelerator clock and reset are separate signals; the local reset does **not** pass through the Decoupler in our RTL.

**Verified end-to-end sequence:** initial 2mm executes correctly → isolate/reset → load 3mm partial through PCAP → release/reconnect → 3mm executes correctly → isolate/reset → reload 2mm → release/reconnect → restored 2mm executes correctly.

### Key terms

| Name | Meaning here |
| --- | --- |
| **Static region** | PS, AXI DMA, AXI GPIO, stream isolation, clock/reset generation, AXI interconnect, their routes |
| **RP** | The fixed, floorplanned region of FPGA resources being reprogrammed (`u_reconfig`) |
| **RM** | One implementation loaded into that region (`rm_mm` or `rm_mmm`) |
| **Partition definition** | Vivado description of the RP's common module/interface (`accel_partition`) |
| **Partition pins** | Fixed routing boundary connecting static logic and the RP |
| **Pblock** | Physical floorplan region defining resources available to the RP |
| **Partial `.bit`** | Configuration payload for the RP rather than the entire PL |
| **DFX/PR Decoupler** | Static logic that forces selected boundary signals to safe values during reconfiguration |
| **GPIO** | Memory-mapped, software-controlled output signals; *not* necessarily package pins |

## 2. Tools, device, file layout

**Recorded setup:** AMD/Xilinx **Vivado 2019.2**, **Vitis 2019.2**, **ZCU102** board, Zynq UltraScale+ **XCZU9EG-FFVB1156-2-E**, Cortex-R5F standalone (bare-metal) R5 #0, JTAG/XSCT boot, AXI DMA simple mode, `xilfpga`/`xilsecure` BSP libraries. UART is used for logs. Do not confuse Vivado 2019.2's **Partial Reconfiguration** UI with newer Vivado's DFX Block Design Container workflows.

Our machine used:

```text
/home/hazem/dpr_experiment/
├── dpr_vivado/
│   └── dpr_vivado.runs/
│       ├── impl_1/
│       │   ├── system_top.bit                       # initial full 2mm PL
│       │   ├── system_top_routed.dcp
│       │   └── u_reconfig_rm_mm_partial.bit         # 2mm partial
│       └── child_0_impl_1/
│           ├── system_top_routed.dcp
│           └── u_reconfig_rm_mmm_partial.bit        # 3mm partial
├── dpr_vitis_2/                                    # new Vitis workspace
├── dpr_platform/                                   # older platform, fallback psu_init.tcl
└── script.tcl                                      # XSCT launch script
```

In a GitHub repo, use the *portable* layout of **this package**:

```text
README.md
rtl/system_top.v                # verified top-level RTL, connects generated IP
vitis/main.c                   # verified timed R5F application
xsct/script.tcl                # JTAG startup; uses original absolute paths
vivado/check_dfx.tcl           # inspection helpers
hls/README.md                  # HLS/import requirements and omissions
```

**Important:** Change absolute paths inside `xsct/script.tcl` if your project or application names differ. It searches `$root/dpr_vitis_2/*/Debug/*.elf` and prefers `dpr_demo.elf`. It does not auto-create the platform.

## 3. HLS accelerator designs and their common interface

Both kernels process **32×32 single-precision floating-point matrices**, in row-major layout. A single incoming AXI4-Stream transaction supplies four matrices, with **4 × 32 × 32 = 4096 floats = 16,384 input bytes**. The outgoing transaction supplies **1024 floats = 4096 bytes**.

### Mathematical operations

- 2mm (`mm`): `E = (A × B) × C + D`.
- 3mm (`mmm`): `E = (A × B) × (C × D)`.

An earlier HLS code version referred to the third/fourth arrays as `input_D` and `add_f` for the 2mm implementation. Do not infer the operation from that variable naming; **verify the actual HLS source**. The R5F software implements both formulas as independent CPU references.

### Required **common** RTL interface

```verilog
module reconfig_accel (
    input         ap_clk,
    input         ap_rst_n,
    input  [31:0] in_A_TDATA,
    input         in_A_TVALID,
    output        in_A_TREADY,
    input         in_A_TLAST,
    output [31:0] out_C_TDATA,
    output        out_C_TVALID,
    input         out_C_TREADY,
    output        out_C_TLAST
);
```

The port list above is a **contract**, not a complete implementation. In each RM-specific source set, the `reconfig_accel` wrapper instantiates the corresponding **HLS-generated** 2mm or 3mm module and connects all ports. A pair of same-named wrappers can be assigned to different RMs; don't compile both into one flat implementation. Check that no other stream/control ports were introduced by changes to HLS pragmas.

The experiment used **`ap_ctrl_none`** (no `ap_start`). `TKEEP` was *not* part of the accelerator ports: we discard MM2S `TKEEP` on the way in and tie S2MM `TKEEP = 4'b1111` (all four output bytes valid). DMA interface data width is **32 bits**. Preserve **`TLAST` on the final sample** for packet completion; without it S2MM can stall even when all words were produced. A 64-bit internal DMA memory-mapped width warning does **not** imply the external stream should be 64-bit.

### Start in HLS (Vivado HLS 2019.2)

1. Create or open the original `mm` and `mmm` HLS projects and choose part `xczu9eg-ffvb1156-2-e`. Use the same clock goal and floating-point format used in the recorded implementation.
2. Inspect the top function and its pragmas: one 32-bit AXI4-Stream input and one 32-bit AXI4-Stream output; no AXI-Lite `ap_start` control (`ap_ctrl_none`). Check this in the HLS synthesis interface report **and** in the generated top module declaration.
3. Implement exactly the 2mm and 3mm matrix equations. Check that both consume four whole matrices and produce 1024 words, with `TLAST` marking the end of each output transaction.
4. Run C simulation (`csim`), synthesis (`csynth`), optionally co-simulation, then inspect the generated RTL in `solution1/syn/verilog/`.
5. Treat **every generated module dependency** as part of the design when integrating the RTL into Vivado (next section).

**Not reproduced here:** The original HLS `.cpp`/`.h` sources and directives were not recovered; a functionally equivalent rewrite is not guaranteed to reproduce the exact accelerator resources, timings, or RM netlists. Copy the original sources or exported RTL from the original project for a faithful rerun.

## 4. Import all the generated HLS RTL and arithmetic dependencies

**This is the easy-to-forget `fmul` / `fmux` / floating-point-helper step.**

HLS often emits a hierarchy of modules rather than a single independent `mm.v` or `mmm.v`. For example, depending on the synthesis, generated dependencies can contain arithmetic (`fmul`, `fadd`, floating-point operation pipelines), mux/control (`fmux`, mux or selection stages), FIFOs, resource sharing, and other helper modules. **`fmul`/`fmux` are illustrative names** here: the precise filenames/names must come from your generated HLS RTL. The original experiment imported the generated RTL from `solution1/syn/verilog/`, including the dependencies, not only the top file.

**Do this for each accelerator:**

1. Open the HLS solution directory and locate `solution1/syn/verilog/` (or your solution's actual name).
2. Identify the top-level `mm.v` or `mmm.v` and its instantiated submodules. A Verilog module that instantiates `foo` requires `foo` to be available from other RTL or a suitable IP/netlist.
3. Import the complete required generated RTL hierarchy using **Add Sources → Add or Create Design Sources**. Preserve source-file provenance (which files belong to mm vs mmm) so one RM does not accidentally use incompatible versions of a helper.
4. If HLS exported Xilinx arithmetic as IP `.xci` rather than only Verilog, add the original IP repository or `.xci` and **Generate Output Products** for those cores. Don't recreate a floating-point IP with guessed latency/settings; the original may require a particular pipeline delay and interface.
5. If Vivado says `module not found`, `black box`, or warns about unresolved `fmul`/`fmux`-like names, stop and recover the missing dependencies before defining the RP or implementing.
6. **Compare the generated top-level port lists** of mm and mmm. If these differ, fix the HLS interface or write proper RM-specific wrappers with *identical* `reconfig_accel` ports. Both wrappers must match every port's direction/width.

Useful terminal commands when inspecting generated HLS RTL:

```bash
find /path/to/mm/solution1/syn/verilog -maxdepth 1 -type f | sort
find /path/to/mmm/solution1/syn/verilog -maxdepth 1 -type f | sort
# Inspect module declarations, instances and potentially missing arithmetic helpers:
grep -R -nE '(^module |fmul|fmux|fadd|floating)' /path/to/solution1/syn/verilog
```

**Two integration choices:** (A) use the original fully generated Verilog hierarchy as sources of the RMs (as recorded in the early experiment), or (B) use packaged HLS IP **only if** Vivado's PR hierarchy/partitioning flow accepts the chosen IP placement and the static/RM interface is exactly preserved. Do not duplicate arithmetic helper cores into static logic unless that was consciously designed; a helper placed inside the RP is reconfigured with the RM.

## 5. Build the static Zynq/AXI-DMA block design

Open Vivado 2019.2, create a project targeting the **ZCU102**, add a Block Design called **`design_1`** (*IP Integrator* is just Vivado's graphical Block Design editor).

The successfully implemented **static** design includes:

| Block | Why present |
| --- | --- |
| Zynq UltraScale+ MPSoC PS (`zynq_ultra_ps_e_0`) | R5F processor, DDR, AXI master/slave ports, clocks |
| AXI DMA (`axi_dma_0`) | Sends matrix data DDR → PL (`MM2S`) and receives results PL → DDR (`S2MM`) |
| AXI interconnect / SmartConnect | PS control access to DMA/GPIO and DMA memory requests to PS HP port |
| Processor System Reset | Generates correct clock-domain reset |
| AXI GPIO (`axi_gpio_0`) | Added later in §10; software-controlled DFX isolation and RM reset |

### PS configuration and memory routes

1. Ensure PS fabric clock `pl_clk0` is enabled and distributed to the PL interfaces; our block design exported `accel_clk` and `accel_resetn` to top-level RTL.
2. Enable PS `M_AXI_HPM0_FPD` for control writes from R5F/PS through AXI interconnect to DMA (and later GPIO).
3. Enable PS `S_AXI_HP0_FPD` to provide the DMA access to external DDR.
4. Connect DMA `S_AXI_LITE` to PS AXI control interconnect; connect both DMA memory-mapped masters (`M_AXI_MM2S`, `M_AXI_S2MM`) through a suitable SmartConnect to PS HP slave.
5. Connect the clocks and reset polarity correctly (`s_axi_lite_aclk`, `m_axi_mm2s_aclk`, `m_axi_s2mm_aclk`, and interconnect clocks). The original project used the PL fabric clock for the streaming accelerator; all two RMs must use a compatible clock.
6. In AXI DMA, choose **Simple Mode** (disable scatter-gather). Configure **32-bit AXI4-Stream** input/output. Check DMA output stream carries `TDATA`, `TKEEP`, `TVALID`, `TREADY`, `TLAST` and the input stream accepts corresponding signals.
7. Make the **M_AXIS_MM2S** and **S_AXIS_S2MM** stream interfaces external to the block design. Also export accelerator clock and active-low reset. (The actual auto-generated wrapper names in our final build are listed below.)
8. Click **Validate Design** and fix errors. When adding/removing ports, regenerate the **managed HDL wrapper**; do not hand-edit `design_1_wrapper.v`.

### Recorded external `design_1_wrapper` ports

```text
M_AXIS_MM2S_0_tdata[31:0], _tkeep[3:0], _tvalid, _tready, _tlast
S_AXIS_S2MM_0_tdata[31:0], _tkeep[3:0], _tvalid, _tready, _tlast
accel_clk
accel_resetn[0:0]
gpio_io_o_0[1:0]       # after §10
```

The known AXI addresses were:

| Peripheral | Base address | Address Editor |
| --- | --- | --- |
| DMA AXI Lite | `0xA0000000` | `axi_dma_0/S_AXI_LITE` |
| GPIO AXI Lite | `0xA0010000` | `axi_gpio_0/S_AXI` |

**Gate before continuing:** PS + DMA + DDR routes validate; DMA really has 32-bit AXI4-Streams; exported stream ports match the names in `rtl/system_top.v`. The R5F will not reach a GPIO that isn't mapped through the PS control path.

## 6. Create the RTL shell and verify hierarchy

At the **RTL top**, instantiate the managed block-design wrapper as **`u_static`** and the accelerator wrapper as **`u_reconfig`**. The RP is **not** the whole block design: it is only the accelerator.

Before adding DFX protection, the original `system_top.v` connected DMA streams directly to the `reconfig_accel` module. That was useful for the initial *static* 2mm verification but was **not sufficient as our reliable runtime DPR design**. Later, §10–11 replaces those direct wires with the Decoupler.

The final RTL top is already supplied in [`rtl/system_top.v`](rtl/system_top.v); use it after you have configured the generated `design_1_wrapper` and Decoupler IP. It expects the same names as our actual Vivado project.

**Hierarchy must be:**

```text
system_top (system_top.v)
├── u_static    : design_1_wrapper    [STATIC]
│   └── design_1_i : design_1         [STATIC]
├── u_decoupler : pr_decoupler_0      [STATIC]
└── u_reconfig  : reconfig_accel      [RECONFIGURABLE]
```

**Gotcha we actually encountered:** `u_decoupler` was missing from Vivado Sources → Hierarchy after editing `system_top.v`, not because the IP was broken, but because **we forgot to save the file**. Save `system_top.v` (Ctrl+S) and refresh the hierarchy before debugging anything else.

### Wrapper regeneration using Tcl

To regenerate the `design_1` wrapper from the **current saved block design**:

```tcl
set bd_file [get_files -filter {FILE_TYPE == "Block Designs"}]
make_wrapper -files $bd_file -top
```

This writes something like `.../sources_1/bd/design_1/hdl/design_1_wrapper.v`. If the wrapper file isn't registered or Vivado has a wrapper conflict, use **Sources → right-click `design_1` → Create HDL Wrapper → Let Vivado manage wrapper and auto-update**. Do not overwrite or change generated ports by hand.

In Vivado's GUI, `update_compile_order -fileset sources_1` may print `not intended for use in the GUI... No update performed`; this is **informational**, not a compilation error.

## 7. Enable Vivado 2019.2 Partial Reconfiguration

**Before creating RMs, ensure your normal single-accelerator design synthesizes.** Missing generated helper modules, incompatible HLS stream ports, bad clocks, or unconnected signals are much easier to diagnose before PR is enabled.

1. Open the Vivado project and select **Tools → Enable Partial Reconfiguration** (or use the equivalent Partial Reconfiguration Wizard available in your Vivado 2019.2 GUI).
2. Confirm **Partial Reconfiguration** is enabled on the project.
3. Tcl sanity check:

```tcl
get_property PR_FLOW [current_project]
```

Expected: enabled/true (`1`). This is **not** the newer Block Design Container flow.

4. The design should preserve the named accelerator cell **`u_reconfig`**. The RP boundary ports are the common accelerator ports above; the DMA, GPIO, Decoupler, reset generator, and PS must remain outside that cell.

## 8. Define the RP, 2mm/3mm RMs, and configurations

**Actual Vivado object names from the working project:**

| Vivado object | Actual name | Represents |
| --- | --- | --- |
| Partition definition | `accel_partition` | Common `reconfig_accel` interface |
| RP instance | `u_reconfig` | Only region dynamically changed |
| RM #1 | `rm_mm` | 2mm implementation |
| RM #2 | `rm_mmm` | 3mm implementation |
| PR configuration #1 | `config_1` | `u_reconfig:rm_mm` |
| PR configuration #2 | `config_2` | `u_reconfig:rm_mmm` |
| Parent implementation run | `impl_1` | Full 2mm design |
| Child implementation run | `child_0_impl_1` | 3mm imported/static-preserving implementation |

### Interactive Vivado workflow

1. Select the `u_reconfig` module instance under `system_top`, and mark it **Reconfigurable** using the Partial Reconfiguration wizard/Properties. Define the associated partition definition (`accel_partition`). The exact menu wording can differ by perspective; confirm by querying the `HD.RECONFIGURABLE` property after synthesis.
2. Create the first RM **`rm_mm`**, supplying the RTL source set that elaborates `reconfig_accel` as an instance of the HLS-generated 2mm.
3. Create the second RM **`rm_mmm`**, supplying the RTL source set that elaborates the **same** `reconfig_accel` ports but instantiates the HLS-generated 3mm RTL. Bring every required generated arithmetic/helper file into that RM's source context.
4. Create the 2mm configuration `config_1` and assign `u_reconfig:rm_mm`.
5. Create the 3mm configuration `config_2` and assign `u_reconfig:rm_mmm`.
6. Create the parent implementation of `config_1` and child implementation for `config_2`. Vivado can import the static routed result from the parent into the child; this matters because both partial bitstreams must have **identical static placement/routing**.
7. Preserve the run/config names above if you want the included XSCT launcher to work unchanged. Otherwise update `xsct/script.tcl` paths accordingly.

### Commands to inspect (actual commands tested in this project)

```tcl
get_pr_configurations
# config_1 config_2

get_property PARTITION_CELL_RMS [get_pr_configurations config_1]
# u_reconfig:rm_mm

get_property PARTITION_CELL_RMS [get_pr_configurations config_2]
# u_reconfig:rm_mmm

report_property [get_pr_configurations config_1]
# Look for PARTITION_CELL_RMS = u_reconfig:rm_mm
```

**Important 2019.2 Tcl gotcha:** We tried `get_property PARTITIONS [get_pr_configurations config_1]` and got `The object 'pr_configuration' does not have a property 'PARTITIONS'`. Use **`PARTITION_CELL_RMS`**, not `PARTITIONS`.

The full Vivado object creation Tcl is not included here because it depends on the *actual imported RM source sets and original project object names*, which were not captured. The above GUI flow + verified inspection commands are the safe reproducible route.

## 9. Floorplan the reconfigurable Pblock

**Why:** Vivado must know exactly which configuration resources belong to `u_reconfig`. Place-and-route can then keep the static circuitry outside/compatible and generate partial bitstreams covering the selected resource frames.

1. After initial synthesis, open **Open Synthesized Design** and then the **Device/Floorplanning** view.
2. Select the RP **`u_reconfig`**, create a Pblock for it, and draw the region on the FPGA floorplan. Enable the required snapping/PR region legality as directed by Vivado.
3. Ensure the selected region includes enough compatible **CLB/LUT/FF, DSP, and BRAM** resources for **both** RMs, not only the smaller 2mm. Include sufficient routing resources and obey Vivado's clocking/placement constraints.
4. Assign `u_reconfig` to this Pblock and confirm it is a legal reconfigurable region. Do not put static GPIO, Decoupler, interconnect, or DMA logic inside the RP.
5. Run DRC, synthesis, and implementation checks; adjust the Pblock if either RM cannot fit, meets congestion problems, or has poor timing.

The Pblock in our proof-of-concept was **intentionally generous**, not optimized for minimum area or minimum switching latency. Its exact rectangle coordinates were not captured. Reuse the original `.xdc`/Pblock if the goal is to recreate our **5,588,168-byte** partial files and ~17.18 ms switching times; a newly drawn smaller region produces different bitstreams and latency.

**Understanding:** configuration time is driven primarily by **partial bitstream bytes / effective configuration bandwidth + fixed software/hardware overhead**. A large RP typically means more configured frames even if the loaded accelerator uses only part of its resources. Two different RMs in the **same region** can have the same-size partial bitstreams.

## 10. Add AXI GPIO and the PR Decoupler

This was the key architectural update between the initially failing live-DPR test and the successful experiment. We added **both** stream decoupling and controlled reset, so the individual contribution of either one was not experimentally isolated.

### 10A. Why add GPIO?

R5F software cannot directly drive an arbitrary net inside the PL. The **memory-mapped AXI GPIO** converts register writes into two PL control signals. These are **internal programmable-logic wires**, not board connector GPIO pins.

Inside **`design_1.bd` (IP Integrator)**:

1. Click the **+ Add IP** toolbar control and insert **AXI GPIO**.
2. Double-click `axi_gpio_0` to configure it: **All Outputs = checked**, **GPIO Width = 2**, **Enable Dual Channel = unchecked**, **Default Output Value = 0x00000000**.
3. Click OK, then the **green Run Connection Automation** banner. Under `axi_gpio_0`, select **`S_AXI`**, **not `GPIO`**. This connects the GPIO's AXI-Lite register interface to the PS control interconnect and clock/reset.
4. Right-click the GPIO output port on the right of the IP block and choose **Make External**. Afterward, the block design exposes **`gpio_io_o_0[1:0]`** (actual name in our generated wrapper).
5. **Validate Design** (the toolbar checkmark) and save. In **Address Editor**, assign/verify `axi_gpio_0/S_AXI` = **`0xA0010000`**; original DMA control `axi_dma_0/S_AXI_LITE` = `0xA0000000`.
6. Regenerate the **managed `design_1_wrapper.v`**. Verify it contains both `output [1:0]gpio_io_o_0;` and `.gpio_io_o_0(gpio_io_o_0)`.
7. Do **not** run the full implementation yet; add the Decoupler next.

The two bits are defined by the RTL and C code:

| GPIO `bit1:bit0` | Hex | Effect |
| --- | --- | --- |
| `00` | `0x0` | Decoupler off, accelerator reset released |
| `01` | `0x1` | Decoupler on, accelerator reset released |
| `10` | `0x2` | Decoupler off, accelerator reset asserted |
| `11` | `0x3` | Decoupler on, accelerator reset asserted |

`GPIO bit 0` drives the Decoupler's `decouple` input. `GPIO bit 1` goes **directly through combinational reset logic** to the RP's `ap_rst_n` pin:

```verilog
wire decouple = gpio_control[0];
wire accel_reset = gpio_control[1];
wire reconfig_resetn = accel_resetn[0] & ~accel_reset;
```

Bit 1 does **not** go through the AXI4-Stream Decoupler. It resets the accelerator's *state*, not its FPGA configuration. Zynq UltraScale+ already supports reset-after-reconfiguration; this separate local reset gives software explicit control over when the new RM can start executing.

### 10B. Why add a Partial Reconfiguration Decoupler?

During partial reconfiguration, the electrical/logical values of signals coming from the changing region **cannot be trusted**. Directly connecting such signals to the static DMA can expose it to invalid `TVALID`, `TLAST`, `TDATA`, etc. The **Decoupler remains static** and overrides selected boundary signals with known constants when GPIO bit 0 is asserted.

For AXI4-Stream, **a transfer occurs only if `TVALID && TREADY`** on the active clock edge. Forcing both low while isolated prevents new handshakes. Decoupling does **not** drain active DMA transactions: software first waits until DMA is idle.

**Vivado steps:**

1. Open **Flow Navigator → Project Manager → IP Catalog** (not the **+** inside the block diagram). Search `Partial Reconfiguration Decoupler`.
2. Double-click it. When asked **Add IP to Block Design** vs **Customize IP**, choose **Customize IP**: we need an **RTL-level IP instance in `system_top.v`**, *outside* the RP, because `u_reconfig` also lives in `system_top.v`.
3. **Global Options:** AXI-Lite disabled, AXI4-Stream control/status channels disabled; **Enable the Decouple Control Signal checked**, **Enable the Decouple Status Signal checked**.
4. **Interface Options → New Interface**: name **`INPUT_AXIS`**, VLNV **`xilinx.com:interface:axis_rtl:1.0`**, **Interface Mode at RP = Slave**, **Number of CDC Stages = 0** (same-clock design).
5. Configure `INPUT_AXIS`: `TVALID`, `TREADY`, `TDATA` (32 bits), `TLAST` (1 bit) **Present = checked** and **Decouple = checked**; each **Decouple Value = 0x0**. `TUSER`, `TID`, `TDEST`, `TSTRB`, `TKEEP` **Present = unchecked**.
6. **New Interface**: name **`OUTPUT_AXIS`**, same VLNV, **Interface Mode at RP = Master**, **CDC Stages = 0**. Use the same `TVALID`, `TREADY`, 32-bit `TDATA`, `TLAST`, decouple=checked and forced-to-zero settings. Leave `TKEEP` absent here too.
7. Click **OK** to create `pr_decoupler_0`. Generate its **Output Products** (we used **Out of context per IP**, 7 jobs) before final synthesis. Vivado writes e.g. `pr_decoupler_0_stub.v`.
8. Insert the instance at the RTL top **between DMA and `u_reconfig`** using [`rtl/system_top.v`](rtl/system_top.v), not in the dynamically reconfigured module.

**Why no `TKEEP`?** The original HLS RMs do not have `TKEEP` ports, while the DMA does. Output `TKEEP` is statically tied to `4'b1111` for full 32-bit words. Input DMA `TKEEP` is not consumed by the HLS accelerator. The design is therefore intended for full-word transfers (as in our four 32×32 matrices), not arbitrary byte-length partial words.

### 10C. Exact Decoupler signal/port names generated in our project

```text
INPUT_AXIS (RP is AXI4-Stream SLAVE):
  s_INPUT_AXIS_TVALID -> rp_INPUT_AXIS_TVALID
  s_INPUT_AXIS_TDATA[31:0] -> rp_INPUT_AXIS_TDATA[31:0]
  s_INPUT_AXIS_TLAST -> rp_INPUT_AXIS_TLAST
  rp_INPUT_AXIS_TREADY -> s_INPUT_AXIS_TREADY   [reverse flow control]

OUTPUT_AXIS (RP is AXI4-Stream MASTER):
  rp_OUTPUT_AXIS_TVALID -> s_OUTPUT_AXIS_TVALID
  rp_OUTPUT_AXIS_TDATA[31:0] -> s_OUTPUT_AXIS_TDATA[31:0]
  rp_OUTPUT_AXIS_TLAST -> s_OUTPUT_AXIS_TLAST
  s_OUTPUT_AXIS_TREADY -> rp_OUTPUT_AXIS_TREADY   [reverse flow control]

Independent control:
  decouple (input) <- gpio_io_o_0[0]
  decouple_status (output; internal signal in our RTL; not polled by R5F)
```

The *direction arrows above are logical signal flow*, not a claim that the Verilog port with prefix `s_` always has direction input. For example, the generated stub confirms `s_INPUT_AXIS_TREADY` is an **output**.

To inspect the **actual stub** without guessing names, run in Vivado Tcl:

```tcl
set ip_file [get_files *pr_decoupler_0.xci]
set ip_dir [file dirname $ip_file]
set f [open "$ip_dir/pr_decoupler_0_stub.v" r]
puts [read $f]
close $f
```

**Gate:** The stub contains *exactly* the two interfaces and these port names. If you add `TKEEP` in the IP customization, your stub port contract will change and the supplied `system_top.v` must also change.

## 11. Replace `system_top.v` and inspect the generated ports

**Copy [`rtl/system_top.v`](rtl/system_top.v) into the Vivado project's `system_top.v`.** It is the exact wiring pattern that worked in our final project (the RTL module's comments were clarified for this README).

Connection map:

| Source | Destination | Purpose |
| --- | --- | --- |
| `u_static.M_AXIS_MM2S_0_*` | `u_decoupler.s_INPUT_AXIS_*` | Stream input data from DDR/DMA to RP |
| `u_decoupler.rp_INPUT_AXIS_*` | `u_reconfig.in_A_*` | Data/handshake on RP side of Decoupler |
| `u_reconfig.out_C_*` | `u_decoupler.rp_OUTPUT_AXIS_*` | Result from accelerator |
| `u_decoupler.s_OUTPUT_AXIS_*` | `u_static.S_AXIS_S2MM_0_*` | Result back into DDR/DMA |
| `u_static.gpio_io_o_0[0]` | `u_decoupler.decouple` | Isolate both streams |
| `u_static.gpio_io_o_0[1]` | `~` and `&` with system reset → `u_reconfig.ap_rst_n` | Assert/release RP reset |
| `u_static.accel_clk` | `u_reconfig.ap_clk` | Same system clock |

### Verify Vivado recognizes the hierarchy

1. Save `system_top.v` (**Ctrl+S**); save the block design.
2. In **Sources → Hierarchy**, expand `system_top`: you must see `u_static`, `u_decoupler`, `u_reconfig`.
3. If `u_decoupler` is missing, verify that you saved your source, and that `pr_decoupler_0.xci` appears under **IP Sources**. Refresh Hierarchy.
4. Run synthesis. Select **Open Synthesized Design** and in Tcl Console execute:

```tcl
get_cells -hierarchical -filter {HD.RECONFIGURABLE == 1}
# Must show ONLY u_reconfig
```

The experiment returned **`u_reconfig`**. If it returns `u_decoupler` or `u_static`, the partition boundary is wrong; stop before implementation.

## 12. Synthesize, implement both configurations, and PR-verify

### Synthesis

1. **Run Synthesis** in Flow Navigator. If Vivado says the run is out of date, rerun it after updating the BD, Decoupler IP, and RTL.
2. Open the synthesized design. Check `HD.RECONFIGURABLE` as above.
3. Run `get_pr_configurations` and `PARTITION_CELL_RMS` property checks to confirm 2mm/3mm mappings.
4. Resolve fatal errors. Warnings observed in our BD included AXI DMA `C_M_AXI_S2MM_DATA_WIDTH` 64 vs propagated 32 and AWUSER/ARUSER metadata width mismatches across AXI interconnect/PS. **Do not blindly ignore warnings in a different project**; check stream/data width, required signals and DRC. These warnings were nonfatal in our working design.

### Implementation

1. Click **Run Implementation** (or launch the parent and child implementation runs). Ensure **both** `impl_1` and `child_0_impl_1` are implemented for the **updated static design**. Old routed checkpoints/partials cannot be mixed with new static logic.
2. Wait until **both** implementation runs show **`route_design Complete!`**.
3. The recorded positive WNS values after adding Decoupler and GPIO were **+4.077 ns (2mm)** and **+3.695 ns (3mm)**. These reflect our particular placement and timing constraints, not mandatory numerical targets.
4. **Before bitstream generation**, compare static designs using **PR Verify**:

```tcl
pr_verify -full_check \
    -initial /home/hazem/dpr_experiment/dpr_vivado/dpr_vivado.runs/impl_1/system_top_routed.dcp \
    -additional /home/hazem/dpr_experiment/dpr_vivado/dpr_vivado.runs/child_0_impl_1/system_top_routed.dcp
```

Recorded success:

```text
Number of reconfigurable modules compared = 1
Number of partition pins compared         = 77
Number of static tiles compared           = 39563
Number of static sites compared           = 1151
Number of static cells compared           = 15412
Number of static routed nodes compared    = 204678
Number of static routed pips compared     = 191995
INFO: [Vivado 12-3253] PR_VERIFY: ... are compatible
```

**Why this matters:** `pr_verify` checks compatibility of *static* routing and partition boundaries. It does **not** prove that the 3mm accelerator computes correctly; the R5F/CPU reference test is still needed.

If `pr_verify` fails, do **not** combine a full bitstream from one static version with partial files from another. Re-implement against a common static parent.

## 13. Generate full and partial bitstreams

The Vivado 2019.2 **Generate Bitstream** GUI action can launch the **parent and child** PR configurations. We used it successfully with 7 jobs. Or from the Vivado Tcl Console:

```tcl
launch_runs impl_1 child_0_impl_1 -to_step write_bitstream -jobs 7
wait_on_run impl_1
wait_on_run child_0_impl_1
```

**Expected output paths** for our named implementation runs:

```text
/home/hazem/dpr_experiment/dpr_vivado/dpr_vivado.runs/impl_1/system_top.bit
/home/hazem/dpr_experiment/dpr_vivado/dpr_vivado.runs/impl_1/u_reconfig_rm_mm_partial.bit
/home/hazem/dpr_experiment/dpr_vivado/dpr_vivado.runs/child_0_impl_1/u_reconfig_rm_mmm_partial.bit
```

A child configuration may also produce a full bitstream, but the launcher only needs **the initial 2mm full image** and both **partial images**. Confirm *actual* filenames; do not guess them if your run names changed.

We observed **5,588,168 bytes** for each partial bitstream. Equal size is expected because both target the same Pblock/configuration frame region, even though the underlying algorithms differ. **Equal file sizes do not prove the files are freshly generated.** Confirm both updated modification timestamps after your build:

```tcl
foreach dir {
    /home/hazem/dpr_experiment/dpr_vivado/dpr_vivado.runs/impl_1
    /home/hazem/dpr_experiment/dpr_vivado/dpr_vivado.runs/child_0_impl_1
} {
    foreach f [glob -nocomplain "$dir/*partial.bit"] {
        puts "[file tail $f] : [file size $f] bytes : [clock format [file mtime $f] -format {%Y-%m-%d %H:%M:%S}]"
    }
}
```

If you change the Pblock or bitstream options, **update the C size constants and the XSCT size check**. Do not silently keep `5588168` if you generated different files.

## 14. Export XSA, build the R5F project in Vitis

### Export from Vivado

1. **File → Export → Export Hardware**.
2. Select **Include bitstream** and export the initial configuration hardware platform. Our new XSA was named **`system_top1.xsa`**.
3. You need only **one static-platform XSA** for Vitis: 2mm and 3mm share the same PS, DMA, GPIO, clock and reset. The separately generated **partial bitstreams are *not* automatically packaged into this XSA**; keep them in the Vivado implementation paths.

### In Vitis 2019.2

1. Open the workspace **`/home/hazem/dpr_experiment/dpr_vitis_2`**.
2. Create or update a hardware platform to reference `system_top1.xsa` (don't accidentally use the older platform without AXI GPIO).
3. Create an **R5F #0 standalone** application project (`dpr_demo` in our working setup) with the platform's BSP.
4. Make sure the BSP has **`xilfpga`**, **`xilsecure`** and the standard `xaxidma`, GPIO MMIO, time/cache libraries. The known-working 2019.2 API here is **`XFpga_PL_BitStream_Load(&Fpga, address, (UINTPTR)size, XFPGA_PARTIAL_EN)`**; don't substitute the API signature from another XilFPGA version.
5. Copy [`vitis/main.c`](vitis/main.c) into the application's source folder as `main.c`. This is the fully working **timed** application: no “enable DPR” macro.
6. Confirm `xparameters.h` contains **`XPAR_AXIDMA_0_DEVICE_ID`**. Confirm the GPIO base in the new hardware is still `0xA0010000`, or update `DPR_GPIO_BASE`.
7. Confirm the ELF linker memory map does **not** overlap the partial-image buffers at `0x30000000` and `0x34000000`. The script uses them as staging areas for **two 5.59 MB files**, not as normal C data buffers. Ensure the ZCU102 DDR address map and boot software permit those ranges.
8. Build. The XSCT script searches `dpr_vitis_2/*/Debug/` for the resulting `.elf`.

### DMA / cache requirements

The R5F source performs cache flush/invalidate before/after DMA. It **arms S2MM (receive) before MM2S (transmit)**; otherwise the accelerator may produce output before the receiver is listening. The application verifies **both** channels have stopped being busy before beginning DPR. It uses a fixed timeout rather than waiting forever.

## 15. Run JTAG/XSCT with PMUFW, FSBL, FPGA, DDR, and R5F

The working launcher is [`xsct/script.tcl`](xsct/script.tcl). Copy it to your project root as `/home/hazem/dpr_experiment/script.tcl`, or run it with its existing absolute paths updated.

### Board/software preparation

1. Use **JTAG** boot mode and a working UART terminal (e.g., your existing USB-UART connection).
2. Ensure Vitis's Debug session or another XSCT session is **not simultaneously controlling the same JTAG target**.
3. Make sure `hw_server` is reachable, the board is powered and selected, and the Zynq R5/A53/PMU cores appear in `targets`.
4. Confirm these files exist: rebuilt R5F ELF under `dpr_vitis_2`; `pmufw.elf`, `fsbl.elf`; matching `psu_init.tcl`; **new** parent full bitstream; both **new** partial bitstreams.
5. From a terminal run:

```bash
cd /home/hazem/dpr_experiment
xsct script.tcl
```

### What `script.tcl` actually does, in order

1. **Connect** over JTAG.
2. Select PSU, enable debug access with the `mwr 0xffca0038 0x1ff` sequence that worked on this board, select `MicroBlaze PMU`, download/run **PMUFW**.
3. Select PSU, source `psu_init.tcl`, run `psu_init`/`psu_post_config` to initialize PS/DDR for JTAG loading.
4. Select `Cortex-A53 #0`, reset it, download/run **FSBL**, allow it to execute briefly, then stop A53. This experiment's JTAG startup is not identical to an SD-card BootROM boot sequence.
5. Select PSU and program **`impl_1/system_top.bit`** (full 2mm configuration including the static GPIO and Decoupler); apply PS–PL isolation removal and reset configuration.
6. Select `Cortex-R5 #0`; reset the R5. Confirm DDR reads at both bitstream staging addresses.
7. Use `dow -data` to place the **2mm partial** at `0x30000000` and the **3mm partial** at `0x34000000`. These XSCT downloads are **pre-staging operations** and are not part of the measured runtime DPR interval.
8. Download the rebuilt R5F ELF; `con` starts the R5F. The program prints its three test results over UART.

**Why PMUFW first here?** Our first partially successful attempt, without the correct PMUFW startup, returned an XilFPGA error (`0x00001A02`) from partial loading; after working PMUFW/FSBL initialization, the loader returned success (`0x00000000`). That was an observed correlation in the JTAG flow; do not interpret any particular status code without checking the matching 2019.2 library.

**Bitstream format note:** This experiment empirically worked with the `*_partial.bit` files staged into DDR via XSCT and passed to the 2019.2 XilFPGA API. Do not assume a `.bit` file and a raw `.bin` are interchangeable for *every* driver/tool version.

## 16. How the C application and isolation sequence work

Open [`vitis/main.c`](vitis/main.c) for the entire implementation. Relevant constants:

```c
#define DPR_GPIO_BASE         0xA0010000U
#define GPIO_DECOUPLE         0x1U
#define GPIO_ACCEL_RESET      0x2U
#define MM_PARTIAL_ADDR       0x30000000U
#define MMM_PARTIAL_ADDR      0x34000000U
#define MM_PARTIAL_BYTES      5588168U
#define MMM_PARTIAL_BYTES     5588168U
```

### Control flow during a switch

1. Check no DMA transfer is running; log that the switch is starting **before starting the timer**.
2. Take timestamp `start`.
3. Write **GPIO `0x1`**: isolate both streams. Wait 10 μs.
4. Write **GPIO `0x3`**: isolate **and** assert active-low accelerator reset via the static reset logic. Wait 10 μs.
5. Flush the staged partial-buffer cache range; invoke **`XFpga_PL_BitStream_Load`** with the correct address, exact byte count and `XFPGA_PARTIAL_EN`.
6. On failure, leave both controls asserted and report failure. On success, write **GPIO `0x1`** to release reset *while still isolated*. Wait 100 μs.
7. Write **GPIO `0x0`** to reconnect the AXI4-Stream interfaces. Wait 10 μs.
8. Take timestamp `end`; **only now** print the loader status, total switch time and `DPR COMPLETE`.
9. Start the next DMA transfer into the newly configured accelerator.

For more background: the FPGA configuration mechanism changes the *interior* of the RP, not its *physical static boundary connections*. The Pblock resources are changed, but the static GPIO and Decoupler stay connected to **fixed partition pins**. `ap_rst_n` reaches the RM through a fixed boundary port; it does not become a permanent “hanging wire” when the old module is replaced. On Zynq UltraScale+ a reset-after-reconfiguration mechanism already initializes the RP, so the extra local reset is a conservative software-controlled startup sequence; our experiment did **not** isolate its effect from decoupling.

## 17. CPU reference, expected numerical results, and actual output

The R5F builds four diagonal 32×32 matrices:

```text
A = 1 × I
B = 2 × I
C = 3 × I
D = 4 × I
```

**Both RMs receive exactly the same 16,384-byte input stream.** Only the selected hardware operation changes:

```text
2mm: ((A × B) × C) + D = ((1I × 2I) × 3I) + 4I = 10I
3mm: (A × B) × (C × D) = (1I × 2I) × (3I × 4I) = 24I
```

Both output matrices have **1024 floats**. Only their 32 diagonal elements should be nonzero; the R5F CPU reference computes every element and verifies **all 1024** with tolerance `0.001f`.

The expected first value is 10 for 2mm and 24 for 3mm; diagonal element `[1,1]` is `Rx[33]` in row-major storage.

The earlier debug code printed the **raw IEEE-754 hexadecimal** bit patterns `0x41200000` for `10.0f` and `0x41C00000` for `24.0f`. The *timed* source now prints the **decimal integer values** by converting the float with `(int)Rx[0]` (appropriate here because both expected results are exact integers; this would truncate fractional results). It still checks floating-point values using `fabsf`, and NaNs fail the comparison.

### Recorded successful output

```text
ZCU102 R5: DFX matrix accelerator demo
Sequence: 2mm -> 3mm -> 2mm

2mm ENABLED (initial full bitstream)
2mm: HW[0,0]=10, SW[0,0]=10, mismatches=0/1024
2mm: verification PASS

DPR START: switching to 3mm
Partial-load status=0x00000000
3mm: total DPR switch time = 17183 us
DPR COMPLETE: 3mm ENABLED
3mm: HW[0,0]=24, SW[0,0]=24, mismatches=0/1024
3mm: verification PASS

DPR START: switching to 2mm
Partial-load status=0x00000000
2mm: total DPR switch time = 17177 us
DPR COMPLETE: 2mm ENABLED
2mm restored: HW[0,0]=10, SW[0,0]=10, mismatches=0/1024
2mm restored: verification PASS

ALL THREE TESTS PASSED
```

## 18. How the 17.18 ms switching time was measured

The timed R5F application uses `XTime_GetTime` from `xtime_l.h` and `COUNTS_PER_SECOND` to convert elapsed counter ticks to microseconds.

```c
XTime_GetTime(&start);
/* decouple, reset, load partial through PCAP, release reset, reconnect */
XTime_GetTime(&end);
/* UART prints happen AFTER end */
```

The code computes elapsed ticks (using `u32` subtraction for the short 2019.2 R5F timer measurement) and converts to microseconds using a 64-bit multiplication. Check `COUNTS_PER_SECOND` against the actual platform clock when porting to a different BSP.

**Included:** GPIO register writes, deliberate `usleep` guard delays, cache flush for the staged bitstream, XilFPGA/PCAP call, control release/reconnection.

**Excluded:** UART prints, 2mm/3mm matrix processing and DMA transfers, *initial* `xsct dow -data` staging of partial images, initial full-FPGA JTAG configuration.

| Switch | Full software-controlled switch time |
| --- | ---: |
| 2mm → 3mm | **17,183 μs (17.183 ms)** |
| 3mm → 2mm | **17,177 μs (17.177 ms)** |
| Difference | **6 μs** |

These were **one measured switch per direction** in the log, not a statistical worst-case bound. Both partial files had **5,588,168 bytes**. Approximate full-switch apparent throughput is **325 MB/s**, but **that is not a pure PCAP link-throughput measurement**, because it includes the software overhead and settle delays. For a rigorous characterization, measure PCAP-only time separately, repeat trials, and report variance/min/max with the actual region/Pblock coordinates.

## 19. Troubleshooting: problems encountered in this experiment

### `u_decoupler` missing from Sources hierarchy

**Observed cause:** Edited but unsaved `system_top.v`. Save the file, refresh Sources; check that `pr_decoupler_0.xci` was created and generated. Expected hierarchy is `u_static`, `u_decoupler`, `u_reconfig`.

### GUI says `update_compile_order` not intended in GUI

Informational; GUI updates hierarchy automatically. The command is not needed just to refresh after saving source.

### `get_property PARTITIONS` error

Wrong property for the PR configuration object. Use:

```tcl
get_property PARTITION_CELL_RMS [get_pr_configurations config_1]
get_property PARTITION_CELL_RMS [get_pr_configurations config_2]
```

### `u_reconfig` not listed as reconfigurable

Open synthesized design before running `get_cells -hierarchical -filter {HD.RECONFIGURABLE == 1}`. Confirm project PR flow enabled and that exactly `u_reconfig` is designated. Never accidentally mark the Decoupler static wrapper as reconfigurable.

### Missing arithmetic IP (`fmul`/`fmux`/other helper submodule)

Import **all HLS-generated Verilog dependencies** for the selected RM; when IP `.xci` was used, restore/configure/generate those original IP cores and match their latencies/parameters. This is independent of PR and must be fixed before synthesis. Avoid blindly renaming/generated helper modules if two accelerators use different modules with the same name.

### Partials both 5,588,168 bytes — are they new?

Not proof of freshness. Check modification times in the generated implementation output folders. Parent and child must both have been rebuilt after adding GPIO/Decoupler. A successful `pr_verify` with new DCPs is the stronger structural compatibility check.

### Initial 2mm succeeds, but 3mm produces NaNs or zeroes

We saw this **before** adding Decoupler and GPIO reset. The first test produced valid 2mm output, but after loading 3mm the output was invalid (`0xFFFFFFFF` for `Rx[0]`, with 32 diagonal mismatches). Both DMA channels reported `0x00001002` (idle + interrupt-on-completion). A completed DMA transfer did **not** prove computation was valid. We then introduced a static Decoupler and explicit local reset, re-implemented both configurations, re-generated the bitstreams and obtained all three PASS results. **We did not separately prove whether Decoupler alone or reset alone corrected the result.**

### `Partial-load status=0x00001A02` or no UART output

We encountered failed or non-running JTAG startup when PMUFW/FSBL/PS DDR initialization was incomplete. The successful script explicitly started PMUFW, PS initialization, FSBL, loaded full PL, staged both partials and ran R5F. Don't assume `dow -data` finishing automatically runs the R5F; the script must select its target and `con`.

### `DAP invalid ACK`, `AP transaction error`, DDR `dow -data` hangs

Close concurrent Vitis debugger/XSCT/hw_server users; ensure board power/JTAG is healthy. In our debugging, power cycling after closing duplicate sessions recovered target access. DDR needs correct PS/FSBL initialization before the two 5.6 MB transfers.

### DMA hangs waiting for S2MM

Verify `TLAST` on the final output word, 32-bit stream data width, stream direction and handshakes, accelerator reset released, decouple off, S2MM started before MM2S, and `TKEEP=4'b1111`. Ensure the new RM is truly streaming the same number of words expected by the R5F application. DMA registers may show completion without checking numerical correctness.

### Timing differs from 17.18 ms

Verify the same Pblock, partial file sizes, PCAP path, BSP/timer clock, DDR staging, cache behavior, and `usleep` guard delays. Large PR regions increase configuration bytes even if the current accelerator utilizes only a small fraction of the region. Our Pblock was not optimized for minimum latency.

## 20. Reproduction checklist and references

### Verification gates

- [ ] Vivado/Vitis **2019.2**, correct ZCU102 part.
- [ ] Both HLS accelerators independently generate 32-bit single-precision AXI4-Stream RTL and **all** generated helper modules (`fmul`/`fmux` etc.) are available.
- [ ] Both RM-specific wrappers have the **identical** `reconfig_accel` boundary and correct output `TLAST`.
- [ ] `design_1.bd` validates; DMA is **simple mode**, 32-bit AXI streams, PS DDR path correct.
- [ ] Only `u_reconfig` is marked reconfigurable; `u_static` and `u_decoupler` stay static.
- [ ] `config_1` = `u_reconfig:rm_mm`; `config_2` = `u_reconfig:rm_mmm`.
- [ ] Pblock includes enough LUT/FF/DSP/BRAM/routing resources for **both** kernels.
- [ ] `axi_gpio_0` is **2-bit output**, base **`0xA0010000`**, exported as `gpio_io_o_0[1:0]`.
- [ ] PR Decoupler has **INPUT_AXIS (Slave at RP)** and **OUTPUT_AXIS (Master at RP)**; `TDATA[31:0]`, `TVALID`, `TREADY`, `TLAST` are decoupled to `0` and `TKEEP` is not present.
- [ ] RTL `system_top` contains the expected three instances; saved and hierarchy refreshed.
- [ ] Synthesis passes; `get_cells -hierarchical -filter {HD.RECONFIGURABLE == 1}` returns only `u_reconfig`.
- [ ] Both implementations route successfully; **`pr_verify -full_check` passes**.
- [ ] New full 2mm and both partial `.bit` files generated **after static changes**; timestamps verified.
- [ ] Export new XSA **with bitstream** (`system_top1.xsa` in our setup), and update Vitis R5F platform.
- [ ] R5F ELF rebuilt with new AXI GPIO access, `xilfpga` + `xilsecure` and correct partial byte sizes.
- [ ] XSCT PMUFW → FSBL → full bitstream → DDR staging → R5F start works.
- [ ] UART reports 2mm **10I**, 3mm **24I**, restored 2mm **10I**, **0/1024 mismatches** each.
- [ ] Both switch time measurements report in microseconds **without UART printing inside the measured interval**.

### Official references

- **AMD/Xilinx UG909, Vivado Design Suite User Guide: Partial Reconfiguration (2019.2):** https://docs.amd.com/v/u/2019.2-English/ug909-vivado-partial-reconfiguration
- **AMD/Xilinx UG947, Vivado Partial Reconfiguration Tutorial:** https://docs.amd.com/r/2022.1-English/ug947-vivado-partial-reconfiguration-tutorial/Step-9-Generating-the-Bitstreams (workflow concepts; UI may differ from 2019.2)
- **AMD Partial Reconfiguration Decoupler IP overview:** https://www.amd.com/en/products/adaptive-socs-and-fpgas/intellectual-property/pr-decoupler.html

**Project-specific reproducibility reminder:** This document describes a real successful board test, but the source archive here does not contain the original HLS kernels, generated RM hierarchy or Vivado project files. For a fully reproducible public repository, add the original HLS projects, the exact `reconfig_accel` wrapper(s) for each RM, all required generated arithmetic modules/IP, `design_1.bd`/IP artifacts or rebuild Tcl, Pblock `.xdc`, and a small README giving license/provenance for generated sources. Avoid committing stale build artifacts or misleadingly calling the tutorial a one-click-from-empty-project build.
