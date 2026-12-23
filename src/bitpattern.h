//
// Yosys slang frontend
//
// Copyright Martin Povišer <povik@cutebit.org>
// Distributed under the terms of the ISC license, see LICENSE
//
// Adapted from Yosys kernel/bitpattern.h
// Copyright (C) 2012  Claire Xenia Wolf <claire@yosyshq.com>
// Budgeted BDD implemented by Nella Tupá
//
#pragma once

#include "ir.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <stdint.h>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace slang_frontend {
// pull in a copy of hashlib into the slang_frontend namespace
#include "hashlib.h"

struct ValuePattern;

namespace bitpattern {

enum class Bit : uint8_t {
	Zero = 0,
	One = 1,
	DontCare = 2,
	LiteralX = 3,
};

using Cube = std::vector<Bit>;

struct ConvertedPattern
{
	bool covers_nothing = false;
	bool has_signal = false;
	Cube cube;
};

ConvertedPattern convert_value_pattern(const ValuePattern &pat);

class BitPatternPool
{
public:
	enum class Terminal : int { Empty = 0, Full = 1 };

	// bounds recursion depth
	static constexpr int MAX_WIDTH = 4096;
	// MSB then LSB first per budget, budgets grow 8x
	static constexpr int MAX_ATTEMPTS = 8;

	int width;
	int max_nodes = 1 << 17;
	bool gave_up = false;

	explicit BitPatternPool(const ir::Value &dispatch);
	explicit BitPatternPool(int width);

	// A literal x/z bit can never match a 2-valued selector, so a pattern containing
	// one covers nothing.
	static bool covers_nothing(const ValuePattern &pat);

	// Does the cube overlap the pool?
	bool has_any(const ValuePattern &pat);

	// Is the cube covered by the pool?
	bool has_all(const ValuePattern &pat);

	// Remove the cube from the pool. True if the pool overlapped the cube.
	bool take(const ValuePattern &pat);

	// Remove all patterns. Returns false if already empty.
	bool take_all();

	bool empty();

private:
	int budget();
	int bit_index(int level);
	int make_node(int level, int low, int high);
	bool reaches(int node, const Cube &bits, int terminal, hashlib::pool<int> &misses);
	int remove_cube(
			int node, int level, const Cube &bits, hashlib::dict<std::pair<int, int>, int> &cache);
	bool remove(const Cube &bits);
	bool rebuild();

	bool has_any_cube(const Cube &bits);
	bool has_all_cube(const Cube &bits);
	bool take_cube(const Cube &bits);

	int attempt = 0;

	// (level, low, high)
	hashlib::idict<std::tuple<int, int, int>> nodes;
	int root = int(Terminal::Empty);

	Cube universe;
	std::vector<Cube> taken;
};

} // namespace bitpattern
} // namespace slang_frontend
