
#pragma once

enum TJSAMP;

class TurboJpeg
{
public:
	// Returns data in the form BGRBGR**********BGR000 where the zeros are padding to 4 byte boundary
	// An embedded ICC profile is applied (or kept with the image, see ICCProfileTransform::CreateTransform()). Without
	// embedded profile, the Adobe RGB profile is used if the EXIF data marks the image as Adobe RGB (see
	// CEXIFReader::IsAdobeRGB()) or bAdobeRGB is true, and ImageColorProfile=true.
	static void * ReadImage(int &width,   // width of the image loaded.
						 int &height,  // height of the image loaded.
						 int &bpp,     // BYTES (not bits) PER PIXEL.
						 TJSAMP &chromoSubsampling, // chromo subsampling of image
						 bool &outOfMemory, // set to true when no memory to read image
						 const void *buffer, // memory address containing jpeg compressed data.
						 int sizebytes, // size of jpeg compressed data.
						 bool bAdobeRGB = false); // image known to be Adobe RGB (e.g. preview of a RAW file shot in Adobe RGB)

	// Reads a CMYK (or YCCK) JPEG and converts it with the given lcms2 transform from CMYK to BGR
	// (see ICCProfileTransform::CreateWideGamutTransform()). Returns data in the same form as ReadImage() with 3 bytes per pixel,
	// NULL if the image is not a CMYK JPEG or cannot be read.
	// profile16, format16, ppPixels16: if profile16 is given (the CMYK profile of the transform, format16 its
	// ICCProfileTransform::PixelFormat), the pixels are converted with 16 bit output instead, see
	// ICCProfileTransform::DoWideGamutTransform16(): *ppPixels16 receives the 16 bit pixels (NULL if not possible).
	static void * ReadImageCMYK(int &width,
						 int &height,
						 TJSAMP &chromoSubsampling,
						 bool &outOfMemory,
						 const void *buffer,
						 int sizebytes,
						 void *transformCMYKToBGR,
						 const void *profile16 = NULL,
						 unsigned int profileSize16 = 0,
						 int format16 = 0,
						 void **ppPixels16 = NULL);

	// Compress image data into JPEG stream, returns compressed data.
	// The returned buffer must be freed with Free()!
	static void * Compress(const void *buffer, // address of image in memory, format must be 3 bytes per pixel BRGBGR with padding to 4 byte boundary
						 int width, // width of image in pixels
						 int height, // height of image in pixels.
						 int &len, // returns length of compressed data
						 bool &outOfMemory, // returns if out of memory
						 int quality=75); // image quality as a percentage

	// Free buffer allocated by Compress
	static void Free(void* buffer);
};
