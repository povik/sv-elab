//
// Yosys slang frontend
//
// Copyright Martin Povišer <povik@cutebit.org>
// Distributed under the terms of the ISC license, see LICENSE
//
#pragma once

#include "diag.h"
#include "slang/numeric/SVInt.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "backend_builder.h"
#include "bitpattern.h"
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

static bool detect_bmux_criteria(
		ir::Value dispatch, const std::vector<std::vector<ValuePattern>> &compares)
{
	int width = (int)dispatch.size();
	while (width > 0 && dispatch[width - 1] == Trit::S0)
		width--;
	if (width == 0)
		return false;

	size_t no_of_covered_cases = 0;
	for (auto &branch_compares : compares) {
		if (branch_compares.empty())
			break;
		for (auto &pat : branch_compares) {
			if ((int)pat.size() < width)
				continue;

			bool skip_pattern = false;
			for (int i = width; i < (int)pat.size(); i++) {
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

	return width <= 24 &&
		   (no_of_covered_cases > (1 << 24) || ((no_of_covered_cases * 4) >> width) >= 1);
}

static slang::SourceRange item_compare_range(const ast::CaseStatement::ItemGroup &item)
{
	return {item.expressions.front()->sourceRange.start(),
			item.expressions.back()->sourceRange.end()};
}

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

struct StatementExecutor
	: public ast::ASTVisitor<StatementExecutor, ast::VisitFlags::Statements | ast::VisitFlags::Bad>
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

	bool active() const { return !context.state.known_unreachable(); }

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

		if (!active())
			return ir::Net(Trit::Sx).repeat(call.type->getBitstreamWidth());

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
					context.do_simple_assign(
							call.sourceRange, eval.variable(*arg_symbols[i]), arg_in[i], true);
			}

			{
				CFGJoinStaging return_node(
						context, context.state, subroutine->getBody().sourceRange);
				{
					RegisterEscapeConstructGuard escape_guard(
							context, EscapeConstructKind::FunctionBody, subroutine, return_node);
					subroutine->getBody().visit(*this);
					return_node.add_inedge(context.take_state());
				}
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
		for (auto &stmt : list.list) {
			// Escapes terminate the current path; stop lowering the rest.
			if (!active())
				break;
			stmt->visit(*this);
		}
	}

	void handle(const ast::ConditionalStatement &cond)
	{
		require(cond, cond.conditions.size() == 1);
		require(cond, cond.conditions[0].pattern == NULL);

		AttributeGuard guard(netlist);
		guard.set_source(cond.sourceRange);

		ir::Net condition = reduce_condition(*cond.conditions[0].expr);
		if (context.timing.kind == ProcessTiming::Initial && condition == Trit::Sx)
			condition = Trit::S0;
		MuxCFGJoinStaging join(context, context.state, cond.sourceRange, condition);
		ProceduralState true_state = context.state.branch(condition);
		ProceduralState false_state = context.take_state();

		auto branch = [&](ProceduralState branch_state, const ast::Statement *stmt,
							  slang::SourceRange branch_source) {
			if (branch_state.known_unreachable())
				return;
			context.state = std::move(branch_state);
			if (stmt)
				stmt->visit(*this);
			join.add_inedge(context.take_state(), branch_source);
		};

		branch(std::move(false_state), cond.ifFalse,
				cond.ifFalse ? statement_range(*cond.ifFalse) : cond.sourceRange);
		branch(std::move(true_state), &cond.ifTrue, statement_range(cond.ifTrue));
	}

	ir::Net reduce_condition(const ast::Expression &expr)
	{
		ir::Value value = eval(expr);
		AttributeGuard guard(netlist);
		guard.set_source(expr.sourceRange);
		return netlist.ReduceBool(value);
	}

	ir::Net match_case_item(ir::Value &dispatch, const std::vector<ValuePattern> &patterns,
			slang::SourceRange signal_range, slang::SourceRange compare_range)
	{
		std::vector<ir::Value> matches;
		{
			AttributeGuard guard(netlist);
			guard.set_sources(std::array{signal_range, compare_range});
			for (auto &pat : patterns)
				matches.push_back(matches_pattern(netlist, pat, dispatch));
		}
		return any_match(matches, compare_range);
	}

	ir::Net match_inside_item(ir::Value &dispatch, const ast::CaseStatement::ItemGroup &item,
			slang::SourceRange signal_range, slang::SourceRange compare_range)
	{
		std::vector<ir::Value> matches;
		{
			AttributeGuard guard(netlist);
			guard.set_sources(std::array{signal_range, compare_range});
			for (auto expr : item.expressions) {
				assert_invariant(expr);
				matches.push_back(inside_comparison(eval, dispatch, *expr));
			}
		}
		return any_match(matches, compare_range);
	}

	ir::Net any_match(const std::vector<ir::Value> &matches, slang::SourceRange compare_range)
	{
		AttributeGuard guard(netlist);
		guard.set_source(compare_range);
		ir::Net ret = Trit::S0;
		for (auto &match : matches)
			ret = netlist.LogicOr(ret, match);
		return ret;
	}

	void handle(const ast::CaseStatement &stmt)
	{
		using Condition = ast::CaseStatementCondition;

		AttributeGuard guard(netlist);
		guard.set_source(stmt.sourceRange);

		bool match_x = false, match_z = false;
		switch (stmt.condition) {
		case Condition::WildcardJustZ: match_z = true; break;
		case Condition::WildcardXOrZ:  match_x = match_z = true; break;
		default:                       break;
		}

		ir::Value dispatch = eval(stmt.expr);
		bool inside_case = stmt.condition == Condition::Inside;
		bitpattern::BitPatternPool pattern_pool(dispatch);

		auto prepare_compares = [&](const auto &item) {
			std::vector<ValuePattern> compares;
			for (auto expr : item.expressions) {
				assert_invariant(expr);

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
					for (auto &bit : compare.bits)
						if (bit == PatternBit(Trit::Sx))
							bit = PatternBit::wildcard();
				}
				assert_invariant(compare.size() == dispatch.size());
				compares.push_back(compare);
			}
			require(stmt, !compares.empty());
			return compares;
		};

		struct PreparedBranch
		{
			ir::Net cond;
			const ast::Statement *body;
		};
		std::vector<PreparedBranch> branches;
		std::vector<std::vector<ValuePattern>> branch_compares;

		if (inside_case) {
			// Not taking `inside` comparisons from the pattern pool is
			// conservative: it keeps the pool non-empty so that an implicit
			// fallthrough is still emitted when needed.
			require(stmt, stmt.expr.type->isIntegral());
			for (auto &item : stmt.items) {
				ir::Net cond = match_inside_item(
						dispatch, item, stmt.expr.sourceRange, item_compare_range(item));
				branches.push_back({cond, item.stmt});
				branch_compares.emplace_back();
			}
		} else {
			for (auto &item : stmt.items) {
				auto compares = prepare_compares(item);
				std::vector<ValuePattern> surviving;
				surviving.reserve(compares.size());
				for (auto &pat : compares) {
					if (pattern_pool.take(pat))
						surviving.push_back(std::move(pat));
				}
				if (surviving.empty())
					continue;
				ir::Net cond = match_case_item(
						dispatch, surviving, stmt.expr.sourceRange, item_compare_range(item));
				branches.push_back({cond, item.stmt});
				branch_compares.push_back(std::move(surviving));
			}
		}

		auto has_attr = [&](std::string_view name) {
			for (auto attr : netlist.compilation.getAttributes(stmt)) {
				if (attr->name == name && !attr->getValue().isFalse())
					return true;
			}
			return false;
		};
		bool full_case = stmt.check == ast::UniquePriorityCheck::Priority ||
						 stmt.check == ast::UniquePriorityCheck::Unique || has_attr("full_case");
		bool parallel_case = stmt.check == ast::UniquePriorityCheck::Unique ||
							 stmt.check == ast::UniquePriorityCheck::Unique0 ||
							 has_attr("parallel_case");

		std::unique_ptr<CFGJoinStaging> join;
		if (!inside_case && detect_bmux_criteria(dispatch, branch_compares)) {
			join = std::make_unique<BmuxCFGJoinStaging>(
					context, context.state, stmt.sourceRange, dispatch);
		} else if (parallel_case) {
			join = std::make_unique<ParallelCFGJoinStaging>(
					context, context.state, stmt.sourceRange);
		} else {
			join = std::make_unique<CFGJoinStaging>(context, context.state, stmt.sourceRange);
		}
		ProceduralState remaining_state = std::move(context.state);

		size_t branch_count = 0;
		auto branch = [&](ir::Net cond_net, const ast::Statement *body,
							  const std::vector<ValuePattern> &compares, bool is_default) {
			ProceduralState branch_state = remaining_state.branch(cond_net);
			if (branch_state.known_unreachable())
				return;
			context.state = std::move(branch_state);
			if (body)
				body->visit(*this);
			ProceduralState edge_state = context.take_state();
			if (!edge_state.known_unreachable()) {
				branch_count++;
				join->add_inedge(std::move(edge_state), compares,
						/* select for ParallelCFGJoinStaging, if in use */
						is_default ? std::optional<ir::Net>{} : cond_net, statement_range(*body));
			}
		};

		for (size_t i = 0; i < branches.size(); i++)
			branch(branches[i].cond, branches[i].body, branch_compares[i], false);

		if (stmt.defaultCase) {
			pattern_pool.take_all();
			branch(Trit::S1, stmt.defaultCase, {}, true);
		} else if ((!full_case && !pattern_pool.empty()) || branch_count == 0) {
			// Unless a case is explicitly marked full case, it has a
			// fallthrough arm. Even when it is full case, add a fallthrough
			// arm when all of its arms were statically determined as
			// unreachable to contain undefined behavior.
			join->add_inedge(std::move(remaining_state), {}, std::nullopt, stmt.sourceRange);
		}
	}

	void handle_loop(
			const ast::Statement &stmt, const ast::Statement &body, const ast::Expression *cond)
	{
		AttributeGuard guard(netlist);
		guard.set_source(stmt.sourceRange);

		CFGJoinStaging loop_exit(context, context.state, stmt.sourceRange);
		{
			RegisterEscapeConstructGuard guard1(
					context, EscapeConstructKind::Loop, &stmt, loop_exit);
			unroll_limit.enter_unrolling();
			while (true) {
				if (!active())
					break;

				ir::Net cv = cond ? reduce_condition(*cond) : ir::Net(Trit::S1);

				ProceduralState body_state = context.state.branch(cv);
				loop_exit.add_inedge(context.take_state());

				if (body_state.known_unreachable())
					break;

				{
					CFGJoinStaging continue_node(context, body_state, stmt.sourceRange);
					{
						RegisterEscapeConstructGuard guard2(
								context, EscapeConstructKind::LoopBody, &stmt, continue_node);
						context.state = std::move(body_state);
						body.visit(*this);
						continue_node.add_inedge(context.take_state());
					}
				}

				if (!unroll_limit.unroll_tick(&stmt)) {
					loop_exit.add_inedge(context.take_state());
					break;
				}
			}
			unroll_limit.exit_unrolling();
		}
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

		AttributeGuard guard(netlist);
		guard.set_source(stmt.sourceRange);

		CFGJoinStaging loop_exit(context, context.state, stmt.sourceRange);
		{
			RegisterEscapeConstructGuard guard1(
					context, EscapeConstructKind::Loop, &stmt, loop_exit);
			unroll_limit.enter_unrolling();
			while (true) {
				if (!active())
					break;

				ir::Net cv = reduce_condition(*stmt.stopExpr);

				ProceduralState body_state = context.state.branch(cv);
				loop_exit.add_inedge(context.take_state());

				if (body_state.known_unreachable())
					break;

				{
					CFGJoinStaging continue_node(context, body_state, stmt.sourceRange);
					{
						RegisterEscapeConstructGuard guard2(
								context, EscapeConstructKind::LoopBody, &stmt, continue_node);
						context.state = std::move(body_state);
						stmt.body.visit(*this);
						continue_node.add_inedge(context.take_state());
					}
				}

				if (!active())
					break;

				for (auto step : stmt.steps)
					eval(*step);

				if (!unroll_limit.unroll_tick(&stmt)) {
					loop_exit.add_inedge(context.take_state());
					break;
				}
			}
			unroll_limit.exit_unrolling();
		}
	}

	void handle(const ast::ForeachLoopStatement &stmt)
	{
		auto set_iterator_value = [this, &stmt](const ast::VariableSymbol &target, int32_t value) {
			context.do_simple_assign(
					stmt.sourceRange, eval.variable(target), TritVector::from_int32(value), true);
		};

		std::vector<std::optional<int32_t>> loopVarStack(stmt.loopDims.size(), std::nullopt);
		for (size_t i = 0; i < stmt.loopDims.size(); ++i) {
			auto loopDim = stmt.loopDims[i];
			if (loopDim.loopVar && loopDim.range) {
				loopVarStack[loopVarStack.size() - i - 1] = loopDim.range->left;
				set_iterator_value(*loopDim.loopVar, loopDim.range->left);
			}
		}

		std::vector<slang::ast::ForeachLoopStatement::LoopDim> reversedDims(
				stmt.loopDims.rbegin(), stmt.loopDims.rend());

		AttributeGuard guard(netlist);
		guard.set_source(stmt.sourceRange);

		CFGJoinStaging loop_exit(context, context.state, stmt.sourceRange);
		{
			RegisterEscapeConstructGuard guard1(
					context, EscapeConstructKind::Loop, &stmt, loop_exit);
			unroll_limit.enter_unrolling();
			while (true) {
				if (!active())
					break;

				{
					CFGJoinStaging continue_node(context, context.state, stmt.sourceRange);
					{
						RegisterEscapeConstructGuard guard2(
								context, EscapeConstructKind::LoopBody, &stmt, continue_node);
						stmt.body.visit(*this);
						continue_node.add_inedge(context.take_state());
					}
				}

				if (!active())
					break;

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
							if (loopVarStack[j] &&
									*loopVarStack[j] != reversedDims[j].range->right) {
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

				if (doBreak) {
					loop_exit.add_inedge(context.take_state());
					break;
				}

				for (size_t i = 0; i < loopVarStack.size(); ++i) {
					if (loopVarStack[i]) {
						auto currDim = reversedDims[i];
						set_iterator_value(*currDim.loopVar, *loopVarStack[i]);
					}
				}

				if (!unroll_limit.unroll_tick(&stmt)) {
					loop_exit.add_inedge(context.take_state());
					break;
				}
			}
			unroll_limit.exit_unrolling();
		}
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
		context.do_simple_assign(name_range(symbol), target, initval, true);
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
			context.do_simple_assign(stmt.sourceRange, eval.variable(*subroutine->returnValVar),
					eval(*stmt.expr), true);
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
