/**************************************************************************/
/*  test_spirv_dominance.cpp                                              */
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

// lestoroer#fix
#include "tests/test_macros.h"

TEST_FORCE_LINK(test_spirv_dominance)

#ifdef VULKAN_ENABLED
#include <thirdparty/re-spirv/re-spirv.h>
#include <thirdparty/spirv-headers/include/spirv/unified1/spirv.h>

TEST_CASE("[RenderingDevice] A conditional store must not replace a load after a join") {
	// float tmp = 0.0; if (!(input < 0.0)) tmp = -input; output = tmp;
	// The order of the successors matters for reproducing the old DFS ancestry check.
	std::vector<uint32_t> words = { SpvMagicNumber, 0x00010500, 0, 20, 0 };
	auto emit = [&](SpvOp p_op, std::initializer_list<uint32_t> p_args) {
		words.push_back((uint32_t(p_args.size() + 1) << 16) | p_op);
		words.insert(words.end(), p_args);
	};
	constexpr uint32_t OUTPUT = 3;
	constexpr uint32_t LOCAL = 13;
	constexpr uint32_t JOIN = 16;
	constexpr uint32_t ARM = 17;
	constexpr uint32_t NEGATED = 18;
	emit(SpvOpCapability, { SpvCapabilityShader });
	emit(SpvOpMemoryModel, { SpvAddressingModelLogical, SpvMemoryModelGLSL450 });
	emit(SpvOpEntryPoint, { SpvExecutionModelFragment, 1, 0x6e69616d, 0, 2, OUTPUT });
	emit(SpvOpExecutionMode, { 1, SpvExecutionModeOriginUpperLeft });
	emit(SpvOpDecorate, { 2, SpvDecorationLocation, 0 });
	emit(SpvOpDecorate, { OUTPUT, SpvDecorationLocation, 0 });
	emit(SpvOpTypeVoid, { 4 });
	emit(SpvOpTypeFunction, { 5, 4 });
	emit(SpvOpTypeBool, { 6 });
	emit(SpvOpTypeFloat, { 7, 32 });
	emit(SpvOpTypePointer, { 8, SpvStorageClassInput, 7 });
	emit(SpvOpTypePointer, { 9, SpvStorageClassOutput, 7 });
	emit(SpvOpTypePointer, { 10, SpvStorageClassFunction, 7 });
	emit(SpvOpVariable, { 8, 2, SpvStorageClassInput });
	emit(SpvOpVariable, { 9, OUTPUT, SpvStorageClassOutput });
	emit(SpvOpConstant, { 7, 11, 0 });
	emit(SpvOpFunction, { 4, 1, 0, 5 });
	emit(SpvOpLabel, { 12 });
	emit(SpvOpVariable, { 10, LOCAL, SpvStorageClassFunction, 11 });
	emit(SpvOpLoad, { 7, 14, 2 });
	emit(SpvOpFOrdLessThan, { 6, 15, 14, 11 });
	emit(SpvOpSelectionMerge, { JOIN, 0 });
	emit(SpvOpBranchConditional, { 15, JOIN, ARM });
	emit(SpvOpLabel, { ARM });
	emit(SpvOpFNegate, { 7, NEGATED, 14 });
	emit(SpvOpStore, { LOCAL, NEGATED });
	emit(SpvOpBranch, { JOIN });
	emit(SpvOpLabel, { JOIN });
	emit(SpvOpLoad, { 7, 19, LOCAL });
	emit(SpvOpStore, { OUTPUT, 19 });
	emit(SpvOpReturn, {});
	emit(SpvOpFunctionEnd, {});

	respv::Shader shader(words.data(), words.size() * sizeof(uint32_t), true);
	REQUIRE_FALSE(shader.empty());
	std::vector<uint8_t> optimized;
	REQUIRE(respv::Optimizer::run(shader, nullptr, 0, optimized));
	const uint32_t *code = reinterpret_cast<const uint32_t *>(optimized.data());
	const size_t length = optimized.size() / sizeof(uint32_t);
	bool found_output = false;
	for (size_t i = 5; i < length;) {
		const uint32_t size = code[i] >> 16;
		REQUIRE(size > 0);
		REQUIRE(i + size <= length);
		if ((code[i] & 0xffff) == SpvOpStore && size >= 3 && code[i + 1] == OUTPUT) {
			CHECK(code[i + 2] != NEGATED);
			found_output = true;
		}
		i += size;
	}
	CHECK(found_output);
}
#endif
