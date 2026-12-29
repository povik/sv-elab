//
// Yosys slang frontend
//
// Copyright Martin Povišer <povik@cutebit.org>
// Distributed under the terms of the ISC license, see LICENSE
//
#include "slang/ast/Expression.h"
#include "slang/ast/Symbol.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/ValueSymbol.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/Type.h"
#include <cstdint>
#include <optional>

#include "backend_builder.h"
#include "diag.h"
#include "slang_frontend.h"
#include "variables.h"

namespace slang_frontend {

std::optional<LValue> LValue::analyze(
		EvalContext &context, const ast::Expression &expr, bool silent)
{
	ast_invariant(expr, expr.kind != ast::ExpressionKind::Streaming);

	if (!expr.type->isFixedSize()) {
		if (!silent) {
			auto &d = context.netlist.add_diag(diag::FixedSizeRequired, expr.sourceRange);
			d << expr.type->toString();
		}
		return std::nullopt;
	}

	switch (expr.kind) {
	case ast::ExpressionKind::HierarchicalValue: {
		const ast::ValueSymbol &symbol = expr.as<ast::ValueExpressionBase>().symbol;
		if (!context.netlist.scopes_remap.count(symbol.getParentScope()) &&
				!context.netlist.check_hier_ref(symbol, expr.sourceRange, silent)) {
			return std::nullopt;
		}
	}
		[[fallthrough]];
	case ast::ExpressionKind::NamedValue: {
		const ast::ValueSymbol &symbol = expr.as<ast::ValueExpressionBase>().symbol;
		if (context.netlist.is_inferred_memory(symbol)) {
			// Unless we are evaluating initial procedures, directly evaluating
			// the memory as an assignment target is disallowed. Memory writes should
			// be handled in `ProceduralContext::assign_rvalue_inner` before they
			// would get here.
			if (!(context.procedural &&
						context.procedural->timing.kind == ProcessTiming::Initial)) {
				if (!silent) {
					context.netlist.add_diag(diag::BadMemoryExpr, expr.sourceRange);
				}
				return std::nullopt;
			}
		}

		if (symbol.kind == ast::SymbolKind::ModportPort &&
				!context.netlist.scopes_remap.count(symbol.getParentScope())) {
			return analyze(
					context, *symbol.as<ast::ModportPortSymbol>().getConnectionExpr(), silent);
		}

		Variable var = context.variable(symbol);
		return LValue::variable(var);
	}
	case ast::ExpressionKind::RangeSelect: {
		const ast::RangeSelectExpression &rse = expr.as<ast::RangeSelectExpression>();
		ast_invariant(
				expr, rse.value().type->isBitstreamType() && rse.value().type->hasFixedRange());

		std::optional<LValue> inner = analyze(context, rse.value(), silent);
		if (!inner)
			return std::nullopt;

		AddressingResolver resolver(context, rse);

		return LValue::rangeSelect(
				std::move(*inner), std::move(resolver), expr.type->getBitstreamWidth());
	}
	case ast::ExpressionKind::ElementSelect: {
		// Handle element select as 1-item range select
		const ast::ElementSelectExpression &ese = expr.as<ast::ElementSelectExpression>();
		ast_invariant(
				expr, ese.value().type->isBitstreamType() && ese.value().type->hasFixedRange());

		if (context.netlist.is_inferred_memory(ese.value()) &&
				context.procedural->timing.kind != ProcessTiming::Initial) {
#ifndef SLANG_NO_YOSYS
			ir::Value address = context(ese.selector());
			auto variable =
					Variable::from_symbol(&ese.value().as<ast::ValueExpressionBase>().symbol);
			return LValue::memoryWrite(variable, address, ese.type->getBitstreamWidth());
#else
			// Unreachable: memory inference is disabled under SLANG_NO_YOSYS
			assert_invariant(false && "unreachable");
#endif
		}

		std::optional<LValue> inner = analyze(context, ese.value());
		if (!inner)
			return std::nullopt;

		AddressingResolver addr(context, ese);

		return LValue::rangeSelect(
				std::move(*inner), std::move(addr), expr.type->getBitstreamWidth());
	}
	case ast::ExpressionKind::Concatenation: {
		std::vector<LValue> elements;
		const ast::ConcatenationExpression &concat = expr.as<ast::ConcatenationExpression>();
		for (auto operand : concat.operands()) {
			auto element_lv = analyze(context, *operand, silent);
			if (!element_lv)
				return std::nullopt;
			elements.push_back(std::move(*element_lv));
		}
		return LValue::concatenation(std::move(elements));
	}
	case ast::ExpressionKind::SimpleAssignmentPattern: {
		std::vector<LValue> elements;
		auto &pattern = expr.as<ast::SimpleAssignmentPatternExpression>();
		for (auto elem : pattern.elements()) {
			ast_invariant(*elem, elem->kind == ast::ExpressionKind::Assignment);
			auto &inner_assign = elem->as<ast::AssignmentExpression>();

			// The synthetic element assignment carries the pattern element
			// type as the EmptyArgument on its right hand side, possibly
			// wrapped in implicit conversions to the lvalue's type.
			const ast::Expression *rhs = &inner_assign.right();
			while (rhs->kind == ast::ExpressionKind::Conversion)
				rhs = &rhs->as<ast::ConversionExpression>().operand();
			ast_invariant(*rhs, rhs->kind == ast::ExpressionKind::EmptyArgument);

			const ast::Type *lhs_type = inner_assign.left().type;
			const ast::Type *rhs_type = rhs->type;
			if (!lhs_type->isBitstreamType() || !rhs_type->isBitstreamType()) {
				if (!silent)
					context.netlist.add_diag(diag::UnsupportedLhs, inner_assign.left().sourceRange);
				return std::nullopt;
			}

			uint64_t lhs_width = lhs_type->getBitstreamWidth();
			uint64_t rhs_width = rhs_type->getBitstreamWidth();
			if (lhs_width != rhs_width) {
				if (!silent) {
					auto &d = context.netlist.add_diag(
							diag::AssignmentPatternWidthMismatch, inner_assign.left().sourceRange);
					d << lhs_width << rhs_width;
				}
				return std::nullopt;
			}

			auto element_lv = analyze(context, inner_assign.left(), silent);
			if (!element_lv)
				return std::nullopt;
			elements.push_back(std::move(*element_lv));
		}
		return LValue::concatenation(std::move(elements));
	}
	case ast::ExpressionKind::MemberAccess: {
		const auto &acc = expr.as<ast::MemberAccessExpression>();

		std::optional<LValue> inner = analyze(context, acc.value());
		if (!inner)
			return std::nullopt;

		require(expr, acc.member.kind == ast::SymbolKind::Field);
		const auto &member = acc.member.as<ast::FieldSymbol>();
		require(expr, member.randMode == ast::RandMode::None);

		uint64_t bit_offset = bitstream_member_offset(member);

		return LValue::memberAccess(std::move(*inner), bit_offset, expr.type->getBitstreamWidth());
	}
	case ast::ExpressionKind::Conversion: {
		const ast::ConversionExpression &conv = expr.as<ast::ConversionExpression>();
		if (conv.operand().kind != ast::ExpressionKind::Streaming) {
			const ast::Type &from = conv.operand().type->getCanonicalType();
			const ast::Type &to = conv.type->getCanonicalType();
			if (to.isBitstreamType() && from.isBitstreamType() &&
					from.getBitstreamWidth() == to.getBitstreamWidth()) {
				return analyze(context, conv.operand(), silent);
			}
		}
	}
		[[fallthrough]];
	default:
		if (!silent) {
			context.netlist.add_diag(diag::UnsupportedLhs, expr.sourceRange);
		}
		return std::nullopt;
	}
}

LValue LValue::variable(Variable variable)
{
	return LValue(variable, variable.bitwidth(), true, true);
}

LValue LValue::concatenation(std::vector<LValue> elements)
{
	uint64_t size_total = 0;
	bool static_ = true;
	for (auto &element : elements) {
		size_total += element.bitsize;
		static_ &= element.static_;
	}
	return LValue(Concatenation{std::move(elements)}, size_total, static_,
			/* contiguous_slice_= */ false);
}

LValue LValue::rangeSelect(LValue inner, AddressingResolver resolver, uint64_t bitsize)
{
	bool static_ = inner.static_ && resolver.is_static();
	bool contiguous_slice_ = inner.contiguous_slice_;
	return LValue(RangeSelect{std::make_unique<AddressingResolver>(std::move(resolver)),
						  std::make_unique<LValue>(std::move(inner))},
			bitsize, static_, contiguous_slice_);
}

LValue LValue::memberAccess(LValue inner, uint64_t base_offset, uint64_t bitsize)
{
	bool static_ = inner.static_;
	bool contiguous_slice_ = inner.contiguous_slice_;
	return LValue(MemberAccess{base_offset, std::make_unique<LValue>(std::move(inner))}, bitsize,
			static_, contiguous_slice_);
}

LValue LValue::memoryWrite(Variable variable, ir::Value address, uint64_t bitsize)
{
	return LValue(MemoryWrite{variable, address}, bitsize, false, false);
}

bool LValue::is_static()
{
	return static_;
}

ir::Value LValue::read(EvalContext &eval) const
{
	if (auto variable = std::get_if<Variable>(&descriptor)) {
		VariableBits bits(*variable);
		if (eval.procedural && (!eval.in_sva_expression || variable->kind != Variable::Static))
			return eval.procedural->substitute_rvalue(bits);
		return eval.netlist.convert_static(bits);
	} else if (auto concat = std::get_if<Concatenation>(&descriptor)) {
		auto &els = concat->elements;
		std::vector<ir::Value> parts;
		parts.reserve(els.size());
		for (auto &el : els)
			parts.push_back(el.read(eval));
		ir::Value ret;
		for (auto it = parts.rbegin(); it != parts.rend(); it++)
			ret.append(*it);
		return ret;
	} else if (auto range_sel = std::get_if<RangeSelect>(&descriptor)) {
		ir::Value inner = range_sel->inner->read(eval);
		if ((uint64_t)range_sel->resolver->stride == bitsize)
			return range_sel->resolver->mux(inner, bitsize);
		return range_sel->resolver->shift_down(inner, bitsize);
	} else if (auto member_acc = std::get_if<MemberAccess>(&descriptor)) {
		ir::Value inner = member_acc->inner->read(eval);
		return inner.extract(member_acc->base_offset, bitsize);
#ifndef SLANG_NO_YOSYS
	} else if (auto mem_write = std::get_if<MemoryWrite>(&descriptor)) {
		auto memory_it = eval.netlist.emitted_mems.find(mem_write->target.get_symbol());
		assert_invariant(memory_it != eval.netlist.emitted_mems.end());
		ir::Memory *memory = memory_it->second;
		ir::Value ret = eval.netlist.add_placeholder_signal(bitsize);
		eval.netlist.backend->add_read_port(memory, mem_write->address, ret);
		return ret;
#endif
	} else {
		assert_invariant(false && "unreachable");
	}
}

VariableBits LValue::evaluate_vbits()
{
	assert_invariant(static_);

	if (auto variable = std::get_if<Variable>(&descriptor)) {
		return *variable;
	} else if (auto concat = std::get_if<Concatenation>(&descriptor)) {
		VariableBits ret;
		ret.reserve(bitsize);
		auto &els = concat->elements;
		for (auto it = els.rbegin(); it != els.rend(); it++)
			ret.append(it->evaluate_vbits());
		return ret;
	} else if (auto range_sel = std::get_if<RangeSelect>(&descriptor)) {
		auto inner_vbits = range_sel->inner->evaluate_vbits();
		return range_sel->resolver->extract<VariableBits>(inner_vbits, bitsize);
	} else if (auto member_acc = std::get_if<MemberAccess>(&descriptor)) {
		auto inner_vbits = member_acc->inner->evaluate_vbits();
		return inner_vbits.extract(member_acc->base_offset, bitsize);
	} else {
		assert_invariant(false && "unreachable");
	}
}

}; // namespace slang_frontend
