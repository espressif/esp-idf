#include <stdio.h>
#include "sdkconfig.h"

#if CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY
static volatile unsigned char extram_bss_probe[32];
#endif

void func4(void)
{
    printf("Hello from func4!\n");
#if CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY
    extram_bss_probe[0] = 1;
#endif
}
