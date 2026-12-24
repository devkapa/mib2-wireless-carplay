#ifndef MFI_H
#define MFI_H
#include "plat.h"
/* load APSMFiSAP_* from the stock libairplay.so; 0 = available */
int mfi_init(void (*log)(const char *, ...));
/* one /auth-setup exchange; 0 = ok, reply bytes in out */
int mfi_exchange(const u8 *in, u32 inlen, u8 *out, u32 cap, u32 *outlen);
#endif
