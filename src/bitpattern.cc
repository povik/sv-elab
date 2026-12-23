//
// Yosys slang frontend
//
// Copyright Martin Povišer <povik@cutebit.org>
// Distributed under the terms of the ISC license, see LICENSE
//
// Adapted from Yosys kernel/bitpattern.cc
// Copyright (C) 2012  Claire Xenia Wolf <claire@yosyshq.com>
// Budgeted BDD implemented by Nella Tupá
//
#include "bitpattern.h"

#include "slang_frontend.h"

namespace slang_frontend::bitpattern {

ConvertedPattern convert_value_pattern(const ValuePattern &pat)
{
	ConvertedPattern result;
	result.cube.reserve(pat.bits.size());
	for (const auto &bit : pat.bits) {
		if (bit.is_wildcard()) {
			result.cube.push_back(Bit::DontCare);
		} else if (bit.net == Trit::S0) {
			result.cube.push_back(Bit::Zero);
		} else if (bit.net == Trit::S1) {
			result.cube.push_back(Bit::One);
		} else if (bit.net == Trit::Sx) {
			result.cube.push_back(Bit::LiteralX);
			result.covers_nothing = true;
		} else {
			assert_invariant(!is_net_const(bit.net));
			result.has_signal = true;
			result.cube.push_back(Bit::DontCare);
		}
	}
	if (result.covers_nothing || result.has_signal)
		result.cube.clear();
	return result;
}

BitPatternPool::BitPatternPool(const ir::Value &dispatch) : width(int(dispatch.size()))
{
	gave_up = width > MAX_WIDTH;
	if (gave_up)
		return;
	universe.assign(width, Bit::DontCare);
	for (int i = 0; i < width; i++) {
		ir::Net bit = dispatch[i];
		if (bit == Trit::S0)
			universe[i] = Bit::Zero;
		else if (bit == Trit::S1)
			universe[i] = Bit::One;
	}
	rebuild();
}

BitPatternPool::BitPatternPool(int width) : width(width)
{
	gave_up = width > MAX_WIDTH;
	if (gave_up)
		return;
	universe.assign(width, Bit::DontCare);
	rebuild();
}

bool BitPatternPool::covers_nothing(const ValuePattern &pat)
{
	return convert_value_pattern(pat).covers_nothing;
}

int BitPatternPool::budget()
{
	return max_nodes >> (3 * ((MAX_ATTEMPTS - 1 - attempt) / 2));
}

int BitPatternPool::bit_index(int level)
{
	return attempt % 2 ? level : width - 1 - level;
}

int BitPatternPool::make_node(int level, int low, int high)
{
	if (low == high)
		return low;
	return nodes(std::make_tuple(level, low, high));
}

bool BitPatternPool::reaches(int node, const Cube &bits, int terminal, hashlib::pool<int> &misses)
{
	if (node == int(Terminal::Empty) || node == int(Terminal::Full))
		return node == terminal;
	if (misses.count(node))
		return false;
	auto [level, low, high] = nodes[node];
	Bit bit = bits[bit_index(level)];
	assert_invariant(bit != Bit::LiteralX);
	if (bit != Bit::One && reaches(low, bits, terminal, misses))
		return true;
	if (bit != Bit::Zero && reaches(high, bits, terminal, misses))
		return true;
	misses.insert(node);
	return false;
}

// node minus cube
int BitPatternPool::remove_cube(
		int node, int level, const Cube &bits, hashlib::dict<std::pair<int, int>, int> &cache)
{
	if (node == int(Terminal::Empty))
		return int(Terminal::Empty);
	while (level < width && bits[bit_index(level)] == Bit::DontCare)
		level++;
	if (level == width || int(nodes.size()) >= budget())
		return int(Terminal::Empty);
	auto it = cache.find({node, level});
	if (it != cache.end())
		return it->second;

	auto [node_level, low, high] = nodes[node];
	int result;
	if (node_level < level) {
		low = remove_cube(low, level, bits, cache);
		high = remove_cube(high, level, bits, cache);
		result = make_node(node_level, low, high);
	} else {
		if (node_level > level)
			low = high = node;
		Bit bit = bits[bit_index(level)];
		assert_invariant(bit != Bit::LiteralX);
		if (bit == Bit::Zero)
			low = remove_cube(low, level + 1, bits, cache);
		else if (bit == Bit::One)
			high = remove_cube(high, level + 1, bits, cache);
		else
			assert_invariant(false && "unexpected don't-care bit");
		result = make_node(level, low, high);
	}
	cache[{node, level}] = result;
	return result;
}

// false if over budget
bool BitPatternPool::remove(const Cube &bits)
{
	assert_invariant(int(bits.size()) == width);
	hashlib::dict<std::pair<int, int>, int> cache;
	int new_root = remove_cube(root, 0, bits, cache);
	if (int(nodes.size()) >= budget())
		return false;
	root = new_root;
	return true;
}

bool BitPatternPool::rebuild()
{
	nodes.clear();
	nodes(std::make_tuple(width, int(Terminal::Empty), int(Terminal::Empty)));
	nodes(std::make_tuple(width, int(Terminal::Full), int(Terminal::Full)));
	root = width > 0 ? int(Terminal::Full) : int(Terminal::Empty);
	for (int level = width - 1; level >= 0; level--) {
		Bit bit = universe[bit_index(level)];
		if (bit == Bit::One)
			root = make_node(level, int(Terminal::Empty), root);
		else if (bit == Bit::Zero)
			root = make_node(level, root, int(Terminal::Empty));
	}
	for (auto &bits : taken)
		if (!remove(bits))
			return false;
	return true;
}

bool BitPatternPool::has_any_cube(const Cube &bits)
{
	if (gave_up)
		return true;
	assert_invariant(int(bits.size()) == width);
	hashlib::pool<int> misses;
	return reaches(root, bits, int(Terminal::Full), misses);
}

bool BitPatternPool::has_all_cube(const Cube &bits)
{
	if (gave_up)
		return false;
	assert_invariant(int(bits.size()) == width);
	hashlib::pool<int> misses;
	return !reaches(root, bits, int(Terminal::Empty), misses);
}

bool BitPatternPool::has_any(const ValuePattern &pat)
{
	auto converted = convert_value_pattern(pat);
	if (converted.covers_nothing)
		return false;
	if (gave_up)
		return true;
	if (converted.has_signal)
		return root != int(Terminal::Empty);
	return has_any_cube(converted.cube);
}

bool BitPatternPool::has_all(const ValuePattern &pat)
{
	auto converted = convert_value_pattern(pat);
	if (converted.covers_nothing)
		return true;
	if (gave_up)
		return false;
	if (converted.has_signal)
		return false;
	return has_all_cube(converted.cube);
}

bool BitPatternPool::take_cube(const Cube &bits)
{
	if (gave_up)
		return true;
	if (root == int(Terminal::Empty))
		return false;
	assert_invariant(int(bits.size()) == width);
	int old_root = root;
	bool removed = remove(bits);
	while (!removed && attempt + 1 < MAX_ATTEMPTS) {
		attempt++;
		if (rebuild()) {
			old_root = root;
			removed = remove(bits);
		}
	}
	if (!removed) {
		gave_up = true;
		nodes.clear();
		taken.clear();
		return true;
	}
	// hash-consed, same root means no overlap
	if (root == old_root)
		return false;
	if (attempt + 1 < MAX_ATTEMPTS)
		taken.push_back(bits);
	return true;
}

bool BitPatternPool::take(const ValuePattern &pat)
{
	auto converted = convert_value_pattern(pat);
	if (converted.covers_nothing)
		return false;
	if (gave_up)
		return true;
	if (root == int(Terminal::Empty))
		return false;
	if (converted.has_signal)
		return true;
	return take_cube(converted.cube);
}

bool BitPatternPool::take_all()
{
	if (empty())
		return false;
	root = int(Terminal::Empty);
	gave_up = false;
	return true;
}

bool BitPatternPool::empty()
{
	return !gave_up && root == int(Terminal::Empty);
}

} // namespace slang_frontend::bitpattern
