//
// Yosys slang frontend
//
// Copyright Martin Povišer <povik@cutebit.org>
// Distributed under the terms of the ISC license, see LICENSE
//
#pragma once

#include "diag.h"
#include "slang/numeric/SVInt.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "backend_builder.h"
#ifndef SLANG_MUX_LOWERING
#include "cases.h"
#endif
#include "slang/ast/ASTVisitor.h"
#include "slang/ast/SemanticFacts.h"
#include "slang/ast/Statement.h"
#include "slang/ast/expressions/CallExpression.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/statements/LoopStatements.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/symbols/ValueSymbol.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/text/SourceLocation.h"
#include "slang_frontend.h"
#include "variables.h"

namespace slang_frontend {

ValuePattern svint_to_pattern(NetlistContext &netlist, const slang::SVInt &svint, bool wildcard_x,
		bool wildcard_z, slang::SourceLocation loc);

#ifdef SLANG_MUX_LOWERING
struct SwitchHelper
{
	using VariableState = ProceduralContext::VariableState;
	ProceduralContext &context;
	VariableState &vstate;
	VariableState::Snapshot save_snap;

	ir::Value dispatch;
	struct CaseInfo
	{
		std::vector<ValuePattern> compare;
		ir::Net cond;
	};

	std::optional<CaseInfo> current_case_info;
	std::vector<std::tuple<CaseInfo, VariableBits, ir::Value>> branch_updates;
	bool finished = false;

	// Enable coming from upstream of the current switch
	ir::Net original_enabled;
	// `original_enabled` with masking to account for already
	// processed branches
	ir::Net masked_enabled;

	SwitchHelper(ProceduralContext &context, ir::Value signal,
			[[maybe_unused]] const ast::Statement *statement = nullptr)
		: context(context), vstate(context.vstate), dispatch(signal),
		  original_enabled(context.enabled), masked_enabled(context.enabled)
	{}

	~SwitchHelper()
	{
		assert_invariant(!current_case_info.has_value());
		assert_invariant(branch_updates.empty() || finished);
	}

	SwitchHelper(const SwitchHelper &) = delete;
	SwitchHelper &operator=(const SwitchHelper &) = delete;
	SwitchHelper(SwitchHelper &&other)
		: context(other.context), vstate(other.vstate), dispatch(std::move(other.dispatch)),
		  current_case_info(std::move(other.current_case_info)), finished(other.finished),
		  original_enabled(other.original_enabled), masked_enabled(other.masked_enabled)
	{
		branch_updates.swap(other.branch_updates);
		std::swap(save_snap, other.save_snap);
		other.current_case_info = std::nullopt;
		other.finished = false;
	}

	ir::Net compute_condition(NetlistContext &netlist, const std::vector<ValuePattern> &compare)
	{
		if (compare.empty())
			return Trit::S1;

		ir::Net cond = Trit::S0;
		for (auto &pat : compare)
			cond = netlist.LogicOr(cond, matches_pattern(netlist, pat, dispatch));
		return cond;
	}

	void enter_branch(std::vector<ValuePattern> compare,
			[[maybe_unused]] const ast::Statement *case_statement = nullptr)
	{
		auto &netlist = context.netlist;
		save_snap = {};
		vstate.save(save_snap);
		assert_invariant(!current_case_info.has_value());
		ir::Net cond = compute_condition(netlist, compare);
		current_case_info = CaseInfo{compare, cond};
		context.enabled = netlist.LogicAnd(masked_enabled, ir::Value(cond));
	}

	void exit_branch()
	{
		auto &netlist = context.netlist;
		assert_invariant(current_case_info.has_value());
		masked_enabled =
				netlist.LogicAnd(masked_enabled, netlist.LogicNot(current_case_info->cond));
		auto updates = vstate.restore(save_snap);
		std::optional<CaseInfo> info;
		info.swap(current_case_info);
		branch_updates.push_back(std::make_tuple(*info, updates.first, updates.second));
	}

	void branch(std::vector<ValuePattern> compare, std::function<void()> f,
			const ast::Statement *case_statement = nullptr)
	{
		if (compare.size() == 1 && compare[0].is_fully_def() && dispatch.is_fully_def() &&
				dispatch != compare[0].to_value()) {
			return;
		}

		enter_branch(compare, case_statement);
		f();
		exit_branch();
	}

