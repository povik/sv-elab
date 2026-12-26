//
// Yosys slang frontend
//
// Copyright Martin Povišer <povik@cutebit.org>
// Distributed under the terms of the ISC license, see LICENSE
//
// clang-format off
#include <inttypes.h>
#include <string.h>
#include <cstdlib>
#include <cstdio>
#include <cassert>
#include <unordered_set>
#include <fstream>
#include <limits>
#include <sstream>
#include <exception>
#include <cmath>
#include <iostream>
#include <cstdint>
#include <string_view>
#include <string>
#include <cstddef>
#include <utility>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <vector>

#include "slang/ast/ASTVisitor.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/Expression.h"
#include "slang/ast/SemanticFacts.h"
#include "slang/ast/Statement.h"
#include "slang/ast/Symbol.h"
#include "slang/ast/SystemSubroutine.h"
#include "slang/ast/expressions/AssertionExpr.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/CallExpression.h"
#include "slang/ast/expressions/LiteralExpressions.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/Operator.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/CheckerSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/ParameterSymbols.h"
#include "slang/ast/symbols/SpecifySymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/AllTypes.h"
#include "slang/diagnostics/CompilationDiags.h"
#include "slang/diagnostics/DiagnosticEngine.h"
#include "slang/diagnostics/Diagnostics.h"
#include "slang/diagnostics/LookupDiags.h"
#include "slang/driver/Driver.h"
#include "slang/numeric/ConstantValue.h"
#include "slang/numeric/SVInt.h"
#include "slang/syntax/SyntaxKind.h"
#include "slang/syntax/SyntaxPrinter.h"
#include "slang/syntax/SyntaxTree.h"
#include "slang/syntax/AllSyntax.h"
#include "slang/text/Json.h"
#include "slang/text/SourceLocation.h"
#include "slang/util/SmallVector.h"
#include "slang/util/Util.h"

#ifndef SLANG_NO_YOSYS
#include "yosys_plugin/driver.h"

#include "kernel/yosys_common.h"
#include "kernel/log.h"
#include "kernel/bitpattern.h"
#include "kernel/celltypes.h"
#include "kernel/fmt.h"
#include "kernel/register.h"
#include "kernel/rtlil.h"
#include "kernel/sigtools.h"
#include "kernel/utils.h"
#endif

#include "statements.h"
#include "slang_frontend.h"
#include "diag.h"
#include "async_pattern.h"
#include "variables.h"

using namespace std::string_literals;

namespace slang_frontend {

// Definition of hashlib static members
namespace hashlib {
uint32_t HasherDJB32::fudge = 0;
}

ValuePattern svint_to_pattern(
		NetlistContext &netlist,
		const slang::SVInt &svint, bool wildcard_x, bool wildcard_z,
		slang::SourceLocation loc)
{
	ValuePattern pat;
	pat.bits.reserve(svint.getBitWidth());
	for (int i = 0; i < (int) svint.getBitWidth(); i++)
	switch (svint[i].value) {
	case 0: pat.bits.push_back(PatternBit(Trit::S0)); break;
	case 1: pat.bits.push_back(PatternBit(Trit::S1)); break;
	case slang::logic_t::X_VALUE:
		pat.bits.push_back(wildcard_x ? PatternBit::wildcard() : PatternBit(Trit::Sx));
		break;
	case slang::logic_t::Z_VALUE:
		if (!wildcard_z)
			netlist.add_diag(diag::HighImpedanceUnsupported, loc);
		pat.bits.push_back(wildcard_z ? PatternBit::wildcard() : PatternBit(Trit::Sx));
		break;
	}
	return pat;
}

void SynthesisSettings::addOptions(slang::CommandLine &cmdLine) {
	cmdLine.add("--dump-ast", dump_ast, "Dump the AST");
	cmdLine.add("--keep-hierarchy", keep_hierarchy,
				"Keep hierarchy (experimental; may crash)");
	cmdLine.add("--best-effort-hierarchy", best_effort_hierarchy,
				"Keep hierarchy in a 'best effort' mode");
	cmdLine.add("--ignore-timing", ignore_timing,
				"Ignore delays for synthesis");
	cmdLine.add("--ignore-initial", ignore_initial,
				"Ignore initial blocks for synthesis");
	cmdLine.add("--ignore-assertions", ignore_assertions,
				"Ignore assertions and formal statements in input");
	cmdLine.add("--unroll-limit", unroll_limit_,
				"Set unrolling limit (default: 4000)", "<limit>");
	cmdLine.add("--call-depth-limit", call_depth_limit_,
				"Set function/task call depth limit (default: 100)", "<limit>");
	cmdLine.add("--no-implicit-memories", no_implicit_memories,
				"Disable implicit memory inference. Without this option used, all variables with at least one unpacked dimension "
				"are candidates for memory inference. With this option used, inference will be restricted to those variables annotated "
				"with one of the following memory style attributes: "
				"ram_block, rom_block, ram_style, rom_style, ramstyle, romstyle, syn_ramstyle, syn_romstyle");
	cmdLine.add("--empty-blackboxes", empty_blackboxes,
				"Assume empty modules are blackboxes");
	cmdLine.add("--ast-compilation-only", ast_compilation_only,
				"For developers: stop after the AST is fully compiled");
	cmdLine.add("--no-default-translate-off-format", no_default_translate_off,
				"Do not interpret any comment directives marking disabled input unless specified with '--translate-off-format'");
	cmdLine.add("--allow-dual-edge-ff", allow_dual_edge_ff,
				"Allow synthesis of dual-edge flip-flops (@(edge))");
	cmdLine.add("--allow-always_comb-latches", allow_always_comb_latches,
				"Allow synthesis of latches inferred from always_comb procedures (downgrade the error to a warning)");
	cmdLine.add("--no-synthesis-define", no_synthesis_define,
				"Don't add implicit -D SYNTHESIS");
	cmdLine.add("--formal", formal,
				"Replace the implicit -D SYNTHESIS with -D FORMAL");
	cmdLine.add("--blackboxed-module",
				[this](std::string_view value) {
					blackboxed_modules.insert(std::string(value));
					return "";
				},
				"Mark the named module for blackboxing. Whenever an instance of the given module is found in the design"
				"hierarchy, its content will not be elaborated and instead the instance will be imported as a black box.");
	cmdLine.addEnum<UdpHandleMode, UdpHandleMode_traits>(
			"--udp-handling", udp_handling, "Set the processing mode for user defined primitives."
			" When set to 'blackboxes' the UDP is treated as a blackboxed instance."
			" When set to 'error', an error is emitted if a UDP is encountered. By default, the frontend emits an error.");

	// Deprecated section
	cmdLine.add("--no-proc", no_proc,
				"Deprecated option which has no effect. The old help description was "
				"\"Disable lowering of processes\"");
	cmdLine.add("--compat-mode", compat_mode,
				"Deprecated option which is effectively always on. The old help description was "
				"\"Be relaxed about the synthesis semantics of some language constructs\"");
	cmdLine.add("--extern-modules", extern_modules,
				"Deprecated option which is effectively always on. The old help description was "
				"\"Import as an instantiable blackbox any module which was previously "
				"loaded into the current design with a Yosys command; this allows composing "
				"hierarchy of SystemVerilog and non-SystemVerilog modules\"");
}

namespace ast = slang::ast;
namespace parsing = slang::parsing;

};

namespace slang_frontend {

#ifndef SLANG_NO_YOSYS
static std::string rtlil_id(const std::string_view &view)
{
	return RTLIL::escape_id(std::string(view));
}
#endif

uint64_t bitstream_member_offset(const ast::FieldSymbol &member)
{
	const ast::Symbol &parent = member.getParentScope()->asSymbol();
	ast_invariant(member, ast::Type::isKind(parent.kind));

	uint64_t bit_offset = member.bitOffset;
	
	const ast::Type &symbol = parent.as<ast::Type>();	
	// Slang stores `FieldSymbol::bitOffset` MSB-first inside unpacked structs, while
	// Yosys works with bitstream-serialization order (LSB-first). This helper
	// mirrors Slang's offset so every caller sees the physical bit index actually
	// used when flattening into a bitstream.
	if (symbol.isUnpackedStruct()) {
		const auto &unpacked = symbol.as<ast::UnpackedStructType>();
		ast_invariant(member, unpacked.bitstreamWidth == unpacked.selectableWidth);
		bit_offset = unpacked.bitstreamWidth - member.bitOffset
				 - member.getType().getBitstreamWidth();
	}
	return bit_offset;
}

const std::string module_type_id(const ast::InstanceBodySymbol &sym)
{
	ast_invariant(sym, sym.parentInstance && sym.parentInstance->isModule());
	std::string instance = sym.getHierarchicalPath();
	if (instance == sym.name)
		return std::string(sym.name);
	else
		return std::string(sym.name) + "$" + instance;
}

TritVector NetlistContext::convert_svint(const slang::SVInt &svint,
										slang::SourceLocation loc)
{
	std::vector<Trit> bits;
	bits.reserve(svint.getBitWidth());
	for (int i = 0; i < (int) svint.getBitWidth(); i++)
	switch (svint[i].value) {
	case 0: bits.push_back(Trit::S0); break;
	case 1: bits.push_back(Trit::S1); break;
	case slang::logic_t::X_VALUE: bits.push_back(Trit::Sx); break;
	case slang::logic_t::Z_VALUE: {
		add_diag(diag::HighImpedanceUnsupported, loc);
		bits.push_back(Trit::Sx); break;
	}
	}
	return bits;
}

const std::optional<TritVector> NetlistContext::convert_const(const slang::ConstantValue &constval,
															 slang::SourceLocation loc)
{
	if (constval.bad()) {
		// no diagnostic in this case as we assume one has been raised upstream
		return {};
	} else if (constval.isReal()) {
		add_diag(diag::UnsupportedBitConversion, loc) << "real"sv;
		return {};
	} else if (constval.isShortReal()) {
		add_diag(diag::UnsupportedBitConversion, loc) << "shortreal"sv;
		return {};
	} else if (constval.isUnbounded()) {
		add_diag(diag::UnsupportedBitConversion, loc) << "unbounded symbol"sv;
		return {};
	} else if (constval.isMap()) {
		add_diag(diag::UnsupportedBitConversion, loc) << "map"sv;
		return {};
	} else if (constval.isQueue()) {
		add_diag(diag::UnsupportedBitConversion, loc) << "queue"sv;
		return {};
	} else if (constval.isUnion()) {
		add_diag(diag::UnsupportedBitConversion, loc) << "union"sv;
		return {};
	}

	if (constval.isInteger()) {
		return convert_svint(constval.integer(), loc);
	} else if (constval.isUnpacked()) {
		std::vector<Trit> bits;
		bits.reserve(constval.getBitstreamWidth());

		auto elems = constval.elements();
		for (auto it = elems.rbegin(); it != elems.rend(); it++) {
			if (auto piece = convert_const(*it, loc)) {
				bits.insert(bits.end(), piece->begin(), piece->end());
			} else {
				return {};
			}
		}

		assert_invariant(bits.size() == constval.getBitstreamWidth());
		return bits;
	} else if (constval.isString()) {
		return convert_svint(constval.convertToInt().integer(), loc);
	} else if (constval.isNullHandle()) {
		return {};
	}

	assert_invariant(false && "unreachable");
}

};

#include "memory.h"

