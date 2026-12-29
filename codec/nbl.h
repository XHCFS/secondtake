/* SPDX-License-Identifier: Apache-2.0 */
#ifndef NBL_H
#define NBL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* NBL1 stores a microscope recording in a size chosen beforehand
 * like MP3 for brain imaging, it loses detail but keeps the level of the noise and the signal of the cells
 * a stream is one header, then blocks of frames
 * a block is one packet that describes it, then one packet for every 8 frames
 * the caller stores the header and the size of each packet, in a file or a video container
 * FORMAT.md describes every byte
 *
 * what it does not keep:
 * each pixel has one noise level for a whole block
 * when the laser power changes inside a block, the quiet part comes back with too much noise
 * unsigned samples cannot go below 0, so a very dim recording comes back brighter and with less noise
 * flicker of the whole image counts as noise of every pixel and makes the loss larger
 *
 * samples are 16-bit in the byte order of the machine, row by row
 * signed samples are passed through the same pointer with their bits unchanged
 *
 * every machine decodes the same samples when the library is built
 * without -ffast-math and with -ffp-contract=off */

/* size of the stream header in bytes */
#define NBL_HEADER_SIZE 16

/* most frames in one packet */
#define NBL_GROUP 8

#define NBL_BLOCK 1   /* first byte of a block packet has this bit set */
#define NBL_CRC 0xc0  /* both bits set for a packet with a checksum */

enum { NBL_OK, NBL_ERROR, NBL_BAD_CRC };

typedef struct NblEncoder NblEncoder;
typedef struct NblDecoder NblDecoder;

void nbl_write_header(uint8_t header[NBL_HEADER_SIZE], int height, int width, int is_signed);

/* returns 0, or -1 when it is not an NBL1 header or the frame size is out of range */
int nbl_read_header(const uint8_t header[NBL_HEADER_SIZE], int *height, int *width, int *is_signed);

/* frames of the next block when this many are left
 * a block holds 256 MB of samples or 256 frames, whichever is more
 * the last one is between half as long and one and a half times as long */
int nbl_block_frames(int height, int width, int frames_left);

/* returns NULL when memory runs out or the frame size is out of range */
NblEncoder *nbl_encoder_new(int height, int width, int is_signed);
void nbl_encoder_free(NblEncoder *encoder);

/* codes the next block, at least target times smaller than its samples
 * the sizes of its packets, 7 bits a byte, and the stream header count as part of it
 * returns the number of packets
 * 0 when the block cannot be made that small
 * -1 when memory runs out */
int nbl_encode(NblEncoder *encoder, const uint16_t *frames, int count, double target);

/* copies rows of one frame of the block, from row y on
 * returns 0, or -1 when it cannot */
typedef int (*NblRead)(void *source, int frame, int y, int rows, uint16_t *to);

/* nbl_encode for a block that stays in a file, saves the memory for its samples
 * gives the same packets
 * reads every row several times
 * also returns -1 when read does */
int nbl_encode_from(NblEncoder *encoder, NblRead read, void *source, int count, double target);

/* packet i of the last block, valid until the next block is coded */
const uint8_t *nbl_packet(const NblEncoder *encoder, int i, size_t *size);

/* use the stream header to select checked or legacy packets
 * returns NULL for an invalid header or when memory runs out */
NblDecoder *nbl_decoder_from_header(const uint8_t header[NBL_HEADER_SIZE]);

/* without a header the decoder expects checksums like the 0.2 encoder writes
 * 0.1 streams need nbl_decoder_from_header with their own header */
NblDecoder *nbl_decoder_new(int height, int width, int is_signed);
void nbl_decoder_free(NblDecoder *decoder);

/* returns NBL_BAD_CRC for a missing or incorrect checksum, NBL_ERROR for other failures
 * returns NBL_OK before the first packet and after a successful decode */
int nbl_decoder_last_error(const NblDecoder *decoder);

/* decodes one packet into frames, which has room for NBL_GROUP frames
 * returns the number of frames
 * returns 0 for the packet that starts a block
 * returns -1 for damage or when memory runs out
 * after an error frames holds wrong samples
 * every packet is then refused until the next block starts */
int nbl_decode(NblDecoder *decoder, const uint8_t *packet, size_t size, uint16_t *frames);

/* frames of this block that are still to come
 * when it's not 0 at the start of the next block or at the end of the stream, packets were lost */
int nbl_frames_left(const NblDecoder *decoder);

#ifdef __cplusplus
}
#endif

#endif
