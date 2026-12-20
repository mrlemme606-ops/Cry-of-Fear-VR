/*
snd_wav.c - wav format load & save
Copyright (C) 2010 Uncle Mike
Copyright (C) 2023 FTEQW developers

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

#include <stddef.h>
#include "soundlib.h"
#include "snd_wavconv.h"

#define SOUND_RATE_FIX	44100	// what a rate that does not fit in 16 bits is brought down to

static const byte *iff_data;
static const byte *iff_dataPtr;
static const byte *iff_end;
static const byte *iff_lastChunk;
static int iff_chunkLen;

static int IsFourCC( const void *ptr, const void *fourcc )
{
	return 0 == memcmp( ptr, fourcc, 4 );
}

/*
=================
GetLittleShort
=================
*/
static short GetLittleShort( void )
{
	short	val = 0;

	val += (*(iff_dataPtr+0) << 0);
	val += (*(iff_dataPtr+1) << 8);
	iff_dataPtr += 2;

	return val;
}

/*
=================
GetLittleLong
=================
*/
static int GetLittleLong( void )
{
	uint val = 0;

	val += ((uint)*(iff_dataPtr+0) << 0);
	val += ((uint)*(iff_dataPtr+1) << 8);
	val += ((uint)*(iff_dataPtr+2) <<16);
	val += ((uint)*(iff_dataPtr+3) <<24);
	iff_dataPtr += 4;

	return val;
}

/*
=================
FindNextChunk
=================
*/
static void FindNextChunk( const char *filename, const char *name )
{
	while( 1 )
	{
		ptrdiff_t remaining = iff_end - iff_lastChunk;

		if( remaining < 8 )
		{
			iff_dataPtr = NULL;
			return;
		}

		iff_dataPtr = iff_lastChunk + 4;
		remaining -= 8;

		iff_chunkLen = GetLittleLong();
		if( iff_chunkLen < 0 )
		{
			iff_dataPtr = NULL;
			return;
		}

		if( iff_chunkLen > remaining )
		{
			// only print this warning if selected chunk is truncated
			//
			// otherwise this warning becomes misleading because some
			// idiot programs like CoolEdit (i.e. Adobe Audition) don't always
			// respect pad byte. The file isn't actually truncated, it just
			// can't be reliably parsed as a whole

			if( IsFourCC( iff_lastChunk, "RIFF" )
				|| IsFourCC( iff_lastChunk, "fmt " )
				|| IsFourCC( iff_lastChunk, "cue " )
				|| IsFourCC( iff_lastChunk, "LIST" )
				|| IsFourCC( iff_lastChunk, "data" ))
			{
				Con_DPrintf( "%s: '%s' truncated by %td bytes\n", __func__, filename, iff_chunkLen - remaining );
			}
			iff_chunkLen = remaining;
		}

		remaining -= iff_chunkLen;
		iff_dataPtr -= 8;

		iff_lastChunk = iff_dataPtr + 8 + iff_chunkLen;
		if(( iff_chunkLen & 1 ) && remaining )
			iff_lastChunk++;
		if( IsFourCC( iff_dataPtr, name ))
			return;
	}
}

/*
=================
FindChunk
=================
*/
static void FindChunk( const char *filename, const char *name )
{
	iff_lastChunk = iff_data;
	FindNextChunk( filename, name );
}

/*
============
StreamFindNextChunk
============
*/
static qboolean StreamFindNextChunk( file_t *file, const char *name, int *last_chunk )
{
	char	chunkName[4];
	int	iff_chunk_len;

	while( 1 )
	{
		FS_Seek( file, *last_chunk, SEEK_SET );

		if( FS_Eof( file ))
			return false;	// didn't find the chunk

		FS_Seek( file, 4, SEEK_CUR );
		if( FS_Read( file, &iff_chunk_len, sizeof( iff_chunk_len )) != sizeof( iff_chunk_len ))
			return false;

		iff_chunk_len = LittleLong( iff_chunk_len );

		if( iff_chunk_len < 0 )
			return false;	// didn't find the chunk

		FS_Seek( file, -8, SEEK_CUR );
		*last_chunk = FS_Tell( file ) + 8 + (( iff_chunk_len + 1 ) & ~1 );
		if( FS_Read( file, chunkName, sizeof( chunkName )) != sizeof( chunkName ))
			return false;

		if( IsFourCC( chunkName, name ))
			return true;
	}

	return false;
}

