/* miniaudio_impl.m — single translation unit that compiles the miniaudio
 * implementation. Every other file includes miniaudio.h without
 * MINIAUDIO_IMPLEMENTATION and just uses the API.
 *
 * NOTE: Must be compiled as Objective-C because miniaudio.h includes
 * Core Audio headers that use Objective-C block syntax.
 */
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"