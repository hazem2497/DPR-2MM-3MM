`timescale 1ns / 1ps

module system_top;
    wire accel_clk;
    wire [0:0] accel_resetn;

    // AXI GPIO: bit 0 decouple, bit 1 reset RM.
    wire [1:0] gpio_control;
    wire decouple = gpio_control[0];
    wire accel_reset = gpio_control[1];
    wire reconfig_resetn = accel_resetn[0] & ~accel_reset;
    wire decouple_status;

    // Static DMA to decoupler
    wire [31:0] dma_in_tdata;
    wire dma_in_tvalid, dma_in_tready, dma_in_tlast;
    wire [3:0] dma_in_tkeep;

    // Decoupler to static DMA
    wire [31:0] dma_out_tdata;
    wire dma_out_tvalid, dma_out_tready, dma_out_tlast;
    wire [3:0] dma_out_tkeep;

    // Decoupler to dynamic module
    wire [31:0] accel_in_tdata;
    wire accel_in_tvalid, accel_in_tready, accel_in_tlast;

    // Dynamic module to decoupler
    wire [31:0] accel_out_tdata;
    wire accel_out_tvalid, accel_out_tready, accel_out_tlast;

    // Each output is a complete 32-bit floating-point word.
    assign dma_out_tkeep = 4'b1111;

    // Vivado IP Integrator design_1: PS + AXI DMA + AXI GPIO.
    design_1_wrapper u_static (
        .accel_clk(accel_clk),
        .accel_resetn(accel_resetn),
        .gpio_io_o_0(gpio_control),

        .M_AXIS_MM2S_0_tdata(dma_in_tdata),
        .M_AXIS_MM2S_0_tkeep(dma_in_tkeep),
        .M_AXIS_MM2S_0_tvalid(dma_in_tvalid),
        .M_AXIS_MM2S_0_tready(dma_in_tready),
        .M_AXIS_MM2S_0_tlast(dma_in_tlast),

        .S_AXIS_S2MM_0_tdata(dma_out_tdata),
        .S_AXIS_S2MM_0_tkeep(dma_out_tkeep),
        .S_AXIS_S2MM_0_tvalid(dma_out_tvalid),
        .S_AXIS_S2MM_0_tready(dma_out_tready),
        .S_AXIS_S2MM_0_tlast(dma_out_tlast)
    );

    // This IP must stay STATIC. The two interfaces use the exact ports
    // of the generated Vivado 2019.2 pr_decoupler_0_stub.v.
    pr_decoupler_0 u_decoupler (
        .decouple(decouple),
        .decouple_status(decouple_status),

        .s_INPUT_AXIS_TDATA(dma_in_tdata),
        .s_INPUT_AXIS_TVALID(dma_in_tvalid),
        .s_INPUT_AXIS_TREADY(dma_in_tready),
        .s_INPUT_AXIS_TLAST(dma_in_tlast),
        .rp_INPUT_AXIS_TDATA(accel_in_tdata),
        .rp_INPUT_AXIS_TVALID(accel_in_tvalid),
        .rp_INPUT_AXIS_TREADY(accel_in_tready),
        .rp_INPUT_AXIS_TLAST(accel_in_tlast),

        .rp_OUTPUT_AXIS_TDATA(accel_out_tdata),
        .rp_OUTPUT_AXIS_TVALID(accel_out_tvalid),
        .rp_OUTPUT_AXIS_TREADY(accel_out_tready),
        .rp_OUTPUT_AXIS_TLAST(accel_out_tlast),
        .s_OUTPUT_AXIS_TDATA(dma_out_tdata),
        .s_OUTPUT_AXIS_TVALID(dma_out_tvalid),
        .s_OUTPUT_AXIS_TREADY(dma_out_tready),
        .s_OUTPUT_AXIS_TLAST(dma_out_tlast)
    );

    // ONLY THIS INSTANCE IS RECONFIGURABLE. The mm and mmm RMs must
    // implement the same reconfig_accel module/port contract.
    reconfig_accel u_reconfig (
        .ap_clk(accel_clk),
        .ap_rst_n(reconfig_resetn),
        .in_A_TDATA(accel_in_tdata),
        .in_A_TVALID(accel_in_tvalid),
        .in_A_TREADY(accel_in_tready),
        .in_A_TLAST(accel_in_tlast),
        .out_C_TDATA(accel_out_tdata),
        .out_C_TVALID(accel_out_tvalid),
        .out_C_TREADY(accel_out_tready),
        .out_C_TLAST(accel_out_tlast)
    );
endmodule
