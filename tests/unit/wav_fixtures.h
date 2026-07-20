/*
 * voip-utility - unit test helpers
 * In-memory / on-disk WAV and PCM fixture generators.
 * Header-only (static inline) so each test translation unit gets its own copy.
 */

#ifndef VU_TEST_WAV_FIXTURES_H
#define VU_TEST_WAV_FIXTURES_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Fill buf with a sine tone. amp_frac is fraction of full scale (0..1). */
static inline void vu_test_gen_sine(int16_t *buf, size_t n, double freq_hz,
                                    double sample_rate, double amp_frac)
{
    for (size_t i = 0; i < n; i++) {
        double s = amp_frac * sin(2.0 * M_PI * freq_hz * (double)i / sample_rate);
        long v = lround(s * 32767.0);
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        buf[i] = (int16_t)v;
    }
}

/* Fill buf with digital silence. */
static inline void vu_test_gen_silence(int16_t *buf, size_t n)
{
    memset(buf, 0, n * sizeof(int16_t));
}

/* Little-endian helpers (canonical WAV is little-endian). */
static inline void vu__put_u32le(FILE *f, uint32_t v)
{
    unsigned char b[4] = { (unsigned char)(v), (unsigned char)(v >> 8),
                           (unsigned char)(v >> 16), (unsigned char)(v >> 24) };
    fwrite(b, 1, 4, f);
}
static inline void vu__put_u16le(FILE *f, uint16_t v)
{
    unsigned char b[2] = { (unsigned char)(v), (unsigned char)(v >> 8) };
    fwrite(b, 1, 2, f);
}

/*
 * Write a canonical PCM WAV file. Returns 0 on success, -1 on failure.
 * samples is interleaved 16-bit PCM; total_samples counts every sample
 * (i.e. frames * channels).
 */
static inline int vu_test_write_wav(const char *path, const int16_t *samples,
                                    size_t total_samples, uint32_t sample_rate,
                                    uint16_t channels, uint16_t bits)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;

    uint16_t block_align = (uint16_t)(channels * (bits / 8));
    uint32_t byte_rate = sample_rate * block_align;
    uint32_t data_size = (uint32_t)(total_samples * (bits / 8));

    fwrite("RIFF", 1, 4, f);
    vu__put_u32le(f, 36 + data_size);
    fwrite("WAVE", 1, 4, f);

    fwrite("fmt ", 1, 4, f);
    vu__put_u32le(f, 16);              /* PCM fmt chunk size */
    vu__put_u16le(f, 1);               /* audio_format = PCM */
    vu__put_u16le(f, channels);
    vu__put_u32le(f, sample_rate);
    vu__put_u32le(f, byte_rate);
    vu__put_u16le(f, block_align);
    vu__put_u16le(f, bits);

    fwrite("data", 1, 4, f);
    vu__put_u32le(f, data_size);
    fwrite(samples, sizeof(int16_t), total_samples, f);

    fclose(f);
    return 0;
}

/*
 * Write a tone-then-silence WAV of the given number of "beeps": each beep is
 * tone_ms of freq_hz followed by gap_ms of silence. Returns 0 on success.
 */
static inline int vu_test_write_beep_wav(const char *path, int beeps,
                                         double freq_hz, double tone_ms,
                                         double gap_ms, uint32_t sample_rate)
{
    size_t tone_n = (size_t)(sample_rate * tone_ms / 1000.0);
    size_t gap_n  = (size_t)(sample_rate * gap_ms / 1000.0);
    size_t per = tone_n + gap_n;
    size_t total = per * (size_t)beeps;
    int16_t *buf = (int16_t *)malloc(total * sizeof(int16_t));
    if (!buf) return -1;

    for (int b = 0; b < beeps; b++) {
        int16_t *seg = buf + (size_t)b * per;
        vu_test_gen_sine(seg, tone_n, freq_hz, sample_rate, 0.6);
        vu_test_gen_silence(seg + tone_n, gap_n);
    }
    int rc = vu_test_write_wav(path, buf, total, sample_rate, 1, 16);
    free(buf);
    return rc;
}

#endif /* VU_TEST_WAV_FIXTURES_H */
