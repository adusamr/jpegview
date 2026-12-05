
#pragma once

#include <vector>

class AvifReader
{
public:
	// Returns data in 4 byte BGRA
	static void* ReadImage(int& width,   // width of the image loaded.
		int& height,  // height of the image loaded.
		int& bpp,     // BYTES (not bits) PER PIXEL.
		bool& has_animation,     // if the image is animated
		int frame_index, // index of frame
		int& frame_count, // number of frames
		int& frame_time, // frame duration in milliseconds
		void*& exif_chunk, // Pointer to Exif data (must be freed by caller)
		bool& outOfMemory, // set to true when no memory to read image
		const void* buffer, // memory address containing jxl compressed data.
		int sizebytes, // size of jxl compressed data
		void** ppBGRA16 = NULL, // receives the 16 bit B, G, R, A pixels if decoded with 16 bits (PreciseDisplayColors=true,
		                         // see Helpers::BlendAlphaToBGR48()), else NULL
		int* pBitDepth = NULL); // receives the bits per channel of the image in the file

	static void DeleteCache();

private:
	struct avif_cache;
	static avif_cache cache;
};
