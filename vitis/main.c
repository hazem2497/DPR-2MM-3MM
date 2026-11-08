/* ZCU102 / Vitis 2019.2 / Cortex-R5 standalone.
 * DFX experiment: 2mm -> 3mm -> 2mm.
 * Timer covers full accelerator switch (isolation through reconnection),
 * with no UART printing inside the timed interval.
 * The initial full bitstream contains 2mm. Partial images are staged
 * in DDR via XSCT before the R5F starts.
 */
#include <math.h>
#include <string.h>
#include "xparameters.h"
#include "xaxidma.h"
#include "xil_cache.h"
#include "xil_io.h"
#include "xil_printf.h"
#include "xilfpga.h"
#include "xstatus.h"
#include "xtime_l.h"
#include "sleep.h"

#define N                     32U
#define MAT_ELEMS             (N * N)
#define IN_ELEMS              (4U * MAT_ELEMS)
#define IN_BYTES              (IN_ELEMS * sizeof(float))
#define OUT_BYTES             (MAT_ELEMS * sizeof(float))
#define DMA_DEVICE_ID         XPAR_AXIDMA_0_DEVICE_ID
#define DMA_POLL_LIMIT        100000000U
#define TOL                   0.001f

/* AXI GPIO at address assigned by Vivado Address Editor. */
#define DPR_GPIO_BASE         0xA0010000U
#define GPIO_DATA_OFFSET      0x0U
#define GPIO_TRI_OFFSET       0x4U
#define GPIO_DECOUPLE         0x1U
#define GPIO_ACCEL_RESET      0x2U

/* Addresses and sizes must match script.tcl and generated partial images. */
#define MM_PARTIAL_ADDR       0x30000000U
#define MMM_PARTIAL_ADDR      0x34000000U
#define MM_PARTIAL_BYTES      5588168U
#define MMM_PARTIAL_BYTES     5588168U

static XFpga Fpga;
static XAxiDma Dma;
static float Tx[IN_ELEMS] __attribute__((aligned(64)));
static float Rx[MAT_ELEMS] __attribute__((aligned(64)));
static float Tmp1[MAT_ELEMS] __attribute__((aligned(64)));
static float Tmp2[MAT_ELEMS] __attribute__((aligned(64)));
static float Ref[MAT_ELEMS] __attribute__((aligned(64)));

static void gpio_write(u32 value)
{
    Xil_Out32(DPR_GPIO_BASE + GPIO_DATA_OFFSET, value);
    (void)Xil_In32(DPR_GPIO_BASE + GPIO_DATA_OFFSET);
}

static void gpio_initialize(void)
{
    /* In the AXI GPIO TRI register, 0 configures an output. */
    Xil_Out32(DPR_GPIO_BASE + GPIO_TRI_OFFSET, 0U);
    gpio_write(0U);
}

static int dma_setup(void)
{
    XAxiDma_Config *cfg = XAxiDma_LookupConfig(DMA_DEVICE_ID);
    if (!cfg) { xil_printf("DMA config missing\r\n"); return XST_FAILURE; }
    if (XAxiDma_CfgInitialize(&Dma, cfg) != XST_SUCCESS) {
        xil_printf("DMA initialization failed\r\n"); return XST_FAILURE;
    }
    if (XAxiDma_HasSg(&Dma)) {
        xil_printf("Expected simple DMA, got scatter-gather\r\n"); return XST_FAILURE;
    }
    XAxiDma_IntrDisable(&Dma, XAXIDMA_IRQ_ALL_MASK, XAXIDMA_DMA_TO_DEVICE);
    XAxiDma_IntrDisable(&Dma, XAXIDMA_IRQ_ALL_MASK, XAXIDMA_DEVICE_TO_DMA);
    return XST_SUCCESS;
}

