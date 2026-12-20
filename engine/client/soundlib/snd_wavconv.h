/*
snd_wavconv.h - decoders for the WAV flavours the plain PCM loader does not know
Copyright (C) 2026 Cry of Fear VR

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

Cry of Fear plays its newer weapon sounds (weapons_new) through its own sound library, which reads WAV files the engine's loader
rejected: 24 and 32 bit PCM, 32 / 64 bit float, MS ADPCM, IMA ADPCM. A rejected file became a second of silence. These
functions turn all of them into 16 bit PCM. Nothing here depends on the engine, so it can be tested on its own.
*/
#ifndef SND_WAVCONV_H
#define SND_WAVCONV_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define WAVC_TAG_PCM		1
#define WAVC_TAG_MSADPCM	2
#define WAVC_TAG_FLOAT		3
#define WAVC_TAG_IMAADPCM	0x11

static inline int WavConv_Rd16( const uint8_t *p )
{
	return (int16_t)( p[0] | ( p[1] << 8 ));
}

static inline int16_t WavConv_Clamp16( int v )
{
	return (int16_t)( v < -32768 ? -32768 : ( v > 32767 ? 32767 : v ));
}

// is this a format that WavConv_ToPCM16 handles? (plain 8 and 16 bit PCM are left to the normal loader)
static inline int WavConv_Wanted( int tag, int bits )
{
	if( tag == WAVC_TAG_PCM )
		return bits == 24 || bits == 32;

	return tag == WAVC_TAG_FLOAT || tag == WAVC_TAG_MSADPCM || tag == WAVC_TAG_IMAADPCM;
}