namespace slang_frontend {


// extract trigger for side-effect cells like $print, $check
#ifndef SLANG_NO_YOSYS
void ProcessTiming::extract_trigger(NetlistContext &netlist, Yosys::Cell *cell, ir::Net enable)
{
	auto &params = cell->parameters;

	cell->setPort(ID::EN, {netlist.LogicAnd(background_enable, enable)});

	switch (kind) {
	case Implicit: {
		params[ID::TRG_ENABLE] = false;
		params[ID::TRG_WIDTH] = 0;
		params[ID::TRG_POLARITY] = {};
		cell->setPort(ID::TRG, {});
		break;
	}
	case EdgeTriggered: {
		params[ID::TRG_ENABLE] = true;
		params[ID::TRG_WIDTH] = triggers.size();
		std::vector<RTLIL::State> pol_bits;
		RTLIL::SigSpec trg_signals;
		for (auto trigger : triggers) {
			pol_bits.push_back(trigger.edge_polarity ? RTLIL::S1 : RTLIL::S0);
			trg_signals.append(trigger.signal);
		}
		params[ID::TRG_POLARITY] = RTLIL::Const(pol_bits);
		cell->setPort(ID::TRG, trg_signals);
		break;
	}
	case Initial: {
		params[ID::TRG_ENABLE] = true;
		params[ID::TRG_WIDTH] = 0;
		params[ID::TRG_POLARITY] = {};
		cell->setPort(ID::TRG, {});
		break;
	}
	default:
		assert_invariant(false && "unreachable");
	}
}

// For $check, $print cells
void ProceduralContext::set_effects_trigger(RTLIL::Cell *cell)
{
	ir::Net en = case_enable();
	timing.extract_trigger(netlist, cell, en);
}
#endif // SLANG_NO_YOSYS

bool ValuePattern::is_fully_concrete() const
{
	for (auto &b : bits)
		if (b.is_wildcard())
			return false;
	return true;
}

bool ValuePattern::is_fully_def() const
{
	for (auto &b : bits)
		if (b.is_wildcard() || !is_net_def(b.net))
			return false;
	return true;
}

bool ValuePattern::is_fully_const() const
{
	for (auto &b : bits)
		if (!b.is_wildcard() && !is_net_const(b.net))
			return false;
	return true;
}

ir::Value ValuePattern::to_value() const
{
	ir::Value v;
	v.reserve(bits.size());
	for (auto &b : bits) {
		assert_invariant(!b.is_wildcard());
		v.append(b.net);
	}
	return v;
}

ir::Net matches_pattern(NetlistContext &netlist, const ValuePattern &pattern, ir::Value &value)
{
	ir::Value sig, filtered_pat;
	sig.reserve(value.width());
	filtered_pat.reserve(value.width());
	for (uint64_t i = 0; i < pattern.size(); i++) {
		if (pattern.bits[i].is_wildcard())
			continue;
		sig.append(value[i]);
		filtered_pat.append(pattern.bits[i].net);
	}
	return sig.empty() ? Trit::S1 : netlist.Eq(sig, filtered_pat);	
}

// TODO: revisit against the spec
ir::Value inside_comparison(EvalContext &eval, ir::Value left,
								const ast::Expression &expr)
{
	require(expr, !expr.type->isUnpackedArray());

	if (expr.kind == ast::ExpressionKind::ValueRange) {
		const auto& vexpr = expr.as<ast::ValueRangeExpression>();
		require(expr, vexpr.rangeKind == ast::ValueRangeKind::Simple);
		ast_invariant(expr, vexpr.left().type->isMatching(*vexpr.right().type));
		// One statement each, as the evaluation order of function arguments is unspecified
		ir::Net lower = eval.netlist.Ge(left, eval(vexpr.left()), vexpr.left().type->isSigned());
		ir::Net upper = eval.netlist.Le(left, eval(vexpr.right()), vexpr.right().type->isSigned());
		return eval.netlist.LogicAnd(lower, upper);
	} else {
		if (expr.type->isIntegral()) {
			auto const_result = expr.eval(eval.const_);
			require(expr, (bool) const_result);
			ast_invariant(expr, const_result.isInteger());
			auto pat = svint_to_pattern(eval.netlist, const_result.integer(), /* match_x= */ true,
								/* match_z= */ true, expr.sourceRange.start());
			assert_invariant(pat.size() == left.size());
			return matches_pattern(eval.netlist, pat, left);
		} else {
			ir::Value expr_signal = eval(expr);
			ast_invariant(expr, expr_signal.size() == left.size());
			return eval.netlist.Eq(left, expr_signal);
		}
	}
}

slang::SourceRange statement_range(const ast::Statement &statement)
{
	if (statement.syntax)
		return statement.syntax->sourceRange();
	return statement.sourceRange;
}

slang::SourceRange name_range(const ast::Symbol &symbol)
{
	return {symbol.location, symbol.location + symbol.name.size()};
}

bool NetlistContext::is_inferred_memory(const ast::Symbol &symbol)
{
	return detected_memories.count(&symbol);
}

bool NetlistContext::is_inferred_memory(const ast::Expression &expr)
{
	return ast::ValueExpressionBase::isKind(expr.kind) &&
			is_inferred_memory(expr.as<ast::ValueExpressionBase>().symbol);
}

const ast::InstanceBodySymbol &get_instance_body(SynthesisSettings &settings, const ast::InstanceSymbol &instance)
{
	if (!settings.disable_instance_caching && instance.getCanonicalBody())
		return *instance.getCanonicalBody();
	else
		return instance.body;
}

void ProceduralState::set(VariableBits lhs, ir::Value value)
{
	assert_invariant(lhs.bitwidth() == (uint64_t)value.size());

	for (uint64_t i = 0; i < lhs.bitwidth(); i++)
		visible_assignments.set(lhs[i], value[i]);
}

ir::Value ProceduralState::evaluate(NetlistContext &netlist, VariableBits vbits)
{
	if (known_unreachable())
		return ir::Net(Trit::Sx).repeat(vbits.bitwidth());

	ir::Value ret;
	for (auto vbit : vbits) {
		if (vbit.variable.kind == Variable::Dummy) {
			ret.append(Trit::Sx);
		} else if (const ir::Net *found = visible_assignments.find(vbit)) {
			ret.append(*found);
		} else {
			assert_invariant(vbit.variable.kind == Variable::Static);
			ret.append(netlist.wire(*vbit.variable.get_symbol())[(int)vbit.offset]);
		}
	}
	return ret;
}

ir::Value ProceduralState::evaluate(NetlistContext &netlist, VariableChunk vchunk)
{
	if (known_unreachable())
		return ir::Net(Trit::Sx).repeat(vchunk.bitwidth());

	ir::Value ret;
	for (uint64_t i = 0; i < vchunk.bitwidth(); i++) {
		if (vchunk.variable.kind == Variable::Dummy) {
			ret.append(Trit::Sx);
		} else if (const ir::Net *found = visible_assignments.find(vchunk[i])) {
			ret.append(*found);
		} else {
			assert_invariant(vchunk.variable.kind == Variable::Static);
			ret.append(netlist.wire(*vchunk.variable.get_symbol())[(int)(vchunk.base + i)]);
		}
	}
	return ret;
}

int EvalContext::find_nest_level(const ast::Scope *scope)
{
	const ast::Scope *upper_scope = scope;

	while (upper_scope && !scope_nest_level.count(upper_scope))
		upper_scope = upper_scope->asSymbol().getParentScope();

	ast_invariant(scope->asSymbol(), upper_scope != nullptr);
	return scope_nest_level.at(upper_scope);
}

Variable EvalContext::variable(const ast::ValueSymbol &symbol)
{
	if (ast::VariableSymbol::isKind(symbol.kind) &&
			symbol.as<ast::VariableSymbol>().lifetime == ast::VariableLifetime::Automatic) {
		return netlist.variables.from_symbol(&symbol, find_nest_level(symbol.getParentScope()));
	} else {
		return netlist.variables.from_symbol(&symbol);
	}
}

template <typename Vector>
Vector extract_struct_field(Vector value, const ast::MemberAccessExpression &expr)
{
	require(expr, expr.member.kind == ast::SymbolKind::Field);
	const auto &member = expr.member.as<ast::FieldSymbol>();
	require(expr, member.randMode == ast::RandMode::None);
	uint64_t bit_offset = bitstream_member_offset(member);
	return value.extract(bit_offset,
		expr.type->getBitstreamWidth());
}

VariableBits EvalContext::lhs(const ast::Expression &expr, bool silent)
{
	ast_invariant(expr, expr.kind != ast::ExpressionKind::Streaming);

	auto analyzed_lvalue = LValue::analyze(*this, expr, silent);
	if (!analyzed_lvalue) {
		// Return dummy, diagnostic has been issued in analyze
		// if `silent` is not true
		return netlist.variables.dummy(expr.type->getBitstreamWidth());
	}

	if (!analyzed_lvalue->is_static()) {
		if (!silent) {
			netlist.add_diag(diag::UnsupportedLhs, expr.sourceRange);
		}
		return netlist.variables.dummy(expr.type->getBitstreamWidth());
	}

	VariableBits ret = analyzed_lvalue->evaluate_vbits();
	assert_invariant(ret.bitwidth() == expr.type->getBitstreamWidth());
	return ret;
}

void NetlistContext::register_driven(const VariableBits &vbits)
{
	for (auto bit : vbits)
		driven_variables.set(bit, true);
}

void NetlistContext::register_driven(const ast::Symbol &symbol)
{
	register_driven(variables.from_symbol(&symbol.as<ast::ValueSymbol>()));
}

void NetlistContext::add_continuous_driver(VariableBits lhs, ir::Value rhs)
{
	VariableBits cl;
	ir::Value cr;

	for (auto [base, size, chunk] : lhs.chunk_spans()) {
		if (chunk.variable.is_special_net()) {
			for (uint64_t i = 0; i < size; i++) {
				special_net_drivers[chunk[i]].append(rhs[(int)(base + i)]);
			}
		} else if (chunk.variable.kind == Variable::Static &&
				chunk.variable.get_symbol() &&
				is_deferred_symbol(*chunk.variable.get_symbol()) &&
				!wire_cache.count(chunk.variable.get_symbol())) {
			register_driven(VariableBits(chunk));
			ir::Value span_rhs = rhs.extract((int)base, (int)size);
			emit_or_defer_driver(chunk, nullptr,
					[this, span_rhs = std::move(span_rhs)](ir::Value target) mutable {
						connect(target, std::move(span_rhs));
					});
		} else {
			cl.append(chunk);
			cr.append(rhs.extract((int)base, (int)size));
		}
	}

	if (!cl.empty()) {
		register_driven(cl);
		connect(convert_static(cl), cr);
	}
}

ir::Value EvalContext::connection_lhs(ast::AssignmentExpression const &assign)
{
	ast_invariant(assign, !assign.timingControl);
	const ast::Expression *rexpr = &assign.right();

	if (ast::SimpleAssignmentPatternExpression::isKind(assign.left().kind)) {
		auto &pattern_lexpr = assign.left().as<ast::SimpleAssignmentPatternExpression>();
		ir::Value link;
		auto els = pattern_lexpr.elements();
		for (auto it = els.rbegin(); it != els.rend(); it++) {
			ast_invariant(**it, (*it)->kind == ast::ExpressionKind::Assignment);
			auto &inner_assign = (*it)->as<ast::AssignmentExpression>();
			link.append(connection_lhs(inner_assign));
		}
		return link;
	}

	VariableBits vbits = lhs(assign.left());
	if (rexpr->kind == ast::ExpressionKind::EmptyArgument &&
			!vbits.has_special_nets()) {
		// early path
		netlist.register_driven(vbits);
		return netlist.convert_static(vbits);
	}

	while (rexpr->kind == ast::ExpressionKind::Conversion)
		rexpr = &rexpr->as<ast::ConversionExpression>().operand();
	ast_invariant(assign, rexpr->kind == ast::ExpressionKind::EmptyArgument);
	ast_invariant(assign, rexpr->type->isBitstreamType());

	ir::Value link = netlist.add_placeholder_signal(
								rexpr->type->getBitstreamWidth());
	netlist.add_continuous_driver(vbits,
			apply_nested_conversion(assign.right(), link));
	return link;
}

VariableBits EvalContext::streaming_lhs(ast::StreamingConcatenationExpression const &expr)
{
	require(expr, expr.isFixedSize());
	VariableBits cat;

	for (auto stream : expr.streams()) {
		require(*stream.operand, !stream.withExpr);
		auto& op = *stream.operand;
		VariableBits item;

		if (op.kind == ast::ExpressionKind::Streaming)
			item = streaming_lhs(op.as<ast::StreamingConcatenationExpression>());
		else
			item = lhs(*stream.operand);

		cat = {cat, item};
	}

	require(expr, expr.getSliceSize() <= std::numeric_limits<int>::max());
	int slice = expr.getSliceSize();
	if (slice == 0) {
		return cat;
	} else {
		VariableBits reorder;
		for (uint64_t i = 0; i < cat.bitwidth(); i += slice)
			reorder = {reorder, cat.extract(i, std::min((uint64_t)slice, cat.bitwidth() - i))};
		return reorder;
	}
}

ir::Value EvalContext::streaming(ast::StreamingConcatenationExpression const &expr)
{
	require(expr, expr.isFixedSize());
	ir::Value cat;
	std::vector<ir::Value> parts;

	auto streams = expr.streams();
	parts.reserve(streams.size());
	for (auto stream : streams) {
		require(*stream.operand, !stream.withExpr);
		auto& op = *stream.operand;
		ir::Value item;

		if (op.kind == ast::ExpressionKind::Streaming)
			item = streaming(op.as<ast::StreamingConcatenationExpression>());
		else
			item = (*this)(*stream.operand);

		parts.push_back(item);
	}

	// SigSpec appends LSB-first; streams were evaluated left-to-right above,
	// so append them in reverse to preserve SystemVerilog ordering.
	for (auto part_it = parts.rbegin(); part_it != parts.rend(); ++part_it)
		cat.append(*part_it);

	require(expr, expr.getSliceSize() <= std::numeric_limits<int>::max());
	uint64_t slice = expr.getSliceSize();
	if (slice == 0) {
		return cat;
	} else {
		ir::Value reorder;
		std::vector<ir::Value> slices;
		for (uint64_t i = 0; i < cat.size(); i += slice)
			slices.push_back(cat.extract(i, std::min(slice, cat.size() - i)));
		// Slice extraction also walks LSB-first, so rebuild in reverse order.
		for (auto part_it = slices.rbegin(); part_it != slices.rend(); ++part_it)
			reorder.append(*part_it);
		return reorder;
	}
}

ir::Value EvalContext::apply_conversion(const ast::ConversionExpression &conv, ir::Value op)
{
	const ast::Type &from = conv.operand().type->getCanonicalType();
	const ast::Type &to = conv.type->getCanonicalType();

	assert_invariant(op.size() == from.getBitstreamWidth());

	if (from.isIntegral() && to.isIntegral()) {
		bool sign_extend = (conv.conversionKind == ast::ConversionKind::Propagated)
								? to.isSigned() : from.isSigned();
		op.extend_u0((int) to.getBitWidth(), sign_extend);
		return op;
	} else if (from.isBitstreamType() && to.isBitstreamType()) {
		require(conv, from.getBitstreamWidth() == to.getBitstreamWidth());
		return op;
	} else {
		unimplemented(conv);
	}
}

ir::Value EvalContext::apply_nested_conversion(const ast::Expression &expr, ir::Value op)
{
	if (expr.kind == ast::ExpressionKind::EmptyArgument) {
		return op;
	} else if (expr.kind == ast::ExpressionKind::Conversion) {
		auto &conv = expr.as<ast::ConversionExpression>();
		ir::Value value = apply_nested_conversion(conv.operand(), op);
		return apply_conversion(conv, value);
	} else {
		assert_invariant(false && "unreachable");
	}
}

// Returns false (having already emitted a diagnostic) if `call` is not being
// evaluated inside a procedural block with a single, explicit clock edge
static bool require_single_clock_context(EvalContext &eval, const ast::CallExpression &call)
{
	NetlistContext &netlist = eval.netlist;
	ProceduralContext *procedural = eval.procedural;

	if (procedural == nullptr || procedural->timing.kind == ProcessTiming::Implicit
			|| procedural->timing.triggers.size() != 1 || !procedural->timing_matches_process) {
		netlist.add_diag(diag::SystemFunctionRequireClockedBlock, call.sourceRange) << call.getSubroutineName();
		return false;
	}
	return true;
}

static ir::Value delay_by_one_cycle(EvalContext &eval, ir::Value value, std::string_view name_hint)
{
	NetlistContext &netlist = eval.netlist;
	ProceduralContext *procedural = eval.procedural;
	auto &trigger = procedural->timing.triggers[0];

	ir::Value delayed = netlist.add_placeholder_signal(value.size(), name_hint);
	netlist.add_dffe(netlist.backend->new_id("past"),
		trigger.signal,
		procedural->timing.background_enable,
		value,
		delayed,
		trigger.edge_polarity,
		true);
	return delayed;
}

ir::Value handle_past(EvalContext &eval, const ast::CallExpression &call)
{
	NetlistContext &netlist = eval.netlist;

	// $past(expr) - returns the value of expr from the previous clock cycle
	// $past(expr, num_cycles) - returns the value from num_cycles ago
	// Note: Full signature is $past(expr, num_ticks, gating_expr, clocking_event) but we only support first 2 args
	if (call.arguments().size() > 2) {
		netlist.add_diag(diag::PastGatingClockingUnsupported, call.sourceRange);
		return ir::Net(Trit::Sx).repeat(call.type->getBitstreamWidth());
	}
	if (!require_single_clock_context(eval, call))
		return ir::Net(Trit::Sx).repeat(call.type->getBitstreamWidth());

	// Check num_cycles if specified (2nd argument)
	int num_cycles = 1;
	if (call.arguments().size() >= 2) {
		auto cycles_result = call.arguments()[1]->eval(eval.const_);
		ast_invariant(call, cycles_result.isInteger());
		auto cycles_int = cycles_result.integer().as<int>();
		num_cycles = cycles_int.value();
	}

	auto arg = call.arguments()[0];
	ir::Value current_val = eval(*arg);

	// Create a chain of DFFs for num_cycles delay
	ir::Value prev_val = current_val;
	for (int i = 0; i < num_cycles; i++)
		prev_val = delay_by_one_cycle(eval, prev_val, "$past");

	return prev_val;
}

enum class SampledValueFunc { Rose, Fell, Stable, Changed };

// IEEE 1800-2017 16.9.3 $rose and $fell look only at the LSB while $stable and $changed compare the whole value.
ir::Value handle_sampled_value_func(EvalContext &eval, const ast::CallExpression &call, SampledValueFunc kind)
{
	NetlistContext &netlist = eval.netlist;

	// We don't support the optional clocking_event (2nd) argument
	if (call.arguments().size() > 1) {
		netlist.add_diag(diag::PastGatingClockingUnsupported, call.sourceRange) << call.getSubroutineName();
		return ir::Net(Trit::Sx).repeat(call.type->getBitstreamWidth());
	}
	if (!require_single_clock_context(eval, call))
		return ir::Net(Trit::Sx).repeat(call.type->getBitstreamWidth());

	auto arg = call.arguments()[0];
	ir::Value current_val = eval(*arg);
	ir::Value past_val = delay_by_one_cycle(eval, current_val, "$past");

	switch (kind) {
	case SampledValueFunc::Stable:
		return netlist.Eq(current_val, past_val);
	case SampledValueFunc::Changed:
		return netlist.LogicNot(netlist.Eq(current_val, past_val));
	case SampledValueFunc::Rose:
		// $rose: the LSB changed to 1, i.e. it is 1 now and was not 1 before
		// (0, x or z). Case (in)equality is used so that x/z counts as "not
		// 1" instead of making the result unknown (IEEE 1800-2017 16.9.3).
		{
			ir::Value past_is_one = netlist.Biop(
					ast::BinaryOperator::CaseEquality,
					ir::Value(past_val[0]), ir::Value(ir::Net(Trit::S1)), false, false, 1);
			ir::Value current_is_one = netlist.Biop(
					ast::BinaryOperator::CaseEquality,
					ir::Value(current_val[0]), ir::Value(ir::Net(Trit::S1)), false, false, 1);
			return netlist.LogicAnd(netlist.LogicNot(past_is_one), current_is_one);
		}
	case SampledValueFunc::Fell:
		// $fell: the LSB changed to 0, i.e. it is 0 now and was not 0 before
		// (1, x or z).
		{
			ir::Value past_is_zero = netlist.Biop(
					ast::BinaryOperator::CaseEquality,
					ir::Value(past_val[0]), ir::Value(ir::Net(Trit::S0)), false, false, 1);
			ir::Value current_is_zero = netlist.Biop(
					ast::BinaryOperator::CaseEquality,
					ir::Value(current_val[0]), ir::Value(ir::Net(Trit::S0)), false, false, 1);
			return netlist.LogicAnd(netlist.LogicNot(past_is_zero), current_is_zero);
		}
	default:
		assert_invariant(false && "unreachable");
	}
}

static const TritVector reverse_data(TritVector &orig, int width)
{
	std::vector<Trit> bits;
	assert_invariant(orig.size() % width == 0);
	bits.reserve(orig.size());
	for (int i = orig.size() - width; i >= 0; i -= width)
		bits.insert(bits.end(), orig.begin() + i, orig.begin() + i + width);
	return bits;
}

/*
 * The following two functions contain parts adapted from Yosys
 * Copyright (C) 2012  Claire Xenia Wolf <claire@yosyshq.com>
 * Licensed under the ISC License
 */
int str_to_state_vect(std::vector<Trit> &data, const char *str, uint64_t mem_width, bool is_hex)
{
	// All digits in string (MSB at index 0)
	std::vector<uint8_t> digits;
	std::vector<Trit> data_word;
	data_word.reserve(mem_width);

	while (*str) {
		if ('0' <= *str && *str <= '9')
			digits.push_back(*str - '0');
		else if ('a' <= *str && *str <= 'f')
			digits.push_back(10 + *str - 'a');
		else if ('A' <= *str && *str <= 'F')
			digits.push_back(10 + *str - 'A');
		else if(*str == 'x' || *str == 'X')
			digits.push_back(0xf0);
		else if (*str == 'z' || *str == 'Z')
			digits.push_back(0xf1);
		str++;
	}

	// Either hex or binary for readmem[h/b]
	int base = is_hex ? 16 : 2;
	int bits_per_digit = is_hex ? 4 : 1;
	
	for (auto it = digits.rbegin(), e = digits.rend(); it != e; it++) {
		if (*it > (base-1) && *it < 0xf0)
			return 1;

		for (int i = 0; i < bits_per_digit; i++) {
			int bitmask = 1 << i;
			if (*it == 0xf0)
				data_word.push_back(Trit::Sx);
			else if (*it == 0xf1)
				data_word.push_back(Trit::Sx);
			else
				data_word.push_back((*it & bitmask) ? Trit::S1 : Trit::S0);
		}
	}

	Trit msb = data_word.empty() ? Trit::S0 : data_word.back();

	// Truncate/expand word to memory width
	if (msb == Trit::S0 || msb == Trit::S1)
		data_word.resize(mem_width, Trit::S0);
	else
		data_word.resize(mem_width, msb);

	data.insert(data.end(), data_word.begin(), data_word.end());
	return 0;
}

// clang-format on
void handle_readmem(ProceduralContext &context, const ast::CallExpression &call)
{
	NetlistContext &netlist = context.netlist;
	std::string mem_filename;

	auto filename_arg = call.arguments()[0];
	auto filename_result = filename_arg->eval(context.eval.const_);
	if (filename_result.bad()) {
		netlist.add_diag(diag::ErrorNonconstantArgument, filename_arg->sourceRange);
		return;
	}

	if (!filename_arg->isImplicitString()) {
		auto &diag = netlist.add_diag(diag::ArgumentTypeUnsupported, filename_arg->sourceRange);
		diag << filename_arg->type->toString();
		return;
	} else {
		auto constval = filename_result.convertToStr();
		mem_filename = constval.str();
	}

	std::ifstream f;
	f.open(mem_filename);

	// Try to find memory file relative to the source file containing readmem
	if (f.fail()) {
		slang::SourceLocation loc = call.sourceRange.start();
		slang::BufferID buf_id = loc.buffer();
		auto *source_mgr = context.netlist.compilation.getSourceManager();
		std::filesystem::path file_path = source_mgr->getFullPath(buf_id);
		std::string parent_path = file_path.parent_path().string();

		if (!parent_path.empty() &&
				parent_path.back() != std::filesystem::path::preferred_separator)
			parent_path += std::filesystem::path::preferred_separator;

		f.open(parent_path + mem_filename);
	}

	if (f.fail() || mem_filename.size() == 0) {
		auto &diag = netlist.add_diag(diag::ReadmemFileNotFound, filename_arg->sourceRange);
		diag << mem_filename;
		return;
	}

	ast_invariant(call, ast::AssignmentExpression::isKind(call.arguments()[1]->kind));
	auto &assign = call.arguments()[1]->as<ast::AssignmentExpression>();
	auto &target_type = *assign.left().type;

	// Check the second argument matches an allowed target
	if (!target_type.isUnpackedArray() ||
			!ast::EmptyArgumentExpression::isKind(assign.right().kind)) {
		netlist.add_diag(diag::UnsupportedLhs, assign.sourceRange);
		return;
	}

	VariableBits target = context.eval.lhs(assign.left());
	slang::ConstantRange target_range = target_type.getFixedRange();
	int32_t start_addr = target_range.lower();
	int32_t finish_addr = target_range.upper();

	if (call.arguments().size() > 2) {
		auto start_arg = call.arguments()[2];
		auto start_result = start_arg->eval(context.eval.const_);
		// Check that start_addr argument is a constant value
		if (start_result.bad()) {
			netlist.add_diag(diag::ErrorNonconstantArgument, start_arg->sourceRange);
			return;
		}
		ast_invariant(call, start_result.isInteger());
		start_addr = start_result.integer().as<int32_t>().value();
		if (!target_range.containsPoint(start_addr)) {
			auto &diag =
					netlist.add_diag(diag::ReadmemAddressOutsideOfRange, start_arg->sourceRange);
			diag << start_addr;
			return;
		}
	}

	if (call.arguments().size() > 3) {
		auto finish_arg = call.arguments()[3];
		auto finish_result = finish_arg->eval(context.eval.const_);
		// Check that finish_addr argument is a constant value
		if (finish_result.bad()) {
			netlist.add_diag(diag::ErrorNonconstantArgument, finish_arg->sourceRange);
			return;
		}
		ast_invariant(call, finish_result.isInteger());
		finish_addr = finish_result.integer().as<int32_t>().value();
		if (!target_range.containsPoint(finish_addr)) {
			auto &diag =
					netlist.add_diag(diag::ReadmemAddressOutsideOfRange, finish_arg->sourceRange);
			diag << finish_addr;
			return;
		}
	}

	std::vector<Trit> data;
	uint64_t word_size = target_type.getArrayElementType()->getBitstreamWidth();
	bool in_comment = false;
	bool no_jumps = true;
	int num_words = 0;
	int increment = start_addr < finish_addr ? 1 : -1;
	int32_t cursor = start_addr;
	int32_t data_first_address = start_addr;

	slang::ConstantRange command_range(start_addr, finish_addr);

	auto flush_data = [&]() {
		TritVector const_(data);
		assert(const_.size() % word_size == 0);

		bool needs_reversal = (increment == -1 && target_range.isDescending()) ||
							  (increment == 1 && !target_range.isDescending());

		int nwords = const_.size() / word_size;
		// HDL address corresponding to the base of const_ after reversal
		int32_t hdl_base =
				needs_reversal ? data_first_address + (nwords - 1) * increment : data_first_address;

		uint32_t base = target_range.isDescending() ? hdl_base - target_range.right
													: target_range.right - hdl_base;

		context.do_simple_assign(call.sourceRange,
				target.extract(((uint64_t)base) * word_size, const_.size()),
				needs_reversal ? reverse_data(const_, word_size) : const_,
				/* blocking= */ true);
		data.clear();
	};

	while (!f.eof()) {
		std::string line, token;
		std::getline(f, line);

		// Remove multiline comments
		for (size_t i = 0; i < line.size(); i++) {
			if (in_comment && line.compare(i, 2, "*/") == 0) {
				line[i] = ' ';
				line[i + 1] = ' ';
				in_comment = false;
				continue;
			}
			if (!in_comment && line.compare(i, 2, "/*") == 0) {
				in_comment = true;
			}
			if (in_comment)
				line[i] = ' ';
		}

		std::istringstream iss(line);
		while (iss >> token) {
			if (token.compare(0, 2, "//") == 0)
				break;

			if (token[0] == '@') {
				token = token.substr(1);
				const char *nptr = token.c_str();
				char *endptr;
				int32_t next_addr = strtol(nptr, &endptr, 16);
				if (!*nptr || *endptr) {
					auto &diag = netlist.add_diag(diag::ReadmemInvalidAddress, call.sourceRange);
					diag << std::string(nptr) << mem_filename;
					return;
				}

				if (!command_range.containsPoint(next_addr)) {
					auto &diag =
							netlist.add_diag(diag::ReadmemAddressOutsideOfRange, call.sourceRange);
					diag << token;
					return;
				}

				// Flush data before jumping to the next address
				if (next_addr != cursor) {
					if (!data.empty())
						flush_data();
					cursor = next_addr;
					data_first_address = next_addr;
				}
				no_jumps = false;
				continue;
			}

			int res = str_to_state_vect(
					data, token.c_str(), word_size, call.getSubroutineName() == "$readmemh");
			if (res != 0) {
				// Can only occur when digit is greater than 1 for $readmemb
				auto &diag = netlist.add_diag(diag::ReadmemBadBinaryDigit, call.sourceRange);
				diag << mem_filename;
				return;
			}
			num_words++;

			if ((cursor == finish_addr) || (increment > 0 && cursor > finish_addr) ||
					(increment < 0 && cursor < finish_addr)) {
				break;
			}

			cursor += increment;
		}
	}

	if (!data.empty())
		flush_data();

	if (call.arguments().size() == 4 && no_jumps &&
			num_words != std::abs(finish_addr - start_addr) + 1) {
		auto &diag = netlist.add_diag(diag::ReadmemWordsRangeMismatch, call.sourceRange);
		diag << mem_filename;
	}
}
// clang-format off

void handle_display([[maybe_unused]] ProceduralContext &context, [[maybe_unused]] const ast::CallExpression &call)
{
#ifndef SLANG_NO_YOSYS
	NetlistContext &netlist = context.netlist;
	auto cell = netlist.backend->canvas->addCell(netlist.backend->new_id(), ID($print));
	transfer_attrs(context.netlist, call, cell);
	context.set_effects_trigger(cell);
	cell->parameters[ID::PRIORITY] = --context.effects_priority;
	std::vector<Yosys::VerilogFmtArg> fmt_args;
	for (auto arg : call.arguments()) {
		assert_invariant(arg);
		Yosys::VerilogFmtArg fmt_arg = {};
		// TODO: location info in fmt_arg
		switch (arg->kind) {
		case ast::ExpressionKind::StringLiteral:
			fmt_arg.type = Yosys::VerilogFmtArg::STRING;
			fmt_arg.str = std::string{arg->as<ast::StringLiteral>().getValue()};
			fmt_arg.sig = {};
			break;
		case ast::ExpressionKind::Call:
			if (arg->as<ast::CallExpression>().getSubroutineName() == "$time") {
				fmt_arg.type = Yosys::VerilogFmtArg::TIME;
				break;
			} else if (arg->as<ast::CallExpression>().getSubroutineName() == "$realtime") {
				fmt_arg.type = Yosys::VerilogFmtArg::TIME;
				fmt_arg.realtime = true;
				break;
			} else {
				[[fallthrough]];
			}
		default:
			fmt_arg.type = Yosys::VerilogFmtArg::INTEGER;
			fmt_arg.sig = context.eval(*arg);
			fmt_arg.signed_ = arg->type->isSigned();
			break;
		}
		fmt_args.push_back(fmt_arg);

	}
	Yosys::Fmt fmt = {};
	// TODO: insert the actual module name
	fmt.parse_verilog(fmt_args, /* sformat_like */ false, /* default_base */ 10,
					  std::string{call.getSubroutineName()}, netlist.backend->canvas->name);
	if (call.getSubroutineName() == "$display")
		fmt.append_literal("\n");
	fmt.emit_rtlil(cell);
#endif
}

ir::Value EvalContext::sva(ast::Expression const &expr)
{
	bool in_sva_expression_save = in_sva_expression;
	in_sva_expression = true;
	auto ret = (*this)(expr);
	in_sva_expression = in_sva_expression_save;
	return ret;
}

ir::Value EvalContext::operator()(ast::Expression const &expr)
{
	if (expr.bad()) {
		// We are expecting a well-formed AST with no bad nodes if slang's elaboration
		// went through not having raised any errors. If this assumption is broken, abort.
		ast_unreachable(expr);
	}

	ir::Value ret;
	size_t repl_count;

	AttributeGuard guard(netlist);
	transfer_attrs(netlist, expr, guard);

	// TODO: Interconnect (untyped) is unimplemented, waiting on slang width resolution
	if (expr.type->isUntypedType())
		unimplemented(expr);

	ast_invariant(expr, expr.kind != ast::ExpressionKind::Streaming);
	if (!(expr.type->isFixedSize() || expr.type->isVoid())) {
		auto &diag = netlist.add_diag(diag::FixedSizeRequired, expr.sourceRange);
		diag << expr.type->toString();
		goto error;
	}

	if (/* flag for testing */ !ignore_ast_constants ||
			expr.kind == ast::ExpressionKind::IntegerLiteral ||
			expr.kind == ast::ExpressionKind::RealLiteral ||
			expr.kind == ast::ExpressionKind::UnbasedUnsizedIntegerLiteral ||
			expr.kind == ast::ExpressionKind::NullLiteral ||
			expr.kind == ast::ExpressionKind::StringLiteral) {
		auto const_result = expr.eval(this->const_);
		if (const_result) {
			auto converted = netlist.convert_const(const_result, expr.sourceRange.start());
			if (converted) {
				ret = *converted;
				goto done;
			} else {
				goto error;
			}
		}
	}

	switch (expr.kind) {
	case ast::ExpressionKind::Assignment:
		{
			auto &assign = expr.as<ast::AssignmentExpression>();
			ast_invariant(expr, procedural != nullptr);

			if (assign.timingControl && !netlist.settings.ignore_timing.value_or(false))
				netlist.add_diag(diag::GenericTimingUnsyn, assign.timingControl->sourceRange);

			const ast::Expression *lvalue_save = lvalue;
			lvalue = &assign.left();
			procedural->assign_rvalue(assign, ret = (*this)(assign.right()));

			// TODO: this is a fixup for a specific scenario, we need to
			// check if there isn't some other general handling of return
			// values we should be doing
			if (assign.left().kind == ast::ExpressionKind::Streaming)
				ret = ir::Value();

			lvalue = lvalue_save;
			break;
		}
	case ast::ExpressionKind::Inside:
		{
			auto &inside_expr = expr.as<ast::InsideExpression>();
			ir::Value left = (*this)(inside_expr.left());
			ir::Value hits;
			require(inside_expr, inside_expr.left().type->isIntegral());

			for (auto elem : inside_expr.rangeList())
				hits.append(inside_comparison(*this, left, *elem));

			ret = netlist.ReduceBool(hits);
			ret.extend_u0(expr.type->getBitstreamWidth());
			break;
		}
	case ast::ExpressionKind::HierarchicalValue:
		{
			const ast::ValueSymbol &symbol = expr.as<ast::ValueExpressionBase>().symbol;
			// Parameters are constants; reading one across a preserved module
			// boundary does not require resolving a net in the child instance.
			if (!ast::ParameterSymbol::isKind(symbol.kind)
					&& !netlist.scopes_remap.count(symbol.getParentScope())
					&& !netlist.check_hier_ref(symbol, expr.sourceRange)) {
				goto error;
			}
		}
		[[fallthrough]];
	case ast::ExpressionKind::NamedValue:
		{
			const ast::Symbol &symbol = expr.as<ast::ValueExpressionBase>().symbol;
			if (netlist.is_inferred_memory(symbol)) {
				netlist.add_diag(diag::BadMemoryExpr, expr.sourceRange);
				goto error;
			}

			if (ast::ParameterSymbol::isKind(symbol.kind)) {
				auto &valsym = symbol.as<ast::ValueSymbol>();
				require(valsym, valsym.getInitializer());
				auto exprconst = valsym.getInitializer()->eval(this->const_);
				if (auto converted = netlist.convert_const(exprconst, valsym.location))
					return *converted;
				return ir::Net(Trit::Sx).repeat(expr.type->getBitstreamWidth());
			}

			if (ast::ModportPortSymbol::isKind(symbol.kind) &&
					!netlist.scopes_remap.count(symbol.getParentScope())) {
				auto &modport_port = symbol.as<ast::ModportPortSymbol>();
				ast_invariant(symbol, modport_port.getConnectionExpr() != nullptr);
				return (*this)(*modport_port.getConnectionExpr());
			}

			ast_invariant(symbol, ast::ValueSymbol::isKind(symbol.kind));
			Variable variable1 = variable(symbol.as<ast::ValueSymbol>());
			assert_invariant((bool) variable1);
			if (procedural && (!in_sva_expression || variable1.kind != Variable::Static)) {
				if (procedural->timing.kind == ProcessTiming::Initial && ast::NetSymbol::isKind(symbol.kind)) {
					netlist.add_diag(diag::ReadingNetStateFromInitialBlockUnsupported, expr.sourceRange);
					ret = ir::Net(Trit::Sx).repeat(expr.type->getBitstreamWidth());
					break;
				}
				ret = procedural->substitute_rvalue(variable1);
			} else {
				ret = netlist.convert_static(variable1);
			}
		}
		break;
	case ast::ExpressionKind::UnaryOp:
		{
			const ast::UnaryExpression &unop = expr.as<ast::UnaryExpression>();
			ir::Value left = (*this)(unop.operand());

			using UnOp = ast::UnaryOperator;

			if (unop.op == UnOp::Postincrement || unop.op == UnOp::Preincrement) {
				require(expr, procedural != nullptr);
				ir::Value add1 = netlist.Biop(
						ast::BinaryOperator::Add, left, {Trit::S0, Trit::S1},
						unop.operand().type->isSigned(), unop.operand().type->isSigned(),
						left.size());
				procedural->do_simple_assign(expr.sourceRange,
											 lhs(unop.operand()), add1, true);
				ret = (unop.op == UnOp::Preincrement) ? add1 : left;
				break;
			}

			if (unop.op == UnOp::Postdecrement || unop.op == UnOp::Predecrement) {
				require(expr, procedural != nullptr);
				ir::Value sub1 = netlist.Biop(
						ast::BinaryOperator::Subtract, left, {Trit::S0, Trit::S1},
						unop.operand().type->isSigned(), unop.operand().type->isSigned(),
						left.size());
				procedural->do_simple_assign(expr.sourceRange,
											 lhs(unop.operand()), sub1, true);
				ret = (unop.op == UnOp::Predecrement) ? sub1 : left;
				break;
			}

			ret = netlist.Unop(unop.op, left, unop.operand().type->isSigned(),
							   expr.type->getBitstreamWidth());
		}
		break;
	case ast::ExpressionKind::BinaryOp:
		{
			const ast::BinaryExpression &biop = expr.as<ast::BinaryExpression>();
			ir::Value left = (*this)(biop.left());

			bool invert;
			switch (biop.op) {
			case ast::BinaryOperator::WildcardEquality:
				invert = false;
				if (0) {
			case ast::BinaryOperator::WildcardInequality:
				invert = true;
				}

				{
					auto const_result = biop.right().eval(this->const_);
					if (!const_result || !const_result.isInteger()) {
						netlist.add_diag(diag::NonconstWildcardEq, expr.sourceRange);
						return ir::Net(Trit::Sx).repeat(expr.type->getBitstreamWidth());
					}
					auto pat = svint_to_pattern(netlist, const_result.integer(), true,
												true, biop.right().sourceRange.start());
					return netlist.Unop(
						invert ? ast::UnaryOperator::LogicalNot : ast::UnaryOperator::BitwiseOr,
						matches_pattern(netlist, pat, left),
						false, expr.type->getBitstreamWidth()
					);
				}
			default:
				break;
			}

			ir::Value right = (*this)(biop.right());
			bool a_signed = biop.left().type->isSigned();
			bool b_signed = biop.right().type->isSigned();

			// apply signedness fixups for shift operators
			switch (biop.op) {
			case ast::BinaryOperator::LogicalShiftLeft:
			case ast::BinaryOperator::LogicalShiftRight:
				a_signed = false;
				b_signed = false;
				break;

			case ast::BinaryOperator::ArithmeticShiftLeft:
			case ast::BinaryOperator::ArithmeticShiftRight:
				b_signed = false;
				break;
			default:
				break;
			}

			ret = netlist.Biop(
				biop.op, left, right,
				a_signed, b_signed, expr.type->getBitstreamWidth()
			);
		}
		break;
	case ast::ExpressionKind::Conversion:
		{
			const ast::ConversionExpression &conv = expr.as<ast::ConversionExpression>();
			if (conv.isConstCast) {
				// See IEEE Std 1800-2017 section 16.14.6: the insides of a const cast
				// follow the rules of ordinary procedural evaluation
				bool in_sva_expression_save = in_sva_expression;
				in_sva_expression = false;
				ret = apply_conversion(conv, (*this)(conv.operand()));
				in_sva_expression = in_sva_expression_save;
			} else if (conv.operand().kind != ast::ExpressionKind::Streaming) {
				ret = apply_conversion(conv, (*this)(conv.operand()));
			} else {
				const ast::Type &to = conv.type->getCanonicalType();
				ast_invariant(conv, to.isBitstreamType());

				// evaluate the bitstream
				auto &stream_expr = conv.operand().as<ast::StreamingConcatenationExpression>();
				ir::Value stream = streaming(stream_expr);

				// pad to fit target size
				ast_invariant(conv, stream.size() <= expr.type->getBitstreamWidth());
				ret = {stream, ir::Net(Trit::S0).repeat(expr.type->getBitstreamWidth() - stream.size())};
			}
		}
		break;
	case ast::ExpressionKind::IntegerLiteral:
		{
			const ast::IntegerLiteral &lit = expr.as<ast::IntegerLiteral>();
			ret = netlist.convert_svint(lit.getValue(), expr.sourceRange.start());
		}
		break;
	case ast::ExpressionKind::RangeSelect:
		{
			const ast::RangeSelectExpression &sel = expr.as<ast::RangeSelectExpression>();
			AddressingResolver addr(*this, sel);
			ret = addr.shift_down((*this)(sel.value()), sel.type->getBitstreamWidth());
		}
		break;
	case ast::ExpressionKind::ElementSelect:
		{
			const ast::ElementSelectExpression &elemsel = expr.as<ast::ElementSelectExpression>();

			if (netlist.is_inferred_memory(elemsel.value()) && !in_sva_expression) {
				uint64_t width = elemsel.type->getBitstreamWidth();
				auto memory_symbol = &elemsel.value().as<ast::ValueExpressionBase>().symbol;
				assert_invariant(netlist.emitted_mems.count(memory_symbol));
				ir::Memory *memory = netlist.emitted_mems.at(memory_symbol);
				ret = netlist.add_placeholder_signal(width);
				// TODO: signedness
				ir::Value address = (*this)(elemsel.selector());
				netlist.backend->add_read_port(memory, address, ret);
				break;
			}

			AddressingResolver addr(*this, elemsel);
			ret = addr.mux((*this)(elemsel.value()), elemsel.type->getBitstreamWidth());
		}
		break;
	case ast::ExpressionKind::Concatenation:
		{
			const ast::ConcatenationExpression &concat = expr.as<ast::ConcatenationExpression>();
			auto operands = concat.operands();
			std::vector<ir::Value> parts;
			parts.reserve(operands.size());
			for (auto op : operands)
				parts.push_back((*this)(*op));
			// SigSpec appends LSB-first; operands are evaluated in source order
			// above and appended in reverse to preserve concatenation order.
			for (auto part_it = parts.rbegin(); part_it != parts.rend(); ++part_it)
				ret.append(*part_it);
		}
		break;
	case ast::ExpressionKind::SimpleAssignmentPattern:
	case ast::ExpressionKind::StructuredAssignmentPattern:
		{
			repl_count = 1;

			if (0) {
	case ast::ExpressionKind::ReplicatedAssignmentPattern:
				repl_count = *expr.as<ast::ReplicatedAssignmentPatternExpression>()
								.count().eval(const_).integer().as<size_t>();
			}

			auto &pattern_expr = static_cast<const ast::AssignmentPatternExpressionBase&>(expr);
			auto elements = pattern_expr.elements();

			ret = ir::Value();
			std::vector<ir::Value> parts;
			parts.reserve(elements.size());
			for (auto elem : elements)
				parts.push_back((*this)(*elem));
			// Assignment patterns use the same bit ordering as concatenations.
			for (auto part_it = parts.rbegin(); part_it != parts.rend(); ++part_it)
				ret.append(*part_it);
			ret = ret.repeat(repl_count);
		}
		break;
	case ast::ExpressionKind::ConditionalOp:
		{
			const auto &ternary = expr.as<ast::ConditionalExpression>();

			require(expr, ternary.conditions.size() == 1);
			require(expr, !ternary.conditions[0].pattern);

			// One statement each, as the evaluation order of function arguments is unspecified
			ir::Net cond = netlist.ReduceBool((*this)(*(ternary.conditions[0].expr)));
			ir::Value when_true = (*this)(ternary.left());
			ir::Value when_false = (*this)(ternary.right());
			ret = netlist.Mux(when_false, when_true, cond);
		}
		break;
	case ast::ExpressionKind::Replication:
		{
			const auto &repl = expr.as<ast::ReplicationExpression>();
			auto count = repl.count().eval(const_);
			ast_invariant(expr, count.isInteger());
			int reps = count.integer().as<int>().value(); // TODO: checking int cast
			ir::Value concat = (*this)(repl.concat());
			for (int i = 0; i < reps; i++)
				ret.append(concat);
		}
		break;
	case ast::ExpressionKind::MemberAccess:
		{
			const auto &acc = expr.as<ast::MemberAccessExpression>();
			ret = extract_struct_field((*this)(acc.value()), acc);
		}
		break;
	case ast::ExpressionKind::Call:
		{
			const auto &call = expr.as<ast::CallExpression>();
			if (call.isSystemCall() && (call.getSubroutineName() == "$display"
					|| call.getSubroutineName() == "$write")) {
				require(expr, procedural != nullptr);
				handle_display(*procedural, call);
			} else if (call.isSystemCall()) {
				auto name = call.getSubroutineName();
				if (name == "$countones") {
					require(expr, call.arguments().size() == 1);
					auto arg = call.arguments()[0];
					auto sig = (*this)(*arg);
					ret = netlist.CountOnes(sig, (int)call.type->getBitstreamWidth());
				} else if (name == "$clog2") {
					ast_invariant(expr, call.arguments().size() == 1);
					auto arg = call.arguments()[0];
					auto sig = (*this)(*arg);
					ret = netlist.Clog2(sig, (int)call.type->getBitstreamWidth());
				} else if (name == "$onehot") {
					ast_invariant(expr, call.arguments().size() == 1);
					auto arg = call.arguments()[0];
					auto sig = (*this)(*arg);
					ret = netlist.OneHot(sig, (int)call.type->getBitstreamWidth());
				} else if (name == "$onehot0") {
					ast_invariant(expr, call.arguments().size() == 1);
					auto arg = call.arguments()[0];
					auto sig = (*this)(*arg);
					ret = netlist.OneHot0(sig, (int)call.type->getBitstreamWidth());
				} else if (name == "$bits") {
					ast_invariant(expr, call.arguments().size() == 1);
					uint64_t bits = call.arguments()[0]->type->getBitstreamWidth();
					ret = netlist.convert_svint(
							slang::SVInt((int)call.type->getBitstreamWidth(), bits,
										 call.type->isSigned()),
							expr.sourceRange.start());
				} else if (name == "$past") {
					ret = handle_past(*this, call);
				} else if (name == "$rose") {
					ret = handle_sampled_value_func(*this, call, SampledValueFunc::Rose);
				} else if (name == "$fell") {
					ret = handle_sampled_value_func(*this, call, SampledValueFunc::Fell);
				} else if (name == "$stable") {
					ret = handle_sampled_value_func(*this, call, SampledValueFunc::Stable);
				} else if (name == "$changed") {
					ret = handle_sampled_value_func(*this, call, SampledValueFunc::Changed);
				} else if (name == "$signed" || name == "$unsigned") {
					require(expr, call.arguments().size() == 1);
					ret = (*this)(*call.arguments()[0]);
				} else if (name == "$readmemb" || name == "$readmemh") {
					require(expr, !(call.arguments().size() < 2 || call.arguments().size() > 4));
					handle_readmem(*procedural, call);
				} else {
					auto &d = netlist.add_diag(diag::UnsupportedSystemTask, expr.sourceRange);
					d << name;
					if (procedural && procedural->timing.kind == ProcessTiming::Initial)
						d.addNote(diag::NoteIgnoreInitial, expr.sourceRange.start());
					goto error;
				}
			} else {
				const auto &subr = *std::get<0>(call.subroutine);
				if (procedural) {
					ret = StatementExecutor(*procedural).handle_call(call);
				} else {
					require(subr, subr.subroutineKind == ast::SubroutineKind::Function);
					ProceduralContext context(netlist, ProcessTiming::implicit);
					StatementExecutor visitor(context);
					visitor.eval.ignore_ast_constants = ignore_ast_constants;
					ret = visitor.handle_call(call);
				}
			}
		}
		break;
	case ast::ExpressionKind::LValueReference:
		ast_invariant(expr, lvalue != nullptr);
		ret = (*this)(*lvalue);
		break;
	default:
		netlist.add_diag(diag::LangFeatureUnsupported, expr.sourceRange);
		goto error;
	}

	if (0) {
error:
	ret = ir::Net(Trit::Sx).repeat(expr.type->getBitstreamWidth());
	}

done:
	ast_invariant(expr, ret.width() == expr.type->getBitstreamWidth());
	return ret;
}

ir::Value EvalContext::eval_signed(ast::Expression const &expr)
{
	assert_invariant(expr.type);

	if (expr.type->isNumeric() && !expr.type->isSigned())
		return {ir::Net(Trit::S0), (*this)(expr)};
	else
		return (*this)(expr);
}

EvalContext::EvalContext(NetlistContext &netlist)
	: netlist(netlist), procedural(nullptr),
	  const_(ast::ASTContext(netlist.compilation.getRoot(), ast::LookupLocation::max))
{
}

EvalContext::EvalContext(ProceduralContext &procedural)
	: netlist(procedural.netlist), procedural(&procedural),
	  const_(ast::ASTContext(netlist.compilation.getRoot(), ast::LookupLocation::max))
{
}

// Helper for visiting the elements of a connected interface array
// and assigning them generated names
template <typename Func> void visit_interface_elements(const ast::PortConnection *conn, Func &&visit_fn)
{
	assert(conn->getIfaceConn().second != nullptr);
	const ast::Symbol &if_instance = *conn->getIfaceConn().first;
	const ast::ModportSymbol &ref_modport = *conn->getIfaceConn().second;
	ast_invariant(if_instance, ast::InstanceArraySymbol::isKind(if_instance.kind) ||
					ast::InstanceSymbol::isKind(if_instance.kind));

	std::span<const slang::ConstantRange> array_range;
	if (ast::InstanceArraySymbol::isKind(if_instance.kind)) {
		auto range1 = conn->port.as<ast::InterfacePortSymbol>().getDeclaredRange();
		ast_invariant(conn->port, range1.has_value());
		array_range = range1.value();
	}

	std::string hierpath_suffix = "";
	int array_level = 0;
	if_instance.visit(ast::makeVisitor(
		[&](auto &visitor, const ast::InstanceArraySymbol &symbol) {
			// Mock instance array symbols made up by slang don't contain
			// the instances as members, but they do contain them as elements
			std::string save = hierpath_suffix;
			int i = 0;
			for (auto &elem : symbol.elements) {
				auto dim = array_range[array_level];
				int hdl_index = dim.lower() + i;
				i++;
				hierpath_suffix += "[" + std::to_string(hdl_index) + "]";
				array_level++;
				elem->visit(visitor);
				array_level--;
				hierpath_suffix = save;
			}
		},
		[&](auto &, const ast::ModportSymbol &modport) {
			// To support interface arrays, we need to match all modports
			// with the same name as ref_modport
			if (!modport.name.compare(ref_modport.name)) {
				visit_fn(modport, hierpath_suffix);
			}
		}
	));
}

struct PopulateNetlist : public TimingPatternInterpretor, public ast::ASTVisitor<PopulateNetlist, ast::VisitFlags::Statements> {
public:
	HierarchyQueue &queue;
	NetlistContext &netlist;
	SynthesisSettings &settings;
	InferredMemoryDetector mem_detect;
	std::vector<NetlistContext> deferred_modules;

