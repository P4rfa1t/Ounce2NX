/* onepass.c: the program NCA straight into the NSP. GPL-2.0, as hacBrewPack. */
#ifndef HACBREWPACK_ONEPASS_H
#define HACBREWPACK_ONEPASS_H

#include <stdio.h>
#include "cnmt.h"
#include "settings.h"

uint64_t onepass_header_size(int count);
void onepass_create_program(hbp_settings_t *settings, cnmt_ctx_t *cnmt_ctx, FILE *nsp, uint64_t base);
void onepass_finish_nsp(hbp_settings_t *settings, cnmt_ctx_t *cnmt_ctx, FILE *nsp, int count);

#endif
