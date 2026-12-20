/**************************************************************************/
/*  khronos_neutral.h                                                     */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

// lestoroer#khronos-neutral
#pragma once

#include "core/math/math_funcs.h"

struct KhronosNeutralParameters {
	float shadow_correction = 1.0f;
	float compression_start = 0.76f;
	float highlight_desaturation = 0.15f;

	void set(float p_shadow_correction, float p_compression_start, float p_highlight_desaturation) {
		ERR_FAIL_COND(!Math::is_finite(p_shadow_correction) || !Math::is_finite(p_compression_start) || !Math::is_finite(p_highlight_desaturation));
		shadow_correction = CLAMP(p_shadow_correction, 0.0f, 1.0f);
		compression_start = CLAMP(p_compression_start, 0.01f, 0.99f);
		highlight_desaturation = CLAMP(p_highlight_desaturation, 0.0f, 1.0f);
	}
};