	PopulateNetlist(HierarchyQueue &queue, NetlistContext &netlist)
		: TimingPatternInterpretor(netlist.settings, (DiagnosticIssuer&) netlist, netlist.eval),
		  queue(queue), netlist(netlist), settings(netlist.settings),
		  mem_detect(netlist, settings, std::bind(&NetlistContext::should_dissolve, &netlist, std::placeholders::_1, nullptr), netlist.eval) {}

	void emit_or_defer_diagnostic(const VariableChunk &chunk, slang::Diagnostic diag)
	{
		NetlistContext *driver_netlist = &netlist;
		netlist.emit_or_defer_driver(chunk, nullptr,
				[driver_netlist, diag = std::move(diag)](ir::Value) mutable {
					driver_netlist->add_diag(std::move(diag));
				});
	}

	void handle_comb_like_process(const ast::ProceduralBlockSymbol &symbol, const ast::Statement &body)
	{
		ProceduralContext procedure(netlist, ProcessTiming::implicit);
		procedure.comb_like_process = true;
		body.visit(StatementExecutor(procedure));
		procedure.finalize_placeholders();

		VariableBits all_driven = procedure.all_driven();
		VariableBits direct_bits;
		VariableBits latched_bits;
		ir::Value direct_rvalue;
		bool always_comb =
				symbol.procedureKind == ast::ProceduralBlockKind::AlwaysComb;
		const ast::Symbol *attr_source = &symbol;

		for (auto driven_bit : all_driven) {
			// `procedure.state.visible_assignments` has the variable's
			// final value as produced by a mux network generated from
			// the procedure's control flow graph.
			//
			// To represent the variable's background value, i.e. the
			// value it held before any assignments, we have allocated
			// a placeholder (see `procedure.placeholders`) and used such
			// placeholder in the mux network.
			//
			// `procedure.old_observable` tells us whether the placeholder
			// ended up being an observability don't care. If so, we can
			// tie off the placeholder to X (as is done in `finalize_placeholders`)
			// and use the mux network as a driver for the variable's global
			// value (either directly or through a latch if one is inferred).
			//
			// If instead the placeholder was observable (this happens e.g.
			// when procedure conditionally assigned to the variable and
			// then read from it), the placeholder needs to be connected
			// to the variable's global value (`netlist.convert_static`)
			// and this means we can't use the same mux network to drive
			// the global value without introducing a loop. Instead,
			// we drive using a secondary mux network (`secondary_assignments`).
			// This network has no side fanouts, so unless selected for
			// driving it gets cleaned up fully post elaboration.
			//
			// Any variable reads from inside the procedure are resolved
			// through the primary network. It may have side fanouts
			// keeping it live through synthesis even when not chosen to
			// drive the final value.
			const auto &driven_map = procedure.old_observable.count(driven_bit)
											 ? procedure.state.secondary_assignments
											 : procedure.state.visible_assignments;
			const ir::Net *found = driven_map.find(driven_bit);
			assert_invariant(found);
			ir::Value driven_value(*found);
			if (procedure.def_assigned(driven_bit)) {
				direct_bits.append(driven_bit);
				direct_rvalue.append(driven_value);
				continue;
			}

			// Some path reaches the end without an assignment: capture the
			// assigned value on paths where an assignment happened, and hold
			// the old value otherwise.
			netlist.driven_variables.set(driven_bit, true);
			netlist.register_driven_variables.set(driven_bit, true);
			latched_bits.append(driven_bit);
		}

		NetlistContext *driver_netlist = &netlist;
		for (auto chunk : latched_bits.chunks()) {
			ir::Value values, enables;
			for (uint64_t i = 0; i < chunk.length; i++) {
				VariableBit bit = chunk[i];
				const auto &driven_map = procedure.old_observable.count(bit)
						? procedure.state.secondary_assignments
						: procedure.state.visible_assignments;
				const ir::Net *found = driven_map.find(bit);
				assert_invariant(found);
				values.append(*found);
				enables.append(procedure.assign_enable(bit));
			}
			netlist.emit_or_defer_driver(chunk, attr_source,
					[driver_netlist, values = std::move(values),
							enables = std::move(enables)](ir::Value target) mutable {
						for (uint64_t i = 0; i < values.width(); i++) {
							driver_netlist->add_dlatch(
									driver_netlist->backend->new_id("dlatch"),
									enables.extract(i, 1).as_net(),
									values.extract(i, 1),
									target.extract(i, 1), true);
						}
					});
			if (always_comb) {
				slang::Diagnostic diag(diag::LatchInferredAlwaysComb, symbol.location);
				diag << chunk.text();
				emit_or_defer_diagnostic(chunk, std::move(diag));
			}
		}

		if (symbol.procedureKind == ast::ProceduralBlockKind::AlwaysLatch &&
				!direct_bits.empty()) {
			for (auto chunk : direct_bits.chunks()) {
				slang::Diagnostic diag(diag::LatchNotInferred, symbol.location);
				diag << chunk.text();
				emit_or_defer_diagnostic(chunk, std::move(diag));
			}
		}

		if (!direct_bits.empty()) {
			AttributeGuard guard(netlist);
			transfer_attrs(netlist, symbol, guard);
			netlist.add_continuous_driver(direct_bits, direct_rvalue);
		}
	}

