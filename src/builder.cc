//
// Yosys slang frontend
//
// Copyright Martin Povišer <povik@cutebit.org>
// Distributed under the terms of the ISC license, see LICENSE
//
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "backend_builder.h"
#include "slang/ast/expressions/Operator.h"
#include "slang_frontend.h"
#include "variables.h"

namespace slang_frontend {

namespace {

Trit reduce_and(const TritVector &bits)
{
	Trit acc = Trit::S1;
	for (Trit bit : bits)
		acc = acc & bit;
	return acc;
}

Trit reduce_or(const TritVector &bits)
{
	Trit acc = Trit::S0;
	for (Trit bit : bits)
		acc = acc | bit;
	return acc;
}

Trit reduce_xor(const TritVector &bits)
{
	Trit acc = Trit::S0;
	for (Trit bit : bits)
		acc = acc ^ bit;
	return acc;
}

} // namespace

ir::Net GraphBuilder::ReduceBool(ir::Value a)
{
	if (a.size() == 1)
		return a[0];

	bool seen_x = false, seen_nonconst = false;
	for (ir::Net bit : a) {
		if (bit == Trit::S1)
			return Trit::S1;
		else if (bit == Trit::Sx)
			seen_x = true;
		else if (bit != Trit::S0)
			seen_nonconst = true;
	}

	if (!seen_nonconst)
		return seen_x ? Trit::Sx : Trit::S0;

	return Unop(ast::UnaryOperator::BitwiseOr, a, false, 1).as_net();
}

ir::Value GraphBuilder::Demux(ir::Value a, ir::Value s)
{
	assert_invariant(s.size() < 24);
	if (s.is_fully_const()) {
		ir::Value zeropad = ir::Net(Trit::S0).repeat(a.size());
		int idx_const = s.as_const().as_int();
		return {zeropad.repeat((1 << s.size()) - 1 - idx_const), a, zeropad.repeat(idx_const)};
	}

	return backend->Demux(a, s);
}

ir::Net GraphBuilder::Le(ir::Value a, ir::Value b, bool is_signed)
{
	return Biop(ast::BinaryOperator::LessThanEqual, a, b, is_signed, is_signed, 1).as_net();
}

ir::Net GraphBuilder::Ge(ir::Value a, ir::Value b, bool is_signed)
{
	return Biop(ast::BinaryOperator::GreaterThanEqual, a, b, is_signed, is_signed, 1).as_net();
}

ir::Net GraphBuilder::Lt(ir::Value a, ir::Value b, bool is_signed)
{
	return Biop(ast::BinaryOperator::LessThan, a, b, is_signed, is_signed, 1).as_net();
}

ir::Net GraphBuilder::Eq(ir::Value a, ir::Value b)
{
	return Biop(ast::BinaryOperator::Equality, a, b, false, false, 1).as_net();
}

ir::Net GraphBuilder::LogicAnd(ir::Value a, ir::Value b)
{
	if (a.is_fully_zero() || b.is_fully_zero())
		return Trit::S0;
	if (a.is_fully_ones() && b.size() == 1)
		return b.as_net();
	if (b.is_fully_ones() && a.size() == 1)
		return a.as_net();

	return Biop(ast::BinaryOperator::LogicalAnd, a, b, false, false, 1).as_net();
}

ir::Net GraphBuilder::LogicOr(ir::Value a, ir::Value b)
{
	if (a.is_fully_ones() || b.is_fully_ones())
		return Trit::S1;
	if (a.is_fully_zero() && b.size() == 1)
		return b.as_net();
	if (b.is_fully_zero() && a.size() == 1)
		return a.as_net();

	return Biop(ast::BinaryOperator::LogicalOr, a, b, false, false, 1).as_net();
}

ir::Net GraphBuilder::LogicNot(ir::Value a)
{
	return Unop(ast::UnaryOperator::LogicalNot, a, false, 1).as_net();
}

ir::Value GraphBuilder::And(ir::Value a, ir::Value b)
{
	return FoldedBitwise(ast::BinaryOperator::BinaryAnd, Trit::S1, a, b);
}

ir::Value GraphBuilder::Or(ir::Value a, ir::Value b)
{
	return FoldedBitwise(ast::BinaryOperator::BinaryOr, Trit::S0, a, b);
}

ir::Value GraphBuilder::FoldedBitwise(
		ast::BinaryOperator op, Trit identity, const ir::Value &a, const ir::Value &b)
{
	assert_invariant(a.size() == b.size());
	ir::Net neutral(identity), absorbing(!identity);

	// Inputs of the cell, and for each result bit either the position in the
	// cell output to take it from, or the bit itself if it needs no gate
	ir::Value cell_a, cell_b;
	std::vector<std::variant<uint64_t, ir::Net>> bits;
	bits.reserve(a.size());

	for (uint64_t i = 0; i < a.size(); i++) {
		ir::Net x = a[i], y = b[i];
		if (x == absorbing || y == absorbing) {
			bits.push_back(absorbing);
		} else if (x == neutral) {
			bits.push_back(y);
		} else if (y == neutral || x == y) {
			bits.push_back(x);
		} else {
			uint64_t n = cell_a.size();
			if (!n || std::as_const(cell_a)[n - 1] != x || std::as_const(cell_b)[n - 1] != y) {
				cell_a.append(x);
				cell_b.append(y);
				n++;
			}
			bits.push_back(n - 1);
		}
	}

	ir::Value cell_y;
	if (!cell_a.empty())
		cell_y = Biop(op, cell_a, cell_b, false, false, cell_a.size());

	ir::Value ret;
	for (auto &bit : bits) {
		if (auto position = std::get_if<uint64_t>(&bit))
			ret.append(std::as_const(cell_y)[*position]);
		else
			ret.append(std::get<ir::Net>(bit));
	}
	return ret;
}

ir::Value GraphBuilder::Mux(ir::Value a, ir::Value b, ir::Net s)
{
	assert_invariant(a.size() == b.size());
	if (a == b)
		return a;
	if (a == ir::Net(Trit::S0) && b == ir::Net(Trit::S1))
		return s;
	if (s == Trit::S0)
		return a;
	if (s == Trit::S1)
		return b;
	return backend->Mux(a, b, s);
}

ir::Value GraphBuilder::Pmux(ir::Value a, ir::Value b, ir::Value s)
{
	assert_invariant(b.size() == a.size() * s.size());
	return backend->Pmux(a, b, s);
}

ir::Value GraphBuilder::Bwmux(ir::Value a, ir::Value b, ir::Value s)
{
	assert_invariant(a.size() == b.size());
	assert_invariant(a.size() == s.size());
	if (s.is_fully_const()) {
		ir::Value result = ir::Net(Trit::Sx).repeat(a.size());
		for (uint64_t i = 0; i < a.size(); i++) {
			if (s[i] == Trit::S0)
				result[i] = a[i];
			else if (s[i] == Trit::S1)
				result[i] = b[i];
		}
		return result;
	}

	return backend->Bwmux(a, b, s);
}

ir::Value GraphBuilder::Shift(ir::Value a, ir::Value b, bool b_signed, uint64_t result_width)
{
	if (b.is_fully_const() && b.size() < 32) {
		assert_invariant(!a.empty());
		int shift_amount = b.as_const().as_int(b_signed);
		ir::Value ret;
		int i;
		uint64_t j;
		for (i = shift_amount, j = 0; j < result_width; i++, j++) {
			if (i >= (int)a.size() || i < 0)
				ret.append(Trit::S0);
			else
				ret.append(a[i]);
		}
		return ret;
	}

	return backend->Shift(a, b, b_signed, result_width);
}

ir::Value GraphBuilder::Shiftx(ir::Value a, ir::Value b, bool b_signed, uint64_t result_width)
{
	if (b.is_fully_const() && b.size() < 32) {
		assert_invariant(!a.empty());
		int shift_amount = b.as_const().as_int(b_signed);
		ir::Value ret;
		int i;
		uint64_t j;
		for (i = shift_amount, j = 0; j < result_width; i++, j++) {
			if (i >= (int)a.size() || i < 0)
				ret.append(Trit::Sx);
			else
				ret.append(a[i]);
		}
		return ret;
	}

	return backend->Shiftx(a, b, b_signed, result_width);
}

ir::Value GraphBuilder::Neg(ir::Value a, bool signed_)
{
	return Unop(ast::UnaryOperator::Minus, a, signed_, a.width() + 1);
}

ir::Value GraphBuilder::Bmux(ir::Value a, ir::Value s)
{
	assert_invariant(a.size() % (1 << s.size()) == 0);
	assert_invariant(a.size() >= 1ULL << s.size());
	int stride = a.size() >> s.size();
	if (s.is_fully_def() && s.width() < 32) {
		return a.extract(s.as_const().as_int() * stride, stride);
	}
	return backend->Bmux(a, s);
}

ir::Value GraphBuilder::Not(ir::Value a)
{
	return Unop(ast::UnaryOperator::BitwiseNot, a, false, a.width());
}

namespace ThreeValued {
int AND(int a, int b)
{
	if (a < 0 || b < 0)
		return -1;
	if (a > 0 && b > 0)
		return 1;
	return 0;
}

int NOT(int lit)
{
	return -lit;
}

int OR(int a, int b)
{
	return NOT(AND(NOT(a), NOT(b)));
}

int XOR(int a, int b)
{
	return OR(AND(a, NOT(b)), AND(NOT(a), b));
}

int XNOR(int a, int b)
{
	return NOT(OR(AND(a, NOT(b)), AND(NOT(a), b)));
}

int CARRY(int a, int b, int c)
{
	if (c > 0)
		return OR(a, b);
	else if (c < 0)
		return AND(a, b);

	return OR(AND(a, b), AND(c, OR(a, b)));
}

int convert(ir::Net bit)
{
	if (bit == Trit::S1)
		return 1;
	else if (bit == Trit::S0)
		return -1;
	else
		return 0;
}
}; // namespace ThreeValued

ir::Value GraphBuilder::Biop(ast::BinaryOperator op, ir::Value a, ir::Value b, bool a_signed,
		bool b_signed, uint64_t y_width)
{
	if (a.is_fully_const() && b.is_fully_const()) {
		TritVector ac = a.as_const();
		TritVector bc = b.as_const();

		auto ext = [](const TritVector &c, bool is_signed, uint64_t w) {
			return c.extended(w, is_signed);
		};

		switch (op) {
		case ast::BinaryOperator::BinaryAnd:
			return ir::Value(ext(ac, a_signed, y_width).and_(ext(bc, b_signed, y_width)));
		case ast::BinaryOperator::BinaryOr:
			return ir::Value(ext(ac, a_signed, y_width).or_(ext(bc, b_signed, y_width)));
		case ast::BinaryOperator::BinaryXor:
			return ir::Value(ext(ac, a_signed, y_width).xor_(ext(bc, b_signed, y_width)));
		case ast::BinaryOperator::BinaryXnor:
			return ir::Value(ext(ac, a_signed, y_width).xor_(ext(bc, b_signed, y_width)).not_());
		case ast::BinaryOperator::Add: {
			if (ac.has_undef() || bc.has_undef())
				return ir::Value(TritVector::undef(y_width));
			auto ea = ext(ac, a_signed, y_width);
			auto eb = ext(bc, b_signed, y_width);
			return ir::Value(ea.adc(eb, Trit::S0).slice(0, y_width));
		}
		case ast::BinaryOperator::Subtract: {
			if (ac.has_undef() || bc.has_undef())
				return ir::Value(TritVector::undef(y_width));
			auto ea = ext(ac, a_signed, y_width);
			auto eb = ext(bc, b_signed, y_width).not_();
			return ir::Value(ea.adc(eb, Trit::S1).slice(0, y_width));
		}
		case ast::BinaryOperator::Multiply:
			if (ac.has_undef() || bc.has_undef())
				return ir::Value(TritVector::undef(y_width));
			return ir::Value(ext(ac, a_signed, y_width).mul(ext(bc, b_signed, y_width)));
		case ast::BinaryOperator::Equality: {
			int w = std::max(ac.size(), bc.size());
			Trit r = ext(ac, a_signed, w).eq(ext(bc, b_signed, w));
			return ir::Value(TritVector(r, 1).extended(y_width, false));
		}
		case ast::BinaryOperator::CaseEquality: {
			int w = std::max(ac.size(), bc.size());
			Trit r = ext(ac, a_signed, w).case_eq(ext(bc, b_signed, w));
			return ir::Value(TritVector(r, 1).extended(y_width, false));
		}
		case ast::BinaryOperator::Inequality: {
			int w = std::max(ac.size(), bc.size());
			Trit r = !ext(ac, a_signed, w).eq(ext(bc, b_signed, w));
			return ir::Value(TritVector(r, 1).extended(y_width, false));
		}
		case ast::BinaryOperator::CaseInequality: {
			int w = std::max(ac.size(), bc.size());
			Trit r = !ext(ac, a_signed, w).case_eq(ext(bc, b_signed, w));
			return ir::Value(TritVector(r, 1).extended(y_width, false));
		}
		case ast::BinaryOperator::LessThan: {
			int w = std::max(ac.size(), bc.size());
			auto ea = ext(ac, a_signed, w);
			auto eb = ext(bc, b_signed, w);
			Trit r = (a_signed && b_signed) ? ea.slt(eb) : ea.ult(eb);
			return ir::Value(TritVector(r, 1).extended(y_width, false));
		}
		case ast::BinaryOperator::LessThanEqual: {
			int w = std::max(ac.size(), bc.size());
			auto ea = ext(ac, a_signed, w);
			auto eb = ext(bc, b_signed, w);
			Trit gt = (a_signed && b_signed) ? eb.slt(ea) : eb.ult(ea);
			return ir::Value(TritVector(!gt, 1).extended(y_width, false));
		}
		case ast::BinaryOperator::GreaterThan: {
			int w = std::max(ac.size(), bc.size());
			auto ea = ext(ac, a_signed, w);
			auto eb = ext(bc, b_signed, w);
			Trit r = (a_signed && b_signed) ? eb.slt(ea) : eb.ult(ea);
			return ir::Value(TritVector(r, 1).extended(y_width, false));
		}
		case ast::BinaryOperator::GreaterThanEqual: {
			int w = std::max(ac.size(), bc.size());
			auto ea = ext(ac, a_signed, w);
			auto eb = ext(bc, b_signed, w);
			Trit lt = (a_signed && b_signed) ? ea.slt(eb) : ea.ult(eb);
			return ir::Value(TritVector(!lt, 1).extended(y_width, false));
		}
		case ast::BinaryOperator::LogicalAnd: {
			Trit r = reduce_or(ac) & reduce_or(bc);
			return ir::Value(TritVector(r, 1).extended(y_width, false));
		}
		case ast::BinaryOperator::LogicalOr: {
			Trit r = reduce_or(ac) | reduce_or(bc);
			return ir::Value(TritVector(r, 1).extended(y_width, false));
		}
		case ast::BinaryOperator::LogicalShiftLeft:
			// const_shl truncates the value to result_len before shifting.
			return ir::Value(ext(ac, a_signed, y_width).shl(bc, 1));
		case ast::BinaryOperator::LogicalShiftRight: {
			// const_shr extends to max(result_len, value width) before shifting.
			uint64_t w = std::max<uint64_t>(y_width, ac.size());
			return ir::Value(ext(ac, a_signed, w).ushr(bc, 1).slice(0, y_width));
		}
		case ast::BinaryOperator::ArithmeticShiftLeft:
			return ir::Value(ext(ac, a_signed, y_width).shl(bc, 1));
		case ast::BinaryOperator::ArithmeticShiftRight: {
			// const_sshr does not truncate the value before shifting.
			uint64_t w = std::max<uint64_t>(y_width, ac.size());
			if (a_signed)
				return ir::Value(ext(ac, a_signed, w).sshr(bc, 1).slice(0, y_width));
			return ir::Value(ext(ac, a_signed, w).ushr(bc, 1).slice(0, y_width));
		}
		default: break;
		}
	}

	if ((op == ast::BinaryOperator::GreaterThanEqual || op == ast::BinaryOperator::GreaterThan ||
				op == ast::BinaryOperator::LessThanEqual || op == ast::BinaryOperator::LessThan) &&
			!a.empty() && !b.empty()) {
		// See if comparison of partially-constant operands can be evaluated
		// to a constant by opportunistic constant propagation over a carry
		// chain structure
		//
		// For less or equal, we look at the sign bit of
		//
		//  (a - b - 1) = (a + b')
		//
		// For less than, we look at the sign bit of
		//
		//  (a - b) = (a + b' + 1)
		//
		// Where b' is b with all bits complemented
		int carry = (op == ast::BinaryOperator::GreaterThanEqual ||
							op == ast::BinaryOperator::LessThanEqual)
							? -1
							: 1;
		int al = 0, bl = 0;
		// Add +1 to avoid overflows
		assert_invariant(a_signed == b_signed);
		uint64_t width = std::max(a.size(), b.size()) + 1;

		bool seen_undef_bit = false;

		for (uint64_t i = 0; i < width; i++) {
			ir::Net abit = i < a.size() ? ir::Net(a[i]) : (a_signed ? a.msb() : ir::Net(Trit::S0));
			ir::Net bbit = i < b.size() ? ir::Net(b[i]) : (b_signed ? b.msb() : ir::Net(Trit::S0));

			if (abit == Trit::Sx || bbit == Trit::Sx) {
				seen_undef_bit = true;
				break;
			}

			al = ThreeValued::convert(abit);
			bl = ThreeValued::convert(bbit);
			if (op == ast::BinaryOperator::GreaterThanEqual ||
					op == ast::BinaryOperator::GreaterThan)
				std::swap(al, bl);
			if (i != width - 1)
				carry = ThreeValued::CARRY(al, ThreeValued::NOT(bl), carry);
		}
		if (seen_undef_bit) {
			ir::Value ret{ir::Net(Trit::Sx)};
			ret.extend_u0(y_width);
			return ret;
		}
		int result = ThreeValued::XOR(carry, ThreeValued::XNOR(al, bl));
		if (result < 0)
			return ir::Net(Trit::S0).repeat(y_width);
		if (result > 0) {
			ir::Value ret{ir::Net(Trit::S1)};
			ret.extend_u0(y_width);
			return ret;
		}
	}

	if (op == ast::BinaryOperator::LogicalAnd) {
		if (a.is_fully_zero() || b.is_fully_zero())
			return ir::Net(Trit::S0).repeat(y_width);
	}

	if (op == ast::BinaryOperator::LogicalOr) {
		// IMPROVEMENT: condition could be relaxed
		if ((a.is_fully_const() && a.as_bool()) || (b.is_fully_const() && b.as_bool())) {
			ir::Value ret{ir::Net(Trit::S1)};
			ret.extend_u0(y_width);
			return ret;
		}
	}

	uint64_t msb_zeroes = 0;
	if (op == ast::BinaryOperator::Multiply && !a_signed && !b_signed) {
		int as = a.size(), bs = b.size();
		while (as > 0 && a[as - 1] == Trit::S0)
			as--;
		while (bs > 0 && b[bs - 1] == Trit::S0)
			bs--;
		msb_zeroes = std::max<int>(0, ((int)y_width) - (as + bs));
	}

	return {ir::Net(Trit::S0).repeat(msb_zeroes),
			backend->Biop(op, a, b, a_signed, b_signed, y_width - msb_zeroes)};
}

ir::Value GraphBuilder::Unop(ast::UnaryOperator op, ir::Value a, bool a_signed, uint64_t y_width)
{
	if (y_width == 0)
		return ir::Value();

	if (a.is_fully_const()) {
		TritVector ac = a.as_const();
		TritVector ext = ac.extended(y_width, a_signed);

		switch (op) {
		case ast::UnaryOperator::Plus: return ir::Value(ext);
		case ast::UnaryOperator::Minus:
			if (ac.has_undef())
				return ir::Value(TritVector::undef(y_width));
			return ir::Value(
					ext.not_().adc(TritVector::zeros(y_width), Trit::S1).slice(0, y_width));
		case ast::UnaryOperator::BitwiseNot: return ir::Value(ext.not_());
		case ast::UnaryOperator::BitwiseAnd:
			return ir::Value(TritVector(reduce_and(ac), 1).extended(y_width, false));
		case ast::UnaryOperator::BitwiseOr:
			return ir::Value(TritVector(reduce_or(ac), 1).extended(y_width, false));
		case ast::UnaryOperator::BitwiseXor:
			return ir::Value(TritVector(reduce_xor(ac), 1).extended(y_width, false));
		case ast::UnaryOperator::BitwiseXnor:
			return ir::Value(TritVector(!reduce_xor(ac), 1).extended(y_width, false));
		case ast::UnaryOperator::BitwiseNand:
			return ir::Value(TritVector(!reduce_and(ac), 1).extended(y_width, false));
		case ast::UnaryOperator::BitwiseNor:
			return ir::Value(TritVector(!reduce_or(ac), 1).extended(y_width, false));
		case ast::UnaryOperator::LogicalNot:
			return ir::Value(TritVector(!reduce_or(ac), 1).extended(y_width, false));
		default: break;
		}
	}

	return backend->Unop(op, a, a_signed, y_width);
}

ir::Value GraphBuilder::CountOnes(ir::Value sig, uint64_t result_width)
{
	ir::Value ret;
	auto width = sig.size();
	if (width == 0) {
		ret = TritVector::from_uint64(0, 1);
	} else if (width == 1) {
		// Single bit
		ret = sig;
	} else {
		// Build tree of adders
		std::vector<ir::Value> curr_level;
		for (uint64_t i = 0; i < width; i++) {
			ir::Value bit = ir::Net(sig[i]);
			bit.extend_u0(result_width);
			curr_level.push_back(bit);
		}

		while (curr_level.size() > 1) {
			std::vector<ir::Value> nxt_level;
			for (size_t i = 0; i + 1 < curr_level.size(); i += 2) {
				auto sum = Biop(ast::BinaryOperator::Add, curr_level[i], curr_level[i + 1], false,
						false, result_width);
				if (sum.size() < result_width)
					sum.extend_u0(result_width);
				nxt_level.push_back(sum);
			}
			if (curr_level.size() % 2 == 1) {
				nxt_level.push_back(curr_level.back());
			}
			curr_level = std::move(nxt_level);
		}
		ret = curr_level[0];
	}
	// Extend to expected type width
	ret.extend_u0(result_width);
	return ret;
}

ir::Value GraphBuilder::OneHot(ir::Value sig, uint64_t result_width)
{
	ir::Value count;
	ir::Value ret;
	auto width = sig.size();
	count = CountOnes(sig, width);
	ret = Eq(count, TritVector::from_uint64(1, width));
	ret.extend_u0(result_width);
	return ret;
}

ir::Value GraphBuilder::OneHot0(ir::Value sig, uint64_t result_width)
{
	ir::Value count;
	ir::Value ret;
	auto width = sig.size();
	count = CountOnes(sig, width);
	ret = Le(count, TritVector::from_uint64(1, width), false);
	ret.extend_u0(result_width);
	return ret;
}

ir::Value GraphBuilder::Clog2(ir::Value sig, uint64_t result_width)
{
	int width = sig.size();

	if (width == 0)
		return TritVector::from_uint64(0, result_width);

	ir::Value n_minus_1 = Biop(ast::BinaryOperator::Subtract, sig,
			TritVector::from_uint64(1, width), false, false, width);

	ir::Value result = TritVector::from_uint64(0, result_width);
	for (int i = 0; i < width; i++)
		result = Mux(result, TritVector::from_uint64(static_cast<uint64_t>(i + 1), result_width),
				n_minus_1[i]);

	ir::Net n_not_zero = ReduceBool(sig);
	return Mux(TritVector::from_uint64(0, result_width), result, n_not_zero);
}

ir::Value GraphBuilder::add_placeholder_signal(
		uint64_t width, std::string_view name_suggestion, bool public_name)
{
	return backend->add_placeholder_signal(width, name_suggestion, public_name);
}

void GraphBuilder::connect(ir::Value target, ir::Value source)
{
	backend->connect(target, source);
}

void GraphBuilder::set_initialization(ir::Value signal, TritVector init_value)
{
	backend->set_initialization(signal, init_value);
}

void GraphBuilder::add_input(std::string_view name, ir::Value signal)
{
	backend->add_input(name, signal);
}

void GraphBuilder::add_output(std::string_view name, ir::Value signal)
{
	backend->add_output(name, signal);
}

void GraphBuilder::add_instance(
		std::string_view cell_type, std::vector<BackendGraphBuilderBase::PortConnection> ports)
{
	backend->add_instance(cell_type, std::move(ports));
}

void GraphBuilder::add_dual_edge_aldff(const std::string &base_name, ir::Net clk, ir::Net aload,
		const ir::Value &d, const ir::Value &q, const ir::Value &ad, bool aload_polarity)
{
	backend->add_dual_edge_aldff(base_name, clk, aload, d, q, ad, aload_polarity);
}

void GraphBuilder::add_dff(std::string_view name, const ir::Net clk, const ir::Value &d,
		const ir::Value &q, bool clk_polarity)
{
	backend->add_dff(name, clk, d, q, clk_polarity);
}

void GraphBuilder::add_dffe(std::string_view name, const ir::Net clk, const ir::Net en,
		const ir::Value &d, const ir::Value &q, bool clk_polarity, bool en_polarity)
{
	if (en == ir::Net(en_polarity ? Trit::S1 : Trit::S0)) {
		backend->add_dff(name, clk, d, q, clk_polarity);
		return;
	}

	backend->add_dffe(name, clk, en, d, q, clk_polarity, en_polarity);
}

void GraphBuilder::add_aldff(std::string_view name, const ir::Net clk, const ir::Net aload,
		const ir::Value &d, const ir::Value &q, const ir::Value &ad, bool clk_polarity,
		bool aload_polarity)
{
	backend->add_aldff(name, clk, aload, d, q, ad, clk_polarity, aload_polarity);
}

void GraphBuilder::add_aldffe(std::string_view name, const ir::Net clk, const ir::Net en,
		const ir::Net aload, const ir::Value &d, const ir::Value &q, const ir::Value &ad,
		bool clk_polarity, bool en_polarity, bool aload_polarity)
{
	if (en == ir::Net(en_polarity ? Trit::S1 : Trit::S0)) {
		return add_aldff(name, clk, aload, d, q, ad, clk_polarity, aload_polarity);
	}

	backend->add_aldffe(name, clk, en, aload, d, q, ad, clk_polarity, en_polarity, aload_polarity);
}

void GraphBuilder::add_dffsre(std::string_view name, const ir::Net clk, const ir::Net en,
		const ir::Net set, const ir::Net clear, const ir::Value &d, const ir::Value &q,
		bool clk_polarity, bool set_polarity, bool clear_polarity, bool set_over_clear)
{
	backend->add_dffsre(name, clk, en, set, clear, d, q, clk_polarity, set_polarity, clear_polarity,
			set_over_clear);
}

void GraphBuilder::add_dlatch(std::string_view name, const ir::Net en, const ir::Value &d,
		const ir::Value &q, bool en_polarity)
{
	backend->add_dlatch(name, en, d, q, en_polarity);
}

GraphBuilder::~GraphBuilder()
{}

}; // namespace slang_frontend