/* Four 32x32 diagonal matrices A=I, B=2I, C=3I, D=4I. */
static void make_input(void)
{
    unsigned m, r, c;
    const float diagonal[4] = {1.0f, 2.0f, 3.0f, 4.0f};
    for (m = 0; m < 4U; ++m)
        for (r = 0; r < N; ++r)
            for (c = 0; c < N; ++c)
                Tx[m * MAT_ELEMS + r * N + c] = (r == c) ? diagonal[m] : 0.0f;
}

static void matmul(const float *a, const float *b, float *out)
{
    unsigned r, c, k;
    for (r = 0; r < N; ++r)
        for (c = 0; c < N; ++c) {
            float sum = 0.0f;
            for (k = 0; k < N; ++k) sum += a[r * N + k] * b[k * N + c];
            out[r * N + c] = sum;
        }
}

static void cpu_reference(int three_mm)
{
    const float *A = &Tx[0], *B = &Tx[MAT_ELEMS];
    const float *C = &Tx[2U * MAT_ELEMS], *D = &Tx[3U * MAT_ELEMS];
    unsigned i;
    matmul(A, B, Tmp1);
    if (three_mm) {
        matmul(C, D, Tmp2);
        matmul(Tmp1, Tmp2, Ref);
    } else {
        matmul(Tmp1, C, Ref);
        for (i = 0; i < MAT_ELEMS; ++i) Ref[i] += D[i];
    }
}

static int dma_transfer(void)
{
    u32 spins;
    memset(Rx, 0, sizeof(Rx));
    Xil_DCacheFlushRange((UINTPTR)Tx, (u32)sizeof(Tx));
    Xil_DCacheFlushRange((UINTPTR)Rx, (u32)sizeof(Rx));

    if (XAxiDma_SimpleTransfer(&Dma, (UINTPTR)Rx, (u32)OUT_BYTES,
                               XAXIDMA_DEVICE_TO_DMA) != XST_SUCCESS) {
        xil_printf("S2MM start failed\r\n"); return XST_FAILURE;
    }
    if (XAxiDma_SimpleTransfer(&Dma, (UINTPTR)Tx, (u32)IN_BYTES,
                               XAXIDMA_DMA_TO_DEVICE) != XST_SUCCESS) {
        xil_printf("MM2S start failed\r\n"); return XST_FAILURE;
    }
    for (spins = 0; spins < DMA_POLL_LIMIT; ++spins) {
        if (!XAxiDma_Busy(&Dma, XAXIDMA_DMA_TO_DEVICE) &&
            !XAxiDma_Busy(&Dma, XAXIDMA_DEVICE_TO_DMA)) break;
    }
    if (spins == DMA_POLL_LIMIT) {
        xil_printf("DMA TIMEOUT: stopping before DPR\r\n");
        return XST_FAILURE;
    }
    Xil_DCacheInvalidateRange((UINTPTR)Rx, (u32)sizeof(Rx));
    return XST_SUCCESS;
}

static int run_and_check(const char *tag, int three_mm)
{
    unsigned i, errors = 0;
    cpu_reference(three_mm);
    if (dma_transfer() != XST_SUCCESS) return XST_FAILURE;
    for (i = 0; i < MAT_ELEMS; ++i) {
        float err = fabsf(Rx[i] - Ref[i]);
        if (!(err <= TOL)) {
            ++errors;
            if (errors <= 4U)
                xil_printf("  mismatch at [%d,%d]\r\n", (int)(i / N), (int)(i % N));
        }
    }
    /* Current diagonal test uses exact integer results (10 and 24).
       Cast converts the float VALUE to decimal integer, not its raw bits. */
    xil_printf("%s: HW[0,0]=%d, SW[0,0]=%d, mismatches=%d/%d\r\n",
               tag, (int)Rx[0], (int)Ref[0], (int)errors, (int)MAT_ELEMS);
    xil_printf("%s: verification %s\r\n", tag, errors ? "FAIL" : "PASS");
    return errors ? XST_FAILURE : XST_SUCCESS;
}

