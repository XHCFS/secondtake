/* SPDX-License-Identifier: Apache-2.0 */
#ifndef NBC_H
#define NBC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* NBC3 stores a microscope recording without losing a bit
 * like FLAC for brain imaging, every pixel comes back as the microscope wrote it
 * a stream is one header then one packet per frame
 * the caller stores the header and the size of each packet, in a file or a video container
 * FORMAT.md describes every byte
 *
 * samples are 16-bit in the byte order of the machine, row by row
 * signed samples are passed through the same pointer with their bits unchanged */

/* size of the stream header in bytes */
#define NBC_HEADER_SIZE 16

/* first byte of a packet, any of these */
#define NBC_KEY 1     /* key frame, decoding can start here */
#define NBC_WEIGHTS 2 /* new neighbour weights come before the pixels */

#define NBC_CRC 0xc0  /* both bits set for a packet with a checksum */

enum { NBC_OK, NBC_ERROR, NBC_BAD_CRC };

typedef struct NbcEncoder NbcEncoder;
typedef struct NbcDecoder NbcDecoder;

void nbc_write_header(uint8_t header[NBC_HEADER_SIZE], int height, int width, int is_signed);

/* returns 0, or -1 when it is not an NBC3 header or the frame size is out of range */
int nbc_read_header(const uint8_t header[NBC_HEADER_SIZE], int *height, int *width, int *is_signed);

/* largest packet a frame of this size can give in bytes, used to allocate */
size_t nbc_packet_bound(int height, int width);

/* returns NULL when memory runs out or the frame has no pixel or more than 2^24 */
NbcEncoder *nbc_encoder_new(int height, int width, int is_signed);
void nbc_encoder_free(NbcEncoder *encoder);

/* codes the next frame and returns the size of its packet
 * packet has room for nbc_packet_bound bytes
 * when key is set the frame is coded alone and the model starts afresh
 * the first frame is always a key frame
 *
 * the encoder learns the neighbour weights from frames 8 to 108
 * live, they are sent with frame 109
 * an earlier key frame is followed by the weights known so far
 * then learning goes on from 8 frames after it
 * and the final weights are sent once it has seen 101 frames
 * with less than 9 frames from key to key there is nothing to learn from
 *
 * with the whole movie at hand, code its first 109 frames and drop the packets
 * then code the movie from the start with key set on frame 0
 * the weights are kept and sent with frame 1, which makes a smaller stream */
size_t nbc_encode(NbcEncoder *encoder, const uint16_t *frame, int key, uint8_t *packet);

/* use the stream header to select checked or legacy packets
 * returns NULL for an invalid header or when memory runs out */
NbcDecoder *nbc_decoder_from_header(const uint8_t header[NBC_HEADER_SIZE]);

/* without a header the decoder expects checksums like the 0.2 encoder writes
 * 0.1 streams need nbc_decoder_from_header with their own header */
NbcDecoder *nbc_decoder_new(int height, int width, int is_signed);
void nbc_decoder_free(NbcDecoder *decoder);

/* returns NBC_BAD_CRC for a missing or incorrect checksum, NBC_ERROR for other failures
 * returns NBC_OK before the first packet and after a successful decode */
int nbc_decoder_last_error(const NbcDecoder *decoder);

/* decodes one packet into frame, which has room for height x width samples
 * returns 0 on success
 * returns -1 for damage
 * after an error the samples in frame mean nothing
 * every packet is then refused until the next key frame */
int nbc_decode(NbcDecoder *decoder, const uint8_t *packet, size_t size, uint16_t *frame);

#ifdef __cplusplus
}
#endif

#endif
