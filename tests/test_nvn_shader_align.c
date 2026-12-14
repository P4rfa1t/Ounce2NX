#include <assert.h>
#include "o2n/nvn_fmt.h"

int main(void)
{
    int32_t value;
    assert(o2n_nvn_device_info(0x67, &value) && value == 256);
    unsigned alignment = (unsigned)value;
    assert(((256u + alignment - 1) & -alignment) == 256u);
    assert(((257u + alignment - 1) & -alignment) == 512u);
    return 0;
}
