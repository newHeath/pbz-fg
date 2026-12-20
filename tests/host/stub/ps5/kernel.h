/* tests/host/stub/ps5/kernel.h - the SDK header's two lookups loader/sensors.c uses, for the PC build of
 * tests/host/sensors_test.c (the test has the functions). SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef NG_TEST_STUB_PS5_KERNEL_H
#define NG_TEST_STUB_PS5_KERNEL_H

#include <stdint.h>
#include <sys/types.h>

int kernel_dynlib_handle(pid_t pid, const char *name, uint32_t *handle);
intptr_t kernel_dynlib_dlsym(pid_t pid, uint32_t handle, const char *sym);

#endif
