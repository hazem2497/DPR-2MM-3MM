# Run inside Vivado 2019.2 project (after synth/implement as noted).
puts "--- PR flow ---"
puts "PR_FLOW = [get_property PR_FLOW [current_project]]"
puts "--- Configurations ---"
foreach cfg [get_pr_configurations] {
    puts "$cfg : [get_property PARTITION_CELL_RMS $cfg]"
}
puts "--- Partition definitions / RMs ---"
puts "partition defs: [get_partition_defs]"
puts "reconfig modules: [get_reconfig_modules]"
puts "--- Implementation run statuses ---"
foreach run [get_runs *impl*] {
    puts "$run : [get_property STATUS $run]"
}
# In the open synthesized or implemented design separately:
# get_cells -hierarchical -filter {HD.RECONFIGURABLE == 1}
# Expect: u_reconfig
# When BOTH new routed DCP files exist:
# pr_verify -full_check -initial /home/hazem/dpr_experiment/dpr_vivado/dpr_vivado.runs/impl_1/system_top_routed.dcp -additional /home/hazem/dpr_experiment/dpr_vivado/dpr_vivado.runs/child_0_impl_1/system_top_routed.dcp
