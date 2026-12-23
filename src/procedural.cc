//
// Yosys slang frontend
//
// Copyright Martin Povišer <povik@cutebit.org>
// Distributed under the terms of the ISC license, see LICENSE
//

#include "slang/ast/Expression.h"
#include "slang/ast/Scope.h"
#include "slang/ast/Statement.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/symbols/SubroutineSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/Type.h"
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

#include "backend_builder.h"
#include "diag.h"
#include "slang/text/SourceLocation.h"
#include "slang_frontend.h"
#include "variables.h"

namespace slang_frontend {

EnterAutomaticScopeGuard::EnterAutomaticScopeGuard(EvalContext &context, const ast::Scope *scope)
	: context(context), scope(scope)
{
	if (scope) {
		++context.scope_nest_level[scope];
	}
}

EnterAutomaticScopeGuard::~EnterAutomaticScopeGuard()
{
	if (scope) {
		auto new_nest_level = --context.scope_nest_level.at(scope);
		assert_invariant(new_nest_level >= 0);
		if (new_nest_level == 0)
			context.scope_nest_level.erase(scope);
	}
}

RegisterEscapeConstructGuard::RegisterEscapeConstructGuard(ProceduralContext &context,
		EscapeConstructKind kind, const ast::SubroutineSymbol *subroutine, CFGJoinStaging &target)
	: context(context)
{
	assert(kind == EscapeConstructKind::FunctionBody);
	context.escape_stack.emplace_back();
	auto &construct = context.escape_stack.back();
	construct.kind = kind;
	construct.subroutine = subroutine;
	construct.target = &target;
}

RegisterEscapeConstructGuard::RegisterEscapeConstructGuard(ProceduralContext &context,
		EscapeConstructKind kind, [[maybe_unused]] const ast::Statement *statement,
		CFGJoinStaging &target)
	: context(context)
{
	assert_invariant(kind == EscapeConstructKind::Loop || kind == EscapeConstructKind::LoopBody);
	context.escape_stack.emplace_back();
	auto &construct = context.escape_stack.back();
	construct.kind = kind;
	construct.target = &target;
}

ProcessTiming::ProcessTiming(Kind kind) : kind(kind)
{}

ProcessTiming ProcessTiming::implicit(ProcessTiming::Implicit);
ProcessTiming ProcessTiming::initial(ProcessTiming::Initial);

void ProceduralContext::signal_escape(
		[[maybe_unused]] slang::SourceLocation loc, EscapeConstructKind kind)
{
	auto it = escape_stack.rbegin();
	while (it != escape_stack.rend()) {
		if (it->kind == kind)
			break;
		it++;
	}
	assert_invariant(it != escape_stack.rend());
	ProceduralState escaped = take_state();
	if (it->target)
		it->target->add_inedge(std::move(escaped));
}

const ast::SubroutineSymbol *ProceduralContext::get_current_subroutine()
{
	for (auto it = escape_stack.rbegin(); it != escape_stack.rend(); it++) {
		if (it->kind == EscapeConstructKind::FunctionBody)
			return it->subroutine;
	}
	assert_invariant(false && "unreachable");
}

RegisterEscapeConstructGuard::~RegisterEscapeConstructGuard()
{
	context.escape_stack.pop_back();
}

ProceduralState ProceduralState::clone() const
{
	ProceduralState ret(netlist);
	ret.visible_assignments = visible_assignments;
	ret.enable = enable;
	return ret;
}

ProceduralState ProceduralState::branch(ir::Net condition)
{
	ProceduralState ret = clone();
	ret.enable = netlist.LogicAnd(enable, condition);
	enable = netlist.LogicAnd(enable, netlist.LogicNot(condition));
	return ret;
}

ProceduralContext::ProceduralContext(NetlistContext &netlist, ProcessTiming &timing)
	: unroll_limit(netlist, netlist.settings.unroll_limit(), netlist.settings.call_depth_limit()),
	  netlist(netlist), timing(timing), eval(*this), state(netlist)
{}

ProceduralContext::~ProceduralContext()
{}

ProceduralState ProceduralContext::take_state()
{
	ProceduralState ret = std::move(state);
	state = ProceduralState(netlist);
	state.enable = Trit::S0;
	return ret;
}

void ProceduralContext::inherit_state(ProceduralContext &other)
{
	assert(&netlist == &other.netlist);
	assert(eval.scope_nest_level == other.eval.scope_nest_level);
	assert(seen_blocking_assignment.empty());
	assert(seen_nonblocking_assignment.empty());
	seen_blocking_assignment = other.seen_blocking_assignment;
	seen_nonblocking_assignment = other.seen_nonblocking_assignment;
	preceding_memwr = other.preceding_memwr;
	state = other.state.clone();
}

VariableBits ProceduralContext::all_driven()
{
	VariableBits all_driven;
	for (auto pair : state.visible_assignments) {
		all_driven.append(pair.first);
	}

	all_driven.sort_and_unify();

	VariableBits all_driven_filtered;
	for (auto chunk : all_driven.chunks())
		if (chunk.variable.kind == Variable::Static)
			all_driven_filtered.append(VariableBits(chunk));

	return all_driven_filtered;
}

ir::Net ProceduralContext::case_enable()
{
	if (timing.kind == ProcessTiming::Initial) {
		return Trit::S1;
	}
	return state.enable;
}

void crop_zero_mask(const ir::Value &mask, ir::Value &target)
{
	for (int i = mask.size() - 1; i >= 0; i--) {
		if (mask[i] == Trit::S0)
			target.remove(i, 1);
	}
}

void crop_zero_mask(const ir::Value &mask, VariableBits &target)
{
	for (int i = mask.size() - 1; i >= 0; i--) {
		if (mask[i] == Trit::S0)
			target.remove(i);
	}
}

void crop_undef_mask(const ir::Value &mask, ir::Value &target)
{
	for (int i = mask.size() - 1; i >= 0; i--) {
		if (mask[i] == Trit::Sx)
			target.remove(i, 1);
	}
}

void crop_undef_mask(const ir::Value &mask, VariableBits &target)
{
	for (int i = mask.size() - 1; i >= 0; i--) {
		if (mask[i] == Trit::Sx)
			target.remove(i);
	}
}

void ProceduralContext::update_variable_state(slang::SourceLocation loc, VariableBits lvalue,
		ir::Value unmasked_rvalue, ir::Value mask, bool blocking)
{
	assert_invariant(lvalue.bitwidth() == (uint64_t)unmasked_rvalue.size());
	assert_invariant(lvalue.bitwidth() == (uint64_t)mask.size());

	crop_zero_mask(mask, lvalue);
	crop_zero_mask(mask, unmasked_rvalue);
	crop_zero_mask(mask, mask);

	for (auto chunk : lvalue.chunks()) {
		if (chunk.variable.kind == Variable::Static) {
			if (blocking) {
				if (seen_nonblocking_assignment.count(chunk.variable)) {
					auto &diag = netlist.add_diag(diag::BlockingAssignmentAfterNonblocking, loc);
					diag << chunk.variable.get_symbol()->name;
					diag.addNote(diag::NotePreviousAssignment,
							seen_nonblocking_assignment.at(chunk.variable));
				} else {
					seen_blocking_assignment[chunk.variable] = loc;
				}
			} else {
				if (timing.kind == ProcessTiming::Initial) {
					auto &diag = netlist.add_diag(diag::NonblockingAssignInInitialUnsupported, loc);
					diag.addNote(diag::NoteIgnoreInitial, loc);
					// We have issued the diagnostic, handle as blocking from
					// this point onward.
					blocking = true;
				} else if (seen_blocking_assignment.count(chunk.variable)) {
					auto &diag = netlist.add_diag(diag::NonblockingAssignmentAfterBlocking, loc);
					diag << chunk.variable.get_symbol()->name;
					diag.addNote(diag::NotePreviousAssignment,
							seen_blocking_assignment.at(chunk.variable));
				} else {
					seen_nonblocking_assignment[chunk.variable] = loc;
				}
			}
		} else if (chunk.variable.kind == Variable::Dummy) {
			// Dummies are for graceful error handling and require
			// no checking of blocking or nonblocking case
		} else {
			// This is expected to be an AST invariant -- we don't have a symbol
			// to use here for the ast_invariant() helper, so it's a plain
			// assert
			assert_invariant(blocking);
		}
	}

	if (timing.kind == ProcessTiming::Initial) {
		crop_undef_mask(mask, lvalue);
		crop_undef_mask(mask, unmasked_rvalue);
		crop_undef_mask(mask, mask);

		ir::Value &rvalue = unmasked_rvalue;

		if (!rvalue.is_fully_const()) {
			netlist.add_diag(diag::ErrorNonconstantInitialEval, loc);
			return;
		}

		for (auto [base, size, chunk] : lvalue.chunk_spans()) {
			switch (chunk.variable.kind) {
			case Variable::Dummy:
			case Variable::Invalid: continue;

			case Variable::Local:
			case Variable::EscapeFlag:
				for (uint64_t i = 0; i < size; i++) {
					initial_locals_state[chunk[i]] = rvalue[base + i].as_trit();
				}
				break;
			case Variable::Static: {
				for (uint64_t i = 0; i < size; i++) {
					netlist.initial_state[chunk[i]] = rvalue[base + i].as_trit();
				}
				const ast::Symbol &symbol = *chunk.variable.get_symbol();
				if (netlist.is_inferred_memory(symbol)) {
					bool big_endian =
							!symbol.as<ast::ValueSymbol>().getType().getFixedRange().isDescending();
					auto memory_it = netlist.emitted_mems.find(&symbol);
					assert(memory_it != netlist.emitted_mems.end());
					auto memory = memory_it->second;
					netlist.backend->add_memory_init(memory, chunk.base, big_endian,
							rvalue.extract((int)base, (int)size).as_const());
				}
			} break;
			default: assert_invariant(false && "unreachable");
			}
		}
		return;
	}

	if (mask.is_fully_ones()) {
		// shortcut path to support initialization of automatic variables
		// (evaluating the background value is unavailable on the first
		// assignment)
		state.set(lvalue, unmasked_rvalue);
	} else {
		ir::Value rvalue_background = state.evaluate(netlist, lvalue);
		ir::Value rvalue = netlist.Bwmux(rvalue_background, unmasked_rvalue, mask);
		state.set(lvalue, rvalue);
	}
}

void ProceduralContext::do_simple_assign(
		slang::SourceLocation loc, VariableBits lvalue, ir::Value rvalue, bool blocking)
{
	update_variable_state(loc, lvalue, rvalue, ir::Net(Trit::S1).repeat(rvalue.size()), blocking);
}

ir::Value ProceduralContext::substitute_rvalue(VariableBits bits)
{
	ir::Value subed;

	if (timing.kind == ProcessTiming::Initial) {
		// No non-blocking assignments allowed in initial procedures.
		for (auto [base, size, chunk] : bits.chunk_spans()) {
			switch (chunk.variable.kind) {
			case Variable::Dummy:
			case Variable::Invalid: assert_invariant(false && "unreachable");

			case Variable::Local:
			case Variable::EscapeFlag:
				for (uint64_t i = 0; i < size; i++) {
					subed.append(initial_locals_state.at(chunk[i], Trit::Sx));
				}
				break;
			case Variable::Static:
				for (uint64_t i = 0; i < size; i++) {
					subed.append(netlist.initial_state.at(chunk[i], Trit::Sx));
				}
				break;
			default: assert_invariant(false && "unreachable");
			}
		}
	} else {
		for (auto chunk : bits.chunks()) {
			// We disallow mixing of blocking and non-blocking assignments to the
			// same variable from the same process. That simplifies the handling
			// here.
			if (chunk.variable.kind != Variable::Static ||
					seen_blocking_assignment.count(chunk.variable))
				subed.append(state.evaluate(netlist, chunk));
			else
				subed.append(netlist.convert_static(chunk));
		}
	}

	return subed;
}

void assign_to_lvalue_with_masking(const ast::AssignmentExpression &assign,
		ProceduralContext &context, LValue &lvalue, ir::Value rvalue, ir::Value mask, bool blocking)
{
	if (lvalue.is_static()) {
		context.update_variable_state(
				assign.sourceRange.start(), lvalue.evaluate_vbits(), rvalue, mask, blocking);
		return;
	}

	if (auto concat = std::get_if<LValue::Concatenation>(&lvalue.descriptor)) {
		uint64_t base = lvalue.bitsize;
		for (auto &el : concat->elements) {
			base -= el.bitsize;
			assign_to_lvalue_with_masking(assign, context, el, rvalue.extract(base, el.bitsize),
					mask.extract(base, el.bitsize), blocking);
		}
		assert_invariant(base == 0);
	} else if (auto range_sel = std::get_if<LValue::RangeSelect>(&lvalue.descriptor)) {
		if ((uint64_t)range_sel->resolver->stride == lvalue.bitsize) {
			// Effectively an element select
			assign_to_lvalue_with_masking(assign, context, *range_sel->inner,
					rvalue.repeat(range_sel->resolver->range.width()),
					range_sel->resolver->demux(mask, range_sel->inner->bitsize), blocking);
		} else {
			// One statement each, as the evaluation order of function arguments is unspecified
			ir::Value shifted_rvalue =
					range_sel->resolver->shift_up(rvalue, true, range_sel->inner->bitsize);
			ir::Value shifted_mask =
					range_sel->resolver->shift_up(mask, false, range_sel->inner->bitsize);
			assign_to_lvalue_with_masking(
					assign, context, *range_sel->inner, shifted_rvalue, shifted_mask, blocking);
		}
	} else if (auto member_acc = std::get_if<LValue::MemberAccess>(&lvalue.descriptor)) {
		uint64_t parent_width = member_acc->inner->bitsize;
		uint64_t pad = parent_width - lvalue.bitsize - member_acc->base_offset;
		assign_to_lvalue_with_masking(assign, context, *member_acc->inner,
				{ir::Net(Trit::Sx).repeat(pad), rvalue,
						ir::Net(Trit::Sx).repeat(member_acc->base_offset)},
				{ir::Net(Trit::S0).repeat(pad), mask,
						ir::Net(Trit::S0).repeat(member_acc->base_offset)},
				blocking);
	} else if (auto mem_write = std::get_if<LValue::MemoryWrite>(&lvalue.descriptor)) {
		auto &netlist = context.netlist;
		auto &timing = context.timing;

		auto memory_it = netlist.emitted_mems.find(mem_write->target.get_symbol());
		assert(memory_it != netlist.emitted_mems.end());
		auto memory = memory_it->second;

		ir::WritePort *port = nullptr;

		ir::Value enable = netlist.Mux(ir::Net(Trit::S0).repeat(mask.size()), mask,
				netlist.LogicAnd(context.case_enable(), timing.background_enable));

		if (timing.kind == ProcessTiming::Implicit) {
			port = netlist.backend->add_write_port(memory, context.preceding_memwr, false, false,
					Trit::Sx, enable, mem_write->address, rvalue);
		} else if (timing.kind == ProcessTiming::EdgeTriggered) {
			require(assign, timing.triggers.size() == 1);
			auto &trigger = timing.triggers[0];
			port = netlist.backend->add_write_port(memory, context.preceding_memwr, true,
					trigger.edge_polarity, trigger.signal, enable, mem_write->address, rvalue);

		} else {
			ast_unreachable(assign);
		}

		context.preceding_memwr.push_back(port);
	} else {
		// unreachable
		assert_invariant(false && "unreachable");
	}
}

void ProceduralContext::assign_rvalue(const ast::AssignmentExpression &assign, ir::Value rvalue)
{
	assign_rvalue(assign, std::move(rvalue), !assign.isNonBlocking());
}

void ProceduralContext::assign_rvalue(
		const ast::AssignmentExpression &assign, ir::Value rvalue, bool blocking)
{
	if (assign.timingControl && !netlist.settings.ignore_timing.value_or(false))
		netlist.add_diag(diag::GenericTimingUnsyn, assign.timingControl->sourceRange);

	const ast::Expression *raw_lexpr = &assign.left();

	if (raw_lexpr->kind == ast::ExpressionKind::Streaming) {
		auto &stream_lexpr = raw_lexpr->as<ast::StreamingConcatenationExpression>();
		VariableBits lvalue = eval.streaming_lhs(stream_lexpr);
		ast_invariant(assign, (uint64_t)rvalue.size() >= lvalue.bitwidth());
		do_simple_assign(assign.sourceRange.start(), lvalue,
				rvalue.extract_end(rvalue.size() - lvalue.bitwidth()), blocking);
		return;
	} else if (raw_lexpr->kind == ast::ExpressionKind::SimpleAssignmentPattern) {
		// break down into individual assignments
		auto &pattern_lexpr = raw_lexpr->as<ast::SimpleAssignmentPatternExpression>();

		int nbits_remaining = rvalue.size();
		for (auto el : pattern_lexpr.elements()) {
			assert_invariant(el->kind == ast::ExpressionKind::Assignment);
			auto &inner_assign = el->as<ast::AssignmentExpression>();

			const ast::Expression *rsymbol = &inner_assign.right();
			while (rsymbol->kind == ast::ExpressionKind::Conversion)
				rsymbol = &rsymbol->as<ast::ConversionExpression>().operand();
			assert_invariant(rsymbol->kind == ast::ExpressionKind::EmptyArgument);
			assert_invariant(rsymbol->type->isBitstreamType());
			int relem_width = rsymbol->type->getBitstreamWidth();

			assert_invariant(nbits_remaining >= relem_width);
			ir::Value relem = rvalue.extract(nbits_remaining - relem_width, relem_width);
			nbits_remaining -= relem_width;

			assign_rvalue(inner_assign, eval.apply_nested_conversion(inner_assign.right(), relem),
					blocking);
		}

		assert_invariant(nbits_remaining == 0);
		return;
	}
	auto analyzed_lvalue = LValue::analyze(this->eval, *raw_lexpr, false);
	if (analyzed_lvalue) {
		assign_to_lvalue_with_masking(assign, *this, *analyzed_lvalue, rvalue,
				ir::Net(Trit::S1).repeat(rvalue.size()), blocking);
	}
}

UnrollLimitTracking::UnrollLimitTracking(NetlistContext &netlist, int limit, int call_depth_limit)
	: netlist(netlist), limit(limit), call_depth_limit(call_depth_limit)
{}

UnrollLimitTracking::~UnrollLimitTracking()
{
	assert_invariant(!unrolling);
}

void UnrollLimitTracking::enter_unrolling()
{
	if (!unrolling++) {
		unroll_counter = 0;
		error_issued = false;
		loops.clear();
	}
}

void UnrollLimitTracking::exit_unrolling()
{
	unrolling--;
	assert_invariant(unrolling >= 0);
}

bool UnrollLimitTracking::unroll_tick(const ast::Statement *symbol)
{
	if (error_issued)
		return false;

	loops.insert(symbol);

	if (++unroll_counter > limit) {
		auto &diag = netlist.add_diag(diag::UnrollLimitExhausted, symbol->sourceRange);
		diag << limit;
		for (auto other_loop : loops) {
			if (other_loop == symbol)
				continue;
			diag.addNote(diag::NoteLoopContributes, other_loop->sourceRange);
		}
		error_issued = true;
		return false;
	}

	return true;
}

bool UnrollLimitTracking::enter_call(
		const ast::SubroutineSymbol &subroutine, slang::SourceRange range)
{
	if (call_error_issued)
		return false;

	if (call_depth >= call_depth_limit) {
		auto &diag = netlist.add_diag(diag::CallDepthLimitReached, range) << call_depth_limit;

		// Report the (partial) call stack we got here through, innermost
		// first. Collapse repeated call sites so that direct recursion
		// does not flood the diagnostic with identical notes.
		std::vector<slang::SourceRange> seen;
		for (auto it = active_calls.rbegin(); it != active_calls.rend(); it++) {
			if (it->range == range || std::find(seen.begin(), seen.end(), it->range) != seen.end())
				continue;
			seen.push_back(it->range);
			diag.addNote(diag::NoteCallChain, it->range) << it->subroutine->name;
		}

		call_error_issued = true;
		return false;
	}

	active_calls.push_back({&subroutine, range});
	call_depth++;
	return true;
}

void UnrollLimitTracking::exit_call()
{
	assert_invariant(call_depth > 0);
	active_calls.pop_back();
	if (--call_depth == 0)
		call_error_issued = false;
}

CFGJoinStaging::CFGJoinStaging(ProceduralContext &context) : context(context)
{}

CFGJoinStaging::~CFGJoinStaging()
{
	assert_invariant(!finalized);
	finalize();
	finalized = true;
}

void CFGJoinStaging::add_inedge(ProceduralState state)
{
	if (state.known_unreachable())
		return;
	inedges.push_back(std::move(state));
}

void CFGJoinStaging::finalize()
{
	assert_invariant(!finalized);
	auto &netlist = context.netlist;

	if (inedges.empty()) {
		context.state = ProceduralState(netlist);
		context.state.enable = Trit::S0;
		return;
	}

	if (inedges.size() == 1) {
		context.state = std::move(inedges[0]);
		return;
	}

	VariableBits updated;
	for (auto &edge : inedges)
		for (auto &entry : edge.visible_assignments)
			updated.append(entry.first);
	updated.sort_and_unify();

	ir::Value inedge_enables;
	for (auto &edge : inedges)
		inedge_enables.append(edge.enable);

	ProceduralState result(netlist);
	result.enable = netlist.ReduceBool(inedge_enables);

	auto edge_value = [&](const ProceduralState &edge, const VariableBit &bit) -> ir::Net {
		if (auto it = edge.visible_assignments.find(bit); it != edge.visible_assignments.end())
			return it->second;
		if (bit.variable.kind == Variable::Static)
			return netlist.wire(*bit.variable.get_symbol())[bit.offset];
		return Trit::Sx;
	};

	VariableBits muxed;
	for (auto bit : updated) {
		ir::Net value = edge_value(inedges[0], bit);
		bool same = true;
		for (size_t i = 1; i < inedges.size(); i++) {
			if (edge_value(inedges[i], bit) != value) {
				same = false;
				break;
			}
		}
		if (same)
			result.visible_assignments[bit] = value;
		else
			muxed.append(bit);
	}

	// TODO: Muxing is currently driven directly by the inedge enable
	// signals. Optimize this later (e.g. leverage mutual exclusivity of
	// the selects or simplify redundant enable conditions).
	for (auto chunk : muxed.chunks()) {
		ir::Value words;
		for (auto &edge : inedges)
			for (uint64_t i = 0; i < chunk.bitwidth(); i++)
				words.append(edge_value(edge, chunk[i]));

		ir::Value merged =
				netlist.Pmux(ir::Net(Trit::Sx).repeat(chunk.bitwidth()), words, inedge_enables);

		for (uint64_t i = 0; i < chunk.bitwidth(); i++)
			result.visible_assignments[chunk[i]] = merged[i];
	}

	context.state = std::move(result);
}

}; // namespace slang_frontend
