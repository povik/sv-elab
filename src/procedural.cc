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
#include <utility>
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
	construct.depth = (int)context.escape_stack.size() - 1;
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
	construct.depth = (int)context.escape_stack.size() - 1;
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
	if (it->target) {
		if (!escaped.known_unreachable())
			seen_escapes = std::min(seen_escapes, it->depth);
		it->target->add_inedge(std::move(escaped));
	}
}

EscapeTripwire::EscapeTripwire(ProceduralContext &context)
	: context(context), saved_seen_escapes(context.seen_escapes),
	  threshold((int)context.escape_stack.size())
{
	context.seen_escapes = threshold;
}

EscapeTripwire::~EscapeTripwire()
{
	if (engaged())
		context.seen_escapes = std::min(saved_seen_escapes, context.seen_escapes);
	else
		context.seen_escapes = saved_seen_escapes;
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

CFGPathPredicate::Ptr CFGPathPredicate::root()
{
	static CFGPathPredicate::Ptr predicate =
			std::make_shared<CFGPathPredicate>(nullptr, ir::Net(Trit::S1), ir::Net(Trit::S1));
	return predicate;
}

CFGPathPredicate::Ptr CFGPathPredicate::unreachable()
{
	static CFGPathPredicate::Ptr predicate =
			std::make_shared<CFGPathPredicate>(nullptr, ir::Net(Trit::S0), ir::Net(Trit::S0));
	return predicate;
}

ProceduralState::ProceduralState(NetlistContext &netlist)
	: netlist(netlist), predicate(CFGPathPredicate::root()), visible_assignments(netlist.variables),
	  secondary_assignments(netlist.variables), def_assigned(netlist.variables),
	  sources(netlist.variables)
{}

ProceduralState ProceduralState::clone() const
{
	ProceduralState ret(netlist);
	ret.predicate = predicate;
	ret.visible_assignments = visible_assignments;
	ret.secondary_assignments = secondary_assignments;
	ret.def_assigned = def_assigned;
	ret.sources = sources;
	return ret;
}

ProceduralState ProceduralState::branch(ir::Net condition)
{
	if (condition == Trit::S1) {
		ProceduralState ret = std::move(*this);
		*this = ProceduralState(netlist);
		predicate = CFGPathPredicate::unreachable();
		return ret;
	}
	if (condition == Trit::S0) {
		ProceduralState ret(netlist);
		ret.predicate = CFGPathPredicate::unreachable();
		return ret;
	}

	ir::Net negated_condition = netlist.LogicNot(condition);
	CFGPathPredicate::Ptr true_predicate = std::make_shared<CFGPathPredicate>(
			predicate, condition, netlist.LogicAnd(predicate->enable, condition));
	CFGPathPredicate::Ptr false_predicate = std::make_shared<CFGPathPredicate>(
			predicate, negated_condition, netlist.LogicAnd(predicate->enable, negated_condition));
	ProceduralState ret = clone();
	ret.predicate = std::move(true_predicate);
	predicate = std::move(false_predicate);
	return ret;
}

ProceduralContext::ProceduralContext(NetlistContext &netlist, ProcessTiming &timing)
	: unroll_limit(netlist, netlist.settings.unroll_limit(), netlist.settings.call_depth_limit()),
	  netlist(netlist), timing(timing), eval(*this), state(netlist)
{}

ProceduralContext::~ProceduralContext()
{
	finalize_placeholders();
}

ProceduralState ProceduralContext::take_state()
{
	ProceduralState ret = std::move(state);
	state = ProceduralState(netlist);
	state.predicate = CFGPathPredicate::unreachable();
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
	VariableBits driven;
	for (auto bit : state.visible_assignments.keys())
		if (bit.variable.kind == Variable::Static)
			driven.append(bit);
	return driven;
}

ir::Net ProceduralContext::case_enable()
{
	if (timing.kind == ProcessTiming::Initial) {
		return Trit::S1;
	}
	return state.enable();
}

// Drops the bit positions at which `mask` equals `dropped`
static void crop_masked_bits(Trit dropped, VariableBits &lvalue, ir::Value &rvalue, ir::Value &mask)
{
	uint64_t width = mask.size();
	uint64_t i = 0;
	while (i < width && std::as_const(mask)[i] != dropped)
		i++;
	if (i == width)
		return;

	VariableBits kept_lvalue = lvalue.extract(0, i);
	ir::Value kept_rvalue = rvalue.extract(0, i);
	ir::Value kept_mask = mask.extract(0, i);
	for (i++; i < width; i++) {
		if (std::as_const(mask)[i] == dropped)
			continue;
		kept_lvalue.append(lvalue[i]);
		kept_rvalue.append(std::as_const(rvalue)[i]);
		kept_mask.append(std::as_const(mask)[i]);
	}
	lvalue = std::move(kept_lvalue);
	rvalue = std::move(kept_rvalue);
	mask = std::move(kept_mask);
}

void ProceduralContext::update_variable_state(slang::SourceRange range, VariableBits lvalue,
		ir::Value unmasked_rvalue, ir::Value mask, bool blocking)
{
	slang::SourceLocation loc = range.start();
	assert_invariant(lvalue.bitwidth() == (uint64_t)unmasked_rvalue.size());
	assert_invariant(lvalue.bitwidth() == (uint64_t)mask.size());

	crop_masked_bits(Trit::S0, lvalue, unmasked_rvalue, mask);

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
		crop_masked_bits(Trit::Sx, lvalue, unmasked_rvalue, mask);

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
				for (uint64_t i = 0; i < size; i++) {
					initial_locals_state[chunk[i]] = rvalue[base + i].as_trit();
				}
				break;
			case Variable::Static: {
				for (uint64_t i = 0; i < size; i++) {
					netlist.initial_state.set(chunk[i], rvalue[base + i].as_trit());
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

	record_assignment(lvalue, mask, state.enable());
	record_secondary_assignment(lvalue, unmasked_rvalue, mask);
	record_source(lvalue, range);

	if (mask.is_fully_ones()) {
		// shortcut path to support initialization of automatic variables
		// (evaluating the background value is unavailable on the first
		// assignment)
		state.set(lvalue, unmasked_rvalue);
	} else {
		materialize_placeholders(lvalue);
		ir::Value rvalue_background = state.evaluate(netlist, lvalue);
		ir::Value rvalue = netlist.Bwmux(rvalue_background, unmasked_rvalue, mask);
		state.set(lvalue, rvalue);
	}
}

void ProceduralContext::do_simple_assign(
		slang::SourceRange range, VariableBits lvalue, ir::Value rvalue, bool blocking)
{
	update_variable_state(range, lvalue, rvalue, ir::Net(Trit::S1).repeat(rvalue.size()), blocking);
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
				for (uint64_t i = 0; i < size; i++) {
					subed.append(initial_locals_state.at(chunk[i], Trit::Sx));
				}
				break;
			case Variable::Static:
				for (uint64_t i = 0; i < size; i++) {
					subed.append(netlist.initial_state.get(chunk[i]));
				}
				break;
			default: assert_invariant(false && "unreachable");
			}
		}
	} else {
		for (auto chunk : bits.chunks()) {
			if (chunk.variable.kind != Variable::Static) {
				subed.append(state.evaluate(netlist, chunk));
				continue;
			}

			// We disallow mixing of blocking and non-blocking assignments to the
			// same variable from the same process. That simplifies the handling
			// here.
			if (!seen_blocking_assignment.count(chunk.variable)) {
				subed.append(netlist.convert_static(chunk));
				continue;
			}

			for (uint64_t i = 0; i < chunk.bitwidth(); i++) {
				VariableBit bit = chunk[i];
				if (!may_assigned(bit)) {
					// No assignment to this bit happened on this path yet, so
					// the static signal is the exact value.
					subed.append(netlist.convert_static(VariableBits(bit)));
					continue;
				}
				// If some path assigned the bit and another did not, a read here can
				// expose the unassigned/background value.
				if (!def_assigned(bit))
					old_observable.insert(bit);
				subed.append(state.evaluate(netlist, VariableBits(bit)));
			}
		}
	}

	return subed;
}