	void handle_ff_process(const ast::ProceduralBlockSymbol &symbol,
						   const ast::SignalEventControl &clock,
						   const ast::StatementBlockSymbol *prologue_block,
						   std::vector<const ast::Statement *> prologue_statements,
						   const ast::Statement &sync_body,
						   std::span<AsyncBranch> async)
	{
		assert_invariant(symbol.getBody().kind == ast::StatementKind::Timed);
		const auto &timed = symbol.getBody().as<ast::TimedStatement>();

		ProcessTiming prologue_timing(ProcessTiming::EdgeTriggered);
		{
			prologue_timing.triggers.push_back({netlist.eval(clock.expr).as_net(), clock.edge == ast::EdgeKind::PosEdge, &clock});
			for (auto &abranch : async)	{
				ir::Value sig = netlist.convert_static(abranch.trigger);
				assert_invariant(sig.size() == 1);
				prologue_timing.triggers.push_back({sig.as_net(), abranch.polarity, nullptr});
			}
		}
		ProceduralContext prologue(netlist, prologue_timing);
		EnterAutomaticScopeGuard prologue_guard(prologue.eval, prologue_block);
		{
			StatementExecutor visitor(prologue);
			for (auto stmt : prologue_statements)
				stmt->visit(visitor);
		}
		struct Aload {
			ir::Net trigger;
			bool trigger_polarity;
			ProceduralState values;
			const ast::Statement *ast_node;
		};
		std::vector<Aload> aloads;
		ir::Value prior_branch_taken;

		// Include in the driven set variables assigned from the sync branch
		// or any async branch
		VariableBits driven;

		for (auto &async_branch : async) {
			ir::Value sig = netlist.convert_static(async_branch.trigger);
			assert_invariant(sig.size() == 1);

			ProcessTiming branch_timing(ProcessTiming::Implicit);
			ir::Value sig_depol = async_branch.polarity ? sig : netlist.LogicNot(sig);
			branch_timing.background_enable = netlist.LogicAnd(netlist.LogicNot(prior_branch_taken), sig_depol);
			prior_branch_taken.append(sig_depol);

			ProceduralContext branch(netlist, branch_timing);
			branch.timing_matches_process = false;
			EnterAutomaticScopeGuard branch_guard(branch.eval, prologue_block);

			branch.inherit_state(prologue);
			async_branch.body.visit(StatementExecutor(branch));
			driven.append(branch.all_driven());

			aloads.push_back({
				sig.as_net(), async_branch.polarity, std::move(branch.state), &async_branch.body
			});
			// TODO: check for non-constant load values and warn about sim/synth mismatch
		}

		if (aloads.size() > 2) {
			auto &diag = netlist.add_diag(diag::HighAloadCount, timed.timing.sourceRange);
			diag << aloads.size();
			return;
		}

		{
			ir::Net event_guard = Trit::S1;
			if (clock.iffCondition)
				event_guard = netlist.ReduceBool(netlist.eval(*clock.iffCondition));

			ProcessTiming timing(ProcessTiming::EdgeTriggered);
			timing.background_enable = netlist.LogicAnd(netlist.LogicNot(prior_branch_taken), event_guard);
			timing.triggers.push_back({netlist.eval(clock.expr).as_net(), clock.edge == ast::EdgeKind::PosEdge, &clock});

			ProceduralContext sync_branch(netlist, timing);
			if (!aloads.empty())
				sync_branch.timing_matches_process = false;
			EnterAutomaticScopeGuard guard(sync_branch.eval, prologue_block);
			sync_branch.inherit_state(prologue);
			sync_body.visit(StatementExecutor(sync_branch));
			driven.append(sync_branch.all_driven());
			driven.sort_and_unify();

			const ast::Symbol *attr_source = &symbol;
			NetlistContext *driver_netlist = &netlist;
			for (VariableChunk driven_chunk : driven.chunks()) {
				const ast::Type *type = &driven_chunk.variable.get_symbol()->getType();
				ir::Value assigned = sync_branch.state.evaluate(netlist, driven_chunk);
				if (aloads.empty()) {
					for (auto [named_chunk, name] : generate_subfield_names(driven_chunk, type)) {
						assert_invariant(named_chunk.variable.get_symbol() != nullptr);
						auto symbol = named_chunk.variable.get_symbol();
						std::string base_name = "$driver$"s + netlist.unescaped_id(*symbol) + name;

						if (clock.edge == ast::EdgeKind::BothEdges) {
							if (clock.iffCondition)
								netlist.add_diag(diag::IffUnsupported, clock.iffCondition->sourceRange);

							ir::Net clk = timing.triggers[0].signal;
							ir::Value d = assigned.extract(named_chunk.base - driven_chunk.base, named_chunk.bitwidth());
							ir::Value ad = ir::Net(Trit::Sx).repeat(named_chunk.bitwidth());
							netlist.emit_or_defer_driver(named_chunk, attr_source,
									[driver_netlist, base_name, clk, d = std::move(d), ad](ir::Value q) mutable {
										driver_netlist->add_dual_edge_aldff(base_name, clk, Trit::S0, d, q, ad, true);
									});
						} else {
							ir::Net clk = timing.triggers[0].signal;
							ir::Net en = event_guard;
							ir::Value d = assigned.extract((int)(named_chunk.base - driven_chunk.base), (int)named_chunk.bitwidth());
							bool clk_polarity = timing.triggers[0].edge_polarity;
							netlist.emit_or_defer_driver(named_chunk, attr_source,
									[driver_netlist, base_name, clk, en, d = std::move(d), clk_polarity](ir::Value q) mutable {
										driver_netlist->add_dffe(base_name, clk, en, d, q, clk_polarity, true);
									});
						}
					}
				} else if (aloads.size() == 1) {
					VariableBits aldff_q;
					VariableBits dffe_q; // fallback

					for (uint64_t i = 0; i < driven_chunk.bitwidth(); i++) {
						// Is this variable bit assigned to from the async branch?
						// Depending on this we either use $aldff or $dffe to drive it
						if (aloads[0].values.visible_assignments.contains(driven_chunk[i]))
							aldff_q.append(driven_chunk[i]);
						else
							dffe_q.append(driven_chunk[i]);
					}

					if (!aldff_q.empty()) {
						for (auto driven_chunk2 : aldff_q.chunks())
						for (auto [named_chunk, name] : generate_subfield_names(driven_chunk2, type)) {
							assert_invariant(named_chunk.variable.get_symbol() != nullptr);
							auto symbol = named_chunk.variable.get_symbol();
							std::string base_name = "$driver$"s + netlist.unescaped_id(*symbol) + name;

							if (clock.edge == ast::EdgeKind::BothEdges) {
								if (clock.iffCondition)
									netlist.add_diag(diag::IffUnsupported, clock.iffCondition->sourceRange);

								ir::Net clk = timing.triggers[0].signal;
								ir::Net aload = aloads[0].trigger;
								ir::Value d = assigned.extract((int)(named_chunk.base - driven_chunk.base), (int)named_chunk.bitwidth());
								ir::Value ad = aloads[0].values.evaluate(netlist, named_chunk);
								bool aload_polarity = aloads[0].trigger_polarity;
								netlist.emit_or_defer_driver(named_chunk, attr_source,
										[driver_netlist, base_name, clk, aload, d = std::move(d), ad = std::move(ad),
												aload_polarity](ir::Value q) mutable {
											driver_netlist->add_dual_edge_aldff(base_name, clk, aload, d, q, ad, aload_polarity);
										});
							} else {
								ir::Net clk = timing.triggers[0].signal;
								ir::Net en = event_guard;
								ir::Net aload = aloads[0].trigger;
								ir::Value next_value = assigned.extract((int)(named_chunk.base - driven_chunk.base), (int)named_chunk.bitwidth());
								ir::Value ad = aloads[0].values.evaluate(netlist, named_chunk);
								bool clk_polarity = timing.triggers[0].edge_polarity;
								bool aload_polarity = aloads[0].trigger_polarity;
								netlist.emit_or_defer_driver(named_chunk, attr_source,
										[driver_netlist, base_name, clk, en, aload, next_value = std::move(next_value),
												ad = std::move(ad), clk_polarity, aload_polarity](ir::Value q) mutable {
											driver_netlist->add_aldffe(base_name, clk, en, aload, next_value, q, ad,
													clk_polarity, /* en_polarity */ true, aload_polarity);
										});
							}
						}
					}

					if (!dffe_q.empty()) {
						for (auto driven_chunk2 : dffe_q.chunks()) {
							slang::Diagnostic diag(diag::MissingAload,
									aloads[0].ast_node->sourceRange.start());
							diag << aloads[0].ast_node->sourceRange;
							diag << netlist.id(*driven_chunk2.variable.get_symbol()) +
									driven_chunk2.slice_text();
							diag.addNote(diag::NoteDuplicateEdgeSense, timed.timing.sourceRange);
							emit_or_defer_diagnostic(driven_chunk2, std::move(diag));
						}

						for (auto driven_chunk2 : dffe_q.chunks())
						for (auto [named_chunk, name] : generate_subfield_names(driven_chunk2, type)) {
							assert_invariant(named_chunk.variable.get_symbol() != nullptr);
							auto symbol = named_chunk.variable.get_symbol();
							std::string base_name = "$driver$"s + netlist.unescaped_id(*symbol) + name;

							bool has_event_guard = !(is_net_def(event_guard) && event_guard == Trit::S1);
							ir::Net clk = timing.triggers[0].signal;
							ir::Net en = has_event_guard ? timing.background_enable : aloads[0].trigger;
							ir::Value d = assigned.extract((int)(named_chunk.base - driven_chunk.base), (int)named_chunk.bitwidth());
							bool clk_polarity = timing.triggers[0].edge_polarity;
							bool en_polarity = has_event_guard ? true : !aloads[0].trigger_polarity;
							netlist.emit_or_defer_driver(named_chunk, attr_source,
									[driver_netlist, base_name, clk, en, d = std::move(d), clk_polarity,
											en_polarity](ir::Value q) mutable {
										driver_netlist->add_dffe(base_name, clk, en, d, q, clk_polarity, en_polarity);
									});
						}
					}
				} else if (aloads.size() == 2) {
					if (clock.edge == ast::EdgeKind::BothEdges) {
						netlist.add_diag(diag::DualEdgeSetResetUnsupported, timed.timing.sourceRange);
						return;
					}

					// One branch sets the bit to one, the other resets it to zero.
					struct SrBit {
						Aload *set_aload = nullptr;
						Aload *reset_aload = nullptr;
						// Whether the set branch has priority over the reset branch,
						// i.e. it comes first in the original if/else chain.
						bool set_over_reset = false;

						bool operator==(const SrBit &o) const
						{
							return set_aload == o.set_aload && reset_aload == o.reset_aload &&
								   set_over_reset == o.set_over_reset;
						}
					};

					std::vector<SrBit> sr_pair;
					sr_pair.reserve(driven_chunk.bitwidth());

					for (uint64_t i = 0; i < driven_chunk.bitwidth(); i++) {
						VariableBit vbit = driven_chunk[i];

						enum AloadBranchEffect {
							One = 0,
							Zero,
							Undef,
							Nonconst,
							None
						};

						const std::string_view effect_names[] = {
							"1", "0", "X", "<non-constant>", "<none>"
						};

						auto resolve_effect = [&](Aload &aload) -> AloadBranchEffect {
							const ir::Net *found = aload.values.visible_assignments.find(vbit);

							if (!found) {
								return None;
							} else if (*found == Trit::S1) {
								return One;
							} else if (*found == Trit::S0) {
								return Zero;
							} else if (*found == Trit::Sx) {
								return Undef;
							}

							return Nonconst;
						};

						auto branch1 = resolve_effect(aloads[0]);
						auto branch2 = resolve_effect(aloads[1]);

						if (branch1 == Zero && branch2 == One) {
							sr_pair.push_back({&aloads[1], &aloads[0], /* set_over_reset */ false});
						} else if (branch1 == One && branch2 == Zero) {
							sr_pair.push_back({&aloads[0], &aloads[1], /* set_over_reset */ true});
						} else {
							std::string vbit_name = vbit.text();

							slang::Diagnostic diag(diag::FailedSetResetInference, symbol.location);
							diag << vbit_name;
							if (branch1 == None) {
								auto &note = diag.addNote(diag::NoteMissingAsynchronousAssign, aloads[0].ast_node->sourceRange);
								note << vbit_name;
							} else {
								auto &note = diag.addNote(diag::NoteAsynchronousBranchAssign, aloads[0].ast_node->sourceRange);
								note << effect_names[branch1] << vbit_name;
							}

							if (branch2 == None) {
								auto &note = diag.addNote(diag::NoteMissingAsynchronousAssign, aloads[1].ast_node->sourceRange);
								note << vbit_name;
							} else {
								auto &note = diag.addNote(diag::NoteAsynchronousBranchAssign, aloads[1].ast_node->sourceRange);
								note << effect_names[branch2] << vbit_name;
							}

							diag.addNote(diag::NoteSynchronousBranchAssign, sync_body.sourceRange) << vbit_name;
							VariableChunk vbit_chunk{vbit.variable, vbit.offset, 1};
							emit_or_defer_diagnostic(vbit_chunk, std::move(diag));

							// Bits for which inference fails are ignored
							sr_pair.push_back({});
						}
					}

					for (uint64_t i = 0; i < driven_chunk.bitwidth();) {
						uint64_t sr_span = 1;
						while (i + sr_span < driven_chunk.bitwidth() && sr_pair[i + sr_span] == sr_pair[i])
							sr_span++;

						SrBit &sr = sr_pair[i];
						if (sr.set_aload != nullptr && sr.reset_aload != nullptr) {
							VariableChunk sr_chunk{driven_chunk.variable,
									driven_chunk.base + i,
									sr_span};
							for (auto [named_chunk, name] : generate_subfield_names(sr_chunk, type)) {
								assert_invariant(named_chunk.variable.get_symbol() != nullptr);
								auto symbol = named_chunk.variable.get_symbol();
								std::string base_name = "$driver$"s + netlist.unescaped_id(*symbol) + name;
								ir::Net clk = timing.triggers[0].signal;
								ir::Net en = event_guard;
								ir::Net set = sr.set_aload->trigger;
								ir::Net clear = sr.reset_aload->trigger;
								ir::Value d = assigned.extract(named_chunk.base - driven_chunk.base,
										named_chunk.bitwidth());
								bool clk_polarity = timing.triggers[0].edge_polarity;
								bool set_polarity = sr.set_aload->trigger_polarity;
								bool clear_polarity = sr.reset_aload->trigger_polarity;
								bool set_over_reset = sr.set_over_reset;
								netlist.emit_or_defer_driver(named_chunk, attr_source,
										[driver_netlist, base_name, clk, en, set, clear, d = std::move(d),
												clk_polarity, set_polarity, clear_polarity,
												set_over_reset](ir::Value q) mutable {
											driver_netlist->add_dffsre(base_name, clk, en, set, clear, d, q,
													clk_polarity, set_polarity, clear_polarity,
													set_over_reset);
										});
							}
						}

						i += sr_span;
					}

				} else {
					assert_invariant(false && "unreachable");
				}
			}

			for (auto vbit : driven) {
				netlist.driven_variables.set(vbit, true);
				netlist.register_driven_variables.set(vbit, true);
			}
		}
	}

