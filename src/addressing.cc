//
// Yosys slang frontend
//
// Copyright Martin Povišer <povik@cutebit.org>
// Distributed under the terms of the ISC license, see LICENSE
//
#include "slang/ast/Expression.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/types/Type.h"
#include <cstddef>
#include <cstdint>

#include "slang_frontend.h"
#include "variables.h"

namespace slang_frontend {

static inline int ceil_log2(uint64_t x)
{
	if (x <= 1) {
		return 0;
	}

#if defined(__GNUC__) || defined(__clang__)
	return sizeof(unsigned long long) * 8 - __builtin_clzll(x - 1);
#else
	uint64_t masks[6] = {
			0x0000000000000002ull,
			0x000000000000000cull,
			0x00000000000000f0ull,
			0x000000000000ff00ull,
			0x00000000ffff0000ull,
			0xffffffff00000000ull,
	};

	unsigned int log_x = 0;
	x -= 1;

	for (int i = 5; i >= 0; i--) {
		log_x <<= 1;
		uint64_t mask = masks[i];
		if (x & mask) {
			x >>= (1 << i);
			log_x |= 1;
		}
	}

	return log_x + 1;
#endif
}

void AddressingResolver::interpret_index(ir::Value signal, int64_t width_down, int64_t width_up)
{
	if (range.isDescending()) {
		base_offset = -range.right - width_down + 1;
		raw_signal = signal;
	} else {
		base_offset = range.right - width_up + 1;

		// We might want some other handling of big-endian
		// indexing.
		raw_signal = netlist.Not(signal);
		base_offset += 1;
	}
}

AddressingResolver::AddressingResolver(EvalContext &eval, const ast::ElementSelectExpression &sel)
	: expr(sel), eval(eval), netlist(eval.netlist)
{
	require(sel, sel.value().type->hasFixedRange());
	range = sel.value().type->getFixedRange();
	interpret_index(eval.eval_signed(sel.selector()));

	stride = sel.type->getBitstreamWidth();
}

AddressingResolver::AddressingResolver(EvalContext &eval, const ast::RangeSelectExpression &sel)
	: expr(sel), eval(eval), netlist(eval.netlist)
{
	require(sel, sel.value().type->hasFixedRange());
	range = sel.value().type->getFixedRange();

	switch (sel.getSelectionKind()) {
	case ast::RangeSelectionKind::Simple: {
		auto lv = sel.left().eval(eval.const_), rv = sel.right().eval(eval.const_);
		ast_invariant(sel, lv.isInteger() && rv.isInteger());
		raw_signal = {Trit::S0};

		if (range.isDescending())
			base_offset = rv.integer().as<int64_t>().value() - range.right;
		else
			base_offset = range.right - rv.integer().as<int64_t>().value();
	} break;
	case ast::RangeSelectionKind::IndexedUp: {
		ir::Value signal = eval.eval_signed(sel.left());
		auto rv = sel.right().eval(eval.const_);
		ast_invariant(sel, rv.isInteger());
		interpret_index(signal, 1, rv.integer().as<int64_t>().value());
	} break;
	case ast::RangeSelectionKind::IndexedDown: {
		ir::Value signal = eval.eval_signed(sel.left());
		auto rv = sel.right().eval(eval.const_);
		ast_invariant(sel, rv.isInteger());
		interpret_index(signal, rv.integer().as<int64_t>().value(), 1);
	} break;
	}

	if (sel.value().type->isArray())
		stride = sel.value().type->getArrayElementType()->getBitstreamWidth();
	else
		stride = 1;
}

ir::Value AddressingResolver::shift_up_bitwise(ir::Value val, bool oor_undef, uint64_t output_len)
{
	uint64_t shifted_len = output_len;
	ir::Value val2 = val, shifted;

	if (base_offset > 0) {
		ir::Value padding = ir::Net(oor_undef ? Trit::Sx : Trit::S0).repeat((uint64_t)base_offset);
		val2 = {val, padding};
	} else if (base_offset < 0) {
		shifted_len += -base_offset;
	}

	if (oor_undef)
		shifted = netlist.Shiftx(val2, netlist.Neg(raw_signal, true), true, shifted_len);
	else
		shifted = netlist.Shift(val2, netlist.Neg(raw_signal, true), true, shifted_len);

	if (base_offset < 0)
		return shifted.extract_end(-base_offset);
	else
		return shifted;
}

ir::Value AddressingResolver::shift_up(ir::Value val, bool oor_undef, uint64_t output_len)
{
	if (raw_signal.is_fully_def()) {
		return embed(val, output_len, stride, oor_undef ? Trit::Sx : Trit::S0);
	} else if (stride == 1) {
		return shift_up_bitwise(val, oor_undef, output_len);
	} else {
		ir::Value ret = ir::Net(Trit::Sx).repeat(output_len);
		std::vector<bool> written(output_len, false);

		for (uint64_t i = 0; i < stride; i++) {
			ir::Value fin, fout;

			for (uint64_t j = i; j < val.size(); j += stride)
				fin.append(val[j]);

			fout = shift_up_bitwise(fin, oor_undef, (output_len - i + stride - 1) / stride);
			for (uint64_t j = 0; j < fout.size(); j++) {
				ret[j * stride + i] = fout[j];
				written[j * stride + i] = true;
			}
		}

		for (size_t i = 0; i < written.size(); i++) {
			assert_invariant(written[i]);
		}

		return ret;
	}
}

template <> VariableBits AddressingResolver::extract<VariableBits>(VariableBits val, uint64_t width)
{
	ast_invariant(expr, raw_signal.is_fully_def());
	int64_t iwidth = (int64_t)width;
	int64_t offset = raw_signal.as_const().as_int(true) + base_offset;
	int64_t valsize = (int64_t)val.bitwidth();

	VariableBits ret;
	ret.append(netlist.variables.dummy(std::clamp<int64_t>(-offset * stride, 0, iwidth)));
	int64_t start = std::clamp<int64_t>(offset * stride, 0, valsize);
	int64_t end = std::clamp<int64_t>(offset * stride + iwidth, 0, valsize);
	ret.append(val.extract(start, end - start));
	ret.append(netlist.variables.dummy(
			std::clamp<int64_t>(iwidth - (-offset * stride + valsize), 0, iwidth)));
	assert_invariant(ret.bitwidth() == width);

	return ret;
}

template <> ir::Value AddressingResolver::extract<ir::Value>(ir::Value val, uint64_t width)
{
	ast_invariant(expr, raw_signal.is_fully_def());
	int64_t iwidth = (int64_t)width;
	int64_t offset = raw_signal.as_const().as_int(true) + base_offset;
	int64_t valsize = (int64_t)val.size();

	ir::Value ret;
	ret.append(
			ir::Net(Trit::Sx).repeat((uint64_t)std::clamp<int64_t>(-offset * stride, 0, iwidth)));
	int64_t start = std::clamp<int64_t>(offset * stride, 0, valsize);
	int64_t end = std::clamp<int64_t>(offset * stride + iwidth, 0, valsize);
	ret.append(val.extract((uint64_t)start, (uint64_t)(end - start)));
	ret.append(ir::Net(Trit::Sx).repeat(
			(uint64_t)std::clamp<int64_t>(iwidth - (-offset * stride + valsize), 0, iwidth)));
	assert_invariant((int64_t)ret.size() == iwidth);

	return ret;
}

static ir::Value sign_extend(const ir::Value &value, uint64_t target_width)
{
	if (value.empty())
		return ir::Net(Trit::S0).repeat(target_width);
	else if (value.width() < target_width)
		return {value.msb().repeat(target_width - value.width()), value};
	else
		return value.extract(0, target_width);
}

ir::Value AddressingResolver::raw_demux(ir::Value val, int64_t from, int64_t to)
{
	assert_invariant(val.width() == stride);
	ir::Value negative, positive;

	if (from < 0) {
		// Build the negative branch
		uint64_t demux_size = std::bit_ceil((uint64_t)-from);
		uint64_t sel_size = ceil_log2(demux_size);

		ir::Value sel = sign_extend(raw_signal, sel_size);

		// check `raw_signal` is in between -2**sel_size...0
		// which is where the demuxing is valid. One statement each, as the
		// evaluation order of function arguments is unspecified
		ir::Net above = netlist.Ge(
				raw_signal, {ir::Net(Trit::S1), ir::Net(Trit::S0).repeat(sel_size)}, true);
		ir::Net below = netlist.Lt(raw_signal, {Trit::S0}, true);
		ir::Net valid = netlist.LogicAnd(above, below);

		ir::Value val_gated = netlist.Mux(ir::Net(Trit::S0).repeat(stride), val, valid);

		negative = netlist.Demux(val_gated, sel).extract_end((stride << sel_size) + from * stride);
		assert_invariant(negative.width() == (uint64_t)(-from * stride));
	}

	if (to > 0) {
		// Build the nonnegative branch
		uint64_t demux_size = std::bit_ceil((unsigned int)to);
		uint64_t sel_size = ceil_log2(demux_size);

		ir::Value sel = sign_extend(raw_signal, sel_size);

		// check `raw_signal` is in between 0...2**sel_size
		// which is where the demuxing is valid. One statement each, as the
		// evaluation order of function arguments is unspecified
		ir::Net above = netlist.Ge(raw_signal, {Trit::S0}, true);
		ir::Net below = netlist.Lt(raw_signal,
				{ir::Net(Trit::S0), ir::Net(Trit::S1), ir::Net(Trit::S0).repeat(sel_size)}, true);
		ir::Net valid = netlist.LogicAnd(above, below);

		ir::Value val_gated = netlist.Mux(ir::Net(Trit::S0).repeat(stride), val, valid);

		positive = netlist.Demux(val_gated, sel).extract(0, to * stride);
		assert_invariant(positive.width() == (uint64_t)(to * stride));
	}

	return {positive, negative};
}

ir::Value AddressingResolver::demux(ir::Value val, uint64_t output_len)
{
	assert_invariant(val.size() == stride);
	assert_invariant(output_len % stride == 0);
	ir::Value demuxed = raw_demux(val, -std::max<int64_t>(0, base_offset),
			std::max<int64_t>(0, ((int64_t)output_len / stride) - base_offset));

	return demuxed.extract(std::max<int64_t>(0, -stride * base_offset), output_len);
}

ir::Value AddressingResolver::raw_mux(ir::Value val, int64_t from, int64_t to, uint64_t stride)
{
	assert_invariant(stride * (to - from) == val.size());
	ir::Value negative = ir::Net(Trit::Sx).repeat(stride),
			  positive = ir::Net(Trit::Sx).repeat(stride);

	if (from < 0) {
		// Build the negative branch
		uint64_t mux_size = std::bit_ceil((unsigned int)-from);
		uint64_t sel_size = ceil_log2(mux_size);

		ir::Value val_cut = val.extract(0, -from * stride);
		ir::Value val_padded = {
				val_cut, ir::Net(Trit::Sx).repeat((1 << sel_size) * stride - (int)val_cut.size())};

		ir::Value sel = sign_extend(raw_signal, sel_size);
		ir::Net valid = netlist.Ge(
				raw_signal, {ir::Net(Trit::S1), ir::Net(Trit::S0).repeat(sel_size)}, true);
		negative =
				netlist.Mux(ir::Net(Trit::Sx).repeat(stride), netlist.Bmux(val_padded, sel), valid);
	}

	if (to > 0) {
		// Build the positive branch
		uint64_t mux_size = std::bit_ceil((unsigned int)to);
		uint64_t sel_size = ceil_log2(mux_size);

		ir::Value val_cut = val.extract_end(-from * stride);
		ir::Value val_padded = {
				ir::Net(Trit::Sx).repeat((1 << sel_size) * stride - (int)val_cut.size()), val_cut};

		ir::Value sel = sign_extend(raw_signal, sel_size);
		ir::Net valid = netlist.Lt(raw_signal,
				{ir::Net(Trit::S0), ir::Net(Trit::S1), ir::Net(Trit::S0).repeat(sel_size)}, true);

		positive =
				netlist.Mux(ir::Net(Trit::Sx).repeat(stride), netlist.Bmux(val_padded, sel), valid);
	}

	return netlist.Mux(positive, negative, raw_signal.msb());
}

ir::Value AddressingResolver::mux(ir::Value val, uint64_t output_len)
{
	assert_invariant(output_len == stride);
	assert_invariant(val.width() % stride == 0);
	if (raw_signal.is_fully_def())
		return extract(val, output_len);
	return raw_mux(
			{ir::Net(Trit::Sx).repeat(
					 std::max<int64_t>(0, base_offset * stride - (int64_t)val.width())),
					val, ir::Net(Trit::Sx).repeat(std::max<int64_t>(0, stride * -base_offset))},
			-std::max<int64_t>(0, base_offset),
			std::max<int64_t>(0, -base_offset + ((int64_t)(val.width() / stride))), output_len);
}

ir::Value AddressingResolver::shift_down_bitwise(ir::Value val, uint64_t output_len)
{
	uint64_t shifted_len = output_len;
	ir::Value val2 = val, shifted;

	if (base_offset > 0)
		shifted_len += base_offset;
	else if (base_offset < 0)
		val2 = {val, ir::Net(Trit::Sx).repeat(-base_offset)};

	shifted = netlist.Shiftx(val2, raw_signal, true, shifted_len);

	if (base_offset > 0)
		return shifted.extract_end(base_offset);
	else
		return shifted;
}

ir::Value AddressingResolver::shift_down(ir::Value val, uint64_t output_len)
{
	if (raw_signal.is_fully_def()) {
		return extract(val, output_len);
	} else if (stride == 1) {
		return shift_down_bitwise(val, output_len);
	} else {
		ir::Value ret = ir::Net(Trit::Sx).repeat(output_len);
		std::vector<bool> written(output_len, false);

		for (uint64_t i = 0; i < stride; i++) {
			ir::Value fin, fout;

			for (uint64_t j = i; j < val.width(); j += stride)
				fin.append(val[j]);

			fout = shift_down_bitwise(fin, ((int64_t)output_len - i + stride - 1) / stride);
			for (uint64_t j = 0; j < fout.width(); j++) {
				ret[j * stride + i] = fout[j];
				written[j * stride + i] = true;
			}
		}

		for (size_t i = 0; i < ret.width(); i++)
			assert_invariant(written[i]);

		return ret;
	}
}

ir::Value AddressingResolver::embed(
		ir::Value val, uint64_t output_len, uint64_t stride, Trit padding)
{
	ast_invariant(expr, raw_signal.is_fully_def());
	int64_t offset = raw_signal.as_const().as_int(true) + base_offset;

	ir::Value ret;
	ret.append(ir::Net(padding).repeat(std::clamp<int64_t>(offset * stride, 0, output_len)));
	int64_t start = std::clamp<int64_t>(-offset * stride, 0, val.size());
	int64_t end = std::clamp<int64_t>(-offset * stride + output_len, 0, val.size());
	ret.append(val.extract(start, end - start));
	ret.append(ir::Net(padding).repeat(std::clamp<int64_t>(
			(int64_t)output_len - offset * stride - (int64_t)val.size(), 0, output_len)));
	assert_invariant(ret.size() == (uint64_t)output_len);

	return ret;
}

bool AddressingResolver::is_static()
{
	return raw_signal.is_fully_def();
}

}; // namespace slang_frontend
