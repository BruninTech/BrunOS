#include <brunos/proc.h>
#include <brunos/syscall.h>

int64_t proc_list(struct brunos_proc_snapshot *out) {
    return sys_proc_list(out);
}