// the rate of a sound is kept in 16 bits (wavdata_t), so 88.2 / 96 / 192 kHz files are brought down to 44.1 kHz here
static void Sound_FixHighRate( void )
{
	size_t maxout;
	int16_t *out;
	size_t n;

	if( sound.rate <= 65535 || sound.width != 2 || !sound.wav || !sound.samples )
		return;

	maxout = (size_t)( (double)sound.samples * SOUND_RATE_FIX / sound.rate ) + 2;
	out = (int16_t *)Mem_Malloc( host.soundpool, maxout * sound.channels * sizeof( int16_t ));
	n = WavConv_Resample16( (const int16_t *)sound.wav, sound.samples, sound.channels, sound.rate, SOUND_RATE_FIX, out );

	if( !n )
	{
		Mem_Free( out );
		return;
	}

	Con_DPrintf( "%s: %d Hz does not fit, brought down to %d Hz\n", __func__, (int)sound.rate, SOUND_RATE_FIX );

	Mem_Free( sound.wav );
	sound.wav = (byte *)out;
	sound.loopstart = (uint)( (double)sound.loopstart * SOUND_RATE_FIX / sound.rate );
	sound.samples = (uint)n;
	sound.size = n * sound.channels * sizeof( int16_t );
	sound.rate = SOUND_RATE_FIX;
}