/* No xil_printf here: invoked inside the timed DPR interval. */
static u32 load_partial(UINTPTR address, u32 size)
{
    if (size == 0U || (address & 3U)) return XST_FAILURE;
    Xil_DCacheFlushRange(address, size);
    return XFpga_PL_BitStream_Load(&Fpga, address, (UINTPTR)size,
                                   XFPGA_PARTIAL_EN);
}

static int switch_accelerator(const char *name, UINTPTR address, u32 size)
{
    XTime start, end;
    u32 status;
    u32 elapsed_ticks;
    u64 elapsed_us;

    xil_printf("\r\nDPR START: switching to %s\r\n", name);

    if (XAxiDma_Busy(&Dma, XAXIDMA_DMA_TO_DEVICE) ||
        XAxiDma_Busy(&Dma, XAXIDMA_DEVICE_TO_DMA)) {
        xil_printf("DMA busy; refusing DPR\r\n");
        return XST_FAILURE;
    }

    /* Timed interval: isolation -> reset -> PCAP load -> reset release
       -> AXI stream reconnection. No UART printing inside this interval. */
    XTime_GetTime(&start);

    gpio_write(GPIO_DECOUPLE);
    usleep(10);
    gpio_write(GPIO_DECOUPLE | GPIO_ACCEL_RESET);
    usleep(10);

    status = load_partial(address, size);

    if (status == XFPGA_SUCCESS) {
        gpio_write(GPIO_DECOUPLE);  /* release reset while isolated */
        usleep(100);
        gpio_write(0U);            /* reconnect both streams */
        usleep(10);
    }
    /* On failure, keep accelerator isolated and in reset. */
    XTime_GetTime(&end);

    /* Cortex-R5 XTime is commonly a 32-bit counter; unsigned subtraction
       handles a single counter wrap for these short measurements. */
    elapsed_ticks = (u32)(end - start);
    elapsed_us = ((u64)elapsed_ticks * 1000000ULL) /
                 (u64)COUNTS_PER_SECOND;

    xil_printf("Partial-load status=0x%08lx\r\n", (unsigned long)status);
    xil_printf("%s: total DPR switch time = %lu us\r\n",
               name, (unsigned long)elapsed_us);
    if (status != XFPGA_SUCCESS) {
        xil_printf("DPR failed; accelerator remains isolated/reset\r\n");
        return XST_FAILURE;
    }
    xil_printf("DPR COMPLETE: %s ENABLED\r\n", name);
    return XST_SUCCESS;
}

int main(void)
{
    xil_printf("\r\nZCU102 R5: DFX matrix accelerator demo\r\n");
    xil_printf("Sequence: 2mm -> 3mm -> 2mm\r\n");

    gpio_initialize();
    make_input();
    if (dma_setup() != XST_SUCCESS) return XST_FAILURE;
    if (XFpga_Initialize(&Fpga) != XFPGA_SUCCESS) {
        xil_printf("XFpga initialization failed\r\n");
        return XST_FAILURE;
    }

    xil_printf("\r\n2mm ENABLED (initial full bitstream)\r\n");
    if (run_and_check("2mm", 0) != XST_SUCCESS) return XST_FAILURE;

    if (switch_accelerator("3mm", MMM_PARTIAL_ADDR, MMM_PARTIAL_BYTES) != XST_SUCCESS)
        return XST_FAILURE;
    if (run_and_check("3mm", 1) != XST_SUCCESS) return XST_FAILURE;

    if (switch_accelerator("2mm", MM_PARTIAL_ADDR, MM_PARTIAL_BYTES) != XST_SUCCESS)
        return XST_FAILURE;
    if (run_and_check("2mm restored", 0) != XST_SUCCESS) return XST_FAILURE;

    xil_printf("\r\nALL THREE TESTS PASSED\r\n");
    while (1) { usleep(1000000); }
}
