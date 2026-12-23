//
// Yosys slang frontend
//
// Copyright Martin Povišer <povik@cutebit.org>
// Distributed under the terms of the ISC license, see LICENSE
//
#include "slang/ast/SemanticFacts.h"
#include "slang/ast/symbols/ValueSymbol.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/NetType.h"
#include "slang/ast/types/Type.h"
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string>

#include "slang_frontend.h"
#include "variables.h"

namespace slang_frontend {

Variable VariableIndex::from_symbol(const ast::ValueSymbol *symbol, int depth)
{
	assert(symbol);
	Variable var;
	var.symbol = symbol;
	if (ast::VariableSymbol::isKind(symbol->kind) &&
			symbol->as<ast::VariableSymbol>().lifetime == ast::VariableLifetime::Automatic) {
		assert(depth >= 0);
		var.kind = Variable::Local;
		var.depth = depth;
	} else {
		assert(depth == -1);
		var.kind = Variable::Static;
	}
	return number(var, {var.kind, symbol, (uint64_t)var.depth});
}

Variable VariableIndex::dummy(uint64_t width)
{
	Variable var;
	var.kind = Variable::Dummy;
	var.width = width;
	return number(var, {var.kind, nullptr, width});
}

Variable VariableIndex::number(Variable var, const Key &key)
{
	auto it = bases.find(key);
	if (it != bases.end()) {
		var.base_ = it->second;
		return var;
	}

	// Variables of no width need a number of their own all the same
	uint64_t width = std::max<uint64_t>(var.bitwidth(), 1);
	var.base_ = end;
	end += width;
	bases[key] = var.base_;
	numbered.push_back(var);
	return var;
}

VariableBit VariableIndex::bit(uint64_t number) const
{
	auto next = std::upper_bound(numbered.begin(), numbered.end(), number,
			[](uint64_t number, const Variable &variable) { return number < variable.base(); });
	const Variable &variable = *std::prev(next);
	return {variable, number - variable.base()};
}

Variable::Variable() : kind(Invalid)
{}

const ast::ValueSymbol *Variable::get_symbol() const
{
	switch (kind) {
	case Static:
	case Local:  return symbol;
	default:     return nullptr;
	}
}

uint64_t Variable::bitwidth() const
{
	switch (kind) {
	case Static:
	case Local:  return symbol->getType().getBitstreamWidth();
	case Dummy:  return width;
	default:     assert_invariant(false && "unreachable");
	}
}

Variable::operator bool() const
{
	return kind != Invalid;
}

std::string Variable::text() const
{
	switch (kind) {
	case Static: return get_symbol()->getHierarchicalPath();
	case Local:
		return "(local " + get_symbol()->getHierarchicalPath() + " at nest level " +
			   std::to_string(depth) + ")";
	case Dummy: return "dummy(" + std::to_string(width) + ")";
	default:    assert_invariant(false && "unreachable");
	}
}

bool Variable::is_special_net()
{
	auto symbol = get_symbol();
	if (symbol != nullptr && ast::NetSymbol::isKind(symbol->kind)) {
		if (is_special_net_type(symbol->as<ast::NetSymbol>().netType))
			return true;
	}
	return false;
}

bool VariableBits::has_special_nets()
{
	for (auto chunk : chunks()) {
		if (chunk.variable.is_special_net())
			return true;
	}
	return false;
}

std::string VariableBit::index_text() const
{
	if (variable.bitwidth() == 1)
		return "";

	if (auto *symbol = variable.get_symbol()) {
		const ast::Type *type = &symbol->getType();
		if (type->isBitstreamType() && type->isFixedSize()) {
			auto named = generate_subfield_names(VariableChunk{variable, offset, 1}, type);
			if (named.size() == 1)
				return named.front().second;
		}
	}

	return "[" + std::to_string(offset) + "]";
}

std::string VariableBit::text() const
{
	return variable.text() + index_text();
}

std::string VariableChunk::slice_text() const
{
	if (length == variable.bitwidth())
		return "";
	else if (length > 1)
		// TODO: hdl indices
		return "[" + std::to_string(base + length - 1) + ":" + std::to_string(base) + "]";
	else
		return "[" + std::to_string(base) + "]";
}

std::string VariableChunk::text() const
{
	return variable.text() + slice_text();
}

} // namespace slang_frontend