/*
=============
Sound_LoadWAV
=============
*/
qboolean Sound_LoadWAV( const char *name, const byte *buffer, fs_offset_t filesize )
{
	qboolean	mpeg_stream = false;

	if( !buffer || filesize <= 0 )
		return false;

	iff_data = buffer;
	iff_end = buffer + filesize;

	// find "RIFF" chunk
	FindChunk( name, "RIFF" );

	if( !iff_dataPtr || !IsFourCC( iff_dataPtr + 8, "WAVE" ))
	{
		Con_DPrintf( S_ERROR "%s: %s missing 'RIFF/WAVE' chunks\n", __func__, name );
		return false;
	}

	// get "fmt " chunk
	iff_data = iff_dataPtr + 12;
	FindChunk( name, "fmt " );

	if( !iff_dataPtr )
	{
		Con_DPrintf( S_ERROR "%s: %s missing 'fmt ' chunk\n", __func__, name );
		return false;
	}

	// the fmt chunk as it is in the file, to read what the sequential reads below skip
	const byte *fmtp = iff_dataPtr + 8;
	int fmtlen = iff_chunkLen;

	iff_dataPtr += 8;
	int fmt = GetLittleShort() & 0xFFFF;
	int wconv = 0, wbits = 0, wblock = 0;
	const byte *wextra = NULL;
	int wextrasize = 0;

	// WAVE_FORMAT_EXTENSIBLE: the real format is the first two bytes of the sub-format GUID
	if( fmt == 0xFFFE && fmtlen >= 40 )
		fmt = fmtp[24] | ( fmtp[25] << 8 );

	if( fmtlen >= 16 )
	{
		wblock = WavConv_Rd16( fmtp + 12 ) & 0xFFFF;
		wbits = WavConv_Rd16( fmtp + 14 ) & 0xFFFF;
	}

	// 24 / 32 bit, float and ADPCM files are turned into 16 bit below
	if( WavConv_Wanted( fmt, wbits ))
	{
		wconv = fmt;

		if( fmtlen >= 18 && ( fmt == WAVC_TAG_MSADPCM || fmt == WAVC_TAG_IMAADPCM ))
		{
			wextra = fmtp + 18;
			wextrasize = Q_min( WavConv_Rd16( fmtp + 16 ) & 0xFFFF, fmtlen - 18 );
		}
	}

	if( fmt != 1 && !wconv )
	{
		if( fmt != 85 )
		{
			// always say it: a file that does not load is replaced by a silent one
			Con_Printf( S_ERROR "%s: %s has an unsupported WAV format (tag %d, %d bit)\n", __func__, name, fmt, wbits );
			return false;
		}
		else
		{
			// mpeg stream in wav container
			mpeg_stream = true;
		}
	}

	sound.channels = GetLittleShort();
	if( sound.channels != 1 && sound.channels != 2 )
	{
		Con_DPrintf( S_ERROR "%s: only mono and stereo WAV files supported (%s)\n", __func__, name );
		return false;
	}

	sound.rate = GetLittleLong();
	iff_dataPtr += 6;

	sound.width = GetLittleShort() / 8;
	if( mpeg_stream || wconv ) sound.width = 2; // mp3 is always 16 bit and converted files are made 16 bit

	if( sound.width != 1 && sound.width != 2 )
	{
		Con_DPrintf( S_ERROR "%s: only 8 and 16 bit WAV files supported (%s)\n", __func__, name );
		return false;
	}

	// get cue chunk
	FindChunk( name, "cue " );

	if( iff_dataPtr && iff_end - iff_dataPtr >= 36 )
	{
		iff_dataPtr += 32;
		sound.loopstart = GetLittleLong();
		SetBits( sound.flags, SOUND_LOOPED );
		FindNextChunk( name, "LIST" ); // if the next chunk is a LIST chunk, look for a cue length marker

		if( iff_dataPtr && iff_end - iff_dataPtr >= 32 )
		{
			if( IsFourCC( iff_dataPtr + 28, "mark" ))
			{
				// this is not a proper parse, but it works with CoolEdit...
				iff_dataPtr += 24;
				sound.samples = sound.loopstart + GetLittleLong(); // samples in loop
			}
		}
	}
	else
	{
		sound.loopstart = 0;
		sound.samples = 0;
	}

	// find data chunk
	FindChunk( name, "data" );

	if( !iff_dataPtr )
	{
		Con_DPrintf( S_ERROR "%s: %s missing 'data' chunk\n", __func__, name );
		return false;
	}

	iff_dataPtr += 4;

	if( wconv )
	{
		size_t dlen = (uint)GetLittleLong();
		size_t avail = iff_end - iff_dataPtr;
		size_t maxframes, frames;
		int16_t *pcm;

		if( dlen > avail )
			dlen = avail;

		maxframes = WavConv_MaxFrames( wconv, dlen, sound.channels, wbits, wblock );

		if( !maxframes )
		{
			Con_Printf( S_ERROR "%s: %s cannot be converted (tag %d, %d bit)\n", __func__, name, wconv, wbits );
			return false;
		}

		pcm = (int16_t *)Mem_Malloc( host.soundpool, ( maxframes * sound.channels + 16 ) * sizeof( int16_t ));
		frames = WavConv_ToPCM16( wconv, iff_dataPtr, dlen, sound.channels, wbits, wblock, wextra, wextrasize, pcm, maxframes );

		if( !frames )
		{
			Con_Printf( S_ERROR "%s: %s cannot be converted (tag %d, %d bit)\n", __func__, name, wconv, wbits );
			Mem_Free( pcm );
			return false;
		}

		Con_DPrintf( "%s: %s converted to 16 bit (tag %d, %d bit, %d Hz, %d channels)\n", __func__, name, wconv, wbits, (int)sound.rate, sound.channels );

		sound.type = WF_PCMDATA;
		sound.width = 2;
		sound.samples = (uint)frames;
		sound.size = frames * sound.channels * sizeof( int16_t );
		sound.wav = (byte *)pcm;
		sound.loopstart = 0;
		ClearBits( sound.flags, SOUND_LOOPED );
		Sound_FixHighRate();
		return true;
	}

	int samples = GetLittleLong() / sound.width;

	if( sound.samples )
	{
		if( samples < sound.samples )
		{
			Con_DPrintf( S_ERROR "%s: %s has a bad loop length\n", __func__, name );
			return false;
		}
	}
	else sound.samples = samples;

	if( sound.samples <= 0 )
	{
		Con_Reportf( S_ERROR "%s: file with %i samples (%s)\n", __func__, sound.samples, name );
		return false;
	}

	sound.type = WF_PCMDATA;
	sound.samples /= sound.channels;

	// g-cont. get support for mp3 streams packed in wav container
	// e.g. CAd menu sounds
	if( mpeg_stream )
	{
		int	hdr_size = (iff_dataPtr - buffer);

		if(( filesize - hdr_size ) < FRAME_SIZE )
		{
			sound.tempbuffer = (byte *)Mem_Realloc( host.soundpool, sound.tempbuffer, FRAME_SIZE );
			memcpy( sound.tempbuffer, buffer + (iff_dataPtr - buffer), filesize - hdr_size );
			return Sound_LoadMPG( name, sound.tempbuffer, FRAME_SIZE );
		}

		return Sound_LoadMPG( name, buffer + hdr_size, filesize - hdr_size );
	}

	if( FBitSet( sound.flags, SOUND_LOOPED ) && sound.loopstart >= sound.samples )
	{
		Con_DPrintf( S_WARN "%s: %s has bad loop start %u (%u samples total), disabling looping\n", __func__, name, sound.loopstart, sound.samples );
		ClearBits( sound.flags, SOUND_LOOPED );
		sound.loopstart = 0;
	}

	// Load the data
	sound.size = sound.samples * sound.width * sound.channels;
	sound.wav = Mem_Malloc( host.soundpool, sound.size );

	memcpy( sound.wav, buffer + (iff_dataPtr - buffer), sound.size );

	// swap 16-bit samples from little endian to native
	if( sound.width == 2 )
	{
		short *p = (short *)sound.wav;
		int count = sound.size / 2;
		for( int i = 0; i < count; i++ )
			p[i] = LittleShort( p[i] );
	}

	// now convert 8-bit sounds to signed
	if( sound.width == 1 )
	{
		signed char	*pData = (signed char *)sound.wav;

		for( int i = 0; i < sound.samples; i++ )
		{
			for( int j = 0; j < sound.channels; j++ )
			{
				*pData = (byte)((int)((byte)*pData) - 128 );
				pData++;
			}
		}
	}

	// silence known-broken WAVs that contain stray non-zero samples masquerading as silence
	if( Q_stristr( name, "null.wav" ) || Q_stristr( name, "_period.wav" ) || Q_stristr( name, "_comma.wav" ))
	{
		static const uint32_t broken_crcs[] =
		{
			0x14a36f29, // common/null.wav (HL1/Q1)
			0x005a43ab, // vox/_period.wav (HL1)
			0x7749ed15, // vox/_comma.wav (HL1)
		};
		uint32_t crc;

		CRC32_Init( &crc );
		CRC32_ProcessBuffer( &crc, buffer, filesize );
		crc = CRC32_Final( crc );

		for( size_t i = 0; i < ARRAYSIZE( broken_crcs ); i++ )
		{
			if( crc == broken_crcs[i] )
			{
				memset( sound.wav, 0, sound.size );
				break;
			}
		}
	}

	Sound_FixHighRate();
	return true;
}