	bool detect_full_case()
	{
		uint64_t full_width = dispatch.size();
		uint64_t width = full_width;
		while (width > 0 && dispatch[width - 1] == Trit::S0)
			width--;
		if (width == 0 || width > 16)
			return false;

		uint64_t total = uint64_t{1} << width;
		std::vector<bool> covered(total, false);
		for (auto &[case1, target, updates] : branch_updates) {
			if (case1.compare.empty()) {
				std::fill(covered.begin(), covered.end(), true);
			} else {
				for (auto &pat : case1.compare) {
					if (pat.size() < width)
						continue;

					bool skip_pattern = false;
					for (uint64_t i = width; i < pat.size(); i++) {
						if (pat.bits[i] != PatternBit(Trit::S0) && !pat.bits[i].is_wildcard()) {
							skip_pattern = true;
							break;
						}
					}
					if (skip_pattern)
						continue;

					uint64_t base = 0;
					uint64_t dc_mask = 0;

					for (uint64_t i = 0; i < width; i++) {
						auto bit = pat.bits[i];
						if (bit.is_wildcard()) {
							dc_mask |= ((uint64_t)1) << i;
						} else if (pat.bits[i] == PatternBit(Trit::S1)) {
							base |= ((uint64_t)1) << i;
						} else if (pat.bits[i] == PatternBit(Trit::S0)) {
							// do nothing
						} else {
							skip_pattern = true;
						}
					}
					if (skip_pattern)
						continue;

					for (uint64_t dc_val = 0;; dc_val = (((dc_val | ~dc_mask) + 1) & dc_mask)) {
						covered[base | dc_val] = true;
						if (dc_val == dc_mask)
							break;
					}
				}
			}
		}

		for (uint64_t i = 0; i < total; i++)
			if (!covered[i])
				return false;

		return true;
	}

	bool detect_bmux_criteria()
	{
		int full_width = dispatch.size();
		int width = full_width;
		while (width > 0 && dispatch[width - 1] == Trit::S0)
			width--;
		if (width == 0)
			return false;

		size_t no_of_covered_cases = 0;
		for (auto &[case1, _target, _updates] : branch_updates) {
			if (case1.compare.empty()) {
				break;
			} else {
				for (auto &pat : case1.compare) {
					if (pat.size() < width)
						continue;

					bool skip_pattern = false;
					for (int i = width; i < pat.size(); i++) {
						if (pat.bits[i] != PatternBit(Trit::S0) && !pat.bits[i].is_wildcard()) {
							if (!pat.bits[i].is_const())
								return false;
							skip_pattern = true;
							break;
						}
					}
					if (skip_pattern)
						continue;

					if (!pat.is_fully_const())
						return false;

					no_of_covered_cases++;
				}
			}
		}

		return width <= 24 &&
			   (no_of_covered_cases > (1 << 24) || ((no_of_covered_cases * 4) >> width) >= 1);
	}

