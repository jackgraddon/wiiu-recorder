/* Mac preview stand-in: OSGetSharedData returns a desktop font instead of the console's system font. */
#pragma once
#include <stdint.h>
typedef enum { OS_SHAREDDATATYPE_FONT_STANDARD = 2 } OSSharedDataType;
int OSGetSharedData(OSSharedDataType type, uint32_t unk, void **addr, uint32_t *size);
