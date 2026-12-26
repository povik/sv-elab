//
// Yosys slang frontend
//
// Copyright Martin Povišer <povik@cutebit.org>
// Distributed under the terms of the ISC license, see LICENSE
//

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "kernel/log.h"
#include "kernel/rtlil.h"

#include "backend_builder.h"
#include "ir.h"
#include "slang_frontend.h"

namespace slang_frontend {

using RTLIL::Cell;
using Yosys::IdString;

std::string BackendGraphBuilder::new_id(std::string base)
{
	if (base.empty())
		return std::string("$") + std::to_string(next_id++);
	else
		return std::string("$") + base + "$" + std::to_string(next_id++);
}

std::string BackendGraphBuilder::dedup_id(std::string name)
{
	std::string candidate = name;
	while (canvas->count_id(lookup_id(canvas, candidate)) != 0)
		candidate = name + "$" + std::to_string(next_id++);
	return candidate;
}

std::pair<std::string, ir::Value> BackendGraphBuilder::add_y_wire(int width)
{
	std::string id = new_id();
	return {id, canvas->addWire(id + "y", width)};
}

void BackendGraphBuilder::bless_object(RTLIL::AttrObject *object)
{
	set_attributes(canvas, object, staged_attributes);
	if (!staged_src && !staged_source_ranges.empty())
		staged_src = make_src(canvas, source_mgr, staged_source_ranges);
	if (!staged_src && staged_source_range_valid)
		staged_src = make_src(canvas, source_mgr, staged_source_range);
	if (staged_src)
		assign_src(object, *staged_src);
}

// Additionally merges source location of the Q output
// to the flip-flop cell source locations
void BackendGraphBuilder::bless_ff(RTLIL::Cell *cell, const ir::Value &q)
{
	bless_object(cell);
	for (auto &chunk : q.chunks())
		if (chunk.wire)
			merge_src(canvas, cell, chunk.wire);
}

ir::Value BackendGraphBuilder::Demux(ir::Value a, ir::Value s)
{
	auto [id, y] = add_y_wire(a.size() << s.size());
	bless_object(canvas->addDemux(id, a, s, y));
	return y;
}

ir::Value BackendGraphBuilder::Mux(ir::Value a, ir::Value b, ir::Net s)
{
	auto [id, y] = add_y_wire(a.size());
	bless_object(canvas->addMux(id, a, b, ir::Value(s), y));
	return y;
}

ir::Value BackendGraphBuilder::Pmux(ir::Value a, ir::Value b, ir::Value s)
{
	assert_invariant(b.size() == a.size() * s.size());
	auto [id, y] = add_y_wire(a.size());
	bless_object(canvas->addPmux(id, a, b, s, y));
	return y;
}

ir::Value BackendGraphBuilder::Bwmux(ir::Value a, ir::Value b, ir::Value s)
{
	auto [id, y] = add_y_wire(a.size());
	bless_object(canvas->addBwmux(id, a, b, s, y));
	return y;
}

ir::Value BackendGraphBuilder::Shift(ir::Value a, ir::Value b, bool b_signed, uint64_t result_width)
{
	auto [id, y] = add_y_wire(result_width);
	Cell *cell = canvas->addCell(id, ID($shift));
	cell->parameters[Yosys::ID::A_SIGNED] = false;
	cell->parameters[Yosys::ID::B_SIGNED] = b_signed;
	cell->parameters[Yosys::ID::A_WIDTH] = a.size();
	cell->parameters[Yosys::ID::B_WIDTH] = b.size();
	cell->parameters[Yosys::ID::Y_WIDTH] = y.size();
	cell->setPort(Yosys::ID::A, a);
	cell->setPort(Yosys::ID::B, b);
	cell->setPort(Yosys::ID::Y, y);
	bless_object(cell);
	return y;
}

ir::Value BackendGraphBuilder::Shiftx(
		ir::Value a, ir::Value s, bool s_signed, uint64_t result_width)
{
	auto [id, y] = add_y_wire(result_width);
	bless_object(canvas->addShiftx(id, a, s, y, s_signed));
	return y;
}

ir::Value BackendGraphBuilder::Bmux(ir::Value a, ir::Value s)
{
	log_assert(a.size() % (1 << s.size()) == 0);
	log_assert(a.size() >= 1ULL << s.size());
	int stride = a.size() >> s.size();
	auto [id, y] = add_y_wire(stride);
	bless_object(canvas->addBmux(id, a, s, y));
	return y;
}

ir::Value BackendGraphBuilder::Biop(ast::BinaryOperator op, ir::Value a, ir::Value b, bool a_signed,
		bool b_signed, uint64_t y_width)
{
	RTLIL::IdString rtlil_op;
	switch (op) {
	case ast::BinaryOperator::Add:              rtlil_op = ID($add); break;
	case ast::BinaryOperator::Subtract:         rtlil_op = ID($sub); break;
	case ast::BinaryOperator::Multiply:         rtlil_op = ID($mul); break;
	case ast::BinaryOperator::Divide:           rtlil_op = ID($div); break;
	case ast::BinaryOperator::Mod:              rtlil_op = ID($mod); break;
	case ast::BinaryOperator::BinaryAnd:        rtlil_op = ID($and); break;
	case ast::BinaryOperator::BinaryOr:         rtlil_op = ID($or); break;
	case ast::BinaryOperator::BinaryXor:        rtlil_op = ID($xor); break;
	case ast::BinaryOperator::BinaryXnor:       rtlil_op = ID($xnor); break;
	case ast::BinaryOperator::Equality:         rtlil_op = ID($eq); break;
	case ast::BinaryOperator::Inequality:       rtlil_op = ID($ne); break;
	case ast::BinaryOperator::CaseInequality:   rtlil_op = ID($nex); break;
	case ast::BinaryOperator::CaseEquality:     rtlil_op = ID($eqx); break;
	case ast::BinaryOperator::GreaterThanEqual: rtlil_op = ID($ge); break;
	case ast::BinaryOperator::GreaterThan:      rtlil_op = ID($gt); break;
	case ast::BinaryOperator::LessThanEqual:    rtlil_op = ID($le); break;
	case ast::BinaryOperator::LessThan:         rtlil_op = ID($lt); break;
	case ast::BinaryOperator::LogicalAnd:       rtlil_op = ID($logic_and); break;
	case ast::BinaryOperator::LogicalOr:        rtlil_op = ID($logic_or); break;
	case ast::BinaryOperator::LogicalImplication:
		rtlil_op = ID($logic_or);
		a = Unop(ast::UnaryOperator::LogicalNot, a, false, 1);
		a_signed = false;
		break;
	case ast::BinaryOperator::LogicalEquivalence:
		rtlil_op = ID($eq);
		a = Unop(ast::UnaryOperator::BitwiseOr, a, false, 1);
		b = Unop(ast::UnaryOperator::BitwiseOr, b, false, 1);
		a_signed = b_signed = false;
		break;
	case ast::BinaryOperator::LogicalShiftLeft:     rtlil_op = ID($shl); break;
	case ast::BinaryOperator::LogicalShiftRight:    rtlil_op = ID($shr); break;
	case ast::BinaryOperator::ArithmeticShiftLeft:  rtlil_op = ID($sshl); break;
	case ast::BinaryOperator::ArithmeticShiftRight: rtlil_op = ID($sshr); break;
	case ast::BinaryOperator::Power:                rtlil_op = ID($pow); break;
	default:                                        log_abort();
	}

	if (a.is_fully_const() && b.is_fully_const()) {
#define OP(type)                                                                                   \
	if (rtlil_op == ID($##type))                                                                   \
		return RTLIL::const_##type(ir::to_rtlil(a.as_const()), ir::to_rtlil(b.as_const()),         \
				a_signed, b_signed, y_width);
		OP(add)
		OP(sub)
		OP(mul)
		OP(divfloor)
		OP(div)
		OP(mod)
		OP(and)
		OP(or)
		OP(xor)
		OP(xnor)
		OP(eq)
		OP(ne)
		OP(nex)
		OP(eqx)
		OP(ge)
		OP(gt)
		OP(le)
		OP(lt)
		OP(logic_and)
		OP(logic_or)
		OP(sshl)
		OP(sshr)
		OP(shl)
		OP(shr)
		OP(pow)
#undef OP
	}

	auto [id, y] = add_y_wire(y_width);
	Cell *cell = canvas->addCell(id, rtlil_op);
	cell->setPort(RTLIL::ID::A, a);
	cell->setPort(RTLIL::ID::B, b);
	cell->setParam(RTLIL::ID::A_WIDTH, a.size());
	cell->setParam(RTLIL::ID::B_WIDTH, b.size());
	cell->setParam(RTLIL::ID::A_SIGNED, a_signed);
	cell->setParam(RTLIL::ID::B_SIGNED, b_signed);
	cell->setParam(RTLIL::ID::Y_WIDTH, y_width);
	cell->setPort(RTLIL::ID::Y, y);
	bless_object(cell);
	return y;
}

ir::Value BackendGraphBuilder::Unop(
		ast::UnaryOperator op, ir::Value a, bool a_signed, uint64_t y_width)
{
	bool invert = false;
	RTLIL::IdString rtlil_op;
	using UnOp = ast::UnaryOperator;
	switch (op) {
	case UnOp::Minus:      rtlil_op = ID($neg); break;
	case UnOp::Plus:       rtlil_op = ID($pos); break;
	case UnOp::LogicalNot: rtlil_op = ID($logic_not); break;
	case UnOp::BitwiseNot: rtlil_op = ID($not); break;
	case UnOp::BitwiseOr:  rtlil_op = ID($reduce_or); break;
	case UnOp::BitwiseAnd: rtlil_op = ID($reduce_and); break;
	case UnOp::BitwiseNand:
		rtlil_op = ID($reduce_and);
		invert = true;
		break;
	case UnOp::BitwiseNor:
		rtlil_op = ID($reduce_or);
		invert = true;
		break;
	case UnOp::BitwiseXor:  rtlil_op = ID($reduce_xor); break;
	case UnOp::BitwiseXnor: rtlil_op = ID($reduce_xnor); break;
	default:                log_abort();
	}

	if (a.is_fully_const()) {
		ir::Value const_result;
		bool have_const = false;
#define OP(type)                                                                                   \
	if (rtlil_op == ID($##type)) {                                                                 \
		const_result =                                                                             \
				RTLIL::const_##type(ir::to_rtlil(a.as_const()), {}, a_signed, false, y_width);     \
		have_const = true;                                                                         \
	}
		OP(pos)
		OP(neg)
		OP(logic_not)
		OP(not)
		OP(reduce_or)
		OP(reduce_and)
		OP(reduce_xor)
		OP(reduce_xnor)
		OP(reduce_bool)
#undef OP
		if (have_const) {
			if (invert) {
				const_result = RTLIL::const_logic_not(
						ir::to_rtlil(const_result.as_const()), {}, false, false, y_width);
			}
			return const_result;
		}
	}

	auto [id, y] = add_y_wire(y_width);
	Cell *cell = canvas->addCell(id, rtlil_op);
	cell->setPort(RTLIL::ID::A, a);
	cell->setParam(RTLIL::ID::A_WIDTH, a.size());
	cell->setParam(RTLIL::ID::A_SIGNED, a_signed);
	cell->setParam(RTLIL::ID::Y_WIDTH, y_width);
	cell->setPort(RTLIL::ID::Y, y);
	bless_object(cell);

	ir::Value ret = y;
	if (invert)
		ret = Unop(ast::UnaryOperator::LogicalNot, ret, false, ret.width());
	return ret;
}

void BackendGraphBuilder::connect(ir::Value lhs, ir::Value rhs)
{
	log_assert(lhs.size() == rhs.size());
	if (!lhs.empty()) {
		Cell *cell = canvas->addBuf(new_id(), rhs, lhs);
		bless_object(cell);
	}
}

void BackendGraphBuilder::set_initialization(ir::Value signal, TritVector init_value)
{
	if (init_value.is_fully_undef())
		return;
	log_assert(signal.is_wire());
	RTLIL::Wire *wire = signal.chunks().begin()->wire;
	wire->attributes[ID::init] = ir::to_rtlil(init_value);
}

// Synthesizes two single-edge FFs (one posedge, one negedge) with the same D input,
// then uses a mux controlled by the clock to select the appropriate FF output.
void BackendGraphBuilder::add_dual_edge_aldff(const std::string &base_name, ir::Net clk,
		ir::Net aload, const ir::Value &d, const ir::Value &q, const ir::Value &ad,
		bool aload_polarity)
{
	RTLIL::Wire *pos_q = canvas->addWire(
			canvas->uniquify(Yosys::stringf("%s$pos$q", base_name.c_str())), d.size());

	RTLIL::Wire *neg_q = canvas->addWire(
			canvas->uniquify(Yosys::stringf("%s$neg$q", base_name.c_str())), d.size());

	if (aload == (aload_polarity ? Trit::S0 : Trit::S1)) {
		RTLIL::Cell *pos_ff =
				canvas->addDff(canvas->uniquify(Yosys::stringf("%s$pos", base_name.c_str())),
						RTLIL::SigBit(clk), d, pos_q, /*edge_polarity=*/true);
		bless_ff(pos_ff, q);

		// Create negedge FF
		RTLIL::Cell *neg_ff =
				canvas->addDff(canvas->uniquify(Yosys::stringf("%s$neg", base_name.c_str())),
						RTLIL::SigBit(clk), d, neg_q, /*edge_polarity=*/false);
		bless_ff(neg_ff, q);
	} else {
		RTLIL::Cell *pos_ff =
				canvas->addAldff(canvas->uniquify(Yosys::stringf("%s$pos", base_name.c_str())),
						RTLIL::SigBit(clk), RTLIL::SigBit(aload), d, pos_q, ad,
						/*clk_polarity=*/true, aload_polarity);
		bless_ff(pos_ff, q);

		RTLIL::Cell *neg_ff =
				canvas->addAldff(canvas->uniquify(Yosys::stringf("%s$neg", base_name.c_str())),
						RTLIL::SigBit(clk), RTLIL::SigBit(aload), d, neg_q, ad,
						/*clk_polarity=*/false, aload_polarity);
		bless_ff(neg_ff, q);
	}

	// behaviour: when clk=0: select neg_q (captures on negedge), when clk=1: select pos_q (captures
	// on posedge)
	RTLIL::Cell *mux = canvas->addMux(canvas->uniquify(Yosys::stringf("%s$mux", base_name.c_str())),
			/*A=*/neg_q, /*B=*/pos_q, /*S=*/RTLIL::SigBit(clk), /*Y=*/q);
	bless_object(mux);
}

void BackendGraphBuilder::add_dff(std::string_view name, const ir::Net clk, const ir::Value &d,
		const ir::Value &q, bool clk_polarity)
{
	RTLIL::Cell *cell =
			canvas->addDff(canvas->uniquify(name), RTLIL::SigBit(clk), d, q, clk_polarity);
	bless_ff(cell, q);
}

void BackendGraphBuilder::add_dffe(std::string_view name, const ir::Net clk, const ir::Net en,
		const ir::Value &d, const ir::Value &q, bool clk_polarity, bool en_polarity)
{
	RTLIL::Cell *cell = canvas->addDffe(canvas->uniquify(name), RTLIL::SigBit(clk),
			RTLIL::SigBit(en), d, q, clk_polarity, en_polarity);
	bless_ff(cell, q);
}

void BackendGraphBuilder::add_aldff(std::string_view name, const ir::Net clk, const ir::Net aload,
		const ir::Value &d, const ir::Value &q, const ir::Value &ad, bool clk_polarity,
		bool aload_polarity)
{
	RTLIL::Cell *cell = canvas->addAldff(canvas->uniquify(name), RTLIL::SigBit(clk),
			RTLIL::SigBit(aload), d, q, ad, clk_polarity, aload_polarity);
	bless_ff(cell, q);
}

void BackendGraphBuilder::add_aldffe(std::string_view name, const ir::Net clk, const ir::Net en,
		const ir::Net aload, const ir::Value &d, const ir::Value &q, const ir::Value &ad,
		bool clk_polarity, bool en_polarity, bool aload_polarity)
{
	RTLIL::Cell *cell =
			canvas->addAldffe(canvas->uniquify(name), RTLIL::SigBit(clk), RTLIL::SigBit(en),
					RTLIL::SigBit(aload), d, q, ad, clk_polarity, en_polarity, aload_polarity);
	bless_ff(cell, q);
}

void BackendGraphBuilder::add_dffsre(std::string_view name, const ir::Net clk, const ir::Net en,
		const ir::Net set, const ir::Net clear, const ir::Value &d, const ir::Value &q,
		bool clk_polarity, bool set_polarity, bool clear_polarity, bool set_over_clear)
{
	// $dffsr/$dffsre set+clear conflict is undefined (Yosys #5655); follow yosys's
	// own code and gate the lower priority input to represent priority
	RTLIL::SigSpec set_sig(set.raw());
	RTLIL::SigSpec clear_sig(clear.raw());
	if (!set_polarity)
		set_sig = canvas->Not(NEW_ID, set_sig);
	if (!clear_polarity)
		clear_sig = canvas->Not(NEW_ID, clear_sig);
	if (set_over_clear)
		clear_sig = canvas->And(NEW_ID, clear_sig, canvas->Not(NEW_ID, set_sig));
	else
		set_sig = canvas->And(NEW_ID, set_sig, canvas->Not(NEW_ID, clear_sig));

	ir::Value set_vec = ir::Value(set_sig).repeat(d.size());
	ir::Value clear_vec = ir::Value(clear_sig).repeat(d.size());
	RTLIL::Cell *cell = canvas->addDffsre(canvas->uniquify(name), RTLIL::SigBit(clk),
			RTLIL::SigBit(en), set_vec, clear_vec, d, q, clk_polarity,
			/* en_polarity */ true, /* set_polarity */ true, /* clear_polarity */ true);
	bless_ff(cell, q);
}

void BackendGraphBuilder::add_dlatch(std::string_view name, const ir::Net en, const ir::Value &d,
		const ir::Value &q, bool en_polarity)
{
	RTLIL::Cell *cell =
			canvas->addDlatch(canvas->uniquify(name), RTLIL::SigSpec(en.raw()), d, q, en_polarity);
	bless_object(cell);
}

void BackendGraphBuilder::instantiate_blackbox(std::string_view cell_type, std::string_view name,
		std::span<PortConnection> port_connections, std::span<ParameterValue> param_values)
{
	RTLIL::Cell *cell = canvas->addCell(name, RTLIL::escape_id(std::string(cell_type)));

	for (auto &conn : port_connections) {
		cell->setPort(RTLIL::escape_id(std::string(conn.name)), conn.value);
	}

	for (auto &param : param_values) {
		auto const_rtlil = ir::to_rtlil(param.value);
		if (param.is_string) {
			const_rtlil.flags |= RTLIL::CONST_FLAG_STRING;
		}
		cell->setParam(RTLIL::escape_id(param.name), const_rtlil);
	}

	bless_object(cell);
}

class BackendMemory : public ir::Memory
{
public:
	BackendMemory(RTLIL::Memory *ptr) : rtlil_memory(ptr) {}

	RTLIL::Memory *rtlil_memory;
	int num_wr_ports = 0;
};

ir::Memory *BackendGraphBuilder::add_memory(
		std::string_view name, uint64_t width, slang::ConstantRange range)
{
	RTLIL::Memory *memory = canvas->addMemory(name);
	memory->width = width;
	memory->start_offset = range.lower();
	memory->size = range.width();
	bless_object(memory);

	memories.push_back(std::make_unique<BackendMemory>(memory));
	return memories.back().get();
}

void BackendGraphBuilder::add_read_port(ir::Memory *memory, ir::Value address, ir::Value data)
{
	auto rtlil_memory = static_cast<BackendMemory *>(memory)->rtlil_memory;
	auto width = rtlil_memory->width;
	assert(data.width() == (uint64_t)width);
	RTLIL::Cell *port = canvas->addCell(new_id(), ID($memrd_v2));
	port->setParam(ID::MEMID, rtlil_memory->name.str());
	port->setParam(ID::ABITS, address.size());
	port->setParam(ID::WIDTH, width);
	port->setParam(ID::CLK_ENABLE, false);
	port->setParam(ID::CLK_POLARITY, false);
	port->setParam(ID::TRANSPARENCY_MASK, RTLIL::Const(0, 0));
	port->setParam(ID::COLLISION_X_MASK, RTLIL::Const(0, 0));
	port->setParam(ID::CE_OVER_SRST, false);
	port->setParam(ID::ARST_VALUE, RTLIL::Const(RTLIL::Sx, width));
	port->setParam(ID::SRST_VALUE, RTLIL::Const(RTLIL::Sx, width));
	port->setParam(ID::INIT_VALUE, RTLIL::Const(RTLIL::Sx, width));
	port->setPort(ID::CLK, RTLIL::Sx);
	port->setPort(ID::EN, RTLIL::S1);
	port->setPort(ID::ARST, RTLIL::S0);
	port->setPort(ID::SRST, RTLIL::S0);
	port->setPort(ID::ADDR, address);
	port->setPort(ID::DATA, data);
	bless_object(port);
}

ir::WritePort *BackendGraphBuilder::add_write_port(ir::Memory *memory,
		std::span<ir::WritePort *> preceding, bool clocked, bool clock_polarity, ir::Net clk,
		const ir::Value &enable, const ir::Value &address, const ir::Value &data)
{
	auto backend_memory = static_cast<BackendMemory *>(memory);
	auto rtlil_memory = backend_memory->rtlil_memory;
	auto width = rtlil_memory->width;
	assert(data.width() == (uint64_t)width);
	(void)width;

	RTLIL::Cell *port = canvas->addCell(new_id(), ID($memwr_v2));
	port->setParam(ID::MEMID, rtlil_memory->name.str());

	if (clocked) {
		port->setParam(ID::CLK_ENABLE, true);
		port->setParam(ID::CLK_POLARITY, clock_polarity);
		port->setPort(ID::CLK, ir::Value(clk));
	} else {
		port->setParam(ID::CLK_ENABLE, false);
		port->setParam(ID::CLK_POLARITY, false);
		port->setPort(ID::CLK, RTLIL::Sx);
	}

	int portid = backend_memory->num_wr_ports++;
	port->setParam(ID::PORTID, portid);
	std::vector<RTLIL::State> prio_mask(portid, RTLIL::S0);
	for (auto preceding_port : preceding) {
		auto preceding_port1 = reinterpret_cast<RTLIL::Cell *>(preceding_port);
		assert(preceding_port1->type == ID($memwr_v2));
		if (port->getParam(ID::MEMID) == preceding_port1->getParam(ID::MEMID)) {
			prio_mask[preceding_port1->getParam(ID::PORTID).as_int()] = RTLIL::S1;
		}
	}

	port->setParam(ID::PRIORITY_MASK, prio_mask);
	port->setPort(ID::EN, enable);
	port->setParam(ID::ABITS, address.size());
	port->setPort(ID::ADDR, address);
	port->setParam(ID::WIDTH, data.size());
	port->setPort(ID::DATA, data);
	bless_object(port);
	return reinterpret_cast<ir::WritePort *>(port);
}

static const RTLIL::Const reverse_data(const RTLIL::Const &orig, int width)
{
	std::vector<RTLIL::State> bits;
	log_assert(orig.size() % width == 0);
	bits.reserve(orig.size());
	for (int i = orig.size() - width; i >= 0; i -= width)
		bits.insert(bits.end(), orig.begin() + i, orig.begin() + i + width);
	return bits;
}

// Private helper
void BackendGraphBuilder::emit_meminit_cell(
		RTLIL::Memory *mem, uint64_t word_offset, bool big_endian, TritVector data, TritVector mask)
{
	if (data.empty())
		return;

	int abits = 32; // TODO: error out if abits too low
	int nwords = data.size() / mem->width;
	log_assert(data.size() % mem->width == 0);
	log_assert(mask.size() == mem->width);
	RTLIL::Cell *cell = canvas->addCell(new_id(), ID($meminit_v2));
	cell->setParam(ID::MEMID, mem->name.str());
	cell->setParam(ID::PRIORITY, meminit_prio_counter++);
	cell->setParam(ID::ABITS, abits);
	cell->setParam(ID::WORDS, nwords);
	cell->setParam(ID::WIDTH, mem->width);
	cell->setPort(ID::ADDR,
			mem->start_offset + (big_endian ? (mem->size - word_offset - nwords) : word_offset));
	cell->setPort(ID::DATA,
			big_endian ? reverse_data(ir::to_rtlil(data), mem->width) : ir::to_rtlil(data));
	cell->setPort(ID::EN, ir::to_rtlil(mask));
	bless_object(cell);
}

void BackendGraphBuilder::add_memory_init(
		ir::Memory *memory, uint64_t bit_offset, bool big_endian, TritVector data)
{
	if (data.empty())
		return;

	auto rtlil_memory = static_cast<BackendMemory *>(memory)->rtlil_memory;

	uint64_t processed = 0;
	const uint64_t data_size = data.size();

	// Depending on the offset alignment with respect to word boundaries
	// we might need to emit up to 3 instances of the `$meminit_v2` cell.
	auto width = rtlil_memory->width;
	if (bit_offset % width != 0) {
		uint64_t offset_in_cell = bit_offset % width;
		uint64_t length = std::min<uint64_t>(width - offset_in_cell, data_size);
		TritVector data1, mask1;
		data1.append(TritVector(Trit::Sx, offset_in_cell));
		data1.append(data.extract(0, length));
		data1.append(TritVector(Trit::Sx, width - offset_in_cell - length));
		mask1.append(TritVector(Trit::S0, offset_in_cell));
		mask1.append(TritVector(Trit::S1, length));
		mask1.append(TritVector(Trit::S0, width - offset_in_cell - length));
		emit_meminit_cell(rtlil_memory, bit_offset / width, big_endian, data1, mask1);
		processed += length;
	}

	if (processed < data_size) {
		log_assert((bit_offset + processed) % width == 0);
		uint64_t length = ((data_size - processed) / width) * width;
		emit_meminit_cell(rtlil_memory, (bit_offset + processed) / width, big_endian,
				data.extract(processed, length), TritVector(Trit::S1, width));
		processed += length;
	}

	if (processed < data_size) {
		uint64_t length = data_size - processed;
		log_assert(length < uint64_t(width));
		TritVector data1, mask1;
		data1.append(data.extract(processed, length));
		data1.append(TritVector(Trit::Sx, width - length));
		mask1.append(TritVector(Trit::S1, length));
		mask1.append(TritVector(Trit::S0, width - length));
		emit_meminit_cell(rtlil_memory, (bit_offset + processed) / width, big_endian, data1, mask1);
		processed += length;
	}

	log_assert(processed == data_size);
}

ir::Value BackendGraphBuilder::add_placeholder_signal(
		uint64_t width, std::string_view name_suggestion, bool public_name)
{
	log_assert(width <= (uint64_t)std::numeric_limits<int>::max());
	std::string name;
	if (public_name) {
		// Names come from symbol hierarchy paths, which can collide for distinct
		// AST symbols (e.g. function locals of different class specializations,
		// or duplicate net declarations under compatibility modes).
		name = dedup_id(std::string(name_suggestion));
	} else {
		name = new_id(std::string(name_suggestion));
	}
	RTLIL::Wire *wire = canvas->addWire(std::move(name), (int)width);
	bless_object(wire);
	return wire;
}

std::unique_ptr<BackendGraphBuilder> BackendGraphBuilder::start_new_graph(
		std::string_view graph_name)
{
	auto backend2 = std::make_unique<BackendGraphBuilder>();
	backend2->source_mgr = source_mgr;
	backend2->canvas = canvas->design->addModule(RTLIL::escape_id(std::string(graph_name)));
	return backend2;
}

void BackendGraphBuilder::finalize()
{
	if (canvas) {
		canvas->fixup_ports();
		canvas->check();
	}
}

BackendGraphBuilder::BackendGraphBuilder()
{}

BackendGraphBuilder::~BackendGraphBuilder()
{}

} // namespace slang_frontend
