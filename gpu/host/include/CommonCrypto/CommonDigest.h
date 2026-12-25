#pragma once
#include <openssl/sha.h>
#define CC_SHA256_DIGEST_LENGTH SHA256_DIGEST_LENGTH
#define CC_SHA256(p, n, out) SHA256((const unsigned char *)(p), (n), (out))