/*
=================
Stream_OpenWAV
=================
*/
stream_t *Stream_OpenWAV( const char *filename )
{
	stream_t	*stream;
	int 	last_chunk = 0;
	char	chunkName[4];
	file_t	*file;
	short	t;

	if( !filename || !*filename )
		return NULL;

	// open
	file = FS_Open( filename, "rb", false );
	if( !file ) return NULL;

	// find "RIFF" chunk
	if( !StreamFindNextChunk( file, "RIFF", &last_chunk ))
	{
		Con_DPrintf( S_ERROR "%s: %s missing RIFF chunk\n", __func__, filename );
		FS_Close( file );
		return NULL;
	}

	FS_Seek( file, 4, SEEK_CUR );

	if( FS_Read( file, chunkName, 4 ) != 4 )
	{
		Con_DPrintf( S_ERROR "%s: %s missing WAVE chunk, truncated\n", __func__, filename );
		FS_Close( file );
		return false;
	}

	if( !IsFourCC( chunkName, "WAVE" ))
	{
		Con_DPrintf( S_ERROR "%s: %s missing WAVE chunk\n", __func__, filename );
		FS_Close( file );
		return NULL;
	}

	// get "fmt " chunk
	int iff_data = FS_Tell( file );
	last_chunk = iff_data;
	if( !StreamFindNextChunk( file, "fmt ", &last_chunk ))
	{
		Con_DPrintf( S_ERROR "%s: %s missing 'fmt ' chunk\n", __func__, filename );
		FS_Close( file );
		return NULL;
	}

	FS_Read( file, chunkName, 4 );

	FS_Read( file, &t, sizeof( t ));
	t = LittleShort( t );
	if( t != 1 )
	{
		Con_DPrintf( S_ERROR "%s: %s not a microsoft PCM format\n", __func__, filename );
		FS_Close( file );
		return NULL;
	}

	FS_Read( file, &t, sizeof( t ));
	sound.channels = LittleShort( t );

	FS_Read( file, &sound.rate, sizeof( int ));
	sound.rate = LittleLong( sound.rate );

	FS_Seek( file, 6, SEEK_CUR );

	FS_Read( file, &t, sizeof( t ));
	sound.width = LittleShort( t ) / 8;

	sound.loopstart = 0;

	// find data chunk
	last_chunk = iff_data;
	if( !StreamFindNextChunk( file, "data", &last_chunk ))
	{
		Con_DPrintf( S_ERROR "%s: %s missing 'data' chunk\n", __func__, filename );
		FS_Close( file );
		return NULL;
	}

	FS_Read( file, &sound.samples, sizeof( int ));
	sound.samples = ( LittleLong( sound.samples ) / sound.width ) / sound.channels;

	// at this point we have valid stream
	stream = Mem_Calloc( host.soundpool, sizeof( stream_t ));
	stream->file = file;
	stream->size = sound.samples * sound.width * sound.channels;
	stream->buffsize = FS_Tell( file ); // header length
	stream->channels = sound.channels;
	stream->width = sound.width;
	stream->rate = sound.rate;
	stream->type = WF_PCMDATA;

	return stream;
}