	void handle_initial_process(const ast::ProceduralBlockSymbol &, const ast::Statement &body) {
		if (settings.ignore_initial.value_or(false))
			return;

		ProceduralContext procedure(netlist, ProcessTiming::initial);
		body.visit(StatementExecutor(procedure));
	}

	void handle(const ast::ProceduralBlockSymbol &symbol)
	{
		if (symbol.isFromAssertion &&
				symbol.procedureKind == ast::ProceduralBlockKind::Always) {
			const ast::StatementBlockSymbol *block_symbol = nullptr;
			const ast::Statement *body = &symbol.getBody();
			if (ast::BlockStatement::isKind(body->kind)) {
				auto &block = body->as<ast::BlockStatement>();
				block_symbol = block.blockSymbol;
				body = &block.body;
			}
			ast_invariant(symbol, ast::ConcurrentAssertionStatement::isKind(body->kind) ||
									ast::ImmediateAssertionStatement::isKind(body->kind));
			if (!netlist.settings.ignore_assertions.value_or(false)) {
				if (ast::ConcurrentAssertionStatement::isKind(body->kind)) {
#ifndef SLANG_NO_YOSYS
					process_freestanding_sva_property(netlist, body->as<ast::ConcurrentAssertionStatement>(),
													  block_symbol);
#else
					netlist.add_diag(diag::AssertionUnsupported, body->sourceRange);
#endif
				} else {
					ProceduralContext procedure(netlist, ProcessTiming::implicit);
					symbol.getBody().visit(StatementExecutor(procedure));
				}
			}
		} else {
			interpret(symbol);
		}
	}

	void handle(const ast::NetSymbol &symbol)
	{
		if (symbol.getInitializer())
			netlist.add_continuous_driver(netlist.variables.from_symbol(&symbol),
				netlist.eval(*symbol.getInitializer()));
	}

	void handle(const ast::PortSymbol &symbol)
	{
		if (symbol.getParentScope()->getContainingInstance() != &netlist.realm)
			return;

		if (!symbol.internalSymbol || symbol.internalSymbol->name.compare(symbol.name)) {
			netlist.add_diag(diag::PortCorrespondence, symbol.location);
			return;
		}

#ifdef SLANG_NO_YOSYS
		{
			ir::Value sig = netlist.wire(*symbol.internalSymbol);
			std::string name = netlist.id(*symbol.internalSymbol);
			switch (symbol.direction) {
			case ast::ArgumentDirection::In:
				netlist.register_driven(*symbol.internalSymbol);
				netlist.add_input(name, sig);
				break;
			case ast::ArgumentDirection::InOut:
				netlist.register_driven(*symbol.internalSymbol);
				netlist.add_input(name, sig);
				netlist.add_output(name, sig);
				break;
			case ast::ArgumentDirection::Out:
				netlist.add_output(name, sig);
				break;
			default:
				break;
			}
		}
#else
		RTLIL::Wire *w = netlist.wire(*symbol.internalSymbol).raw().as_wire();
		assert_invariant(w);
		switch (symbol.direction) {
		case ast::ArgumentDirection::In:
			if (is_special_net(*symbol.internalSymbol)) {
				auto &diag = netlist.add_diag(diag::InputPortCannotBeSpecialNet, symbol.location);
				auto &net = symbol.internalSymbol->as<ast::NetSymbol>();
				diag << net.netType.name;
				return;
			}
			netlist.register_driven(*symbol.internalSymbol);
			w->port_input = true;
			break;
		case ast::ArgumentDirection::InOut:
			if (is_special_net(*symbol.internalSymbol)) {
				auto &diag = netlist.add_diag(diag::InputPortCannotBeSpecialNet, symbol.location);
				auto &net = symbol.internalSymbol->as<ast::NetSymbol>();
				diag << net.netType.name;
				return;
			}
			netlist.register_driven(*symbol.internalSymbol);
			w->port_input = true;
			w->port_output = true;
			break;
		case ast::ArgumentDirection::Out:
			w->port_output = true;
			break;
		case ast::ArgumentDirection::Ref:
			netlist.add_diag(diag::RefUnsupported, symbol.location);
			break;
		}
#endif
	}

	void handle(const ast::MultiPortSymbol &sym)
	{
		if (sym.getParentScope()->getContainingInstance() != &netlist.realm)
			return;

		netlist.add_diag(diag::MultiportUnsupported, sym.location);
	}

	void inline_port_connection(const ast::PortSymbol &port, ir::Value connection, [[maybe_unused]] slang::SourceRange range)
	{
		if (port.isNullPort)
			return;

		VariableBits internal_signal;
		if (auto expr = port.getInternalExpr()) {
			internal_signal = netlist.eval.lhs(*expr);
		} else {
			ast_invariant(port, ast::ValueSymbol::isKind(port.internalSymbol->kind));
			internal_signal = netlist.variables.from_symbol(&port.internalSymbol->as<ast::ValueSymbol>());
		}
		ast_invariant(port, internal_signal.bitwidth() == (uint64_t)connection.size());
		ast_invariant(port, port.direction == ast::ArgumentDirection::In);
		netlist.add_continuous_driver(internal_signal, connection);
	}

	void inline_port_connection(const ast::PortSymbol &port, VariableBits connection, [[maybe_unused]] slang::SourceRange range)
	{
		if (port.isNullPort)
			return;

		VariableBits internal_signal;
		if (auto expr = port.getInternalExpr()) {
			internal_signal = netlist.eval.lhs(*expr);
		} else {
			ast_invariant(port, ast::ValueSymbol::isKind(port.internalSymbol->kind));
			internal_signal = netlist.variables.from_symbol(&port.internalSymbol->as<ast::ValueSymbol>());
		}
		assert_invariant(internal_signal.bitwidth() == connection.bitwidth());

		switch (port.direction) {
		case ast::ArgumentDirection::Out:
			netlist.add_continuous_driver(connection, netlist.convert_static(internal_signal));
			break;
		case ast::ArgumentDirection::In:
			netlist.add_continuous_driver(internal_signal, netlist.convert_static(connection));
			break;
		case ast::ArgumentDirection::InOut:
		case ast::ArgumentDirection::Ref:
			ast_unreachable(port);
		}
	}

	void inline_port_connection_driver(const ast::PortSymbol &port, ir::Value connection, [[maybe_unused]] slang::SourceRange range)
	{
		if (port.isNullPort)
			return;

		VariableBits internal_signal;
		if (auto expr = port.getInternalExpr()) {
			internal_signal = netlist.eval.lhs(*expr);
		} else {
			ast_invariant(port, ast::ValueSymbol::isKind(port.internalSymbol->kind));
			internal_signal = netlist.variables.from_symbol(&port.internalSymbol->as<ast::ValueSymbol>());
		}
		ast_invariant(port, internal_signal.bitwidth() == (uint64_t)connection.size());
		ast_invariant(port, port.direction == ast::ArgumentDirection::Out);
		netlist.connect(connection, netlist.convert_static(internal_signal));
	}

	void handle(const ast::InstanceSymbol &sym)
	{
		if (sym.getDefinition().definitionKind == ast::DefinitionKind::Program) {
			netlist.add_diag(diag::ProgramUnsupported, sym.location);
			return;
		}

		// clang-format on
		// blackboxes get special handling no matter the hierarchy mode
		if (sym.isModule() && netlist.is_blackbox(sym.body.getDefinition())) {
			// Build the port list first
			std::vector<BackendGraphBuilderBase::PortConnection> ports;
			for (auto *conn : sym.getPortConnections()) {
				slang::SourceLocation loc;
				if (auto expr = conn->getExpression())
					loc = expr->sourceRange.start();
				else
					loc = sym.location;

				switch (conn->port.kind) {
				case ast::SymbolKind::MultiPort:
				case ast::SymbolKind::InterfacePort: {
					auto &diag = netlist.add_diag(diag::UnsupportedBlackboxConnection, loc);
					diag << (conn->port.kind == ast::SymbolKind::MultiPort ? "multi"s
																		   : "interface"s);
					break;
				}
				case ast::SymbolKind::Port: {
					auto &port = conn->port.as<ast::PortSymbol>();
					if (!conn->getExpression())
						continue;
					auto &expr = *conn->getExpression();
					switch (port.direction) {
					case ast::ArgumentDirection::InOut:
					case ast::ArgumentDirection::Out:   {
						ast_invariant(expr, ast::AssignmentExpression::isKind(expr.kind));
						auto &assign = expr.as<ast::AssignmentExpression>();
						ports.push_back(BackendGraphBuilderBase::PortConnection{conn->port.name,
								port.direction == ast::ArgumentDirection::InOut
										? BackendGraphBuilderBase::PortConnection::kInOut
										: BackendGraphBuilderBase::PortConnection::kOutput,
								netlist.eval.connection_lhs(assign)});
						break;
					}
					case ast::ArgumentDirection::In: {
						ports.push_back(BackendGraphBuilderBase::PortConnection{conn->port.name,
								BackendGraphBuilderBase::PortConnection::kInput,
								netlist.eval(expr)});
						break;
					}
					case ast::ArgumentDirection::Ref: {
						auto &diag = netlist.add_diag(diag::RefUnsupported, loc);
						diag << port.name;
					}
					}
					break;
				}
				default: ast_unreachable(sym);
				}
			}

			// Then build parameter list
			std::vector<BackendGraphBuilderBase::ParameterValue> params;
			sym.body.visit(ast::makeVisitor(
					[&](auto &, const ast::ParameterSymbol &symbol) {
						// Local parameters are not settable externally
						if (symbol.isLocalParam())
							return;

						auto converted = netlist.convert_const(symbol.getValue(), symbol.location);
						if (converted) {
							params.push_back({std::string(symbol.name), *converted,
									(symbol.isImplicitString(
											 slang::SourceRange(sym.location, sym.location)) ||
											symbol.getValue().isString()) &&
											converted->size() % 8 == 0});
						}
					},
					[&](auto &, const ast::TypeParameterSymbol &symbol) {
						netlist.add_diag(diag::BboxTypeParameter, symbol.location);
					},
					[&](auto &, const ast::InstanceSymbol &) {
						// no-op
					}));

			{
				AttributeGuard guard(netlist);
#ifndef SLANG_NO_YOSYS
				guard.set(ID::hdlname, netlist.hdlname(sym));
#endif
				transfer_attrs(netlist, sym, guard);
				netlist.backend->instantiate_blackbox(
						std::string(sym.body.name), netlist.id(sym), ports, params);
			}

#ifndef SLANG_NO_YOSYS
			export_blackbox_to_rtlil(netlist, sym, netlist.backend->canvas->design);
#endif
			return;
		}
		// clang-format off

		if (netlist.should_dissolve(sym)) {
			sym.body.visit(*this);

			for (auto *conn : sym.getPortConnections()) {
				// Empty connections ".foo()" are without effect
				if (!conn->getExpression())
					continue;
				auto &expr = *conn->getExpression();

				switch (conn->port.kind) {
				case ast::SymbolKind::InterfacePort:
				case ast::SymbolKind::ModportPort:
					// Interface port connections are handled by transparent named value
					// lookup through the port
					continue;

				case ast::SymbolKind::MultiPort: {
					auto &multiport = conn->port.as<ast::MultiPortSymbol>();
					switch (multiport.direction) {
					case ast::ArgumentDirection::In: {
						ir::Value connection = netlist.eval(expr);
						int offset = 0;
						for (auto component : multiport.ports) {
							int width = component->getType().getBitstreamWidth();
							inline_port_connection(*component, connection.extract(offset, width), expr.sourceRange);
							offset += width;
						}
						ast_invariant(expr, offset == (int) multiport.getType().getBitstreamWidth());
						break;
					}
					case ast::ArgumentDirection::Out: {
						ast_invariant(expr, expr.kind == ast::ExpressionKind::Assignment);
						auto &assign = expr.as<ast::AssignmentExpression>();

						if (assign.right().kind != ast::ExpressionKind::EmptyArgument) {
							// If for all components in multiport.ports the component direction
							// was out, we could handle this case via connection_lhs with a bit of
							// extra effort. For now we issue a blanket error.
							auto &diag = netlist.add_diag(diag::MultiPortConversion, expr.sourceRange);
							diag << multiport.name;
							break;
						}

						VariableBits connection = netlist.eval.lhs(assign.left());
						ast_invariant(expr, connection.bitwidth() == multiport.getType().getBitstreamWidth());
						int offset = 0;
						for (auto component : multiport.ports) {
							int width = component->getType().getBitstreamWidth();
							inline_port_connection(*component, connection.extract(offset, width), expr.sourceRange);
							offset += width;
						}
						ast_invariant(expr, offset == (int) multiport.getType().getBitstreamWidth());
						break;
					}
					case ast::ArgumentDirection::InOut: {
						auto &diag = netlist.add_diag(diag::InlinedInOutUnsupported, expr.sourceRange);
						diag << multiport.name;
						break;
					}
					case ast::ArgumentDirection::Ref: {
						auto &diag = netlist.add_diag(diag::RefUnsupported, expr.sourceRange);
						diag << multiport.name;
						break;
					}
					}
					break;
				}
				case ast::SymbolKind::Port: {
					auto &port = conn->port.as<ast::PortSymbol>();
					switch (port.direction) {
					case ast::ArgumentDirection::In:
						inline_port_connection(port, netlist.eval(expr), expr.sourceRange);
						break;
					case ast::ArgumentDirection::Out: {
						ast_invariant(expr, ast::AssignmentExpression::isKind(expr.kind));
						auto &assign = expr.as<ast::AssignmentExpression>();
						inline_port_connection_driver(port, netlist.eval.connection_lhs(assign), expr.sourceRange);	
						break;
					}
					case ast::ArgumentDirection::InOut: {
						auto &diag = netlist.add_diag(diag::InlinedInOutUnsupported, expr.sourceRange);
						diag << port.name;
						break;
					}
					case ast::ArgumentDirection::Ref: {
						auto &diag = netlist.add_diag(diag::RefUnsupported, expr.sourceRange);
						diag << port.name;
						break;
					}
					}
					break;
				}
				default:
					ast_unreachable(conn->port);
				}
			}
		} else {
			assert_invariant(sym.isModule());
			auto ref_body = &get_instance_body(settings, sym);
			ast_invariant(sym, ref_body->parentInstance != nullptr);
			auto [submodule, inserted] = queue.get_or_emplace(ref_body, netlist, *ref_body->parentInstance);

#ifndef SLANG_NO_YOSYS
			RTLIL::Cell *cell = netlist.backend->canvas->addCell(netlist.id(sym), RTLIL::escape_id(module_type_id(*ref_body)));
			cell->set_string_attribute(ID::hdlname, netlist.hdlname(sym));
			for (auto *conn : sym.getPortConnections()) {
				slang::SourceLocation loc;
				if (auto expr = conn->getExpression())
					loc = expr->sourceRange.start();
				else
					loc = sym.location;

				switch (conn->port.kind) {
				case ast::SymbolKind::Port: {
					if (!conn->getExpression())
						continue;
					auto &expr = *conn->getExpression();
					ir::Value signal;
					if (expr.kind == ast::ExpressionKind::Assignment) {
						auto &assign = expr.as<ast::AssignmentExpression>();
						signal = netlist.eval.connection_lhs(assign);
					} else {
						signal = netlist.eval(expr);
					}
					cell->setPort(rtlil_id(conn->port.name), signal);
					break;
				}
				case ast::SymbolKind::InterfacePort: {
					if (!conn->getIfaceConn().second) {
						netlist.add_diag(diag::ModportRequired, loc);
						if (inserted) {
							submodule.disabled = true;
						}
						continue;
					}

					visit_interface_elements(conn, [&](const ast::ModportSymbol &modport, std::string &hierpath_suffix) {
						std::string modport_prefix = RTLIL::escape_id(std::string(conn->port.name) + hierpath_suffix);

						modport.visit(ast::makeVisitor([&](auto&, const ast::ModportPortSymbol &port) {
							ast_invariant(port, port.internalSymbol);
							const ast::Scope *parent = port.getParentScope();
							ast_invariant(port, parent->asSymbol().kind == ast::SymbolKind::Modport);
							const ast::ModportSymbol &modport = parent->asSymbol().as<ast::ModportSymbol>();

							std::string port_name = modport_prefix \
							 	+ hierpath_relative_to(&static_cast<const ast::Scope&>(modport), port.getParentScope()) \
							 	+ std::string(".") + std::string(port.name);

							if (netlist.scopes_remap.count(&modport)) {
								cell->setPort(port_name, netlist.wire(port));
								if (port.direction == ast::ArgumentDirection::Out || port.direction == ast::ArgumentDirection::InOut)
									netlist.register_driven(port);
							} else {
								cell->setPort(port_name, netlist.wire(*port.internalSymbol));
								if (port.direction == ast::ArgumentDirection::Out || port.direction == ast::ArgumentDirection::InOut)
									netlist.register_driven(*port.internalSymbol);
							}
						}));
					});
					break;
				}
				case ast::SymbolKind::MultiPort: {
					netlist.add_diag(diag::MultiportUnsupported, loc);
					break;
				}
				default:
					ast_unreachable(conn->port);
				}
			}
			transfer_attrs(netlist, sym, cell);
#else
			// Lower the kept instantiation through the backend-agnostic
			// add_instance interface
			std::vector<BackendGraphBuilderBase::PortConnection> ports;
			for (auto *conn : sym.getPortConnections()) {
				if (conn->port.kind == ast::SymbolKind::InterfacePort) {
					auto &d = netlist.add_diag(diag::IfacePortUnsupported, conn->port.location);
					d << sym.body.name;
					continue;
				}
				if (!conn->getExpression() || conn->port.kind != ast::SymbolKind::Port)
					continue;
				auto &expr = *conn->getExpression();

				auto &port = conn->port.as<ast::PortSymbol>();
				BackendGraphBuilderBase::PortConnection::Direction dir;
				ir::Value sig;

				switch (port.direction) {
				case ast::ArgumentDirection::In:
					dir = BackendGraphBuilderBase::PortConnection::kInput;
					sig = netlist.eval(expr);
					break;
				case ast::ArgumentDirection::Out: {
					dir = BackendGraphBuilderBase::PortConnection::kOutput;
					ast_invariant(expr, ast::AssignmentExpression::isKind(expr.kind));
					auto &assign = expr.as<ast::AssignmentExpression>();
					sig = netlist.eval.connection_lhs(assign);
					break;
				}
				case ast::ArgumentDirection::InOut:
					dir = BackendGraphBuilderBase::PortConnection::kInOut;
					sig = netlist.eval(expr);
					break;
				default:
					continue;
				}

				ports.push_back({port.name, dir, sig});
			}

			netlist.add_instance(module_type_id(sym.body), std::move(ports));
			(void)submodule;
			(void)inserted;
#endif
		}
	}

