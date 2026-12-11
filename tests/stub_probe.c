/* stub_probe.c — fake hardware probe for the model-free unit tests.
 *
 * The real probe.c queries the ggml backend registry, which would drag ggml
 * into a test binary whose whole point is running without a model, a GPU or an
 * audio server. The tests only need a plausible olas_hw, so this provides one
 * and the plan logic is exercised against it.
 */
#include "probe.h"

#include <string.h>

void olas_probe(olas_hw *hw) {
    if (!hw) return;
    memset(hw, 0, sizeof *hw);
    /* A typical 6-core/12-thread desktop, matching the machine the thread
     * measurements in plan.c were taken on. */
    hw->logical  = 12;
    hw->physical = 6;
    hw->has_smt  = 1;
    hw->mem_total_mb = 32000;
    hw->mem_avail_mb = 16000;
    hw->n_dev = 1;   /* the CPU device */
}

void olas_probe_print(const olas_hw *hw, FILE *out) { (void)hw; (void)out; }
void olas_probe_summary(const olas_hw *hw, char *out, size_t out_sz) {
    (void)hw;
    if (out && out_sz) out[0] = '\0';
}
