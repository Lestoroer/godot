/**************************************************************************/
/*  sun_tile_mask.h                                                       */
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

#pragma once

// lestoroer#sun: Какие плитки карты солнца устарели. Прямоугольники — в плитках, правая и нижняя границы не входят.

#include "core/math/rect2i.h"
#include "core/typedefs.h"

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

class SunTileMask {
public:
	static constexpr int SIZE = 64;

private:
	uint64_t rows[SIZE] = {};

	static _FORCE_INLINE_ int ctz64(uint64_t p_bits) {
#if defined(_MSC_VER) && !defined(__clang__)
		unsigned long index = 0;
		_BitScanForward64(&index, p_bits);
		return int(index);
#else
		return __builtin_ctzll(p_bits);
#endif
	}

	static _FORCE_INLINE_ int clz64(uint64_t p_bits) {
#if defined(_MSC_VER) && !defined(__clang__)
		unsigned long index = 0;
		_BitScanReverse64(&index, p_bits);
		return 63 - int(index);
#else
		return __builtin_clzll(p_bits);
#endif
	}

	static _FORCE_INLINE_ Rect2i clamp_rect(const Rect2i &p_tiles) {
		const int x0 = CLAMP(p_tiles.position.x, 0, SIZE);
		const int y0 = CLAMP(p_tiles.position.y, 0, SIZE);
		const int x1 = CLAMP(p_tiles.position.x + p_tiles.size.x, 0, SIZE);
		const int y1 = CLAMP(p_tiles.position.y + p_tiles.size.y, 0, SIZE);
		return Rect2i(x0, y0, MAX(0, x1 - x0), MAX(0, y1 - y0));
	}

	static _FORCE_INLINE_ uint64_t row_bits(int p_from, int p_count) {
		const int from = CLAMP(p_from, 0, SIZE);
		const int to = CLAMP(p_from + p_count, 0, SIZE);
		const int count = to - from;
		if (count <= 0) {
			return 0;
		}
		const uint64_t bits = count >= SIZE ? ~uint64_t(0) : (uint64_t(1) << count) - 1;
		return bits << from;
	}

public:
	void set_all() {
		for (uint64_t &row : rows) {
			row = ~uint64_t(0);
		}
	}

	void set_rect(const Rect2i &p_tiles) {
		const Rect2i rect = clamp_rect(p_tiles);
		if (rect.size.x <= 0 || rect.size.y <= 0) {
			return;
		}
		const uint64_t bits = row_bits(rect.position.x, rect.size.x);
		for (int y = rect.position.y; y < rect.position.y + rect.size.y; y++) {
			rows[y] |= bits;
		}
	}

	void clear_rect(const Rect2i &p_tiles) {
		const Rect2i rect = clamp_rect(p_tiles);
		if (rect.size.x <= 0 || rect.size.y <= 0) {
			return;
		}
		const uint64_t bits = row_bits(rect.position.x, rect.size.x);
		for (int y = rect.position.y; y < rect.position.y + rect.size.y; y++) {
			rows[y] &= ~bits;
		}
	}

	bool any() const {
		for (const uint64_t row : rows) {
			if (row != 0) {
				return true;
			}
		}
		return false;
	}

	void reset() {
		for (uint64_t &row : rows) {
			row = 0;
		}
	}

	void clear_mask(const SunTileMask &p_mask) {
		for (int y = 0; y < SIZE; y++) {
			rows[y] &= ~p_mask.rows[y];
		}
	}

	void keep_mask(const SunTileMask &p_mask) {
		for (int y = 0; y < SIZE; y++) {
			rows[y] &= p_mask.rows[y];
		}
	}

	void keep_rect(const Rect2i &p_tiles) {
		const Rect2i rect = clamp_rect(p_tiles);
		if (rect.size.x <= 0 || rect.size.y <= 0) {
			reset();
			return;
		}
		const uint64_t bits = row_bits(rect.position.x, rect.size.x);
		for (int y = 0; y < SIZE; y++) {
			rows[y] &= (y >= rect.position.y && y < rect.position.y + rect.size.y) ? bits : uint64_t(0);
		}
	}

	bool intersects(const Rect2i &p_tiles) const {
		const Rect2i rect = clamp_rect(p_tiles);
		if (rect.size.x <= 0 || rect.size.y <= 0) {
			return false;
		}
		const uint64_t bits = row_bits(rect.position.x, rect.size.x);
		for (int y = rect.position.y; y < rect.position.y + rect.size.y; y++) {
			if (rows[y] & bits) {
				return true;
			}
		}
		return false;
	}

	// Охватывающий прямоугольник плиток, отмеченных и здесь, и в другой маске; пустой, если таких нет.
	Rect2i bounds_within(const SunTileMask &p_mask) const {
		int min_y = SIZE, max_y = -1;
		uint64_t cols = 0;
		for (int y = 0; y < SIZE; y++) {
			const uint64_t row = rows[y] & p_mask.rows[y];
			if (row == 0) {
				continue;
			}
			min_y = MIN(min_y, y);
			max_y = y;
			cols |= row;
		}
		if (max_y < 0) {
			return Rect2i();
		}
		const int min_x = ctz64(cols);
		const int max_x = 63 - clz64(cols);
		return Rect2i(min_x, min_y, max_x - min_x + 1, max_y - min_y + 1);
	}