	void handle(const ast::ContinuousAssignSymbol &symbol)
	{
		if (symbol.getDelay() && !settings.ignore_timing.value_or(false))
			netlist.add_diag(diag::GenericTimingUnsyn, symbol.getDelay()->sourceRange);

		const ast::AssignmentExpression &expr = symbol.getAssignment().as<ast::AssignmentExpression>();
		ast_invariant(expr, !expr.timingControl);

		if (expr.left().kind == ast::ExpressionKind::Streaming) {
			auto& stream_lexpr = expr.left().as<ast::StreamingConcatenationExpression>();

			ir::Value rvalue = netlist.eval(expr.right());
			VariableBits lvalue = netlist.eval.streaming_lhs(stream_lexpr);
			ast_invariant(expr, (uint64_t)rvalue.size() >= lvalue.bitwidth());

			netlist.add_continuous_driver(lvalue, rvalue.extract(0, lvalue.bitwidth()));
			return;
		}

		if (ast::SimpleAssignmentPatternExpression::isKind(expr.left().kind)) {
			auto &pattern_lexpr = expr.left().as<ast::SimpleAssignmentPatternExpression>();

			ir::Value rvalue = netlist.eval(expr.right());
			ir::Value link;
			auto els = pattern_lexpr.elements();
			for (auto it = els.rbegin(); it != els.rend(); it++) {
				ast_invariant(**it, (*it)->kind == ast::ExpressionKind::Assignment);
				auto &inner_assign = (*it)->as<ast::AssignmentExpression>();
				link.append(netlist.eval.connection_lhs(inner_assign));
			}
			netlist.connect(link, rvalue);
			return;
		}

#ifndef SLANG_NO_YOSYS
		if (ast::ConditionalExpression::isKind(expr.right().kind)) {
			auto &ternary = expr.right().as<ast::ConditionalExpression>();
			auto lhs_value = ternary.left().eval(netlist.eval.const_);
			auto rhs_value = ternary.right().eval(netlist.eval.const_);
			bool lhs_z = lhs_value.isInteger() && (lhs_value.integer().countZs() == lhs_value.integer().getBitWidth());
			bool rhs_z = rhs_value.isInteger() && (rhs_value.integer().countZs() == rhs_value.integer().getBitWidth());

			if (lhs_z || rhs_z) {
				auto canvas = netlist.backend->canvas;
				require(ternary, ternary.conditions.size() == 1);
				require(ternary, !ternary.conditions[0].pattern);
				ir::Value enable = netlist.eval(*(ternary.conditions[0].expr));
				auto lvalue = netlist.eval.lhs(expr.left());
				// One statement each, as the evaluation order of function arguments is unspecified
				ir::Value data = lhs_z ? netlist.eval(ternary.right()) : netlist.eval(ternary.left());
				ir::Net tri_enable = lhs_z ? netlist.LogicNot(enable) : netlist.ReduceBool(enable);
				auto id = netlist.backend->new_id();
				ir::Value target = netlist.convert_static(lvalue);
				auto cell = canvas->addTribuf(id, data.raw(), tri_enable.raw(), target);
				netlist.register_driven(lvalue);
				transfer_attrs(netlist, symbol, cell);
				return;
			}
		}
#endif

		ir::Value rvalue = netlist.eval(expr.right());
		netlist.add_continuous_driver(netlist.eval.lhs(expr.left()), rvalue);
	}

	void handle(const ast::GenerateBlockSymbol &sym)
	{
		if (sym.isUninstantiated)
			return;
		visitDefault(sym);
	}

	void handle(const ast::GenerateBlockArraySymbol &sym)
	{
		visitDefault(sym);
	}

	void detect_memories(const ast::InstanceBodySymbol &body)
	{
		mem_detect.process(body);
		netlist.detected_memories = mem_detect.memory_candidates;
	}

	void add_internal_wires(const ast::InstanceBodySymbol &body)
	{
		std::unordered_set<const slang::ast::SubroutineSymbol *> visited_subroutines;
		body.visit(ast::makeVisitor([&](auto&, const ast::ValueSymbol &sym) {
			if (!sym.getType().isFixedSize())
				return;

			if (sym.kind != ast::SymbolKind::Variable
					&& sym.kind != ast::SymbolKind::Net
					&& sym.kind != ast::SymbolKind::FormalArgument)
				return;

			if (ast::VariableSymbol::isKind(sym.kind)
					&& sym.as<ast::VariableSymbol>().lifetime == ast::VariableLifetime::Automatic)
				return;

			if (sym.kind == ast::SymbolKind::Net) {
				auto &net = sym.as<ast::NetSymbol>();
				switch (net.netType.netKind) {
				case ast::NetType::TriAnd:
				case ast::NetType::TriOr:
				case ast::NetType::Tri0:
				case ast::NetType::Tri1:
				case ast::NetType::TriReg:
				case ast::NetType::Supply0:
				case ast::NetType::Supply1:
					{
						auto &diag = netlist.add_diag(diag::NetTypeUnsupported, sym.location);
						diag << net.netType.name;
					}
					break;
				default:
					break;
				}
			}

			std::string kind{ast::toString(sym.kind)};
			log_debug("Adding %s (%s)\n", netlist.id(sym).c_str(), kind.c_str());

			if (netlist.is_deferred_symbol(sym)) {
				// Preserve declaration-order variable numbering without
				// materializing a signal.
				if (ast::VariableSymbol::isKind(sym.kind) &&
						sym.as<ast::VariableSymbol>().lifetime == ast::VariableLifetime::Static)
					netlist.variables.from_symbol(&sym);
				return;
			}
			if (netlist.is_inferred_memory(sym)) {
				AttributeGuard guard(netlist);
#ifndef SLANG_NO_YOSYS
				guard.set(ID::hdlname, netlist.hdlname(sym));
#endif
				transfer_attrs(netlist, sym, guard);

				uint64_t width = sym.getType().getArrayElementType()->getBitstreamWidth();
				auto range = sym.getType().getFixedRange();
				ir::Memory *memory = netlist.backend->add_memory(netlist.id(sym), width, range);
				netlist.emitted_mems[&sym] = memory;
				log_debug("Memory inferred for variable %s ([%" PRId32 ":%" PRId32 "], width: %" PRIu64 ")\n",
						  netlist.id(sym).c_str(), range.left, range.right, width);
			} else {
				netlist.add_wire(sym);
			}
		}, [&](auto& visitor, const ast::InstanceSymbol& sym) {
			if (netlist.should_dissolve(sym))
				visitor.visitDefault(sym);
		}, [&](auto& visitor, const ast::CallExpression &call) {
			if (call.isSystemCall())
				return;
			auto* subroutine = std::get<0>(call.subroutine);
			subroutine->visit(visitor);
		}, [&](auto& visitor, const ast::SubroutineSymbol& subroutine) {
			if (visited_subroutines.contains(&subroutine))
				return;

			visited_subroutines.emplace(&subroutine);
			visitor.visitDefault(subroutine);
		}, [&](auto& visitor, const ast::GenerateBlockSymbol& sym) {
			/* stop at uninstantiated generate blocks */
			if (sym.isUninstantiated)
				return;
			visitor.visitDefault(sym);
		}));
	}

	void handle(const ast::InstanceBodySymbol &body)
	{
		if (&body == &netlist.realm) {
#ifndef SLANG_NO_YOSYS
			// This is the containing instance body for this netlist;
			// find inferred memories. Without Yosys there is no memory
			// lowering, so nothing is ever inferred as a memory and the
			// memory read/write handling stays unreachable.
			detect_memories(body);
#endif
			// add all internal wires before we enter the body
			add_internal_wires(body);
			// Evaluate inline initializers on variables
			evaluate_decl_initializers(netlist);
			// Visit the body for the bulk of processing
			visitDefault(body);
			// Now transfer initializers (possibly updated from initial statements)
			// onto the netlist
			finalize_variable_initialization(netlist);
			finalize_special_nets(netlist);
		} else {
			visitDefault(body);
		}
	}

	void handle(const ast::ClockingBlockSymbol& symbol) {
		if (!netlist.settings.ignore_timing.value_or(false))
			netlist.add_diag(diag::GenericTimingUnsyn, symbol.location);
	}

	void handle(const ast::Type&) {}
	void handle(const ast::NetType&) {}
	void handle(const ast::ForwardingTypedefSymbol&) {}
	void handle(const ast::TransparentMemberSymbol&) {}
	void handle(const ast::SubroutineSymbol&) {}
	void handle(const ast::ParameterSymbol&) {}
	void handle(const ast::TypeParameterSymbol&) {}
	void handle(const ast::WildcardImportSymbol&) {}
	void handle(const ast::ExplicitImportSymbol&) {}
	void handle(const ast::GenvarSymbol&) {}
	void handle(const ast::VariableSymbol&) {}
	void handle(const ast::EmptyMemberSymbol&) {}
	void handle(const ast::ModportSymbol&) {}

	void handle(const ast::InterfacePortSymbol &symbol)
	{
		if (symbol.getParentScope()->getContainingInstance() != &netlist.realm)
			return;

		// Only handle top-level interface ports. For submodules with interface ports
		// in keep-hierarchy mode, the parent's processing already sets up port wires.
		auto *parent_scope = netlist.realm.parentInstance->getParentScope();
		if (!parent_scope || parent_scope->asSymbol().kind != ast::SymbolKind::Root)
			return;

		auto [iface_sym, ref_modport] = symbol.getConnection();
		if (!iface_sym || !ref_modport)
			return;
		if (iface_sym->kind != ast::SymbolKind::Instance)
			return;

#ifndef SLANG_NO_YOSYS
		iface_sym->visit(ast::makeVisitor(
			[&](auto &visitor, const ast::ModportSymbol &modport) {
				if (!modport.name.compare(ref_modport->name))
					visitor.visitDefault(modport);
			},
			[&](auto &, const ast::ModportPortSymbol &port) {
				RTLIL::Wire *w = netlist.wire(port).raw().as_wire();
				assert_invariant(w);
				switch (port.direction) {
				case ast::ArgumentDirection::In:
					netlist.register_driven(netlist.variables.from_symbol(&port));
					w->port_input = true;
					break;
				case ast::ArgumentDirection::Out:
					w->port_output = true;
					break;
				case ast::ArgumentDirection::InOut:
					netlist.register_driven(netlist.variables.from_symbol(&port));
					w->port_input = true;
					w->port_output = true;
					break;
				case ast::ArgumentDirection::Ref:
					netlist.add_diag(diag::RefUnsupported, port.location);
					break;
				default:
					assert_invariant(false && "unreachable");
				}
			}
		));
#else
		auto &d = netlist.add_diag(diag::IfacePortUnsupported, symbol.location);
		d << netlist.realm.parentInstance->body.name;
#endif
	}
	void handle(const ast::GenericClassDefSymbol&) {}
	void handle(const ast::LetDeclSymbol&) {}
	void handle(const ast::SpecparamSymbol&) {}
	void handle(const ast::DefParamSymbol&) {}
	void handle(const ast::SpecifyBlockSymbol &sym) {
		visitDefault(sym);
	}

	#ifndef SLANG_NO_YOSYS
		struct SpecifyTriple {
			RTLIL::Const t_min, t_avg, t_max;
		};
	
		SpecifyTriple eval_specify_triple(const ast::Expression &expr)
		{
			auto eval = [&](const ast::Expression &part) -> std::optional<RTLIL::Const> {
				auto value = part.eval(netlist.eval.const_);
				std::optional<RTLIL::Const> result_opt = convert_const_rtlil(netlist, value, part.sourceRange.start());
				ast_invariant(part, result_opt);
				RTLIL::Const result = *result_opt;
				if (value.isInteger() && value.integer().isSigned())
					result.flags |= RTLIL::CONST_FLAG_SIGNED;
				return result;
			};
	
			if (expr.kind == ast::ExpressionKind::MinTypMax) {
				auto &triple = expr.as<ast::MinTypMaxExpression>();
				auto min = eval(triple.min());
				auto typ = eval(triple.typ());
				auto max = eval(triple.max());
				ast_invariant(expr, min && typ && max);
				return SpecifyTriple{*min, *typ, *max};
			}
			auto value = eval(expr);
			ast_invariant(expr, value);
			return SpecifyTriple{*value, *value, *value};
		}
	#endif
	
	void handle(const ast::TimingPathSymbol &path)
	{
	#ifndef SLANG_NO_YOSYS
		using Path = ast::TimingPathSymbol;

		auto en_expr = path.getConditionExpr();
		auto src_exprs = path.getInputs();
		auto dest_exprs = path.getOutputs();
		auto oper = path.connectionKind;
		auto delays = path.getDelays();
		auto dat_expr = path.getEdgeSourceExpr();

		auto count = delays.size();
		ast_invariant(path, count == 1 || count == 2 || count == 3 || count == 6 || count == 12);
		
		if (count > 2)
			netlist.add_diag(diag::SpecifyExtraDelaysIgnored, path.location);

		SpecifyTriple rise_triple = eval_specify_triple(*delays[0]);
		int fall_idx = delays.size() == 1 ? 0 : 1;
		SpecifyTriple fall_triple = eval_specify_triple(*delays[fall_idx]);
		
		RTLIL::IdString type = dat_expr ? ID($specify3) : ID($specify2);

		auto en = en_expr ? netlist.eval(*en_expr) : ir::Net(Trit::S1);
		auto dat = dat_expr ? std::optional(netlist.eval(*dat_expr)) : std::nullopt;
		bool full = oper == Path::ConnectionKind::Full;	

		auto src_dst_pen = path.polarity != Path::Polarity::Unknown;
		auto src_dst_pol = path.polarity == Path::Polarity::Positive;

		auto edge_en = path.edgeIdentifier != ast::EdgeKind::None;
		auto edge_pol = path.edgeIdentifier == ast::EdgeKind::PosEdge;

		auto dat_dst_pen = path.edgePolarity != Path::Polarity::Unknown;
		auto dat_dst_pol = path.edgePolarity == Path::Polarity::Positive;
		
		for (auto &src_e : src_exprs) {
			for (auto &dst_e : dest_exprs) {

				auto src = netlist.eval(*src_e);
				auto dst = netlist.eval(*dst_e);			
				if (!full && src.size() != dst.size()) {
					netlist.add_diag(diag::SpecifyParallelWidthMismatch, slang::SourceRange(src_e->sourceRange.start(), dst_e->sourceRange.end()))
							<< src.size() << dst.size();
					return;
				}
				
				auto cell = netlist.backend->canvas->addCell(
							netlist.backend->new_id(), type);
				transfer_attrs(netlist, path, cell);
				
				cell->setPort(ID::SRC, src);
				cell->setPort(ID::DST, dst);
				cell->setPort(ID::EN, en);
				cell->setParam(ID::SRC_WIDTH, int(src.size()));
				cell->setParam(ID::DST_WIDTH, int(dst.size()));
				cell->setParam(ID::FULL, RTLIL::Const(full, 1));
				cell->setParam(ID::SRC_DST_PEN, RTLIL::Const(src_dst_pen, 1));
				cell->setParam(ID::SRC_DST_POL, RTLIL::Const(src_dst_pol, 1));
				if (dat) {
					cell->setPort(ID::DAT, *dat);
					cell->setParam(ID::DAT_DST_PEN, RTLIL::Const(dat_dst_pen, 1));
					cell->setParam(ID::DAT_DST_POL, RTLIL::Const(dat_dst_pol, 1));
					cell->setParam(ID::EDGE_EN, RTLIL::Const(edge_en, 1));
					cell->setParam(ID::EDGE_POL, RTLIL::Const(edge_pol, 1));
				}
				cell->setParam(ID::T_RISE_MIN, rise_triple.t_min);
				cell->setParam(ID::T_RISE_TYP, rise_triple.t_avg);
				cell->setParam(ID::T_RISE_MAX, rise_triple.t_max);
				cell->setParam(ID::T_FALL_MIN, fall_triple.t_min);
				cell->setParam(ID::T_FALL_TYP, fall_triple.t_avg);
				cell->setParam(ID::T_FALL_MAX, fall_triple.t_max);
			}
		}
	#endif
	}

	void handle(const ast::SystemTimingCheckSymbol &check)
	{
#ifndef SLANG_NO_YOSYS
		auto &syntax = check.getSyntax()
				->as<slang::syntax::SystemTimingCheckSyntax>();
		std::string rule_name(syntax.name.valueText());
		if (rule_name != "$setup" && rule_name != "$hold" && rule_name != "$setuphold" &&
				rule_name != "$removal" && rule_name != "$recovery" && rule_name != "$recrem" &&
				rule_name != "$skew" && rule_name != "$timeskew" && rule_name != "$fullskew" &&
				rule_name != "$nochange") {
			netlist.add_diag(diag::SpecifyRuleUnsupported, check.location) << rule_name;
			return;
		}

		auto args = check.getArguments();
		if (args.size() != 3 && args.size() != 4) {
			netlist.add_diag(diag::SpecifyRuleArgumentsUnsupported, check.location) << rule_name;
			return;
		}
		for (const auto &arg : args) {
			if (!arg.expr) {
				netlist.add_diag(diag::SpecifyRuleMissingArgument, check.location) << rule_name;
				return;
			}
			if (!arg.edgeDescriptors.empty() || arg.edge == ast::EdgeKind::BothEdges) {
				netlist.add_diag(diag::SpecifyRuleEdgeUnsupported, arg.expr->sourceRange) << rule_name;
				return;
			}
		}

		auto src_pen = RTLIL::Const(args[0].edge != ast::EdgeKind::None, 1);
		auto src_pol = RTLIL::Const(args[0].edge == ast::EdgeKind::PosEdge, 1);
		auto src_expr = netlist.eval(*args[0].expr);
		auto src_en = args[0].condition
				? netlist.eval(*args[0].condition) : ir::Net(Trit::S1);

		auto dst_pen = RTLIL::Const(args[1].edge != ast::EdgeKind::None, 1);
		auto dst_pol = RTLIL::Const(args[1].edge == ast::EdgeKind::PosEdge, 1);
		auto dst_expr = netlist.eval(*args[1].expr);
		auto dst_en = args[1].condition
				? netlist.eval(*args[1].condition) : ir::Net(Trit::S1);

		SpecifyTriple limit = eval_specify_triple(*args[2].expr);
		std::optional<SpecifyTriple> limit2 = std::nullopt;
		if (args.size() == 4) {
			limit2 = eval_specify_triple(*args[3].expr);
		}
		RTLIL::Const zero(0);
		zero.flags |= RTLIL::CONST_FLAG_SIGNED;

		auto cell = netlist.backend->canvas->addCell(netlist.backend->new_id(), ID($specrule));
		transfer_attrs(netlist, check, cell);

		cell->setParam(ID::TYPE, RTLIL::Const(rule_name));
		cell->setParam(ID::T_LIMIT_MIN, limit.t_min);
		cell->setParam(ID::T_LIMIT_TYP, limit.t_avg);
		cell->setParam(ID::T_LIMIT_MAX, limit.t_max);
		cell->setParam(ID::T_LIMIT2_MIN, limit2 ? limit2->t_min : zero);
		cell->setParam(ID::T_LIMIT2_TYP, limit2 ? limit2->t_avg : zero);
		cell->setParam(ID::T_LIMIT2_MAX, limit2 ? limit2->t_max : zero);
		cell->setParam(ID::SRC_PEN, src_pen);
		cell->setParam(ID::SRC_POL, src_pol);
		cell->setParam(ID::DST_PEN, dst_pen);
		cell->setParam(ID::DST_POL, dst_pol);
		cell->setPort(ID::SRC_EN, src_en);
		cell->setPort(ID::SRC, src_expr);
		cell->setPort(ID::DST_EN, dst_en);
		cell->setPort(ID::DST, dst_expr);
		cell->setParam(ID::SRC_WIDTH, int(src_expr.size()));
		cell->setParam(ID::DST_WIDTH, int(dst_expr.size()));
#endif
	}

