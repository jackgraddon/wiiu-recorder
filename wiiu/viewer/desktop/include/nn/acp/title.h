/* Mac preview stand-in: a few known game names instead of the console's title metadata. */
#pragma once
#include <stdint.h>
typedef struct { char longname_en[512]; } ACPMetaXml;
#define ACP_RESULT_SUCCESS 0
int ACPGetTitleMetaXml(uint64_t tid, ACPMetaXml *meta);