/*
=================
Stream_ReadWAV

assume stream is valid
=================
*/
int Stream_ReadWAV( stream_t *stream, int bytes, void *buffer )
{
	if( !stream->file ) return 0;	// invalid file

	int remaining = stream->size - stream->pos;
	if( remaining <= 0 ) return 0;
	if( bytes > remaining ) bytes = remaining;

	stream->pos += bytes;
	FS_Read( stream->file, buffer, bytes );

	if( stream->width == 2 )
	{
		short *p = (short *)buffer;
		int count = bytes / 2;
		for( int i = 0; i < count; i++ )
			p[i] = LittleShort( p[i] );
	}

	return bytes;
}

/*
=================
Stream_SetPosWAV

assume stream is valid
=================
*/
int Stream_SetPosWAV( stream_t *stream, int newpos )
{
	// NOTE: stream->pos it's real file position without header size
	if( FS_Seek( stream->file, stream->buffsize + newpos, SEEK_SET ) != -1 )
	{
		stream->pos = newpos;
		return true;
	}

	return false;
}

/*
=================
Stream_GetPosWAV

assume stream is valid
=================
*/
int Stream_GetPosWAV( stream_t *stream )
{
	return stream->pos;
}

/*
=================
Stream_FreeWAV

assume stream is valid
=================
*/
void Stream_FreeWAV( stream_t *stream )
{
	if( stream->file )
		FS_Close( stream->file );
	Mem_Free( stream );
}
