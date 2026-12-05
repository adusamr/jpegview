#pragma once

// Must not be bigger than 65535 due to internal limitations!
const unsigned int MAX_IMAGE_DIMENSION = 65535;

// Sizes are in bytes

const unsigned int MAX_JPEG_FILE_SIZE = 1024 * 1024 * 1024;

const unsigned int MAX_PNG_FILE_SIZE = 1024 * 1024 * 1024;

const unsigned int MAX_WEBP_FILE_SIZE = 1024 * 1024 * 1024;

const unsigned int MAX_JXL_FILE_SIZE = 1024 * 1024 * 1024;

const unsigned int MAX_HEIF_FILE_SIZE = 1024 * 1024 * 1024;

const unsigned int MAX_PSD_FILE_SIZE = 1024 * 1024 * 1024;

const unsigned int MAX_BMP_FILE_SIZE = 1024 * 1024 * 1024;

// Image files in archives (CBZ, CB7...): the largest of the limits above. The archive libraries take the size of an
// entry from the archive's directory without checking it.
const unsigned int MAX_ARCHIVE_ENTRY_SIZE = 1024 * 1024 * 1024;

const unsigned int MAX_IMAGE_PIXELS = (unsigned)MAX_IMAGE_DIMENSION * MAX_IMAGE_DIMENSION;