	ir::Value emit_bmux(
			NetlistContext &netlist, VariableChunk chunk, ir::Value background, bool full_case)
	{
		int full_width = dispatch.size();
		int width = full_width;
		while (width > 0 && dispatch[width - 1] == Trit::S0)
			width--;
		ir::Value bmux_a;

		if (full_case)
			bmux_a = ir::Net(Trit::Sx).repeat(background.width() << width);
		else
			bmux_a = background.repeat(1 << width);

		for (auto it = branch_updates.rbegin(); it != branch_updates.rend(); it++) {
			auto &[case1, target, updates] = *it;

			ir::Value chunk_updated;
			for (int i = 0; i < chunk.bitwidth(); i++) {
				auto lb = std::lower_bound(target.begin(), target.end(), chunk[i]);
				bool exists = (lb != target.end() && *lb == chunk[i]);
				if (exists)
					chunk_updated.append(updates[lb - target.begin()]);
				else
					chunk_updated.append(background[i]);
			}

			if (case1.compare.empty()) {
				bmux_a = chunk_updated.repeat(1 << width);
			} else {
				for (auto &pat : case1.compare) {
					if (pat.size() < width)
						continue;

					bool ignore_pattern = false;
					for (int i = width; i < pat.size(); i++) {
						if (pat.bits[i] != PatternBit(Trit::S0) && !pat.bits[i].is_wildcard()) {
							assert(pat.bits[i].is_const());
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
						} else if (pat.bits[i] == PatternBit(Trit::S1)) {
							base |= ((uint64_t)1) << i;
						} else if (pat.bits[i] == PatternBit(Trit::S0)) {
							// do nothing
						} else if (pat.bits[i] == PatternBit(Trit::Sx)) {
							ignore_pattern = true;
						} else {
							// We should not reach this point
							// with a non-constant pattern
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
		}
		return netlist.Bmux(bmux_a, dispatch.extract(0, width));
	}

	void finish(NetlistContext &netlist, bool full_case = false,
			[[maybe_unused]] bool parallel_case = false)
	{
		if (!full_case)
			full_case = detect_full_case();

		VariableBits updated_anybranch;
		for (auto &branch : branch_updates)
			updated_anybranch.append(std::get<1>(branch));
		updated_anybranch.sort_and_unify();

		hashlib::pool<Variable> eos_variables;
		auto &va = vstate.visible_assignments;
		for (auto bit : updated_anybranch)
			if (bit.variable.kind != Variable::Static && !va.count(bit))
				eos_variables.insert(bit.variable);

		ir::Value background;
		for (auto chunk : updated_anybranch.chunks()) {
			if (chunk.variable.kind != Variable::Static && eos_variables.count(chunk.variable)) {
				for (uint64_t i = 0; i < chunk.bitwidth(); i++)
					assert_invariant(!va.count(chunk[i]));
				background.append(ir::Net(Trit::Sx).repeat(chunk.bitwidth()));
				continue;
			}
			background.append(vstate.evaluate(netlist, chunk));
			if (full_case)
				vstate.set(chunk, ir::Net(Trit::Sx).repeat(chunk.bitwidth()));
		}

		if (detect_bmux_criteria()) {
			int done = 0;
			for (auto chunk : updated_anybranch.chunks()) {
				if (eos_variables.count(chunk.variable)) {
					done += chunk.bitwidth();
					continue;
				}

				vstate.set(chunk, emit_bmux(netlist, chunk,
										  background.extract(done, chunk.bitwidth()), full_case));
				done += chunk.bitwidth();
			}
		} else {
			for (auto it = branch_updates.rbegin(); it != branch_updates.rend(); it++) {
				auto &[info, target, updates] = *it;

				int done = 0;
				for (auto chunk : updated_anybranch.chunks()) {
					if (eos_variables.count(chunk.variable)) {
						done += chunk.bitwidth();
						continue;
					}

					ir::Value chunk_updated;
					for (uint64_t i = 0; i < chunk.bitwidth(); i++) {
						auto lb = std::lower_bound(target.begin(), target.end(), chunk[i]);
						bool exists = (lb != target.end() && *lb == chunk[i]);
						if (exists)
							chunk_updated.append(updates[lb - target.begin()]);
						else
							chunk_updated.append(background[done + i]);
					}
					vstate.set(chunk,
							netlist.Mux(vstate.evaluate(netlist, chunk), chunk_updated, info.cond));
					done += chunk.bitwidth();
				}
			}
		}

		context.enabled = original_enabled;
		finished = true;
	}
};

#else // non SLANG_MUX_LOWERING

struct SwitchHelper
{
	Case *parent;
	Case *&current_case;
	Switch *sw;

	using VariableState = ProceduralContext::VariableState;

	VariableState &vstate;
	VariableState::Snapshot save_snap;
	std::vector<std::tuple<Case *, VariableBits, ir::Value>> branch_updates;
	bool entered = false, finished = false;

	SwitchHelper(
			ProceduralContext &context, ir::Value signal, const ast::Statement *statement = nullptr)
		: parent(context.current_case), current_case(context.current_case), vstate(context.vstate)
	{
		sw = parent->add_switch(signal);
		sw->statement = statement;
	}

	~SwitchHelper()
	{
		assert_invariant(!entered);
		assert_invariant(branch_updates.empty() || finished);
	}

	SwitchHelper(const SwitchHelper &) = delete;
	SwitchHelper &operator=(const SwitchHelper &) = delete;
	SwitchHelper(SwitchHelper &&other)
		: parent(other.parent), current_case(other.current_case), sw(other.sw),
		  vstate(other.vstate), entered(other.entered), finished(other.finished)
	{
		branch_updates.swap(other.branch_updates);
		std::swap(save_snap, other.save_snap);
		other.entered = false;
		other.finished = false;
	}

	void enter_branch(std::vector<ValuePattern> compare,
			[[maybe_unused]] const ast::Statement *case_statement = nullptr)
	{
		save_snap = {};
		vstate.save(save_snap);
		assert_invariant(!entered);
		assert_invariant(current_case == parent);
		current_case = sw->add_case(compare);
		current_case->statement = case_statement;
		entered = true;
	}

	void exit_branch()
	{
		assert_invariant(entered);
		assert_invariant(current_case != parent);
		Case *this_case = current_case;
		current_case = parent;
		entered = false;
		auto updates = vstate.restore(save_snap);
		branch_updates.push_back(std::make_tuple(this_case, updates.first, updates.second));
	}

	void branch(std::vector<ValuePattern> compare, std::function<void()> f,
			const ast::Statement *case_statement = nullptr)
	{
		// TODO: extend detection
		if (compare.size() == 1 && compare[0].is_fully_def() && sw->signal.is_fully_def() &&
				sw->signal.raw() != lower_pattern(compare[0])) {
			// dead branch
			return;
		}

		enter_branch(compare, case_statement);
		f();
		exit_branch();
	}

	void finish(NetlistContext &netlist, bool full_case = false, bool parallel_case = false)
	{
		sw->full_case = full_case;
		sw->parallel_case = parallel_case;

		VariableBits updated_anybranch;
		for (auto &branch : branch_updates)
			updated_anybranch.append(std::get<1>(branch));
		updated_anybranch.sort_and_unify();

		// end-of-scope variables
		hashlib::pool<Variable> eos_variables;

		auto &va = vstate.visible_assignments;
		for (auto bit : updated_anybranch)
			if (bit.variable.kind != Variable::Static && !va.count(bit))
				eos_variables.insert(bit.variable);

		// A switch is total when it is declared full or one of its cases is the default
		// (an `else`, a `default:`); then every path runs through one of `branch_updates`.
		bool total = full_case;
		for (auto &branch : branch_updates)
			if (std::get<0>(branch)->compare.empty())
				total = true;

		// Bits that every path through a total switch leaves at the same defined
		// constant: after the switch each IS that constant, so it is not read through
		// a placeholder. A placeholder hides the constant from everything downstream,
		// so a loop whose exit flag is set on every path never folds its condition and
		// unrolls until the limit (see issue #157).
		hashlib::pool<VariableBit> folded;

		for (auto chunk : updated_anybranch.chunks()) {
			if (chunk.variable.kind != Variable::Static && eos_variables.count(chunk.variable)) {
				for (uint64_t i = 0; i < chunk.bitwidth(); i++)
					assert_invariant(!va.count(chunk[i]));

				continue;
			}

			ir::Value w_default = vstate.evaluate(netlist, chunk);

			if (total) {
				ir::Value agreed = constant_on_every_path(chunk, w_default);
				if (!agreed.empty()) {
					for (uint64_t i = 0; i < chunk.bitwidth(); i++)
						folded.insert(chunk[i]);
					vstate.set(chunk, agreed);
					continue;
				}
			}

			std::string name_suggestion;
			if (auto symbol = chunk.variable.get_symbol())
				name_suggestion = RTLIL::unescape_id(netlist.id(*symbol)) + chunk.slice_text();

			AttributeGuard guard(netlist);
			if (sw->statement)
				transfer_attrs(netlist, *sw->statement, guard);

			ir::Value w = netlist.add_placeholder_signal(chunk.bitwidth(), name_suggestion);
			parent->aux_actions.push_back(RTLIL::SigSig(w, w_default));
			vstate.set(chunk, w);
		}

		for (auto &branch : branch_updates) {
			Case *rule;
			VariableBits target;
			ir::Value source;
			std::tie(rule, target, source) = branch;

			int done = 0;
			for (auto chunk : target.chunks()) {
				if (eos_variables.count(chunk.variable)) {
					done += (int)chunk.bitwidth();
					continue;
				}

				// get the wire (or some part of it) which we created up above; a folded
				// bit has no wire, since its value is the constant every path agrees on
				ir::Value target_w, target_source;
				for (uint64_t i = 0; i < chunk.bitwidth(); i++) {
					if (folded.count(chunk[i]))
						continue;
					assert_invariant(va.count(chunk[i]));
					target_w.append(va.at(chunk[i]));
					target_source.append(source[done + i]);
				}

				if (!target_w.empty())
					rule->aux_actions.push_back(RTLIL::SigSig(target_w, target_source));
				done += (int)chunk.bitwidth();
			}
		}

		finished = true;
	}

private:
	// The value of `chunk` that every branch leaves, when it is one fully defined
	// constant; empty otherwise. A branch that does not assign a bit leaves the
	// value it had before the switch (`before`).
	ir::Value constant_on_every_path(const VariableChunk &chunk, const ir::Value &before) const
	{
		ir::Value agreed;
		for (uint64_t i = 0; i < chunk.bitwidth(); i++) {
			std::optional<ir::Net> common;
			for (auto &branch : branch_updates) {
				auto &target = std::get<1>(branch);
				auto &source = std::get<2>(branch);
				auto lb = std::lower_bound(target.begin(), target.end(), chunk[i]);
				ir::Net value = (lb != target.end() && *lb == chunk[i])
										? source[lb - target.begin()]
										: before[i];
				if (!is_net_def(value) || (common && *common != value))
					return {};
				common = value;
			}
			if (!common)
				return {};
			agreed.append(*common);
		}
		return agreed;
	}
};

#endif

static const ast::Statement *unwrap_statement(const ast::Statement *statement)
{
	switch (statement->kind) {
	case ast::StatementKind::Block:
		return unwrap_statement(&statement->as<ast::BlockStatement>().body);
	case ast::StatementKind::List: {
		auto &list = statement->as<ast::StatementList>();
		if (list.list.size() == 1) {
			return unwrap_statement(list.list[0]);
		}
		break;
	}
	default: break;
	}
	return statement;
}

struct StatementExecutor : public ast::ASTVisitor<StatementExecutor,
		ast::VisitFlags::Statements | ast::VisitFlags::Bad>
{
public:
	NetlistContext &netlist;
	ProceduralContext &context;
	EvalContext &eval;
	UnrollLimitTracking &unroll_limit;
	const ast::StatementBlockSymbol *containing_block = nullptr;

	StatementExecutor(ProceduralContext &context)
		: netlist(context.netlist), context(context), eval(context.eval),
		  unroll_limit(context.unroll_limit)
	{}

	void handle(const ast::ImmediateAssertionStatement &statement)
	{
		if (netlist.settings.ignore_assertions.value_or(false))
			return;

		std::string flavor;
		switch (statement.assertionKind) {
		case ast::AssertionKind::Assert:        flavor = "assert"; break;
		case ast::AssertionKind::Assume:        flavor = "assume"; break;
		case ast::AssertionKind::CoverProperty: flavor = "cover"; break;
		default: netlist.add_diag(diag::AssertionUnsupported, statement.sourceRange); return;
		}

#ifndef SLANG_NO_YOSYS
		std::string cell_name;

		if (containing_block &&
				unwrap_statement(containing_block->tryGetStatement()) == &statement &&
				!containing_block->name.empty()) {
			// If we are the sole statement in a block, use the block's label
			cell_name = netlist.id(*containing_block);
		} else {
			cell_name = netlist.backend->new_id();
		}

		auto cell = netlist.backend->canvas->addCell(std::move(cell_name), ID($check));

		context.set_effects_trigger(cell);
		cell->setParam(ID::FLAVOR, flavor);
		cell->setParam(ID::FORMAT, std::string(""));
		cell->setParam(ID::ARGS_WIDTH, 0);
		cell->setParam(ID::PRIORITY, --context.effects_priority);
		cell->setPort(ID::ARGS, {});
		cell->setPort(ID::A, {netlist.ReduceBool(eval(statement.cond))});
		transfer_attrs(netlist, statement, cell);
#else
		// TODO(dummy): lower $check through the backend-agnostic interface
		netlist.add_diag(diag::AssertionUnsupported, statement.sourceRange);
#endif
	}

	void handle(const ast::ConcurrentAssertionStatement &statement)
	{
		if (!netlist.settings.ignore_assertions.value_or(false)) {
			if (statement.assertionKind == ast::AssertionKind::Expect) {
				netlist.add_diag(diag::ExpectStatementUnsupported, statement.sourceRange);
			} else {
#ifndef SLANG_NO_YOSYS
				process_sva_property(statement, containing_block, context, statement.propertySpec);
#else
				netlist.add_diag(diag::AssertionUnsupported, statement.sourceRange);
#endif
			}
		}
	}

	ir::Value handle_call(const ast::CallExpression &call)
	{
		ir::Value ret;

		require(call, !call.isSystemCall());
		auto subroutine = std::get<0>(call.subroutine);
		auto arg_symbols = subroutine->getArguments();

		// Elaborating a call expands the callee body inline. A call that
		// cannot be resolved to a constant (e.g. recursion on a signal
		// argument) would expand forever and overflow the stack, so bound
		// the nesting depth.
		if (!unroll_limit.enter_call(*subroutine, call.sourceRange))
			return ir::Net(Trit::Sx).repeat(call.type->getBitstreamWidth());

		std::vector<ir::Value> arg_in, arg_out;

		for (int i = 0; i < (int)arg_symbols.size(); i++) {
			const ast::Expression *arg = call.arguments()[i];
			auto dir = arg_symbols[i]->direction;

			if (dir == ast::ArgumentDirection::In || dir == ast::ArgumentDirection::InOut)
				arg_in.push_back(eval(*arg));
			else
				arg_in.push_back(ir::Value());
		}

		slang::SourceLocation loc = call.sourceRange.start();

		{
			EnterAutomaticScopeGuard scope_guard(eval, subroutine);

			for (auto &member : subroutine->members())
				if (ast::VariableSymbol::isKind(member.kind)) {
					auto &var = member.as<ast::VariableSymbol>();

					if (var.kind == ast::SymbolKind::FormalArgument ||
							var.flags.has(ast::VariableFlags::CompilerGenerated))
						var.visit(*this);
				}

			for (int i = 0; i < (int)arg_symbols.size(); i++) {
				auto dir = arg_symbols[i]->direction;
				if (dir == ast::ArgumentDirection::In || dir == ast::ArgumentDirection::InOut)
					context.do_simple_assign(loc, eval.variable(*arg_symbols[i]), arg_in[i], true);
			}

			{
				RegisterEscapeConstructGuard escape_guard(
						context, EscapeConstructKind::FunctionBody, subroutine);
				subroutine->getBody().visit(*this);
			}

			for (int i = 0; i < (int)arg_symbols.size(); i++) {
				auto dir = arg_symbols[i]->direction;
				if (dir == ast::ArgumentDirection::Out || dir == ast::ArgumentDirection::InOut)
					arg_out.push_back(context.substitute_rvalue(eval.variable(*arg_symbols[i])));
				else
					arg_out.push_back(ir::Value());
			}

			if (subroutine->returnValVar)
				ret = context.substitute_rvalue(eval.variable(*subroutine->returnValVar));
		}

		for (int i = 0; i < (int)arg_symbols.size(); i++) {
			const ast::Expression *arg = call.arguments()[i];
			auto dir = arg_symbols[i]->direction;

			if (dir == ast::ArgumentDirection::Out || dir == ast::ArgumentDirection::InOut)
				context.assign_rvalue(arg->as<ast::AssignmentExpression>(), arg_out[i]);
		}

		unroll_limit.exit_call();
		return ret;
	}

	void handle(const ast::ExpressionStatement &stmt) { eval(stmt.expr); }

	void handle(const ast::BlockStatement &blk)
	{
		if (blk.blockKind != ast::StatementBlockKind::Sequential) {
			netlist.add_diag(diag::UnsynthesizableFeature, blk.sourceRange);
			return;
		}
		EnterAutomaticScopeGuard guard(context.eval, blk.blockSymbol);

		if (blk.blockSymbol) {
			ast_invariant(*blk.blockSymbol, blk.blockSymbol->tryGetStatement() == &blk);
			const ast::StatementBlockSymbol *symbol_save = containing_block;
			containing_block = blk.blockSymbol;
			blk.body.visit(*this);
			containing_block = symbol_save;
		} else {
			blk.body.visit(*this);
		}
	}

	void handle(const ast::StatementList &list)
	{
		Variable disable = context.get_disable_flag();

		std::vector<SwitchHelper> sw_stack;

		for (auto &stmt : list.list) {
			ir::Value disable_rv = disable ? context.substitute_rvalue(disable) : ir::Net(Trit::S0);
			if (!disable_rv.is_fully_const()) {
				auto &b = sw_stack.emplace_back(context, disable_rv, stmt);
				b.enter_branch({Trit::S0}, stmt);

				// From a semantical POV the following is a no-op, but it allows us to
				// do more constant folding.
				context.do_simple_assign(
						slang::SourceLocation::NoLocation, disable, ir::Net(Trit::S0), true);
			} else if (disable_rv.as_bool()) {
				break;
			} else {
				assert_invariant(!disable_rv.as_bool());
			}

			stmt->visit(*this);
		}

		for (auto it = sw_stack.rbegin(); it != sw_stack.rend(); it++) {
			it->exit_branch();
			it->finish(netlist);
		}
	}

	void handle(const ast::ConditionalStatement &cond)
	{
		require(cond, cond.conditions.size() == 1);
		require(cond, cond.conditions[0].pattern == NULL);

		ir::Net condition = netlist.ReduceBool(eval(*cond.conditions[0].expr));

		if (is_net_def(condition)) {
			if (condition == Trit::S1) {
				cond.ifTrue.visit(*this);
				return;
			} else if (condition == Trit::S0) {
				if (cond.ifFalse)
					cond.ifFalse->visit(*this);
				return;
			}
			// fall through on Sx
		}

		SwitchHelper b(context, condition, &cond);

		b.branch({Trit::S1}, [&]() { cond.ifTrue.visit(*this); }, &cond.ifTrue);

		if (cond.ifFalse) {
			b.branch({}, [&]() { cond.ifFalse->visit(*this); }, cond.ifFalse);
		}
		b.finish(netlist);

		// descend into an empty switch so we force action priority for follow-up statements
		context.descend_into_empty_case();
	}

	void handle(const ast::CaseStatement &stmt)
	{
		bool match_x, match_z;
		using Condition = ast::CaseStatementCondition;
		switch (stmt.condition) {
		case Condition::WildcardJustZ:
			match_x = false;
			match_z = true;
			break;
		case Condition::WildcardXOrZ: match_x = match_z = true; break;
		default:                      match_x = match_z = false; break;
		}

		ir::Value dispatch = eval(stmt.expr);
		SwitchHelper b(context,
				stmt.condition == ast::CaseStatementCondition::Inside ? ir::Net(Trit::S1)
																	  : dispatch,
				&stmt);

		bool full_case = false, parallel_case = false;
		switch (stmt.check) {
		case ast::UniquePriorityCheck::Priority: full_case = true; break;
		case ast::UniquePriorityCheck::Unique:   full_case = parallel_case = true; break;
		case ast::UniquePriorityCheck::Unique0:  parallel_case = true; break;
		case ast::UniquePriorityCheck::None:     break;
		}

		for (auto item : stmt.items) {
			std::vector<ValuePattern> compares;
			for (auto expr : item.expressions) {
				assert_invariant(expr);

				if (stmt.condition == ast::CaseStatementCondition::Inside) {
					require(stmt, stmt.expr.type->isIntegral());
					compares.push_back(inside_comparison(eval, dispatch, *expr));
					continue;
				}

				if (match_z || match_x) {
					auto const_result = expr->eval(eval.const_);
					if (const_result && const_result.isInteger()) {
						auto pat = svint_to_pattern(netlist, const_result.integer(), match_x,
								match_z, expr->sourceRange.start());
						assert_invariant(pat.size() == dispatch.size());
						compares.push_back(std::move(pat));
						continue;
					}
				}

				ValuePattern compare = eval(*expr);
				if (match_x) {
					for (auto &bit : compare.bits) {
						if (bit == PatternBit(Trit::Sx)) {
							bit = PatternBit::wildcard();
						}
					}
				}
				assert_invariant(compare.size() == dispatch.size());
				compares.push_back(compare);
			}
			require(stmt, !compares.empty());
			b.branch(compares, [&]() { item.stmt->visit(*this); }, item.stmt);
		}

		if (stmt.defaultCase) {
			b.branch(
					std::vector<ValuePattern>{}, [&]() { stmt.defaultCase->visit(*this); },
					stmt.defaultCase);
		}
		b.finish(netlist, full_case, parallel_case);

		context.descend_into_empty_case();
	}

	void handle_loop(
			const ast::Statement &stmt, const ast::Statement &body, const ast::Expression *cond)
	{
		RegisterEscapeConstructGuard guard1(context, EscapeConstructKind::Loop, &stmt);
		std::vector<SwitchHelper> sw_stack;
		unroll_limit.enter_unrolling();
		while (true) {
			ir::Value cv = {Trit::S1};
			if (cond)
				cv = netlist.ReduceBool(eval(*cond));
			ir::Value break_rv = context.substitute_rvalue(guard1.flag);
			ir::Value joint_break = netlist.LogicOr(netlist.LogicNot(cv), break_rv);

			if (!joint_break.is_fully_const()) {
				auto &b = sw_stack.emplace_back(context, joint_break, &stmt);
				b.enter_branch({Trit::S0}, &body);

				// From a semantical POV the following is a no-op, but it allows us to
				// do more constant folding.
				context.do_simple_assign(
						slang::SourceLocation::NoLocation, guard1.flag, ir::Net(Trit::S0), true);
			} else if (joint_break.as_bool()) {
				break;
			} else {
				assert_invariant(!joint_break.as_bool());
			}

			{
				RegisterEscapeConstructGuard guard2(context, EscapeConstructKind::LoopBody, &stmt);
				body.visit(*this);
			}

			if (!unroll_limit.unroll_tick(&stmt))
				break;
		}
		unroll_limit.exit_unrolling();

		for (auto it = sw_stack.rbegin(); it != sw_stack.rend(); it++) {
			it->exit_branch();
			it->finish(netlist);
		}

		context.descend_into_empty_case();
	}

	void handle(const ast::WhileLoopStatement &stmt) { handle_loop(stmt, stmt.body, &stmt.cond); }

	void handle(const ast::ForeverLoopStatement &stmt) { handle_loop(stmt, stmt.body, nullptr); }

	void handle(const ast::ForLoopStatement &stmt)
	{
		for (auto init : stmt.initializers)
			eval(*init);

		if (!stmt.stopExpr) {
			netlist.add_diag(diag::MissingStopCondition, stmt.sourceRange.start());
			return;
		}

		RegisterEscapeConstructGuard guard1(context, EscapeConstructKind::Loop, &stmt);

		std::vector<SwitchHelper> sw_stack;
		unroll_limit.enter_unrolling();
		while (true) {
			ir::Value cv = netlist.ReduceBool(eval(*stmt.stopExpr));

			if (!cv.is_fully_const()) {
				auto &b = sw_stack.emplace_back(context, cv, &stmt);
				b.enter_branch({Trit::S1}, &stmt.body);
			} else if (!cv.as_bool()) {
				break;
			} else {
				assert_invariant(cv.as_bool());
			}

			{
				RegisterEscapeConstructGuard guard2(context, EscapeConstructKind::LoopBody, &stmt);
				stmt.body.visit(*this);
			}

			ir::Value break_rv = context.substitute_rvalue(guard1.flag);

			if (!break_rv.is_fully_const()) {
				auto &b = sw_stack.emplace_back(context, break_rv, &stmt);
				b.enter_branch({Trit::S0}, &stmt.body);
			} else if (break_rv.as_bool()) {
				break;
			} else {
				assert_invariant(!break_rv.as_bool());
			}

			for (auto step : stmt.steps)
				eval(*step);

			if (!unroll_limit.unroll_tick(&stmt))
				break;
		}
		unroll_limit.exit_unrolling();

		for (auto it = sw_stack.rbegin(); it != sw_stack.rend(); it++) {
			it->exit_branch();
			it->finish(netlist);
		}

		context.descend_into_empty_case();
	}

	void handle(const ast::ForeachLoopStatement &stmt)
	{
		auto set_iterator_value = [this, &stmt](const ast::VariableSymbol &target, int32_t value) {
			context.do_simple_assign(stmt.sourceRange.start(), eval.variable(target),
					TritVector::from_int32(value), true);
		};

		std::vector<SwitchHelper> sw_stack;
		std::vector<std::optional<int32_t>> loopVarStack(stmt.loopDims.size(), std::nullopt);
		// Initialize loop vars ranges
		for (size_t i = 0; i < stmt.loopDims.size(); ++i) {
			auto loopDim = stmt.loopDims[i];
			if (loopDim.loopVar && loopDim.range) {
				loopVarStack[loopVarStack.size() - i - 1] = loopDim.range->left;
				set_iterator_value(*loopDim.loopVar, loopDim.range->left);
			}
		}

		std::vector<slang::ast::ForeachLoopStatement::LoopDim> reversedDims(
				stmt.loopDims.rbegin(), stmt.loopDims.rend());

		RegisterEscapeConstructGuard guard1(context, EscapeConstructKind::Loop, &stmt);
		unroll_limit.enter_unrolling();
		while (true) {
			{
				RegisterEscapeConstructGuard guard2(context, EscapeConstructKind::LoopBody, &stmt);
				stmt.body.visit(*this);
			}

			ir::Value break_rv = context.substitute_rvalue(guard1.flag);

			if (!break_rv.is_fully_const()) {
				auto &b = sw_stack.emplace_back(context, break_rv, &stmt);
				b.enter_branch({Trit::S0}, &stmt.body);
			} else if (break_rv.as_bool()) {
				break;
			} else {
				assert_invariant(!break_rv.as_bool());
			}

			bool doBreak = true;
			for (size_t i = 0; i < loopVarStack.size(); ++i) {
				if (!loopVarStack[i])
					continue;

				if (*loopVarStack[i] != reversedDims[i].range->right) {
					*loopVarStack[i] = *loopVarStack[i] > reversedDims[i].range->right
											   ? *loopVarStack[i] - 1
											   : *loopVarStack[i] + 1;
					doBreak = false;
					break;
				} else if (i != loopVarStack.size() - 1) {
					bool nextDimFound = false;
					size_t j = i + 1;
					for (; j < loopVarStack.size(); ++j) {
						if (loopVarStack[j] && *loopVarStack[j] != reversedDims[j].range->right) {
							nextDimFound = true;
							break;
						}
					}

					if (nextDimFound) {
						*loopVarStack[j] = *loopVarStack[j] > reversedDims[j].range->right
												   ? *loopVarStack[j] - 1
												   : *loopVarStack[j] + 1;
						doBreak = false;
						for (size_t k = 0; k < j; ++k) {
							if (loopVarStack[k])
								*loopVarStack[k] = reversedDims[k].range->left;
						}

						break;
					}
				}
			}

			for (size_t i = 0; i < loopVarStack.size(); ++i) {
				if (loopVarStack[i]) {
					auto currDim = reversedDims[i];
					set_iterator_value(*currDim.loopVar, *loopVarStack[i]);
				}
			}

			if (doBreak || !unroll_limit.unroll_tick(&stmt))
				break;
		}
		unroll_limit.exit_unrolling();

		for (auto it = sw_stack.rbegin(); it != sw_stack.rend(); it++) {
			it->exit_branch();
			it->finish(netlist);
		}

		context.descend_into_empty_case();
	}

	void handle(const ast::EmptyStatement &) {}

	void handle(const ast::InvalidStatement &stmt)
	{
		// We are expecting a well-formed AST with no bad nodes if slang's elaboration
		// went through not having raised any errors. If this assumption is broken, abort.
		ast_unreachable(stmt);
	}

	void init_nonstatic_variable(const ast::ValueSymbol &symbol)
	{
		Variable target = eval.variable(symbol);
		assert_invariant((bool)target);

		if (!target.bitwidth())
			return;

		ir::Value initval;
		if (symbol.getInitializer()) {
			initval = eval(*symbol.getInitializer());
		} else {
			auto converted =
					netlist.convert_const(symbol.getType().getDefaultValue(), symbol.location);
			if (converted) {
				initval = *converted;
			} else {
				initval = ir::Net(Trit::Sx).repeat(target.bitwidth());
			}
		}
		context.do_simple_assign(symbol.location, target, initval, true);
	}

	void handle(const ast::VariableSymbol &symbol)
	{
		if (symbol.lifetime != ast::VariableLifetime::Static) {
			init_nonstatic_variable(symbol);
		}
	}
	void handle(const ast::VariableDeclStatement &stmt) { stmt.symbol.visit(*this); }

	void handle(const ast::BreakStatement &brk)
	{
		context.signal_escape(brk.sourceRange.start(), EscapeConstructKind::Loop);
	}

	void handle(const ast::ContinueStatement &brk)
	{
		context.signal_escape(brk.sourceRange.start(), EscapeConstructKind::LoopBody);
	}

	void handle(const ast::ReturnStatement &stmt)
	{
		auto subroutine = context.get_current_subroutine();
		assert_invariant(subroutine);

		if (stmt.expr) {
			ast_invariant(stmt, subroutine->subroutineKind == ast::SubroutineKind::Function);
			assert_invariant(subroutine->returnValVar);
			context.do_simple_assign(stmt.sourceRange.start(),
					eval.variable(*subroutine->returnValVar), eval(*stmt.expr), true);
		}

		context.signal_escape(stmt.sourceRange.start(), EscapeConstructKind::FunctionBody);
	}

	void handle(const ast::TimedStatement &stmt)
	{
		if (!netlist.settings.ignore_timing.value_or(false))
			netlist.add_diag(diag::GenericTimingUnsyn, stmt.timing.sourceRange);

		stmt.stmt.visit(*this);
	}

	void handle(const ast::WaitStatement &stmt)
	{
		netlist.add_diag(diag::WaitStatementUnsupported, stmt.sourceRange);
	}

	void handle(const ast::Statement &stmt)
	{
		netlist.add_diag(diag::LangFeatureUnsupported, stmt.sourceRange.start());
	}

	void handle(const ast::Expression &expr) { unimplemented(expr); }
};

}; // namespace slang_frontend
