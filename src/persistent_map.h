//
// Yosys slang frontend
//
// Copyright Martin Povišer <povik@cutebit.org>
// Distributed under the terms of the ISC license, see LICENSE
//
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace slang_frontend {

// A map from integer keys to values which is cheap to copy.
//
// It behaves as an ordinary map with value semantics, with two guarantees on
// top: a copy takes constant time, and comparing maps which were copied from one
// another costs in proportion to what was written since, not to their size.
// Keys are expected to be dense, starting at zero.
//
// Internally this is a radix tree whose nodes are shared between copies and
// duplicated on first write.
template <typename V> class PersistentMap
{
public:
	// The returned pointer is valid until the map is next modified
	const V *find(uint64_t key) const
	{
		if (!root || key >= capacity(height))
			return nullptr;

		const void *node = root.get();
		for (int level = height; level > 0 && node; level--)
			node = static_cast<const Branch *>(node)->children[child_index(key, level)].get();
		return entry(node, key % LeafSize);
	}

	void set(uint64_t key, V value)
	{
		// Writing what is already there must not end the sharing of any node
		if (const V *current = find(key); current && *current == value)
			return;

		Leaf &leaf = writable_leaf(key);
		leaf.present |= uint32_t{1} << (key % LeafSize);
		leaf.values[key % LeafSize] = std::move(value);
	}

	void erase(uint64_t key)
	{
		if (!find(key))
			return;

		Leaf &leaf = writable_leaf(key);
		leaf.present &= ~(uint32_t{1} << (key % LeafSize));
		leaf.values[key % LeafSize] = V();
	}

	// Calls `f(key, value)` for every entry, in increasing order of keys
	template <typename F> void for_each(F &&f) const { visit(root.get(), height, 0, f); }

	// Calls `f(key)`, in increasing order of keys, for every key whose entry is
	// not the same in all of `maps`, be it in presence or in value
	template <typename F>
	static void for_each_difference(const std::vector<const PersistentMap *> &maps, F &&f)
	{
		int height = 0;
		std::vector<Cursor> cursors;
		for (auto map : maps) {
			height = std::max(height, map->height);
			cursors.push_back({map->root.get(), map->height});
		}
		compare(cursors, height, 0, f);
	}

private:
	static constexpr int LeafBits = 5;
	static constexpr int BranchBits = 4;
	static constexpr uint32_t LeafSize = 1 << LeafBits;
	static constexpr uint32_t BranchSize = 1 << BranchBits;

	struct Leaf
	{
		uint32_t present = 0;
		std::array<V, LeafSize> values{};
	};

	struct Branch
	{
		std::array<std::shared_ptr<void>, BranchSize> children;
	};

	// A position in one of the trees being compared. `level` is that of `node`,
	// which is below the level of the comparison for trees of lesser height.
	struct Cursor
	{
		const void *node;
		int level;
	};

	// A `Leaf` if `height` is zero, a `Branch` otherwise
	std::shared_ptr<void> root;
	int height = 0;

	static uint64_t capacity(int height) { return uint64_t{LeafSize} << (BranchBits * height); }

	static uint32_t child_index(uint64_t key, int level)
	{
		return (key >> (LeafBits + BranchBits * (level - 1))) % BranchSize;
	}

	static const V *entry(const void *leaf_node, uint32_t slot)
	{
		auto leaf = static_cast<const Leaf *>(leaf_node);
		if (!leaf || !(leaf->present >> slot & 1))
			return nullptr;
		return &leaf->values[slot];
	}

	template <typename Node> static Node &writable(std::shared_ptr<void> &node)
	{
		if (!node)
			node = std::make_shared<Node>();
		else if (node.use_count() > 1)
			node = std::make_shared<Node>(*static_cast<const Node *>(node.get()));
		return *static_cast<Node *>(node.get());
	}

	Leaf &writable_leaf(uint64_t key)
	{
		for (; key >= capacity(height); height++) {
			if (!root)
				continue;
			auto top = std::make_shared<Branch>();
			top->children[0] = std::move(root);
			root = std::move(top);
		}

		std::shared_ptr<void> *node = &root;
		for (int level = height; level > 0; level--)
			node = &writable<Branch>(*node).children[child_index(key, level)];
		return writable<Leaf>(*node);
	}

	template <typename F> static void visit(const void *node, int level, uint64_t base, F &f)
	{
		if (!node)
			return;

		if (level == 0) {
			for (uint32_t slot = 0; slot < LeafSize; slot++)
				if (const V *value = entry(node, slot))
					f(base + slot, *value);
			return;
		}

		for (uint32_t i = 0; i < BranchSize; i++)
			visit(static_cast<const Branch *>(node)->children[i].get(), level - 1,
					base + i * capacity(level - 1), f);
	}

	template <typename F>
	static void compare(const std::vector<Cursor> &cursors, int level, uint64_t base, F &f)
	{
		if (std::all_of(cursors.begin(), cursors.end(),
					[&](const Cursor &c) { return c.node == cursors.front().node; }))
			return;

		if (level == 0) {
			for (uint32_t slot = 0; slot < LeafSize; slot++) {
				const V *first = entry(cursors.front().node, slot);
				for (auto &cursor : cursors) {
					const V *other = entry(cursor.node, slot);
					if (!first != !other || (first && !(*first == *other))) {
						f(base + slot);
						break;
					}
				}
			}
			return;
		}

		std::vector<Cursor> below(cursors.size());
		for (uint32_t i = 0; i < BranchSize; i++) {
			for (size_t j = 0; j < cursors.size(); j++) {
				auto [node, node_level] = cursors[j];
				if (node_level < level) {
					// A shorter tree only covers the start of the key range
					below[j] = {i == 0 ? node : nullptr, node_level};
				} else {
					const void *child = nullptr;
					if (node)
						child = static_cast<const Branch *>(node)->children[i].get();
					below[j] = {child, level - 1};
				}
			}
			compare(below, level - 1, base + i * capacity(level - 1), f);
		}
	}
};

}; // namespace slang_frontend
