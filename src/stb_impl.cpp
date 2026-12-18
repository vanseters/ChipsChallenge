// JPEG and zlib decoding for the title menu (stb_image, public domain).
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_SUPPORT_ZLIB
#define STBI_NO_STDIO
#define STBI_FAILURE_USERMSG
#include "../third_party/stb_image.h"
