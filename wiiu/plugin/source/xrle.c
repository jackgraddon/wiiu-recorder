/* Reuse the upstream 3DS recorder's portable XOR-RLE codec (MIT, codec/source/codec.c) for .rwu frames.
 * Its stream is defined little-endian byte by byte, so it is identical on the big-endian Wii U. */
#include "../../../codec/source/codec.c"