void assign_to_lvalue_with_masking(const ast::AssignmentExpression &assign,
		ProceduralContext &context, LValue &lvalue, ir::Value rvalue, ir::Value mask, bool blocking)
{
	if (lvalue.is_static()) {
		context.update_variable_state(
				assign.sourceRange, lvalue.evaluate_vbits(), rvalue, mask, blocking);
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
		do_simple_assign(assign.sourceRange, lvalue,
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

ir::Net ProceduralContext::placeholder(const VariableBit &bit)
{
	auto it = placeholders.find(bit.variable);
	if (it == placeholders.end()) {
		ir::Value sig = netlist.add_placeholder_signal(bit.variable.bitwidth(), "unassigned");
		it = placeholders.emplace(bit.variable, sig).first;
	}
	placeholder_bits.insert(bit);
	return std::as_const(it->second)[bit.offset];
}

ir::Net ProceduralContext::assign_enable(const VariableBit &bit)
{
	if (auto it = assign_enables.find(bit); it != assign_enables.end())
		return it->second;
	return ir::Net(Trit::S0);
}

void ProceduralContext::record_assignment(
		const VariableBits &lvalue, const ir::Value &mask, ir::Net enabled)
{
	if (state.known_unreachable())
		return;

	VariableBits static_bits;
	ir::Value static_mask;
	for (uint64_t i = 0; i < lvalue.bitwidth(); i++) {
		VariableBit bit = lvalue[i];
		if (bit.variable.kind != Variable::Static)
			continue;

		if (mask[i] == Trit::S1)
			state.def_assigned.set(bit, {});
		static_bits.append(bit);
		static_mask.append(mask[i]);
	}

	// The enables are only read when inferring latches
	if (!comb_like_process || static_bits.empty())
		return;

	ir::Value previous;
	for (auto bit : static_bits)
		previous.append(assign_enable(bit));

	ir::Value enables = netlist.Or(
			previous, netlist.And(ir::Value(enabled).repeat(static_mask.size()), static_mask));

	for (uint64_t i = 0; i < static_bits.bitwidth(); i++)
		assign_enables[static_bits[i]] = std::as_const(enables)[i];
}

void ProceduralContext::record_secondary_assignment(
		const VariableBits &lvalue, const ir::Value &unmasked_rvalue, const ir::Value &mask)
{
	if (state.known_unreachable())
		return;

	// Bits written under a mask, to be merged with what was assigned before
	VariableBits masked_bits;
	ir::Value previous, masked_rvalue, masked_mask;

	for (uint64_t i = 0; i < lvalue.bitwidth(); i++) {
		VariableBit bit = lvalue[i];
		if (bit.variable.kind != Variable::Static)
			continue;

		// The values are only read under comb_like_process, where they form the
		// secondary mux network. Elsewhere all that matters is that the bit has
		// an entry, marking it as assigned.
		if (!comb_like_process) {
			state.secondary_assignments.set(bit, Trit::Sx);
		} else if (mask[i] == Trit::S1) {
			state.secondary_assignments.set(bit, unmasked_rvalue[i]);
		} else {
			const ir::Net *found = state.secondary_assignments.find(bit);
			masked_bits.append(bit);
			previous.append(found ? *found : ir::Net(Trit::Sx));
			masked_rvalue.append(unmasked_rvalue[i]);
			masked_mask.append(mask[i]);
		}
	}

	if (masked_bits.empty())
		return;

	ir::Value merged = netlist.Bwmux(previous, masked_rvalue, masked_mask);
	for (uint64_t i = 0; i < masked_bits.bitwidth(); i++)
		state.secondary_assignments.set(masked_bits[i], std::as_const(merged)[i]);
}

void ProceduralContext::record_source(const VariableBits &lvalue, slang::SourceRange range)
{
	if (state.known_unreachable())
		return;

	for (uint64_t i = 0; i < lvalue.bitwidth(); i++)
		state.sources.set(lvalue[i], range);
}

void ProceduralContext::materialize_placeholders(const VariableBits &bits)
{
	// At a value merge point, unassigned static background bits must be
	// represented by the per-process old-value placeholder rather than the
	// static signal itself.
	for (uint64_t i = 0; i < bits.bitwidth(); i++) {
		VariableBit bit = bits[i];
		if (bit.variable.kind == Variable::Static && !state.visible_assignments.contains(bit))
			state.set(VariableBits(bit), placeholder(bit));
	}
}

void ProceduralContext::finalize_placeholders()
{
	for (auto &[variable, signal] : placeholders) {
		ir::Value target, source;
		for (uint64_t i = 0; i < variable.bitwidth(); i++) {
			VariableBit bit{variable, i};
			if (!placeholder_bits.count(bit))
				continue;

			// The background placeholder stands for the old value; see
			// handle_comb_like_process for details.
			target.append(std::as_const(signal)[i]);
			if (old_observable.count(bit) || !comb_like_process)
				source.append(netlist.convert_static(VariableBits(bit)));
			else
				source.append(Trit::Sx);
		}
		const ast::Symbol *symbol = variable.get_symbol();
		AttributeGuard guard(netlist);
		guard.set_source(name_range(*symbol));
		netlist.connect(target, source);
	}
	placeholders.clear();
	placeholder_bits.clear();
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

CFGJoinStaging::CFGJoinStaging(
		ProceduralContext &context, const ProceduralState &base, slang::SourceRange source)
	: context(context), base_predicate(base.predicate), base_sources(base.sources), source(source),
	  escape_tripwire(context)
{}

CFGJoinStaging::~CFGJoinStaging()
{
	if (!finalized)
		finalize();
}

void CFGJoinStaging::add_inedge(ProceduralState state, slang::SourceRange branch_source)
{
	if (state.known_unreachable())
		return;
	inedges.push_back(std::move(state));
	inedge_sources.push_back(branch_source.start().valid() ? branch_source : source);
}

static bool source_order(const slang::SourceRange &a, const slang::SourceRange &b)
{
	if (a.start() != b.start())
		return a.start() < b.start();
	return a.end() < b.end();
}

void CFGJoinStaging::collect_sources(
		const VariableBit &bit, std::vector<slang::SourceRange> &sources) const
{
	sources.clear();
	const slang::SourceRange *before = base_sources.find(bit);
	for (size_t i = 0; i < inedges.size(); i++) {
		const slang::SourceRange *assigned = inedges[i].sources.find(bit);
		if (assigned && (!before || !(*assigned == *before)))
			sources.push_back(*assigned);
		else
			sources.push_back(inedge_sources[i]);
	}
	std::sort(sources.begin(), sources.end(), source_order);
	sources.erase(std::unique(sources.begin(), sources.end()), sources.end());
}

struct CFGJoinStaging::SourceRun
{
	VariableBits bits;
	std::vector<slang::SourceRange> sources;
};

std::vector<CFGJoinStaging::SourceRun> CFGJoinStaging::source_runs(
		const std::vector<VariableBit> &bits) const
{
	std::vector<SourceRun> runs;
	std::vector<slang::SourceRange> sources;
	for (auto &bit : bits) {
		collect_sources(bit, sources);
		if (runs.empty() || runs.back().sources != sources)
			runs.push_back({{}, sources});
		runs.back().bits.append(bit);
	}
	return runs;
}

VariableBitMap<slang::SourceRange> CFGJoinStaging::merged_sources() const
{
	std::vector<const VariableBitMap<slang::SourceRange> *> maps;
	for (auto &edge : inedges)
		maps.push_back(&edge.sources);

	VariableBitMap<slang::SourceRange> merged = inedges[0].sources;
	for (auto bit : VariableBitMap<slang::SourceRange>::differences(maps))
		merged.set(bit, source);
	return merged;
}

void CFGJoinStaging::finalize()
{
	assert_invariant(!finalized);
	finalized = true;
	auto &netlist = context.netlist;

	if (inedges.empty()) {
		context.state = ProceduralState(netlist);
		context.state.predicate = CFGPathPredicate::unreachable();
		return;
	}

	if (inedges.size() == 1) {
		context.state = std::move(inedges[0]);
		// Apply the same base predicate restore to the single-edge case as
		// well; see below for the rationale.
		if (!escape_tripwire.engaged())
			context.state.predicate = base_predicate;
		return;
	}

	assert_invariant(base_predicate != nullptr);
	AttributeGuard guard(netlist);
	guard.set_source(source);

	// TODO: cache storage could later be moved onto CFGPathPredicate itself
	// in a scratch field.
	hashlib::dict<const CFGPathPredicate *, ir::Net> local_select_cache;
	local_select_cache[base_predicate.get()] = Trit::S1;

	auto local_select = [&](const ProceduralState &edge) -> ir::Net {
		std::vector<const CFGPathPredicate *> chain;
		const CFGPathPredicate *predicate = edge.predicate.get();
		while (!local_select_cache.count(predicate)) {
			assert_invariant(predicate != nullptr);
			chain.push_back(predicate);
			predicate = predicate->parent.get();
		}

		ir::Net ret = local_select_cache.at(predicate);
		for (auto it = chain.rbegin(); it != chain.rend(); it++) {
			ret = netlist.LogicAnd(ret, (*it)->condition);
			local_select_cache[*it] = ret;
		}
		return ret;
	};

	std::vector<ir::Net> path_selects;
	for (auto &edge : inedges)
		path_selects.push_back(local_select(edge));

	// Restoring the base predicate when no escape occurred keeps the undefined
	// behavior of a case explicitly annotated 'full' from spreading downstream
	// and makes for simpler downstream control logic.
	ProceduralState result(netlist);
	if (!escape_tripwire.engaged()) {
		result.predicate = base_predicate;
	} else {
		ir::Value inedge_selects;
		for (auto select : path_selects)
			inedge_selects.append(select);
		ir::Net local_enable = netlist.ReduceBool(inedge_selects);
		result.predicate = std::make_shared<CFGPathPredicate>(base_predicate, local_enable,
				netlist.LogicAnd(base_predicate->enable, local_enable));
	}

	// Merges one of the value maps of the inedges into `result`, calling on
	// `missing` for the value of bits an edge has no entry for. Only the bits on
	// which the maps differ need any work, the rest is carried over from the
	// first edge.
	auto merge = [&](VariableBitMap<ir::Net> ProceduralState::*map, auto &&missing) {
		std::vector<const VariableBitMap<ir::Net> *> maps;
		for (auto &edge : inedges)
			maps.push_back(&(edge.*map));

		auto edge_value = [&](const ProceduralState &edge, const VariableBit &bit) -> ir::Net {
			if (const ir::Net *found = (edge.*map).find(bit))
				return *found;
			return missing(bit);
		};

		result.*map = inedges[0].*map;

		std::vector<VariableBit> muxed;
		for (auto bit : VariableBitMap<ir::Net>::differences(maps)) {
			ir::Net value = edge_value(inedges[0], bit);
			bool same = true;
			for (size_t i = 1; i < inedges.size(); i++) {
				if (edge_value(inedges[i], bit) != value) {
					same = false;
					break;
				}
			}
			if (same)
				(result.*map).set(bit, value);
			else
				muxed.push_back(bit);
		}

		for (auto &run : source_runs(muxed)) {
			AttributeGuard run_guard(netlist);
			run_guard.set_sources(run.sources);
			for (auto chunk : run.bits.chunks()) {
				std::vector<ir::Value> values;
				for (auto &edge : inedges) {
					ir::Value word;
					for (uint64_t i = 0; i < chunk.bitwidth(); i++)
						word.append(edge_value(edge, chunk[i]));
					values.push_back(std::move(word));
				}

				ir::Value merged = mux_chunk(netlist, chunk, values, path_selects);

				for (uint64_t i = 0; i < chunk.bitwidth(); i++)
					(result.*map).set(chunk[i], merged[i]);
			}
		}
	};

	// Selects use only the path predicate conditions below the base predicate;
	// its enable is factored into the result predicate. Materialized full
	// enables are allowed to contain redundant gates for synthesis to clean up.
	merge(&ProceduralState::visible_assignments, [&](const VariableBit &bit) -> ir::Net {
		if (bit.variable.kind == Variable::Static)
			return context.placeholder(bit);
		return Trit::Sx;
	});

	// The secondary assignment-only tree is merged separately. Missing values on
	// a path fall back to X, so this tree never structurally refers to
	// background placeholders.
	merge(&ProceduralState::secondary_assignments,
			[](const VariableBit &) -> ir::Net { return Trit::Sx; });

	// Def-assigned is intersected across accepted paths
	std::vector<const VariableBitSet *> def_sets;
	for (auto &edge : inedges)
		def_sets.push_back(&edge.def_assigned);
	result.def_assigned = inedges[0].def_assigned;
	for (auto bit : VariableBitSet::differences(def_sets))
		result.def_assigned.erase(bit);

	result.sources = merged_sources();

	context.state = std::move(result);
}

ir::Value CFGJoinStaging::mux_chunk(NetlistContext &netlist, const VariableChunk &chunk,
		const std::vector<ir::Value> &values, const std::vector<ir::Net> &path_selects)
{
	assert_invariant(values.size() == path_selects.size());
	ir::Value words;
	for (auto &word : values)
		words.append(word);
	ir::Value selects;
	for (auto select : path_selects)
		selects.append(select);
	return netlist.Pmux(ir::Net(Trit::Sx).repeat(chunk.bitwidth()), words, selects);
}

ParallelCFGJoinStaging::~ParallelCFGJoinStaging()
{
	finalize();
}

void ParallelCFGJoinStaging::add_inedge(ProceduralState state,
		[[maybe_unused]] const std::vector<ValuePattern> &compares, std::optional<ir::Net> select,
		slang::SourceRange branch_source)
{
	if (state.known_unreachable())
		return;
	inedge_selects.push_back(select);
	CFGJoinStaging::add_inedge(std::move(state), branch_source);
}

ir::Value ParallelCFGJoinStaging::mux_chunk(NetlistContext &netlist, const VariableChunk &chunk,
		const std::vector<ir::Value> &values,
		[[maybe_unused]] const std::vector<ir::Net> &path_selects)
{
	assert_invariant(values.size() == inedges.size());
	assert_invariant(inedge_selects.size() == inedges.size());

	ir::Value default_word = ir::Net(Trit::Sx).repeat(chunk.bitwidth());
	ir::Value words, selects;
	bool has_background = false;
	for (size_t i = 0; i < values.size(); i++) {
		if (inedge_selects[i]) {
			words.append(values[i]);
			selects.append(*inedge_selects[i]);
		} else {
			assert_invariant(!has_background);
			default_word = values[i];
			has_background = true;
		}
	}

	if (selects.empty())
		return default_word;
	return netlist.Pmux(default_word, words, selects);
}

MuxCFGJoinStaging::MuxCFGJoinStaging(ProceduralContext &context, const ProceduralState &base,
		slang::SourceRange source, ir::Net condition)
	: CFGJoinStaging(context, base, source), condition(condition)
{}

MuxCFGJoinStaging::~MuxCFGJoinStaging()
{
	finalize();
}

ir::Value MuxCFGJoinStaging::mux_chunk(NetlistContext &netlist,
		[[maybe_unused]] const VariableChunk &chunk, const std::vector<ir::Value> &values,
		[[maybe_unused]] const std::vector<ir::Net> &path_selects)
{
	assert_invariant(values.size() == 2);
	return netlist.Mux(values[0], values[1], condition);
}

BmuxCFGJoinStaging::BmuxCFGJoinStaging(ProceduralContext &context, const ProceduralState &base,
		slang::SourceRange source, ir::Value dispatch)
	: CFGJoinStaging(context, base, source), dispatch(std::move(dispatch))
{}

BmuxCFGJoinStaging::~BmuxCFGJoinStaging()
{
	finalize();
}

void BmuxCFGJoinStaging::add_inedge(ProceduralState state,
		const std::vector<ValuePattern> &compares, [[maybe_unused]] std::optional<ir::Net> select,
		slang::SourceRange branch_source)
{
	if (state.known_unreachable())
		return;
	inedge_compares.push_back(compares);
	CFGJoinStaging::add_inedge(std::move(state), branch_source);
}

ir::Value BmuxCFGJoinStaging::mux_chunk(NetlistContext &netlist, const VariableChunk &chunk,
		const std::vector<ir::Value> &values,
		[[maybe_unused]] const std::vector<ir::Net> &path_selects)
{
	assert_invariant(values.size() == inedge_compares.size());
	assert_invariant(values.size() == inedges.size());

	int width = (int)dispatch.size();
	while (width > 0 && dispatch[width - 1] == Trit::S0)
		width--;
	assert_invariant(width > 0 && width <= 24);

	ir::Value bmux_a = ir::Net(Trit::Sx).repeat(chunk.bitwidth() << width);
	for (size_t idx = inedges.size(); idx-- > 0;) {
		auto &compares = inedge_compares[idx];
		ir::Value chunk_updated = values[idx];

		if (compares.empty()) {
			bmux_a = chunk_updated.repeat(1 << width);
			continue;
		}

		for (auto &pat : compares) {
			if ((int)pat.size() < width)
				continue;

			bool ignore_pattern = false;
			for (int i = width; i < (int)pat.size(); i++) {
				if (pat.bits[i] != PatternBit(Trit::S0) && !pat.bits[i].is_wildcard()) {
					assert_invariant(pat.bits[i].is_const());
					ignore_pattern = true;
					break;
				}
			}
			if (ignore_pattern)
				continue;

			uint64_t base = 0;
			uint64_t dc_mask = 0;
			for (int i = 0; i < width; i++) {
				auto bit = pat.bits[i];
				if (bit.is_wildcard()) {
					dc_mask |= ((uint64_t)1) << i;
				} else if (bit == PatternBit(Trit::S1)) {
					base |= ((uint64_t)1) << i;
				} else if (bit == PatternBit(Trit::S0)) {
					// do nothing
				} else if (bit == PatternBit(Trit::Sx)) {
					ignore_pattern = true;
				} else {
					assert_invariant(false && "unreachable");
				}
			}
			if (ignore_pattern)
				continue;

			for (uint64_t dc_val = 0;; dc_val = (((dc_val | ~dc_mask) + 1) & dc_mask)) {
				uint64_t base_idx = (base | dc_val) * chunk.bitwidth();
				for (uint64_t offset = 0; offset < chunk.bitwidth(); offset++)
					bmux_a[base_idx + offset] = chunk_updated[offset];
				if (dc_val == dc_mask)
					break;
			}
		}
	}

	return netlist.Bmux(bmux_a, dispatch.extract(0, width));
}

}; // namespace slang_frontend
