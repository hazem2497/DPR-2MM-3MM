# HLS source/import placeholder — important for a faithful build

The confirmed experiment imported HLS-generated RTL for `mm` (2mm) and `mmm` (3mm) from each project's `solution1/syn/verilog/`. Those original generated Verilog trees and original C++ kernels were not attached to the documentation request, so they are **not reconstructed or invented** here.

To complete this repo, add for each RM:

1. Original HLS `.cpp` / headers / solution Tcl / clock / reports where available.
2. Original `solution1/syn/verilog/` generated RTL with the top module and all instantiated arithmetic/helper modules (e.g. floating-point `fmul` and any `fmux`-like generated helpers; exact names depend on synthesis).
3. Any exported `.xci` IP dependencies and their parameters/netlists (where license permits).
4. The **exact** `reconfig_accel` wrapper for `rm_mm`, and the **exact** wrapper for `rm_mmm`; both must expose identical ports, as specified in the root README.
5. The Vivado constraints (`.xdc`) assigning the reconfigurable region/Pblock, and the actual project/RM source membership.

Do **not** assume the interface-only `reconfig_accel` declaration in README is functional RTL. A stub won't perform calculations and must not be used as a replacement for your HLS IP.
