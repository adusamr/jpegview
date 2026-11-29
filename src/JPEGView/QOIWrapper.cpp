#include "stdafx.h"

#include "QOIWrapper.h"
#define QOI_IMPLEMENTATION
#define QOI_NO_STDIO
#include "qoi/qoi.h"
#include "MaxImageDef.h"
#include "Helpers.h"

// Table of the sRGB encoded values of the linear values 0..255, rounded (all values >= 1 are in the power segment)
static const unsigned char* GetLinearToSRGBTable() {
	static unsigned char s_table[256];
	static volatile bool s_bInitialized = false;
	if (!s_bInitialized) {
		s_table[0] = 0;
		for (int i = 1; i < 256; i++) {
			double dValue = 255.0 * (1.055 * pow(i / 255.0, 1.0 / 2.4) - 0.055);
			s_table[i] = (unsigned char)min(255, (int)(dValue + 0.5));
		}
		s_bInitialized = true;
	}
	return s_table;
}

void* QoiReaderWriter::ReadImage(int& width,
	int& height,
	int& nchannels,
	bool& outOfMemory,
	const void* buffer,
	int sizebytes)
{
	outOfMemory = false;

	qoi_desc desc = { 0 };
	unsigned char* pDecodedPixels = (unsigned char*)qoi_decode(buffer, sizebytes, &desc, 0);
	if (pDecodedPixels == NULL)
		return NULL;
	width = desc.width;
	height = desc.height;
	nchannels = desc.channels;
	if (abs((double)width * height) > MAX_IMAGE_PIXELS)
		outOfMemory = true;
	if (outOfMemory || width > MAX_IMAGE_DIMENSION || height > MAX_IMAGE_DIMENSION) {
		QOI_FREE(pDecodedPixels);
		return NULL;
	}
	int decoded_stride = width * nchannels;
	int padded_stride = Helpers::DoPadding(decoded_stride, 4);
	int size = decoded_stride * height;
	unsigned char* pPixelData = new(std::nothrow) unsigned char[padded_stride * height];
	if (pPixelData != NULL) {
		// Copy from RGB(A) to BGR(A)
		const unsigned char* pLinearToSRGB = GetLinearToSRGBTable();
		for (int i = 0; i < size; i += nchannels) {
			int j = i / decoded_stride * padded_stride + i % decoded_stride;
			if (desc.colorspace == QOI_LINEAR) {
				pPixelData[j  ] = pLinearToSRGB[pDecodedPixels[i+2]];
				pPixelData[j+1] = pLinearToSRGB[pDecodedPixels[i+1]];
				pPixelData[j+2] = pLinearToSRGB[pDecodedPixels[i  ]];
			} else {
				pPixelData[j  ] = pDecodedPixels[i+2];
				pPixelData[j+1] = pDecodedPixels[i+1];
				pPixelData[j+2] = pDecodedPixels[i  ];
			}
			if (nchannels == 4)
				pPixelData[j+3] = pDecodedPixels[i+3];
		}
	} else {
		outOfMemory = true;
	}
	QOI_FREE(pDecodedPixels);
	return (void*)pPixelData;
}

void* QoiReaderWriter::Compress(const void* source,
	int width,
	int height,
	int& len) {

	int nchannels = 3;
	void* pOutput = NULL;

	qoi_desc desc;
	desc.width = width;
	desc.height = height;
	desc.channels = nchannels;
	desc.colorspace = QOI_SRGB;
	int input_stride = width * nchannels;
	int padded_stride = Helpers::DoPadding(input_stride, 4);
	int size = input_stride * height;
	unsigned char* pPixelData = new(std::nothrow) unsigned char[input_stride * height];
	unsigned char* pSourcePixels = (unsigned char*)source;
	if (pPixelData != NULL) {
		// Copy from BGR to RGB
		for (int i = 0; i < size; i += nchannels) {
			int j = i / input_stride * padded_stride + i % input_stride;
			pPixelData[i  ] = pSourcePixels[j+2];
			pPixelData[i+1] = pSourcePixels[j+1];
			pPixelData[i+2] = pSourcePixels[j  ];
		}
		pOutput = qoi_encode(pPixelData, &desc, &len);
		delete[] pPixelData;
	}
	return pOutput;
}

void QoiReaderWriter::FreeMemory(void* pointer) {
	QOI_FREE(pointer);
}
