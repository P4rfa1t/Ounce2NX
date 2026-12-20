/* Run in an isolated working directory. */
#include "shader_publication.h"
#include <assert.h>
#include <string.h>

int main(void)
{
    const char *marker = "shaders.publish.pending";
    assert(o2n_shader_publication_ready("."));
    FILE *f = fopen(marker, "wbx");
    assert(f && !fclose(f));
    /* Even an empty/torn journal blocks loading. Not-a-directory is an
       error inspecting the marker, not permission to use the pack. */
    assert(!o2n_shader_publication_ready("."));
    assert(!o2n_shader_publication_ready(marker));
    assert(!remove(marker));
    assert(o2n_shader_publication_ready("."));
    char path[O2N_PATH_MAX + 1];
    memset(path, 'a', sizeof(path) - 1);
    path[sizeof(path) - 1] = 0;
    assert(!o2n_shader_publication_ready(path));
    puts("shader publication guard passed");
}
