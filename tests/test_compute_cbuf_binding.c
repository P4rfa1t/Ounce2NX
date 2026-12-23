/* o2n_compute_cbuf_binding (o2n/dksh_edit.h): the uniform binding a compute
   program can read a game buffer at as a constant bank. deko3d binds only
   bindings 0 to 5 of a compute job as constant banks (2 to 7); 0 is the
   runtime's support block.

   gcc -std=c11 -Wall -Wextra -Werror -Iinclude tests/test_compute_cbuf_binding.c \
       src/common/dksh_edit.c -o /tmp/t && /tmp/t */

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/dksh_edit.h"

int main(void)
{
    bool add = true;

    /* A binding below 6 already reads it: that one, nothing to add. */
    const uint8_t reuse[] = {1, 1, 3, 3};
    assert(o2n_compute_cbuf_binding(reuse, 2, 3, &add) == 3 && !add);

    /* At binding 7 it is not a constant bank: the lowest free binding. */
    const uint8_t at7[] = {7, 4};
    assert(o2n_compute_cbuf_binding(at7, 1, 4, &add) == 1 && add);

    /* The lowest free one, never 0. */
    const uint8_t some[] = {1, 1, 2, 3, 3, 4};
    assert(o2n_compute_cbuf_binding(some, 3, 9, &add) == 4 && add);
    assert(o2n_compute_cbuf_binding(NULL, 0, 3, &add) == 1 && add);

    /* 1 to 5 taken: none (6 and 7 are free but no constant banks). */
    const uint8_t full[] = {1, 1, 2, 3, 3, 4, 4, 5, 5, 6};
    add = true;
    assert(o2n_compute_cbuf_binding(full, 5, 9, &add) == 0 && !add);

    /* Taken at 6 and 7 changes nothing below. */
    const uint8_t high[] = {6, 7, 7, 8, 1, 1};
    assert(o2n_compute_cbuf_binding(high, 3, 7, &add) == 2 && add);
    return 0;
}
