# cython: language_level=3
from libc.stdint cimport uint8_t, uint16_t

import numpy as np

cdef extern from "nbc.h" nogil:
    enum:
        NBC_HEADER_SIZE
        NBC_BAD_CRC
    ctypedef struct NbcEncoder
    ctypedef struct NbcDecoder
    void nbc_write_header(uint8_t *header, int height, int width, int is_signed)
    int nbc_read_header(const uint8_t *header, int *height, int *width, int *is_signed)
    size_t nbc_packet_bound(int height, int width)
    NbcEncoder *nbc_encoder_new(int height, int width, int is_signed)
    void nbc_encoder_free(NbcEncoder *encoder)
    size_t nbc_encode(NbcEncoder *encoder, const uint16_t *frame, int key, uint8_t *packet)
    NbcDecoder *nbc_decoder_from_header(const uint8_t *header)
    int nbc_decoder_last_error(const NbcDecoder *decoder)
    void nbc_decoder_free(NbcDecoder *decoder)
    int nbc_decode(NbcDecoder *decoder, const uint8_t *packet, size_t size, uint16_t *frame)

cdef extern from "nbl.h" nogil:
    enum:
        NBL_HEADER_SIZE
        NBL_GROUP
        NBL_BLOCK
        NBL_BAD_CRC
    ctypedef struct NblEncoder
    ctypedef struct NblDecoder
    void nbl_write_header(uint8_t *header, int height, int width, int is_signed)
    int nbl_read_header(const uint8_t *header, int *height, int *width, int *is_signed)
    int nbl_block_frames(int height, int width, int frames_left)
    NblEncoder *nbl_encoder_new(int height, int width, int is_signed)
    void nbl_encoder_free(NblEncoder *encoder)
    int nbl_encode(NblEncoder *encoder, const uint16_t *frames, int count, double target)
    const uint8_t *nbl_packet(const NblEncoder *encoder, int i, size_t *size)
    NblDecoder *nbl_decoder_from_header(const uint8_t *header)
    int nbl_decoder_last_error(const NblDecoder *decoder)
    void nbl_decoder_free(NblDecoder *decoder)
    int nbl_decode(NblDecoder *decoder, const uint8_t *packet, size_t size, uint16_t *frames)
    int nbl_frames_left(const NblDecoder *decoder)

cdef enum:
    FIT_FRAMES = 109


def check(shape, dtype):
    if len(shape) != 3 or dtype not in (np.int16, np.uint16):
        raise ValueError(
            f"need (frames, height, width) of int16 or uint16 in native byte order, not {tuple(shape)} of {dtype.str}"
        )


def plain_ratio(ratio):
    """The ratio as a number that JSON can hold."""
    if ratio is None:
        return None
    if not 1 <= ratio < np.inf:
        raise ValueError(f"ratio must be a number from 1, not {ratio}")
    return float(ratio)


cdef bytes with_size(const uint8_t *packet, size_t size):
    cdef uint8_t[4] head
    cdef size_t rest = size
    cdef int n = 0
    if size >> 28:
        raise ValueError("frames are too large for this ratio")
    while rest > 127:
        head[n] = rest & 127 | 128
        rest >>= 7
        n += 1
    head[n] = rest
    return head[:n + 1] + packet[:size]


cdef lossless(movie, bint is_signed, double ratio=0):
    """With a ratio, None as soon as the stream is too large for it."""
    cdef int height = movie.shape[1], width = movie.shape[2]
    cdef const uint16_t[:, :, ::1] frames = movie
    cdef uint8_t[::1] packet
    cdef uint8_t[NBC_HEADER_SIZE] header
    cdef Py_ssize_t t
    cdef size_t size
    cdef double total = NBC_HEADER_SIZE, raw = movie.nbytes
    cdef NbcEncoder *encoder = nbc_encoder_new(height, width, is_signed)
    if not encoder:
        raise ValueError("out of memory or frame size out of range")
    try:
        packet = bytearray(nbc_packet_bound(height, width))
        with nogil:
            for t in range(min(frames.shape[0], FIT_FRAMES)):
                nbc_encode(encoder, &frames[t, 0, 0], 0, &packet[0])
        nbc_write_header(header, height, width, is_signed)
        parts = [header[:NBC_HEADER_SIZE]]
        for t in range(frames.shape[0]):
            with nogil:
                size = nbc_encode(encoder, &frames[t, 0, 0], t == 0, &packet[0])
            parts.append(with_size(&packet[0], size))
            total += len(parts[-1])
            if total * ratio > raw:
                return None
        return b"".join(parts)
    finally:
        nbc_encoder_free(encoder)


