
#pragma once

class PngReader
{
public:
	// Returns data in 4 byte BGRA
	static void* ReadImage(int& width,   // width of the image loaded.
		int& height,  // height of the image loaded.
		int& bpp,     // BYTES (not bits) PER PIXEL.
		bool& has_animation,     // if the image is animated
		int& frame_count, // number of frames
		int& frame_time, // frame duration in milliseconds
		void*& exif_chunk, // Pointer to Exif data (must be freed by caller)
		bool& outOfMemory, // set to true when no memory to read image
		void* buffer, // memory address containing png compressed data.
		size_t sizebytes, // size of png compressed data
		void** ppBGRA16 = NULL, // receives the 16 bit B, G, R, A pixels if read with 16 bits (PreciseDisplayColors=true,
		                         // see Helpers::BlendAlphaToBGR48()), else NULL
		int* pBitDepth = NULL); // receives the bits per channel of the image in the file (8 for fewer)

	static void DeleteCache();

	// Returns true if PNG is unsupported by GDI+
	static bool MustUseLibpng(const void* buffer, size_t sizebytes);
	// Get EXIF Block
	static void* GetEXIFBlock(void* buffer, size_t sizebytes);

private:
	struct png_cache;
	static png_cache cache;
	static bool BeginReading(void* buffer, size_t sizebytes, bool& outOfMemory);
	static void* ReadNextFrame(void** exif_chunk, unsigned int* exif_size, void** ppBGRA16);
	static void DeleteCacheInternal(bool free_buffer);
};