	void handle(const ast::StatementBlockSymbol &sym)
	{
		visitDefault(sym);
	}

	void handle(const ast::InstanceArraySymbol &sym)
	{
		visitDefault(sym);
	}

	void handle(const ast::PrimitiveInstanceSymbol &sym)
	{
#ifndef SLANG_NO_YOSYS
		auto ports = sym.getPortConnections();
		auto type = sym.primitiveType.name;
		auto id = (!sym.name.compare("")) ? netlist.backend->new_id() : netlist.id(sym);
		RTLIL::IdString op;
		bool inv_y = false;
		RTLIL::Cell *cell = nullptr;
		ast_invariant(sym, ports.front()->kind == ast::ExpressionKind::Assignment);
		auto &assign = ports.front()->as<ast::AssignmentExpression>();
		auto y = netlist.eval.connection_lhs(assign);
		switch (sym.primitiveType.primitiveKind) {
		case ast::PrimitiveSymbol::PrimitiveKind::NInput:
			{
				// and, or, xor, xnor, nand, nor
				if (!type.compare("and")) {
					op = (ports.size() == 3) ? ID($and) : ID($reduce_and);
				} else if (!type.compare("or")) {
					op = (ports.size() == 3) ? ID($or) : ID($reduce_or);
				} else if (!type.compare("nand")) {
					op = (ports.size() == 3) ? ID($and) : ID($reduce_and);
					inv_y = 1;
				} else if (!type.compare("nor")) {
					op = (ports.size() == 3) ? ID($or) : ID($reduce_or);
					inv_y = 1;
				} else if (!type.compare("xor")) {
					op = (ports.size() == 3) ? ID($xor) : ID($reduce_xor);
				} else if (!type.compare("xnor")) {
					op = (ports.size() == 3) ? ID($xnor) : ID($reduce_xnor);
				} else {
					ast_unreachable(sym);
				}
				cell = netlist.backend->canvas->addCell(id, op);
				if (ports.size() == 3) {
					// word-level primitive cell for 2 input ports
					cell->setPort(ID::A, netlist.eval(*ports[1]));
					cell->setPort(ID::B, netlist.eval(*ports[2]));
				} else {
					// reduce_* cell for 3 or more input ports
					RTLIL::SigSpec a;
					for (auto port : ports)
						if (port != ports.front())
							a.append(netlist.eval(*port));
					cell->setPort(ID::A, a);
				}
				cell->setPort(ID::Y, y);
				break;
			}
		case ast::PrimitiveSymbol::PrimitiveKind::NOutput:
			{
				// buf, not
				// Last port is input, all others are outputs
				if (!type.compare("buf")) {
					op = ID($buf);
				} else if (!type.compare("not")) {
					op = ID($not);
				} else {
					ast_unreachable(sym);
				}
				cell = netlist.backend->canvas->addCell(id, op);
				cell->setPort(ID::A, netlist.eval(*(ports.back())));
				cell->setPort(ID::Y, y);
				for (auto port : ports) {
					if (port != ports.front() && port != ports.back()) {
						auto &assign = port->as<ast::AssignmentExpression>();
						netlist.backend->canvas->connect(cell->getPort(ID::Y), netlist.eval.connection_lhs(assign));
					}
				}
				break;
			}
		case ast::PrimitiveSymbol::PrimitiveKind::UserDefined:
			{
				if (settings.udp_handling.has_value() && *settings.udp_handling == UdpHandleMode::blackboxes) {
					RTLIL::Cell *cell = netlist.backend->canvas->addCell(id, RTLIL::escape_id(std::string(sym.primitiveType.name)));
					cell->set_string_attribute(ID::hdlname, netlist.hdlname(sym));
					transfer_attrs(netlist, sym, cell);
					const auto& ports = sym.primitiveType.ports;

					for (size_t i = 0; i < sym.getPortConnections().size(); ++i) {
						const auto *conn= sym.getPortConnections()[i];
						if (!conn)
							continue;

						const auto& port = ports[i];
						if (port->direction != ast::PrimitivePortDirection::In) {
							auto &assign = conn->as<ast::AssignmentExpression>();
							cell->setPort(RTLIL::escape_id(std::string(port->name)), netlist.eval.connection_lhs(assign));
						} else {
							cell->setPort(RTLIL::escape_id(std::string(port->name)), netlist.eval(*conn));
						}
					}
				} else {
					netlist.add_diag(diag::UdpUnsupported, sym.location);
				}
				return;
			}
		default:
			{
				if (!type.compare("pulldown")) {
					// pulldown is equivalent to: buffer with constant 0 input
					cell = netlist.backend->canvas->addCell(id, ID($buf));
					cell->setPort(ID::A, RTLIL::S0);
					cell->setPort(ID::Y, y);
				} else if (!type.compare("pullup")) {
					// pullup is equivalent to: buffer with constant 1 input
					cell = netlist.backend->canvas->addCell(id, ID($buf));
					cell->setPort(ID::A, RTLIL::S1);
					cell->setPort(ID::Y, y);
				} else if (!type.compare("bufif0") || !type.compare("bufif1") ||
				           !type.compare("notif0") || !type.compare("notif1") ||
					         !type.compare("pmos")   || !type.compare("rpmos")  ||
					         !type.compare("nmos")   || !type.compare("rnmos")) {
					// These are all tri-state buffers, some having inverted enable/output
					// Use $mux instead of $tribuf to avoid Yosys issues...
					bool inv_a = false;
					bool inv_en = false;
					if (!type.compare("notif0")) {
						inv_a = inv_en = true;
					} else if (!type.compare("notif1")) {
						inv_a = true;
					} else if (!type.compare("bufif0")) {
						inv_en = true;
					} else if (!type.compare("pmos")) {
						inv_en = true;
					} else if (!type.compare("rpmos")) {
						inv_en = true;
					}
					auto in = netlist.eval(*ports[1]);
					if (inv_a) {
						auto mid_wire = netlist.add_placeholder_signal(in.size(), id + "_mid", true);
						auto inv_cell = netlist.backend->canvas->addNot(id + "_ainv", in, mid_wire);
						in = mid_wire;
						transfer_attrs(netlist, sym, inv_cell);
					}
					auto en = netlist.eval(*ports[2]);
					if (inv_en) {
						auto mid_wire = netlist.add_placeholder_signal(1, id + "_en", true);
						auto inv_cell = netlist.backend->canvas->addNot(id + "_eninv", en, mid_wire);
						en = mid_wire;
						transfer_attrs(netlist, sym, inv_cell);
					}
					cell = netlist.backend->canvas->addCell(id, ID($_TBUF_));
					cell->setPort(ID::A, in);
					cell->setPort(ID::E, en);
					cell->setPort(ID::Y, y);
				} else if (!type.compare("cmos") || !type.compare("rcmos")) {
					// cmos (w, datain, ncontrol, pcontrol);
					// is equivalent to:
					// nmos (w, datain, ncontrol); pmos (w, datain, pcontrol);
					// Use $mux instead of $tribuf to avoid Yosys issues...
					auto a = netlist.eval(*ports[1]);
					auto n_en = netlist.eval(*ports[2]);
					auto p_en = netlist.eval(*ports[3]);
					auto nmos = netlist.backend->canvas->addMux(id + "_n", RTLIL::Sz, a, n_en, y);
					auto pmos = netlist.backend->canvas->addMux(id + "_p", a, RTLIL::Sz, p_en, y);
					transfer_attrs(netlist, sym, nmos);
					cell = pmos; // transfer_attrs to pmos after switch block
				} else {
					// bidir (tran/rtran/tranif0/rtranif0/tranif1/rtranif1) are unsupported
					netlist.add_diag(diag::PrimTypeUnsupported, sym.location) << type;
				}
			}
		}

		if (!cell) {
			// We've encountered an error - let's stop right here
			return;
		}

		cell->fixup_parameters();
		transfer_attrs(netlist, sym, cell);
		if (inv_y) {
			// Invert output signal where needed
			netlist.backend->canvas->rename(cell->name, id + "_yinv");
			auto mid_wire = netlist.add_placeholder_signal(y.size(), id + "_mid", true);
			auto inv_cell = netlist.backend->canvas->addNot(id, mid_wire, y);
			cell->setPort(ID::Y, mid_wire);
			transfer_attrs(netlist, sym, inv_cell);
		}
#else
		netlist.add_diag(diag::PrimTypeUnsupported, sym.location)
				<< std::string{sym.primitiveType.name};
#endif
	}

	void handle(const ast::PropertySymbol &sym) {
		if (!netlist.settings.ignore_assertions.value_or(false)) {
			netlist.add_diag(diag::SVAUnsupported, sym.location);
		}
	}