	bool covers(const Rect2i &p_tiles) const {
		const Rect2i rect = clamp_rect(p_tiles);
		if (rect.size.x <= 0 || rect.size.y <= 0) {
			return true;
		}
		const uint64_t bits = row_bits(rect.position.x, rect.size.x);
		for (int y = rect.position.y; y < rect.position.y + rect.size.y; y++) {
			if ((rows[y] & bits) != bits) {
				return false;
			}
		}
		return true;
	}

	// Охватывающий прямоугольник отмеченных плиток внутри заданного; пустой, если таких нет.
	Rect2i bounds_within(const Rect2i &p_tiles) const {
		const Rect2i rect = clamp_rect(p_tiles);
		if (rect.size.x <= 0 || rect.size.y <= 0) {
			return Rect2i();
		}
		const uint64_t bits = row_bits(rect.position.x, rect.size.x);
		int min_y = SIZE, max_y = -1;
		uint64_t cols = 0;
		for (int y = rect.position.y; y < rect.position.y + rect.size.y; y++) {
			const uint64_t row = rows[y] & bits;
			if (row == 0) {
				continue;
			}
			min_y = MIN(min_y, y);
			max_y = y;
			cols |= row;
		}
		if (max_y < 0) {
			return Rect2i();
		}
		const int min_x = ctz64(cols);
		const int max_x = 63 - clz64(cols);
		return Rect2i(min_x, min_y, max_x - min_x + 1, max_y - min_y + 1);
	}

	// Разбивает отмеченные плитки внутри p_bounds на непересекающиеся прямоугольники по пустым строкам и столбцам,
	// чтобы разнесённые подвижные кастеры не заставляли перерисовывать пустоту между ними.
	int split_rects(const Rect2i &p_bounds, Rect2i *r_rects, int p_max_rects) const {
		static constexpr int MIN_SAVED_TILES = 64;
		if (p_max_rects <= 0) {
			return 0;
		}
		const Rect2i root = bounds_within(p_bounds);
		if (!root.has_area()) {
			return 0;
		}
		r_rects[0] = root;
		int count = 1;
		while (count < p_max_rects) {
			int best_index = -1;
			int best_saved = 0;
			Rect2i best_a;
			Rect2i best_b;
			for (int i = 0; i < count; i++) {
				const Rect2i &rect = r_rects[i];
				const int area = rect.get_area();
				if (area < MIN_SAVED_TILES * 2) {
					continue;
				}
				const uint64_t bits = row_bits(rect.position.x, rect.size.x);
				uint64_t cols = 0;
				const int y_end = rect.position.y + rect.size.y;
				for (int y = rect.position.y; y < y_end; y++) {
					cols |= rows[y] & bits;
				}
				// Разрез по пустым строкам.
				for (int y = rect.position.y + 1; y < y_end - 1; y++) {
					if ((rows[y] & bits) != 0) {
						continue;
					}
					const int gap_start = y;
					while (y + 1 < y_end && (rows[y + 1] & bits) == 0) {
						y++;
					}
					const int gap_end = y + 1;
					if (gap_end >= y_end) {
						break;
					}
					const Rect2i a = bounds_within(Rect2i(rect.position.x, rect.position.y, rect.size.x, gap_start - rect.position.y));
					const Rect2i b = bounds_within(Rect2i(rect.position.x, gap_end, rect.size.x, y_end - gap_end));
					const int new_area = a.get_area() + b.get_area();
					const int saved = area - new_area;
					if (saved > best_saved && saved >= MIN_SAVED_TILES && new_area * 4 <= area * 3) {
						best_saved = saved;
						best_index = i;
						best_a = a;
						best_b = b;
					}
				}
				// Разрез по пустым столбцам.
				const int x_end = rect.position.x + rect.size.x;
				for (int x = rect.position.x + 1; x < x_end - 1; x++) {
					if ((cols & (uint64_t(1) << x)) != 0) {
						continue;
					}
					const int gap_start = x;
					while (x + 1 < x_end && (cols & (uint64_t(1) << (x + 1))) == 0) {
						x++;
					}
					const int gap_end = x + 1;
					if (gap_end >= x_end) {
						break;
					}
					const Rect2i a = bounds_within(Rect2i(rect.position.x, rect.position.y, gap_start - rect.position.x, rect.size.y));
					const Rect2i b = bounds_within(Rect2i(gap_end, rect.position.y, x_end - gap_end, rect.size.y));
					const int new_area = a.get_area() + b.get_area();
					const int saved = area - new_area;
					if (saved > best_saved && saved >= MIN_SAVED_TILES && new_area * 4 <= area * 3) {
						best_saved = saved;
						best_index = i;
						best_a = a;
						best_b = b;
					}
				}
			}
			if (best_index < 0) {
				break;
			}
			r_rects[best_index] = best_a;
			r_rects[count++] = best_b;
		}
		return count;
	}

	uint64_t get_row(int p_row) const { return rows[p_row]; }
};