static const int wavc_ima_index[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

static const int wavc_ima_step[89] =
{
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
	157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552,
	1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487,
	12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static inline int WavConv_IMANibble( int nib, int *pred, int *index )
{
	int step = wavc_ima_step[*index];
	int diff = ((( nib & 7 ) * 2 + 1 ) * step ) >> 3;	// the exact form of the usual shift-and-add steps

	if( nib & 8 ) diff = -diff;

	*pred += diff;
	if( *pred > 32767 ) *pred = 32767;
	if( *pred < -32768 ) *pred = -32768;

	*index += wavc_ima_index[nib & 15];
	if( *index < 0 ) *index = 0;
	if( *index > 88 ) *index = 88;

	return *pred;
}

// IMA ADPCM (format 0x11): every block starts with a predictor and a step index per channel
static size_t WavConv_IMA( const uint8_t *in, size_t insize, int channels, int blockalign, int16_t *out, size_t maxframes )
{
	size_t frames = 0;

	if( channels < 1 || channels > 2 || blockalign < 4 * channels )
		return 0;

	while( insize >= (size_t)( 4 * channels ))
	{
		size_t blk = insize < (size_t)blockalign ? insize : (size_t)blockalign;
		int pred[2], index[2], ch;
		size_t groups, g, n;
		size_t bf = frames;

		for( ch = 0; ch < channels; ch++ )
		{
			pred[ch] = WavConv_Rd16( in + ch * 4 );
			index[ch] = in[ch * 4 + 2];
			if( index[ch] > 88 ) index[ch] = 88;
		}

		if( frames >= maxframes )
			break;

		for( ch = 0; ch < channels; ch++ )
			out[frames * channels + ch] = (int16_t)pred[ch];

		frames++;

		// 4 bytes (8 samples) per channel, channels take turns
		groups = ( blk - 4 * channels ) / ( 4 * channels );

		for( g = 0; g < groups; g++ )
		{
			const uint8_t *p = in + 4 * channels + g * 4 * channels;

			for( ch = 0; ch < channels; ch++ )
			{
				for( n = 0; n < 8; n++ )
				{
					int byte = p[ch * 4 + n / 2];
					int nib = ( n & 1 ) ? ( byte >> 4 ) : ( byte & 15 );
					size_t f = bf + 1 + g * 8 + n;

					if( f >= maxframes )
						break;

					out[f * channels + ch] = (int16_t)WavConv_IMANibble( nib, &pred[ch], &index[ch] );
				}
			}
		}

		frames = bf + 1 + groups * 8;
		if( frames > maxframes )
			frames = maxframes;

		in += blk;
		insize -= blk;
	}

	return frames;
}

static const int wavc_ms_adapt[16] = { 230, 230, 230, 230, 307, 409, 512, 614, 768, 614, 512, 409, 307, 230, 230, 230 };
static const int wavc_ms_coef_default[7][2] = { { 256, 0 }, { 512, -256 }, { 0, 0 }, { 192, 64 }, { 240, 0 }, { 460, -208 }, { 392, -232 } };

static inline int WavConv_MSNibble( int nib, int *delta, int *s1, int *s2, int c1, int c2 )
{
	int signed_nib = ( nib & 8 ) ? nib - 16 : nib;
	int pred = ( *s1 * c1 + *s2 * c2 ) / 256 + signed_nib * *delta;
	int v = WavConv_Clamp16( pred );

	*s2 = *s1;
	*s1 = v;
	*delta = ( wavc_ms_adapt[nib & 15] * *delta ) / 256;
	if( *delta < 16 ) *delta = 16;

	return v;
}

// MS ADPCM (format 2). extra = what follows the fmt chunk's cbSize (samples per block, number of coefficients, the coefficients)
static size_t WavConv_MS( const uint8_t *in, size_t insize, int channels, int blockalign, const uint8_t *extra, int extrasize, int16_t *out, size_t maxframes )
{
	int coef[256][2];
	int ncoef = 7, i;
	size_t frames = 0;

	if( channels < 1 || channels > 2 || blockalign < 7 * channels )
		return 0;

	for( i = 0; i < 7; i++ )
	{
		coef[i][0] = wavc_ms_coef_default[i][0];
		coef[i][1] = wavc_ms_coef_default[i][1];
	}

	if( extra && extrasize >= 4 )
	{
		int n = WavConv_Rd16( extra + 2 );

		if( n > 0 && n <= 256 && extrasize >= 4 + n * 4 )
		{
			ncoef = n;

			for( i = 0; i < n; i++ )
			{
				coef[i][0] = WavConv_Rd16( extra + 4 + i * 4 );
				coef[i][1] = WavConv_Rd16( extra + 6 + i * 4 );
			}
		}
	}

	while( insize >= (size_t)( 7 * channels ))
	{
		size_t blk = insize < (size_t)blockalign ? insize : (size_t)blockalign;
		const uint8_t *p = in;
		int bp[2], delta[2], s1[2], s2[2], ch;
		size_t bytes, k, bf = frames;

		for( ch = 0; ch < channels; ch++ )
		{
			bp[ch] = *p++;
			if( bp[ch] >= ncoef ) bp[ch] = ncoef - 1;
		}

		for( ch = 0; ch < channels; ch++ ) { delta[ch] = WavConv_Rd16( p ); p += 2; }
		for( ch = 0; ch < channels; ch++ ) { s1[ch] = WavConv_Rd16( p ); p += 2; }
		for( ch = 0; ch < channels; ch++ ) { s2[ch] = WavConv_Rd16( p ); p += 2; }

		if( frames + 2 > maxframes )
			break;

		// the two samples of the header come first, the older one first
		for( ch = 0; ch < channels; ch++ ) out[frames * channels + ch] = (int16_t)s2[ch];
		frames++;
		for( ch = 0; ch < channels; ch++ ) out[frames * channels + ch] = (int16_t)s1[ch];
		frames++;

		bytes = blk - (size_t)( p - in );

		for( k = 0; k < bytes; k++ )
		{
			int hi = p[k] >> 4, lo = p[k] & 15;

			if( channels == 1 )
			{
				if( frames + 2 > maxframes ) break;
				out[frames++] = (int16_t)WavConv_MSNibble( hi, &delta[0], &s1[0], &s2[0], coef[bp[0]][0], coef[bp[0]][1] );
				out[frames++] = (int16_t)WavConv_MSNibble( lo, &delta[0], &s1[0], &s2[0], coef[bp[0]][0], coef[bp[0]][1] );
			}
			else
			{
				if( frames + 1 > maxframes ) break;
				out[frames * 2 + 0] = (int16_t)WavConv_MSNibble( hi, &delta[0], &s1[0], &s2[0], coef[bp[0]][0], coef[bp[0]][1] );
				out[frames * 2 + 1] = (int16_t)WavConv_MSNibble( lo, &delta[1], &s1[1], &s2[1], coef[bp[1]][0], coef[bp[1]][1] );
				frames++;
			}
		}

		(void)bf;
		in += blk;
		insize -= blk;
	}

	return frames;
}

/*
Turns the data chunk of a WAV into 16 bit PCM. out must have room for maxframes * channels samples (see WavConv_MaxFrames).
Gives the number of frames, 0 when the data could not be read.
*/
static inline size_t WavConv_MaxFrames( int tag, size_t insize, int channels, int bits, int blockalign )
{
	if( channels < 1 )
		return 0;

	if( tag == WAVC_TAG_IMAADPCM || tag == WAVC_TAG_MSADPCM )
	{
		size_t blocks, per;

		if( blockalign < 4 * channels )
			return 0;

		blocks = insize / blockalign + 1;
		per = (size_t)( blockalign - 4 * channels ) * 2 / channels + 2;	// nibbles per channel in a block, plus the header samples
		return blocks * per;
	}

	if( bits < 8 )
		return 0;

	return insize / ( (size_t)( bits / 8 ) * channels );
}

static size_t WavConv_ToPCM16( int tag, const uint8_t *in, size_t insize, int channels, int bits, int blockalign, const uint8_t *extra, int extrasize, int16_t *out, size_t maxframes )
{
	size_t frames, i, total;

	if( tag == WAVC_TAG_IMAADPCM )
		return WavConv_IMA( in, insize, channels, blockalign, out, maxframes );

	if( tag == WAVC_TAG_MSADPCM )
		return WavConv_MS( in, insize, channels, blockalign, extra, extrasize, out, maxframes );

	if( bits < 8 || channels < 1 )
		return 0;

	frames = insize / ( (size_t)( bits / 8 ) * channels );
	if( frames > maxframes )
		frames = maxframes;

	total = frames * channels;

	if( tag == WAVC_TAG_PCM && bits == 24 )
	{
		for( i = 0; i < total; i++ )
			out[i] = (int16_t)( in[i * 3 + 1] | ( in[i * 3 + 2] << 8 ));	// the top 16 of the 24 bits

		return frames;
	}

	if( tag == WAVC_TAG_PCM && bits == 32 )
	{
		for( i = 0; i < total; i++ )
			out[i] = (int16_t)( in[i * 4 + 2] | ( in[i * 4 + 3] << 8 ));

		return frames;
	}

	if( tag == WAVC_TAG_FLOAT && bits == 32 )
	{
		for( i = 0; i < total; i++ )
		{
			float f;

			memcpy( &f, in + i * 4, 4 );
			out[i] = WavConv_Clamp16( (int)( f * 32767.0f + ( f < 0 ? -0.5f : 0.5f )));
		}

		return frames;
	}

	if( tag == WAVC_TAG_FLOAT && bits == 64 )
	{
		for( i = 0; i < total; i++ )
		{
			double f;

			memcpy( &f, in + i * 8, 8 );
			out[i] = WavConv_Clamp16( (int)( f * 32767.0 + ( f < 0 ? -0.5 : 0.5 )));
		}

		return frames;
	}

	return 0;
}

/*
The engine keeps the sample rate of a sound in 16 bits: a 96 kHz or 88.2 kHz file wraps around (96000 reads as 30464), is then
"corrected" from the wrong rate and plays several times too slowly. A 16 bit sound of such a rate is brought down to outrate here,
by averaging the input frames that fall into each output frame (so the high part that is left out does not fold back as noise).
Gives the number of output frames. out needs ceil( frames * outrate / inrate ) + 1 frames.
*/
static size_t WavConv_Resample16( const int16_t *in, size_t frames, int channels, int inrate, int outrate, int16_t *out )
{
	double step = (double)inrate / (double)outrate;
	size_t outframes = (size_t)( (double)frames / step ), i;
	int ch;

	if( inrate <= 0 || outrate <= 0 || channels < 1 || !frames )
		return 0;

	for( i = 0; i < outframes; i++ )
	{
		double a = (double)i * step, b = a + step;
		size_t f0 = (size_t)a, f1 = (size_t)b;

		if( f1 >= frames ) f1 = frames - 1;

		for( ch = 0; ch < channels; ch++ )
		{
			double sum = 0.0, wsum = 0.0;
			size_t f;

			for( f = f0; f <= f1; f++ )
			{
				double lo = f > a ? (double)f : a;
				double hi = ( f + 1 ) < b ? (double)( f + 1 ) : b;
				double w = hi - lo;

				if( w <= 0.0 ) continue;

				sum += in[f * channels + ch] * w;
				wsum += w;
			}

			out[i * channels + ch] = WavConv_Clamp16( (int)( wsum > 0.0 ? sum / wsum + ( sum < 0.0 ? -0.5 : 0.5 ) : 0.0 ));
		}
	}

	return outframes;
}

#endif // SND_WAVCONV_H