cdef lossy(movie, bint is_signed, double ratio):
    """None when the movie cannot be made that small."""
    cdef int height = movie.shape[1], width = movie.shape[2], count, packets, i
    cdef const uint16_t[:, :, ::1] frames = movie
    cdef uint8_t[NBL_HEADER_SIZE] header
    cdef const uint8_t *packet
    cdef Py_ssize_t t = 0
    cdef size_t size
    cdef NblEncoder *encoder = nbl_encoder_new(height, width, is_signed)
    if not encoder:
        raise MemoryError
    try:
        nbl_write_header(header, height, width, is_signed)
        parts = [header[:NBL_HEADER_SIZE]]
        while t < frames.shape[0]:
            count = nbl_block_frames(height, width, frames.shape[0] - t)
            with nogil:
                packets = nbl_encode(encoder, &frames[t, 0, 0], count, ratio)
            if packets < 0:
                raise MemoryError
            if not packets:
                return None
            for i in range(packets):
                packet = nbl_packet(encoder, i, &size)
                parts.append(with_size(packet, size))
            t += count
        return b"".join(parts)
    finally:
        nbl_encoder_free(encoder)


def encode(movie, ratio=None):
    """Compress an int16 or uint16 array of shape (frames, height, width).

    Without a ratio every pixel is kept. With a ratio the result is at least that many times smaller than the array
    and loses detail, unless it can be that small without loss. A movie that cannot be made that small, such as one
    of less than 16 frames, is stored without loss and is then larger than asked for.

    Returns the content of an .nbc or .nbl file. It starts with NBC3 when nothing was lost and with NBL1 otherwise.
    """
    movie = np.asarray(movie)
    check(movie.shape, movie.dtype)
    ratio = plain_ratio(ratio)
    is_signed = movie.dtype == np.int16
    movie = np.ascontiguousarray(movie).view(np.uint16)
    if ratio is None:
        return lossless(movie, is_signed)
    return lossless(movie, is_signed, ratio) or lossy(movie, is_signed, ratio) or lossless(movie, is_signed)


def decode(data, shape=None):
    """Return the movie that encode() has stored, or raise ValueError when the data are damaged.

    With a shape, a movie of any other shape is refused before it takes much memory.
    Packets written since version 0.2 have a checksum. Older packets are read without one.
    """
    cdef const uint8_t[::1] stream = data
    cdef size_t at = NBC_HEADER_SIZE, end = stream.shape[0], size
    cdef Py_ssize_t t = 0, i, room, most
    cdef int height, width, is_signed, shift, byte, n
    cdef bint is_lossy = end >= NBL_HEADER_SIZE and not nbl_read_header(&stream[0], &height, &width, &is_signed)
    if not is_lossy and (end < NBC_HEADER_SIZE or nbc_read_header(&stream[0], &height, &width, &is_signed)):
        raise ValueError("not an NBC3 or NBL1 stream")
    if shape is not None and (height, width) != tuple(shape[1:]):
        raise ValueError(f"frames are {height} x {width}, not {' x '.join(map(str, shape[1:]))}")
    packets = []
    while at < end:
        size = shift = 0
        byte = 128
        while byte > 127:
            if at == end or shift == 28:
                raise ValueError(f"packet {len(packets)} is damaged or cut short")
            byte = stream[at]
            size |= <size_t>(byte & 127) << shift
            at += 1
            shift += 7
        if not size or size > end - at:
            raise ValueError(f"packet {len(packets)} is damaged or cut short")
        packets.append((at, size))
        at += size

    # room for one packet more than the movie needs, a damaged one can hold too many frames
    room = len(packets) * NBL_GROUP if is_lossy else len(packets)
    most = room if shape is None else shape[0]
    room = min(room, most + NBL_GROUP)
    movie = np.empty((min(room, NBL_GROUP), height, width), np.uint16)
    cdef uint16_t[:, :, ::1] frames = movie
    cdef NbcDecoder *exact = NULL
    cdef NblDecoder *coarse = NULL
    if is_lossy:
        coarse = nbl_decoder_from_header(&stream[0])
    else:
        exact = nbc_decoder_from_header(&stream[0])
    if not exact and not coarse:
        raise MemoryError
    try:
        for i, (at, size) in enumerate(packets):
            # a damaged header does not get past the first packet, only now its frame size can be trusted
            if i == 1:
                first, movie = movie, np.empty((room, height, width), np.uint16)
                movie[:t] = first[:t]
                frames = movie
            if is_lossy and stream[at] & NBL_BLOCK and nbl_frames_left(coarse):
                raise ValueError(f"frame {t} is missing")
            with nogil:
                if is_lossy:
                    n = nbl_decode(coarse, &stream[at], size, &frames[t, 0, 0])
                else:
                    n = nbc_decode(exact, &stream[at], size, &frames[t, 0, 0])
                    if not n:
                        n = 1
            if n < 0:
                if (nbl_decoder_last_error(coarse) == NBL_BAD_CRC if is_lossy
                        else nbc_decoder_last_error(exact) == NBC_BAD_CRC):
                    raise ValueError(f"checksum mismatch in packet {i} at frame {t}")
                raise ValueError(f"frame {t} is damaged")
            t += n
            if t > most:
                raise ValueError(f"more than {most} frames")
        if is_lossy and nbl_frames_left(coarse):
            raise ValueError(f"frame {t} is missing")
    finally:
        nbc_decoder_free(exact)
        nbl_decoder_free(coarse)
    if shape is not None and t != most:
        raise ValueError(f"{t} frames, not {most}")
    movie = movie[:t]
    return movie.view(np.int16) if is_signed else movie