	void handle(const ast::Symbol &sym)
	{
		unimplemented(sym);
	}
};

static void build_hierpath2(NetlistContext &netlist,
							std::ostringstream &s, const ast::Scope *scope,
							const std::string &sep = ".")
{
	if (!scope ||
		static_cast<const ast::Scope *>(&netlist.realm) == scope)
		return;

	if (netlist.scopes_remap.count(scope)) {
		s << netlist.scopes_remap.at(scope) << sep;
		return;
	}

	const ast::Symbol *symbol = &scope->asSymbol();

	if (symbol->kind == ast::SymbolKind::InstanceBody)
		symbol = symbol->as<ast::InstanceBodySymbol>().parentInstance;
	if (symbol->kind == ast::SymbolKind::CheckerInstanceBody)
		symbol = symbol->as<ast::CheckerInstanceBodySymbol>().parentInstance;

	if (auto parent = symbol->getParentScope())
		build_hierpath2(netlist, s, parent, sep);

	if (symbol->kind == ast::SymbolKind::GenerateBlockArray) {
		auto &array = symbol->as<ast::GenerateBlockArraySymbol>();
		s << array.getExternalName();
	} else if (symbol->kind == ast::SymbolKind::GenerateBlock) {
		auto &block = symbol->as<ast::GenerateBlockSymbol>();
		if (auto index = block.getArrayIndex()) {
			s << "[" << index->toString(slang::LiteralBase::Decimal, false) << "]" << sep;
		} else {
			s << block.getExternalName() << sep;
		}
	} else if (symbol->kind == ast::SymbolKind::Instance ||
			   symbol->kind == ast::SymbolKind::CheckerInstance) {
		s << symbol->name;

		auto &inst = symbol->as<ast::InstanceSymbolBase>();
		if (!inst.arrayPath.empty()) {
			slang::SmallVector<slang::ConstantRange, 8> dimensions;
			inst.getArrayDimensions(dimensions);

			for (size_t i = 0; i < inst.arrayPath.size(); i++)
				s << "[" << ((int) inst.arrayPath[i]) + dimensions[i].lower() << "]";
		}

		s << sep;
	} else if (symbol->kind == ast::SymbolKind::InstanceArray) {
		s << symbol->name;
	} else if (!symbol->name.empty()) {
		s << symbol->name << sep;
	} else if (symbol->kind == ast::SymbolKind::StatementBlock) {
		s << "$" << (int) symbol->getIndex() << sep;
	}
}

static bool build_hierpath3(const ast::Scope *relative_to,
							std::ostringstream &s, const ast::Scope *scope)
{
	assert_invariant(scope);

	if (relative_to == scope)
		return false;

	const ast::Symbol *symbol = &scope->asSymbol();

	if (symbol->kind == ast::SymbolKind::InstanceBody)
		symbol = symbol->as<ast::InstanceBodySymbol>().parentInstance;
	if (symbol->kind == ast::SymbolKind::CheckerInstanceBody)
		symbol = symbol->as<ast::CheckerInstanceBodySymbol>().parentInstance;

	bool pending;
	if (auto parent = symbol->getParentScope()) {
		pending = build_hierpath3(relative_to, s, parent);
	} else {
		assert_invariant(false && "unreachable");
	}

	if ((symbol->kind == ast::SymbolKind::GenerateBlockArray ||
			symbol->kind == ast::SymbolKind::GenerateBlock ||
			symbol->kind == ast::SymbolKind::Instance ||
			symbol->kind == ast::SymbolKind::CheckerInstance ||
			!symbol->name.empty() ||
			symbol->kind == ast::SymbolKind::StatementBlock) &&
			pending) {
		s << ".";
		pending = false;
	}

	if (symbol->kind == ast::SymbolKind::GenerateBlockArray) {
		auto &array = symbol->as<ast::GenerateBlockArraySymbol>();
		s << array.getExternalName();
	} else if (symbol->kind == ast::SymbolKind::GenerateBlock) {
		auto &block = symbol->as<ast::GenerateBlockSymbol>();
		if (auto index = block.getArrayIndex()) {
			s << "[" << index->toString(slang::LiteralBase::Decimal, false) << "]";
		} else {
			s << block.getExternalName();
		}

		pending = true;
	} else if (symbol->kind == ast::SymbolKind::Instance ||
			   symbol->kind == ast::SymbolKind::CheckerInstance) {
		s << symbol->name;

		auto &inst = symbol->as<ast::InstanceSymbolBase>();
		if (!inst.arrayPath.empty()) {
			slang::SmallVector<slang::ConstantRange, 8> dimensions;
			inst.getArrayDimensions(dimensions);

			for (size_t i = 0; i < inst.arrayPath.size(); i++)
				s << "[" << ((int) inst.arrayPath[i]) + dimensions[i].lower() << "]";
		}

		pending = true;
	} else if (symbol->kind == ast::SymbolKind::InstanceArray) {
		s << symbol->name;
	} else if (!symbol->name.empty()) {
		s << symbol->name;

		pending = true;
	} else if (symbol->kind == ast::SymbolKind::StatementBlock) {
		s << "$" << (int) symbol->getIndex();

		pending = true;
	}

	return pending;
}

std::string hierpath_relative_to(const ast::Scope *relative_to, const ast::Scope *scope)
{
	std::ostringstream path;
	build_hierpath3(relative_to, path, scope);
	return path.str();
}

std::string build_hiername(NetlistContext &netlist, const ast::Symbol &symbol,
						   const std::string &sep)
{
	std::ostringstream path;
	build_hierpath2(netlist, path, symbol.getParentScope(), sep);
	path << symbol.name;

	if (symbol.kind == ast::SymbolKind::Instance ||
			symbol.kind == ast::SymbolKind::PrimitiveInstance) {
		auto &inst = symbol.as<ast::InstanceSymbolBase>();
		if (!inst.arrayPath.empty()) {
			slang::SmallVector<slang::ConstantRange, 8> dimensions;
			inst.getArrayDimensions(dimensions);
			for (size_t i = 0; i < inst.arrayPath.size(); i++)
				path << "[" << ((int) inst.arrayPath[i]) + dimensions[i].lower() << "]";
		}
	}

	return path.str();
}

std::string NetlistContext::id(const ast::Symbol &symbol)
{
#ifdef SLANG_NO_YOSYS
	return build_hiername(*this, symbol, ".");
#else
	return RTLIL::escape_id(build_hiername(*this, symbol, "."));
#endif
}

std::string NetlistContext::unescaped_id(const ast::Symbol &symbol)
{
	return build_hiername(*this, symbol, ".");
}

std::string NetlistContext::id(const ast::ValueSymbol &symbol)
{
	return id(static_cast<const ast::Symbol &>(symbol));
}

std::string NetlistContext::hdlname(const ast::Symbol &symbol)
{
	return build_hiername(*this, symbol, " ");
}

bool is_special_net_type(const ast::NetType &type)
{
	switch (type.netKind) {
		case ast::NetType::WAnd:
		case ast::NetType::WOr:
		case ast::NetType::TriAnd:
		case ast::NetType::TriOr:
			return true;
		default:
			// Everything else is treated as an ordinary wire here. Net kinds
			// that are not supported are reported by add_internal_wires();
			// asserting here would preempt that diagnostic.
			return false;
	}
}

bool is_special_net(const ast::Symbol &symbol)
{
	return ast::NetSymbol::isKind(symbol.kind)
		&& is_special_net_type(symbol.as<ast::NetSymbol>().netType);
}

const ir::Value &NetlistContext::add_wire(const ast::ValueSymbol &symbol)
{
	auto &type = symbol.getType();

	AttributeGuard guard(*this);
#ifndef SLANG_NO_YOSYS
	guard.set(ID::hdlname, hdlname(symbol));
#else
	guard.set("hdlname", hdlname(symbol));
#endif
	transfer_attrs(*this, symbol, guard);

	ir::Value sig = add_placeholder_signal(type.getBitstreamWidth(), id(symbol), true);

	if (type.kind == ast::SymbolKind::PackedArrayType &&
			type.as<ast::PackedArrayType>().elementType.isScalar()) {
#ifndef SLANG_NO_YOSYS
		auto range = type.getFixedRange();
		auto *w = sig.raw_.as_wire();
		if (!range.isDescending())
			w->upto = true;
		w->start_offset = range.lower();
#endif
	}

	wire_cache[&symbol] = sig;
	// Numbering static variables here orders them by declaration, rather than by
	// their first use. Automatic variables are numbered at their nest level instead.
	if (!ast::VariableSymbol::isKind(symbol.kind) ||
			symbol.as<ast::VariableSymbol>().lifetime == ast::VariableLifetime::Static)
		variables.from_symbol(&symbol);
	if (ast::NetSymbol::isKind(symbol.kind)) {
		auto &net = symbol.as<ast::NetSymbol>();
		if (is_special_net_type(net.netType)) {
			special_net_symbols.push_back(&net);
		}
	}
	return wire_cache.at(&symbol);
}

void finalize_special_nets(NetlistContext &netlist)
{
#ifdef SLANG_NO_YOSYS
	for (auto symbol : netlist.special_net_symbols) {
		for (auto bit : VariableBits(netlist.variables.from_symbol(symbol))) {
			ast::UnaryOperator op;
			switch (symbol->netType.netKind) {
			case ast::NetType::WAnd:
			case ast::NetType::TriAnd:
				op = ast::UnaryOperator::BitwiseAnd;
				break;
			case ast::NetType::WOr:
			case ast::NetType::TriOr:
				op = ast::UnaryOperator::BitwiseOr;
				break;
			default:
				ast_unreachable(*symbol);
			}
			ir::Value reduced = netlist.backend->Unop(
				op, netlist.special_net_drivers[bit], /*a_signed=*/false, /*y_width=*/1);
			netlist.backend->connect(netlist.convert_static(bit), reduced);
		}
	}
#else
	for (auto symbol : netlist.special_net_symbols) {
		for (auto bit : VariableBits(netlist.variables.from_symbol(symbol))) {
			switch (symbol->netType.netKind) {
			case ast::NetType::WAnd:
			case ast::NetType::TriAnd: {
				netlist.backend->canvas->addReduceAnd(netlist.backend->new_id("wand"),
					netlist.special_net_drivers[bit],
					netlist.convert_static(bit));
				break;
			}
			case ast::NetType::WOr:
			case ast::NetType::TriOr: {
				netlist.backend->canvas->addReduceOr(netlist.backend->new_id("wor"),
					netlist.special_net_drivers[bit],
					netlist.convert_static(bit));
				break;
			}
			default:
				ast_unreachable(*symbol);
			}
		}
	}
#endif
}

bool NetlistContext::is_blackbox(const ast::DefinitionSymbol &sym, slang::Diagnostic *why_blackbox)
{
	if (sym.cellDefine)
		return true;

	if (settings.blackboxed_modules.contains(sym.name))
		return true;

	if (sym.getSourceLibrary() && sym.getSourceLibrary()->name == slang_frontend::BLACKBOX_LIBRARY)
		return true;

	for (auto attr : sym.getParentScope()->getCompilation().getAttributes(sym)) {
		if (attr->name == "blackbox"sv && !attr->getValue().isFalse()) {
			if (why_blackbox) {
				auto &note = why_blackbox->addNote(diag::NoteModuleBlackboxBecauseAttribute,
													attr->location);
				note << sym.name;
			}
			return true;
		}
	}

	if (settings.empty_blackboxes.value_or(false)) {
		if (why_blackbox) {
			auto &note = why_blackbox->addNote(diag::NoteModuleBlackboxBecauseEmpty, sym.location);
			note << sym.name;
		}
#ifndef SLANG_NO_YOSYS
		return is_decl_empty_module(*sym.getSyntax());
#else
		return false;
#endif
	}

	return false;
}

static const ast::AttributeSymbol *find_keep_hierarchy_attr(const ast::InstanceSymbol &sym)
{
	auto &compilation = sym.getParentScope()->getCompilation();
	for (const ast::Symbol *holder : {static_cast<const ast::Symbol *>(&sym),
			static_cast<const ast::Symbol *>(&sym.body.getDefinition())}) {
		for (auto attr : compilation.getAttributes(*holder)) {
			if (attr->name == "keep_hierarchy"sv)
				return attr;
		}
	}
	return nullptr;
}

bool NetlistContext::should_dissolve(const ast::InstanceSymbol &sym, slang::Diagnostic *why_not_dissolved)
{
	// blackboxes are never dissolved
	if (sym.isModule() && is_blackbox(sym.body.getDefinition())) {
		if (why_not_dissolved) {
			auto &note = why_not_dissolved->addNote(diag::NoteModuleNotDissolvedBecauseBlackbox, sym.location);
			note << sym.body.name;
			// insert note about blackbox reason
			is_blackbox(sym.body.getDefinition(), why_not_dissolved);
		}
		return false;
	}

	// interfaces are always dissolved
	if (sym.isInterface())
		return true;

	if (sym.isModule()) {
		for (auto *conn : sym.getPortConnections()) {
			if (conn->port.kind == ast::SymbolKind::Port) {
				auto &port = conn->port.as<ast::PortSymbol>();
				if (port.direction != ast::ArgumentDirection::InOut)
					continue;
				if (why_not_dissolved) {
					auto &note = why_not_dissolved->addNote(diag::NoteModuleNotDissolvedBecauseInOut, port.location);
					note << sym.body.name;
				}
				return false;
			}
			if (conn->port.kind == ast::SymbolKind::MultiPort) {
				auto &port = conn->port.as<ast::MultiPortSymbol>();
				if (port.direction != ast::ArgumentDirection::InOut)
					continue;
				if (why_not_dissolved) {
					auto &note = why_not_dissolved->addNote(diag::NoteModuleNotDissolvedBecauseInOut, port.location);
					note << sym.body.name;
				}
				return false;
			}
		}
	}

	if (sym.isModule()) {
		if (auto attr = find_keep_hierarchy_attr(sym)) {
			if (attr->getValue().isFalse())
				return true;

			if (why_not_dissolved) {
				auto &note = why_not_dissolved->addNote(diag::NoteModuleNotDissolvedBecauseAttribute, attr->location);
				note << sym.body.name;
			}

			return false;
		}
	}

	// the rest depends on the hierarchy mode
	switch (settings.hierarchy_mode()) {
	case SynthesisSettings::NONE:
		return true;
	case SynthesisSettings::BEST_EFFORT: {
		for (auto *conn : sym.getPortConnections()) {
			switch (conn->port.kind) {
			case ast::SymbolKind::Port:
			case ast::SymbolKind::MultiPort:
				break;
			case ast::SymbolKind::InterfacePort:
				if (!conn->getIfaceConn().second)
					return true;
				break;
			default:
				return true;
				break;
			}
		}

		if (!sym.isModule())
			return true;

		return false;
		}
	case SynthesisSettings::ALL:
		if (why_not_dissolved) {
			auto &note = why_not_dissolved->addNote(diag::NoteModuleNotDissolvedBecauseKeepHierarchy, sym.location);
			note << sym.body.name;
		}
		return false;
	default:
		return false;
	}
}

// clang-format on
std::vector<const ast::InstanceSymbol *> NetlistContext::collect_nondissolved_instances()
{
	std::vector<const ast::InstanceSymbol *> instances;

	realm.visit(ast::makeVisitor(
			[&](auto &visitor, const ast::InstanceSymbol &sym) {
				if (should_dissolve(sym))
					visitor.visitDefault(sym);
				else
					instances.push_back(&sym);
			},
			[&](auto &visitor, const ast::GenerateBlockSymbol &sym) {
				/* stop at uninstantiated generate blocks */
				if (sym.isUninstantiated)
					return;
				visitor.visitDefault(sym);
			}));

	return instances;
}
// clang-format off

const ast::InstanceBodySymbol *NetlistContext::find_symbol_realm(const ast::Symbol &symbol)
{
	const ast::Scope *scope = symbol.getParentScope();

	while (true) {
		const ast::Symbol &scope_symbol = scope->asSymbol();
		if (scope_symbol.kind == ast::SymbolKind::Root) {
			// For special cases when the hierarchical value
			// is outside the hierarchy of modules
			// (e.g. a static variable inside a package).
			return nullptr;
		}
		if (scope_symbol.kind == ast::SymbolKind::InstanceBody) {
			auto parent = scope_symbol.as<ast::InstanceBodySymbol>().parentInstance;
			assert_invariant(parent->getParentScope());
			if (parent->getParentScope()->asSymbol().kind == ast::SymbolKind::Root
					|| !should_dissolve(*parent)) {
				return &scope_symbol.as<ast::InstanceBodySymbol>();
			} else {
				scope = parent->getParentScope();
			}
		} else {
			scope = scope->asSymbol().getParentScope();
		}
	}
}

const ast::InstanceBodySymbol &NetlistContext::find_common_ancestor(const ast::InstanceBodySymbol &a,
																  	const ast::InstanceBodySymbol &b)
{
	auto path = [&](const ast::InstanceBodySymbol *body) -> std::vector<const ast::InstanceBodySymbol*> {
		std::vector<const ast::InstanceBodySymbol*> path;
		path.push_back(body);
		while (body->parentInstance->getParentScope()->asSymbol().kind !=
					ast::SymbolKind::Root) {
			body = find_symbol_realm(*body->parentInstance);
			assert_invariant(body);
			path.push_back(body);
			assert_invariant(body->parentInstance);
			assert_invariant(body->parentInstance->getParentScope());
		}
		std::reverse(std::begin(path), std::end(path));
		return path;
	};

	auto pa = path(&a);
	auto pb = path(&b);

	size_t i = 0;
	for (; i < std::min(pa.size(), pb.size()); i++) {
		if (pa[i] != pb[i])
			break;
	}
	assert_invariant(i > 0);
	return *pa[i - 1];
}

bool NetlistContext::check_hier_ref(const ast::ValueSymbol &symbol, slang::SourceRange range, bool silent)
{
	const ast::InstanceBodySymbol *symbol_realm = find_symbol_realm(symbol);
	if (!symbol_realm) {
		add_diag(diag::HierarchicalRefOutsideModulesUnsupported, range);
		return false;
	}

	if (symbol_realm != &realm) {
		auto &diag = add_diag(diag::ReferenceAcrossKeptHierBoundary, range);
		auto &common = find_common_ancestor(*symbol_realm, realm);
		if (!silent) {
			if (symbol_realm != &common) {
				// emit diagnostic for boundary on the hierarchical path to the symbol
				(void) should_dissolve(*symbol_realm->parentInstance, &diag);
			} else {
				// emit diagnostic for boundary on the hierarchical path to the expression
				(void) should_dissolve(*realm.parentInstance, &diag);
			}			
		}
		return false;
	}
	return true;
}

bool NetlistContext::is_deferred_symbol(const ast::ValueSymbol &symbol) const
{
	if (detected_memories.count(&symbol))
		return false;
	if (!ast::VariableSymbol::isKind(symbol.kind))
		return false;

	const auto &var = symbol.as<ast::VariableSymbol>();
	if (var.lifetime != ast::VariableLifetime::Static)
		return false;
	if (var.kind == ast::SymbolKind::FormalArgument)
		return true;

	// Static variables declared inside a subroutine (implicit return value,
	// static locals) are only observable through their signal if something
	// reads it explicitly outside the inlined call evaluation.
	for (const ast::Scope *scope = var.getParentScope(); scope;
			scope = scope->asSymbol().getParentScope()) {
		const ast::Symbol &parent = scope->asSymbol();
		if (parent.kind == ast::SymbolKind::Subroutine)
			return true;
		if (parent.kind == ast::SymbolKind::InstanceBody)
			return false;
	}
	return false;
}

void NetlistContext::emit_or_defer_driver(const VariableChunk &chunk,
		const ast::Symbol *attr_source, DeferredDriverFn emit)
{
	if (chunk.variable.kind == Variable::Static && chunk.variable.get_symbol() &&
			is_deferred_symbol(*chunk.variable.get_symbol()) &&
			!wire_cache.count(chunk.variable.get_symbol())) {
		auto wrapped = [this, attr_source, emit = std::move(emit)](ir::Value target) mutable {
			if (attr_source) {
				AttributeGuard guard(*this);
				transfer_attrs(*this, *attr_source, guard);
				emit(std::move(target));
			} else {
				emit(std::move(target));
			}
		};
		deferred_drivers[chunk.variable.get_symbol()].push_back(
				{chunk.base, chunk.length, std::move(wrapped)});
		return;
	}

	ir::Value target = convert_static(VariableBits(chunk));
	if (attr_source) {
		AttributeGuard guard(*this);
		transfer_attrs(*this, *attr_source, guard);
		emit(std::move(target));
	} else {
		emit(std::move(target));
	}
}

void NetlistContext::flush_deferred_drivers(const ast::Symbol *symbol, ir::Value signal)
{
	auto it = deferred_drivers.find(symbol);
	if (it == deferred_drivers.end())
		return;
	auto drivers = std::move(it->second);
	deferred_drivers.erase(it);

	for (auto &driver : drivers) {
		ir::Value target = signal.extract((int)driver.base, (int)driver.length);
		driver.emit(std::move(target));
	}
}

const ir::Value &NetlistContext::wire(const ast::Symbol &symbol)
{
	auto it = wire_cache.find(&symbol);
	if (it != wire_cache.end())
		return it->second;

	if (ast::ValueSymbol::isKind(symbol.kind) &&
			is_deferred_symbol(symbol.as<ast::ValueSymbol>())) {
		// A reader prompted materialization of a deferred function-local
		// static signal. Materialize the signal and any pending drivers.
		ir::Value sig = add_wire(symbol.as<ast::ValueSymbol>());
		flush_deferred_drivers(&symbol, sig);
		return wire_cache.at(&symbol);
	}

	wire_missing(*this, symbol);
}

ir::Value NetlistContext::convert_static(VariableBits bits)
{
	ir::Value ret;

	for (auto vchunk : bits.chunks()) {
		switch (vchunk.variable.kind) {
		case Variable::Static: {
			const ir::Value &signal = wire(*vchunk.variable.get_symbol());
			ret.append(signal.extract((int)vchunk.base, (int)vchunk.length));
			break;
		}
		case Variable::Dummy:
			ret.append(add_placeholder_signal(vchunk.length, "dummy"));
			break;
		default:
			assert_invariant(false && "unreachable");
		}
	}

	return ret;
}

NetlistContext::NetlistContext(
		std::unique_ptr<BackendGraphBuilder> backend,
		SynthesisSettings &settings,
		ast::Compilation &compilation,
		const ast::InstanceSymbol &instance)
	: settings(settings), compilation(compilation),
	  realm_instance(instance), realm(instance.body), eval(*this)
{
	GraphBuilder::backend = std::move(backend);
#ifndef SLANG_NO_YOSYS
	transfer_attrs(*this, instance.body.getDefinition(), GraphBuilder::backend->canvas);
#endif
	prepare_interface_ports();
}

NetlistContext::NetlistContext(
		NetlistContext &other,
		const ast::InstanceSymbol &instance)
	: NetlistContext(other.backend->start_new_graph(module_type_id(instance.body)), other.settings, other.compilation, instance)
{
}

void NetlistContext::prepare_interface_ports()
{
	// Set up scopes_remap and add wires for externally connected modport port symbols
	// so expressions and initializers can resolve them. This is done for any interface
	// conections on a kept module boundary, both at the top level and deeper in the design
	// hierarchy.
	//
	// For top-level modules with AllowTopLevelIfacePorts, slang creates synthetic
	// interface instances that live outside the realm body.

	auto *parent_scope = realm_instance.getParentScope();
	assert_invariant(parent_scope != nullptr);
	bool is_top_level = parent_scope->asSymbol().kind == ast::SymbolKind::Root;

	for (auto *conn : realm_instance.getPortConnections()) {
		if (conn->port.kind != ast::SymbolKind::InterfacePort)
			continue;

		slang::SourceLocation loc;
		if (auto expr = conn->getExpression()) {
			loc = expr->sourceRange.start();
		} else if (is_top_level) {
			loc = conn->port.location;
		} else {
			loc = realm_instance.location;
		}

		if (!conn->getIfaceConn().second) {
			add_diag(diag::ModportRequired, loc);
			disabled = true;
			continue;
		}

		visit_interface_elements(conn, [&](const ast::ModportSymbol &modport, std::string &hierpath_suffix) {
			scopes_remap[&static_cast<const ast::Scope&>(modport)] = std::string(conn->port.name) + hierpath_suffix;
			modport.visit(ast::makeVisitor([&](auto &, const ast::ModportPortSymbol &port) {
				if (!port.getType().isFixedSize())
					return;
#ifndef SLANG_NO_YOSYS
				ir::Value port_sig = add_wire(port);
				RTLIL::Wire *w = port_sig.raw_.as_wire();
				assert_invariant(w);
				switch (port.direction) {
				case ast::ArgumentDirection::In:
					register_driven(variables.from_symbol(&port));
					w->port_input = true;
					break;
				case ast::ArgumentDirection::Out:
					w->port_output = true;
					break;
				case ast::ArgumentDirection::InOut:
					register_driven(variables.from_symbol(&port));
					w->port_input = true;
					w->port_output = true;
					break;
				case ast::ArgumentDirection::Ref:
					add_diag(diag::RefUnsupported, port.location);
					break;
				default:
					assert_invariant(false && "unreachable");
				}
#else
				switch (port.direction) {
				case ast::ArgumentDirection::In:
				case ast::ArgumentDirection::InOut:
					register_driven(variables.from_symbol(&port));
					break;
				case ast::ArgumentDirection::Ref:
					add_diag(diag::RefUnsupported, port.location);
					break;
				default:
					break;
				}
#endif
			}));
		});
	}
}

NetlistContext::~NetlistContext()
{
	backend->finalize();
}

std::vector<slang::DiagCode> forbidden_diag_demotions = {
	slang::diag::UnknownSystemName
};

void catch_forbidden_options(slang::driver::Driver &driver) {
	slang::DiagnosticEngine &engine = driver.diagEngine;

	// FIXME: this doesn't catch demotions which are location specific via pragmas
	for (auto code : forbidden_diag_demotions) {
		if (engine.getSeverity(code, slang::SourceLocation::NoLocation) !=
				slang::DiagnosticSeverity::Error) {
			slang::Diagnostic demotion_diag(diag::ForbiddenDemotion, slang::SourceLocation::NoLocation);
			demotion_diag << engine.getOptionName(code);
			engine.issue(demotion_diag);
			engine.setSeverity(slang::diag::UnknownSystemName, slang::DiagnosticSeverity::Error);
		}
	}

	if (driver.options.compilationFlags[ast::CompilationFlags::LintMode]) {
		slang::Diagnostic diag(diag::OptionRequiresStandaloneSlang, slang::SourceLocation::NoLocation);
		diag << "--lint-only"sv;
		engine.issue(diag);
	}

	if (driver.options.compilationFlags[ast::CompilationFlags::IgnoreUnknownModules]) {
		engine.issue({diag::NoIgnoreUnknownModules, slang::SourceLocation::NoLocation});
	}
}

void fixup_options(SynthesisSettings &settings, slang::driver::Driver &driver)
{
	// Waivers can suppress error diagnostics that netlist construction depends
	// on, leaving error-typed AST nodes and undefined behavior downstream.
	if (!driver.options.waiverFiles.empty()) {
		slang::Diagnostic d(diag::OptionRequiresStandaloneSlang, slang::SourceLocation::NoLocation);
		d << "--waiver-file"sv;
		driver.diagEngine.issue(d);
		driver.options.waiverFiles.clear();
	}

	if (settings.compat_mode.has_value()) {
		slang::Diagnostic d(diag::DeprecatedOption, slang::SourceLocation::NoLocation);
		d << std::string_view("--compat-mode");
		driver.diagEngine.issue(d);
	}
	if (settings.extern_modules.has_value()) {
		slang::Diagnostic d(diag::DeprecatedOption, slang::SourceLocation::NoLocation);
		d << std::string_view("--extern-modules");
		driver.diagEngine.issue(d);
	}
	if (settings.no_proc.has_value()) {
		slang::Diagnostic d(diag::DeprecatedOption, slang::SourceLocation::NoLocation);
		d << std::string_view("--no-proc");
		driver.diagEngine.issue(d);
	}

	if (settings.formal.value_or(false)) {
		driver.options.defines.push_back("FORMAL=1");
	}
	if (!settings.formal.value_or(false) && !settings.no_synthesis_define.value_or(false)) {
		driver.options.defines.push_back("SYNTHESIS=1");
	}

	if (settings.allow_always_comb_latches.value_or(false))
		driver.diagEngine.setSeverity(diag::LatchInferredAlwaysComb, slang::DiagnosticSeverity::Warning);

	if (!settings.no_default_translate_off.value_or(false)) {
		auto &format_list = driver.options.translateOffOptions;
		format_list.insert(format_list.end(), {
			"pragma,synthesis_off,synthesis_on",
			"pragma,translate_off,translate_on",
			"synopsys,synthesis_off,synthesis_on",
			"synopsys,translate_off,translate_on",
			"synthesis,translate_off,translate_on",
			"xilinx,translate_off,translate_on",
		});
	}

	auto &flags = driver.options.compilationFlags;

	auto &disable_inst_caching = flags[ast::CompilationFlags::DisableInstanceCaching];
	if (!disable_inst_caching.has_value()) {
		disable_inst_caching = true;
	}
	settings.disable_instance_caching = disable_inst_caching.value();

	// we cannot handle references into unknown modules
	flags[ast::CompilationFlags::DisallowRefsToUnknownInstances] = true;

	// revisit slang#1326 in case of issues with this override
	auto &time_scale = driver.options.timeScale;
	if (!time_scale.has_value()) {
		time_scale = "1ns/1ns";
	}
}

void populate_netlist(HierarchyQueue &hqueue, NetlistContext &netlist)
{
	// Check population of the netlist isn't disabled as side effect
	// of a previously issued diagnostic
	if (!netlist.disabled) {
		PopulateNetlist populate(hqueue, netlist);
		netlist.realm.visit(populate);
	}
}

void add_internal_symbols(NetlistContext &netlist, const ast::InstanceBodySymbol &body)
{
	HierarchyQueue dummy_queue;
	PopulateNetlist populate(dummy_queue, netlist);
	populate.add_internal_wires(body);
}

#ifdef SLANG_NO_YOSYS

// clang-format on

static slang::SourceRange source_location(const ast::Symbol &obj)
{
	return slang::SourceRange(obj.location, obj.location);
}
static slang::SourceRange source_location(const ast::Expression &expr)
{
	return expr.sourceRange;
}
static slang::SourceRange source_location(const ast::Statement &stmt)
{
	return stmt.sourceRange;
}
static slang::SourceRange source_location(const ast::TimingControl &stmt)
{
	return stmt.sourceRange;
}

[[noreturn]] void error_(const char *file, int line, const char *condition)
{
	throw InternalError(
			"internal error at "s + file + ":" + std::to_string(line) + ": " + condition, {});
}

template <typename T>
[[noreturn]] void error_on_node__(const T &obj, const char *file, int line, const char *condition)
{
	throw InternalError("internal error at "s + file + ":" + std::to_string(line) + ": " +
								(condition ? condition : "reached code expected unreachable"),
			source_location(obj));
}

[[noreturn]] void error_on_node_(
		const ast::Symbol &obj, const char *file, int line, const char *condition)
{
	error_on_node__(obj, file, line, condition);
}

[[noreturn]] void error_on_node_(
		const ast::Expression &obj, const char *file, int line, const char *condition)
{
	error_on_node__(obj, file, line, condition);
}

[[noreturn]] void error_on_node_(
		const ast::Statement &obj, const char *file, int line, const char *condition)
{
	error_on_node__(obj, file, line, condition);
}

[[noreturn]] void error_on_node_(
		const ast::TimingControl &obj, const char *file, int line, const char *condition)
{
	error_on_node__(obj, file, line, condition);
}

[[noreturn]] void wire_missing_(
		NetlistContext &netlist, const ast::Symbol &symbol, const char *file, int line)
{
	std::string hier = netlist.realm.getHierarchicalPath();
	std::string symbol_hier = symbol.getHierarchicalPath();
	throw InternalError("internal error at "s + file + ":" + std::to_string(line) +
								": while generating the netlist content of HDL instance '" + hier +
								"' of module '" + std::string(netlist.realm.getDefinition().name) +
								"' signal for symbol '" + symbol_hier + "' is missing",
			source_location(symbol));
}

#endif

}; // namespace slang_frontend
