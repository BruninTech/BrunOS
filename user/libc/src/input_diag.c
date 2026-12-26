#include <brunos/input_diag.h>

#include <brunos/syscall.h>
#include <stddef.h>

int64_t input_diag_get(struct brunos_input_diag *out, int reset) {
    if (out == NULL) {
        return -14;
    }
    return sys_input_diag(out, reset);
}
