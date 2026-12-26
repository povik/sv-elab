//
// Yosys slang frontend
//
// Copyright Martin Povišer <povik@cutebit.org>
// Distributed under the terms of the ISC license, see LICENSE
//
// clang-format off
#pragma once
#include <functional>
#include <variant>
#include <vector>
#include <memory>
#include <limits>
#include <cassert>
#include <tuple>
#include <cstdint>
#include <string_view>
#include <string>
#include <utility>
#include <optional>
#include <set>
#include <stdexcept>
#include "ir.h"
#include "persistent_map.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/Scope.h"
#include "slang/ast/SemanticFacts.h"
#include "slang/ast/expressions/Operator.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/diagnostics/Diagnostics.h"
#include "slang/numeric/ConstantValue.h"
#include "slang/numeric/SVInt.h"
#include "slang/text/SourceLocation.h"
#include "slang/util/Enum.h"
#ifndef SLANG_NO_YOSYS
#include "kernel/yosys_common.h"
#include "kernel/rtlil.h"
#include "kernel/log.h"
#if __has_include("kernel/attributes/transfer.h")
#include "kernel/attributes/import_export.h"
#include "kernel/attributes/transfer.h"
#endif
#endif

namespace slang_frontend {
// pull in a copy of hashlib into the slang_frontend namespace
#include "hashlib.h"

template<> struct hashlib::hash_ops<const slang::ast::Symbol*> : hashlib::hash_ptr_ops {};
template<> struct hashlib::hash_ops<const slang::ast::Scope*> : hashlib::hash_ptr_ops {};
template<> struct hashlib::hash_ops<void*> : hashlib::hash_ptr_ops {};	
}

namespace slang {
	struct ConstantRange;
	class SourceManager;
	class DiagnosticEngine;
	class CommandLine;
	namespace ast {
		class AssertionExpr;
		class Compilation;
		class ConcurrentAssertionStatement;
		class Symbol;
		class Expression;
		class SubroutineSymbol;
		class InstanceSymbol;
		class InstanceBodySymbol;
		class Statement;
		class SignalEventControl;
		class ProceduralBlockSymbol;
		class StreamingConcatenationExpression;
		class ConversionExpression;
		class AssignmentExpression;
		class FieldSymbol;
		class NetSymbol;
		class ElementSelectExpression;
		class RangeSelectExpression;
		class StatementBlockSymbol;
	};
	namespace driver {
		class Driver;
	}
};

namespace ir {
class Memory {};
class WritePort {};
};

namespace slang_frontend {
constexpr std::string_view BLACKBOX_LIBRARY = "TARGET_BLACKBOX_SV_ELAB";

#ifndef SLANG_NO_YOSYS

using Yosys::log;
using Yosys::log_error;
using Yosys::ys_debug;
#ifndef log_debug
using Yosys::log_debug;
#endif
#if __has_include("kernel/twine.h")
#define YOSYS_TWINES 1
#else
#define YOSYS_TWINES 0
#endif

#if YOSYS_TWINES
using Yosys::ID;
#else
namespace ID = ::Yosys::RTLIL::ID;
#endif
using Yosys::IdString;
namespace RTLIL = ::Yosys::RTLIL;
using RTLIL::escape_id;

#if YOSYS_TWINES
template <typename T> IdString intern_id(T *owner, std::string_view name)
{
	return owner->twines().add(name);
}

template <typename T> IdString lookup_id(T *owner, std::string_view name)
{
	return owner->twines().find(name);
}
#else
template <typename T> IdString intern_id(T *, std::string_view name)
{
	return std::string(name);
}

template <typename T> IdString lookup_id(T *, std::string_view name)
{
	return std::string(name);
}
#endif

// only used for Yosys lowering

#if __has_include("kernel/srcpool.h")
using SrcHandle = Yosys::SrcRef;

inline SrcHandle make_src(RTLIL::Module *owner, std::string_view src)
{
	return src.empty() ? SrcHandle() : src_pool(owner).add_parsed(src);
}

inline void assign_src(RTLIL::AttrObject *obj, SrcHandle src)
{
	if (src != SrcHandle::Null)
		obj->attributes.set_src(src);
}

inline void merge_src(RTLIL::Module *owner, RTLIL::AttrObject *target, const RTLIL::AttrObject *source)
{
	Yosys::absorb_attributes({owner, target}, {owner, source});
}
#else
using SrcHandle = RTLIL::Const;

inline SrcHandle make_src(RTLIL::Module *, std::string_view src)
{
	return RTLIL::Const(std::string(src));
}

inline void assign_src(RTLIL::AttrObject *obj, SrcHandle src)
{
	if (src.size())
		obj->attributes[ID::src] = std::move(src);
}

inline void merge_src(RTLIL::Module *, RTLIL::AttrObject *target, const RTLIL::AttrObject *source)
{
	target->add_strpool_attribute(ID::src, source->get_strpool_attribute(ID::src));
}
#endif

inline void set_attribute([[maybe_unused]] RTLIL::Module *owner, RTLIL::AttrObject *obj, IdString id, const RTLIL::Const &value)
{
#if __has_include("kernel/attributes/transfer.h")
	Yosys::import_attribute({owner, obj}, id, value);
#else
	obj->attributes[id] = value;
#endif
}

inline void set_attributes([[maybe_unused]] RTLIL::Module *owner, RTLIL::AttrObject *obj, const Yosys::dict<IdString, RTLIL::Const> &attributes)
{
#if __has_include("kernel/attributes/transfer.h")
	Yosys::import_attributes({owner, obj}, attributes);
#else
	obj->attributes = attributes;
#endif
}

using SyncAction = decltype(RTLIL::CaseRule::actions)::value_type;

template <typename Action = SyncAction>
Action make_action(RTLIL::SigSpec lhs, RTLIL::SigSpec rhs, [[maybe_unused]] SrcHandle src)
{
	if constexpr (std::is_same_v<Action, RTLIL::SigSig>)
		return {std::move(lhs), std::move(rhs)};
	else
		return {std::move(lhs), std::move(rhs), std::move(src)};
}

template <typename Rule> void assign_compare_src(Rule *rule, [[maybe_unused]] SrcHandle src)
{
	if constexpr (requires(Rule &r) { r.compare_attributes; })
		rule->compare_attributes.set_src(std::move(src));
	else if constexpr (requires(Rule &r) { r.compare_src; })
		rule->compare_src = std::move(src);
}

template <typename Rule> void assign_signal_src(Rule *rule, [[maybe_unused]] SrcHandle src)
{
	if constexpr (requires(Rule &r) { r.signal_attributes; })
		rule->signal_attributes.set_src(std::move(src));
	else if constexpr (requires(Rule &r) { r.signal_src; })
		rule->signal_src = std::move(src);
}

template <typename Rule> Rule *new_rule([[maybe_unused]] RTLIL::Module *module)
{
	if constexpr (std::is_constructible_v<Rule, RTLIL::Module *>)
		return new Rule(module);
	else
		return new Rule;
}

template <typename Rule> RTLIL::Module *module_of([[maybe_unused]] Rule *rule)
{
	if constexpr (requires(Rule *r) { r->module; })
		return rule->module;
	else
		return nullptr;
}

#else // SLANG_NO_YOSYS

// Used for failed internal invariants
class InternalError : public std::logic_error {
public:
	InternalError(std::string message, slang::SourceRange range={})
		: std::logic_error(message), range(range) {}

	slang::SourceRange range;
};

[[gnu::format(printf, 1, 2)]]
inline void log_debug(const char*, ...)
{
}

#endif

namespace ast = ::slang::ast;
struct NetlistContext;
class ProceduralContext;
class CFGJoinStaging;
class RegisterEscafeConstructGuard;
class EnterAutomaticScopeGuard;
class VariableBits;
struct VariableBit;
struct VariableChunk;
struct ProcessTiming;
class LValue;
struct HierarchyQueue;
class AttributeGuard;

// clang-format on
enum Trit : uint8_t { S0 = 0, S1 = 1, Sx = 2 };

inline Trit operator!(Trit a)
{
	if (a == Trit::S0)
		return Trit::S1;
	if (a == Trit::S1)
		return Trit::S0;
	return Trit::Sx;
}

inline Trit operator&(Trit a, Trit b)
{
	if (a == Trit::S0 || b == Trit::S0)
		return Trit::S0;
	if (a == Trit::Sx || b == Trit::Sx)
		return Trit::Sx;
	return Trit::S1;
}

inline Trit operator|(Trit a, Trit b)
{
	if (a == Trit::S1 || b == Trit::S1)
		return Trit::S1;
	if (a == Trit::Sx || b == Trit::Sx)
		return Trit::Sx;
	return Trit::S0;
}

inline Trit operator^(Trit a, Trit b)
{
	if (a == Trit::Sx || b == Trit::Sx)
		return Trit::Sx;
	return a != b ? Trit::S1 : Trit::S0;
}

class TritVector
{
	std::vector<Trit> bits_;

public:
	TritVector() = default;
	static TritVector from_uint64(uint64_t val, uint64_t width)
	{
		TritVector result;
		result.bits_.reserve(width);
		uint64_t i = 0;
		for (; i < width && i < 64; i++) {
			result.bits_.push_back((val >> i) & 1 ? S1 : S0);
		}
		for (; i < width; i++) {
			result.bits_.push_back(S0);
		}
		return result;
	}
	static TritVector from_int32(int32_t val)
	{
		return from_uint64(static_cast<uint32_t>(val), 32);
	}
	explicit TritVector(Trit t, uint64_t width) : bits_(width, t) {}
	TritVector(const std::vector<Trit> &bits) : bits_(bits) {}

	int size() const { return (int)bits_.size(); }
	int width() const { return size(); }
	bool empty() const { return bits_.empty(); }
	Trit msb() const { return bits_.back(); }
	bool has_undef() const;

	static TritVector zeros(uint64_t width);
	static TritVector ones(uint64_t width);
	static TritVector undef(uint64_t width);

	TritVector slice(uint64_t offset, uint64_t width) const;
	TritVector concat(const TritVector &other) const;

	TritVector extract(int offset, int length) const
	{
		TritVector result;
		result.bits_.assign(bits_.begin() + offset, bits_.begin() + offset + length);
		return result;
	}

	void append(TritVector other)
	{
		bits_.insert(bits_.end(), other.bits_.begin(), other.bits_.end());
	}
	void append(Trit t) { bits_.push_back(t); }

	int as_int(bool is_signed = false) const
	{
		int result = 0;
		for (int i = 0; i < size() && i < 32; i++) {
			if (bits_[i] == S1) {
				result |= (1 << i);
			}
		}
		if (is_signed && size() > 0 && size() <= 32 && bits_[size() - 1] == S1) {
			for (int i = size(); i < 32; i++) {
				result |= (1 << i);
			}
		}
		return result;
	}

	bool is_fully_undef() const
	{
		for (auto &b : bits_) {
			if (b != Sx) {
				return false;
			}
		}
		return true;
	}

	void set(int i, Trit t) { bits_[i] = t; }

	Trit operator[](int i) const { return bits_[i]; }

	TritVector not_() const;
	TritVector and_(const TritVector &other) const;
	TritVector or_(const TritVector &other) const;
	TritVector xor_(const TritVector &other) const;

	TritVector adc(const TritVector &other, Trit ci) const;

	Trit eq(const TritVector &other) const;
	Trit ult(const TritVector &other) const;
	Trit slt(const TritVector &other) const;
	Trit case_eq(const TritVector &other) const;

	TritVector shl(const TritVector &amt, uint64_t stride) const;
	TritVector ushr(const TritVector &amt, uint64_t stride) const;
	TritVector sshr(const TritVector &amt, uint64_t stride) const;

	TritVector mul(const TritVector &other) const;
	TritVector extended(uint64_t width, bool is_signed) const;

	using const_iterator = std::vector<Trit>::const_iterator;
	const_iterator begin() const { return bits_.begin(); }
	const_iterator end() const { return bits_.end(); }

	const std::vector<Trit> &bits() const { return bits_; }
};
// clang-format off

// Variables are created by `VariableIndex`, which gives each one a range of bit
// numbers. Variables, and their bits, are ordered by these numbers. Neither may
// be compared across different netlists.
class Variable {
public:
	enum Kind {
		Static,
		Local,
		Dummy,
		Invalid
	} kind;

	Variable();
	const ast::ValueSymbol *get_symbol() const;
	uint64_t bitwidth() const;
	explicit operator bool() const;

	// Number of the first bit of this variable
	uint64_t base() const { return base_; }

	bool operator==(const Variable &other) const { return base_ == other.base_; }
	bool operator<(const Variable &other) const { return base_ < other.base_; }

	std::string text() const;

private:
	union {
		const ast::ValueSymbol *symbol;
		uint64_t width;
	};
	int depth = 0;
	uint64_t base_ = std::numeric_limits<uint64_t>::max();

public:
	bool is_special_net();

	friend class VariableIndex;
};

struct VariableBit
{
	Variable variable;
	uint64_t offset;

	typedef std::tuple<Variable, uint64_t> Label;
	Label label() const { return std::make_tuple(variable, offset); }

	bool operator==(const VariableBit &other) const { return label() == other.label(); }
	bool operator<(const VariableBit &other) const { return label() < other.label(); }
	uint64_t number() const { return variable.base() + offset; }

	std::string index_text() const;
	std::string text() const;
};

template<> struct hashlib::hash_ops<Variable>
{
	static inline bool cmp(const Variable &a, const Variable &b) { return a == b; }
	[[nodiscard]] static inline hashlib::Hasher hash(const Variable &variable)
	{
		hashlib::Hasher h;
		h.force(variable.base());
		return h;
	}
	[[nodiscard]] static inline hashlib::Hasher hash_into(const Variable &variable, hashlib::Hasher h)
	{
		h.eat(variable.base());
		return h;
	}
};

template<> struct hashlib::hash_ops<VariableBit>
{
	static inline bool cmp(const VariableBit &a, const VariableBit &b) { return a == b; }
	[[nodiscard]] static inline hashlib::Hasher hash(const VariableBit &bit)
	{
		hashlib::Hasher h;
		h.force(bit.number());
		return h;
	}
	[[nodiscard]] static inline hashlib::Hasher hash_into(const VariableBit &bit, hashlib::Hasher h)
	{
		h.eat(bit.number());
		return h;
	}
};

template<typename T>
class VariableBitArray
{
public:
	explicit VariableBitArray(T fallback) : fallback(fallback) {}

	T get(VariableBit bit) const
	{
		uint64_t number = bit.number();
		return number < values.size() ? values[number] : fallback;
	}

	void set(VariableBit bit, T value)
	{
		uint64_t number = bit.number();
		if (number >= values.size())
			values.resize(number + 1, fallback);
		values[number] = value;
	}

private:
	std::vector<T> values;
	T fallback;
};

// Creates the variables of a netlist, returning the same variable whenever asked
// for the same one again
class VariableIndex {
public:
	// `depth` tells apart instances of an automatic variable, and is only to be
	// passed for those
	Variable from_symbol(const ast::ValueSymbol *symbol, int depth = -1);

	// Stands in for bits which do not exist
	Variable dummy(uint64_t width);

	// The bit with the given number
	VariableBit bit(uint64_t number) const;

private:
	using Key = std::tuple<int, const void *, uint64_t>;

	Variable number(Variable variable, const Key &key);

	hashlib::dict<Key, uint64_t> bases;
	// In the order of numbering
	std::vector<Variable> numbered;
	uint64_t end = 0;
};

// A map from variable bits to values, to hold the state of a procedural path.
//
// It behaves as an ordinary map with value semantics. Copying takes constant
// time, and the cost of comparing copies of a map, as well as the memory they
// take up, grow with what was written since copying, not with their size.
template<typename V>
class VariableBitMap
{
public:
	explicit VariableBitMap(const VariableIndex &index) : index(&index) {}

	// The returned pointer is valid until the map is next modified
	const V *find(const VariableBit &bit) const { return map.find(number(bit)); }
	bool contains(const VariableBit &bit) const { return find(bit) != nullptr; }
	void set(const VariableBit &bit, V value) { map.set(number(bit), std::move(value)); }
	void erase(const VariableBit &bit) { map.erase(number(bit)); }

	// All bits with an entry, in `VariableBit` order
	std::vector<VariableBit> keys() const
	{
		std::vector<VariableBit> ret;
		map.for_each([&](uint64_t number, const V &) { ret.push_back(index->bit(number)); });
		return ret;
	}

	// The bits whose entry is not the same in all of `maps`, be it in presence or
	// in value, in `VariableBit` order. The maps must be of the same netlist.
	static std::vector<VariableBit> differences(const std::vector<const VariableBitMap *> &maps)
	{
		std::vector<const PersistentMap<V> *> underlying;
		for (auto other : maps)
			underlying.push_back(&other->map);

		std::vector<VariableBit> ret;
		PersistentMap<V>::for_each_difference(underlying,
				[&](uint64_t number) { ret.push_back(maps.front()->index->bit(number)); });
		return ret;
	}

private:
	static uint64_t number(const VariableBit &bit) { return bit.variable.base() + bit.offset; }

	const VariableIndex *index;
	PersistentMap<V> map;
};

using VariableBitSet = VariableBitMap<std::monostate>;

struct CFGPathPredicate {
	using Ptr = std::shared_ptr<const CFGPathPredicate>;

	Ptr parent;
	ir::Net condition;
	ir::Net enable;

	CFGPathPredicate(Ptr parent_, ir::Net condition, ir::Net enable)
		: parent(std::move(parent_)), condition(condition), enable(enable)
	{}

	static Ptr root();
	static Ptr unreachable();
};

struct ProceduralState {
	NetlistContext &netlist;
	CFGPathPredicate::Ptr predicate;
	// Value of each bit as seen by the code on this path
	VariableBitMap<ir::Net> visible_assignments;
	// Static bits which may have been assigned, with the value made up of the
	// assignments alone, X standing for anything else. The stored value (as
	// opposed to the presence of an entry, which marks the bit as may-assigned)
	// only has meaning under comb_like_process, where it forms the secondary mux
	// network, see handle_comb_like_process.
	VariableBitMap<ir::Net> secondary_assignments;
	// Static bits which have been assigned on every path leading here
	VariableBitSet def_assigned;

	explicit ProceduralState(NetlistContext &netlist);
	ProceduralState(const ProceduralState &) = delete;
	ProceduralState &operator=(const ProceduralState &) = delete;
	ProceduralState(ProceduralState &&other) = default;
	ProceduralState &operator=(ProceduralState &&other)
	{
		assert(&netlist == &other.netlist);
		predicate = std::move(other.predicate);
		visible_assignments = std::move(other.visible_assignments);
		secondary_assignments = std::move(other.secondary_assignments);
		def_assigned = std::move(other.def_assigned);
		return *this;
	}

	ir::Net enable() const { return predicate->enable; }
	bool known_unreachable() const { return enable() == Trit::S0; }

	ProceduralState clone() const;
	ProceduralState branch(ir::Net condition);

	void set(VariableBits lhs, ir::Value value);
	ir::Value evaluate(NetlistContext &netlist, VariableBits vbits);
	ir::Value evaluate(NetlistContext &netlist, VariableChunk vchunk);
};

struct EvalContext {
	NetlistContext &netlist;
	ProceduralContext *procedural;

	ast::EvalContext const_;
	const ast::Expression *lvalue = nullptr;

	// Scope nest level tracking to isolate automatic variables of reentrant
	// scopes (i.e. functions)
	hashlib::dict<const ast::Scope *, int> scope_nest_level;

	int find_nest_level(const ast::Scope *scope);
	Variable variable(const ast::ValueSymbol &symbol);

	ir::Value apply_conversion(const ast::ConversionExpression &conv, ir::Value op);
	ir::Value apply_nested_conversion(const ast::Expression &expr, ir::Value val);
	VariableBits streaming_lhs(ast::StreamingConcatenationExpression const &expr);
	ir::Value streaming(ast::StreamingConcatenationExpression const &expr);

	// Evaluates the given symbols/expressions to their value in this context
	ir::Value operator()(ast::Expression const &expr);

	// Evaluates the given expression using SVA rules.
	// See IEEE Std 1800-2017 section 16.14.6
	ir::Value sva(ast::Expression const &expr);

	// Evaluates the given expression, inserts an extra sign bit if need
	// be so that the result can always be interpreted as a signed value
	ir::Value eval_signed(ast::Expression const &expr);

	// Describes the given LHS expression in terms of `VariableBits`, if possible.
	//
	// This doesn't handle dynamic addressing and streaming expressions,
	// the caller needs to handle those separately.
	VariableBits lhs(ast::Expression const &expr, bool silent=false);

	// Helper for cases where the AST uses `EmptyArgument` on the RHS of
	// an assignment as a stand-in for a value implied by the context
	// (instance output connection or inside pattern assignments)
	ir::Value connection_lhs(ast::AssignmentExpression const &assign);

	EvalContext(NetlistContext &netlist);
	EvalContext(ProceduralContext &procedural);

	// for testing
	bool ignore_ast_constants = false;

	// Variable reading within SVA is special depending on whether the variable
	// is static, automatic, or is part of an expression casted to `const`
	bool in_sva_expression = false;

	friend class EnterAutomaticScopeGuard;
};

// guard for entering scopes with automatic variables
class EnterAutomaticScopeGuard {
public:
	EnterAutomaticScopeGuard(EvalContext &context, const ast::Scope *scope);
	~EnterAutomaticScopeGuard();
private:
	EvalContext &context;
	const ast::Scope *scope;
};

class UnrollLimitTracking {
public:
	UnrollLimitTracking(NetlistContext &netlist, int limit, int call_depth_limit);
	~UnrollLimitTracking();
	void enter_unrolling();
	void exit_unrolling();
	bool unroll_tick(const ast::Statement *symbol);
	bool enter_call(const ast::SubroutineSymbol &subroutine, slang::SourceRange range);
	void exit_call();

private:
	struct ActiveCall {
		const ast::SubroutineSymbol *subroutine;
		slang::SourceRange range;
	};

	NetlistContext &netlist;
	int limit;
	int call_depth_limit;
	int unrolling = 0;
	int unroll_counter = 0;
	int call_depth = 0;
	std::vector<ActiveCall> active_calls;
	hashlib::pool<const ast::Statement *> loops;
	bool error_issued = false;
	bool call_error_issued = false;
};

struct ProcessTiming {
	enum Kind {
		Initial,
		Implicit,
		EdgeTriggered
	} kind = Implicit;

	ir::Net background_enable = Trit::S1;
	struct Sensitivity {
		ir::Net signal;
		bool edge_polarity;
		const ast::TimingControl *ast_node;
	};
	std::vector<Sensitivity> triggers;

#ifndef SLANG_NO_YOSYS
	void extract_trigger(NetlistContext &netlist, Yosys::Cell *cell, ir::Net enable);
#endif

	static ProcessTiming implicit;
	static ProcessTiming initial;

	ProcessTiming(Kind kind);
};

class ProceduralContext {
public:
	UnrollLimitTracking unroll_limit;
	NetlistContext &netlist;
	ProcessTiming &timing;

	// Does `timing` faithfully match the triggers on the always procedure?
	// This will be false if we have inferred the asynchronous reset pattern
	// and reinterpret the timing within synchronous/asynchronous branches
	bool timing_matches_process = true;

	// Set for always_comb/always_latch/always @(*) processes, whose drivers
	// are combinational latch/direct-driver logic rather than flops.
	bool comb_like_process = false;

	EvalContext eval;
	int effects_priority = 0;

	// only used when timing.kind==ProcessTiming::Initial
	hashlib::dict<VariableBit, Trit> initial_locals_state;
	std::vector<ir::WritePort *> preceding_memwr;

private:
	hashlib::dict<Variable, slang::SourceLocation> seen_blocking_assignment;
	hashlib::dict<Variable, slang::SourceLocation> seen_nonblocking_assignment;

public:
	ProceduralContext(NetlistContext &netlist, ProcessTiming &timing);
	~ProceduralContext();

	// used to inherit the variable state and effect sequencing of another
	// ProceduralContext without inheriting the ProcessTiming
	void inherit_state(ProceduralContext &other);
	VariableBits all_driven();

	// Move out the current state and leave an unreachable state behind.
	ProceduralState take_state();

	// Return an enable signal for the current procedural path
	ir::Net case_enable();

#ifndef SLANG_NO_YOSYS
	// For $check, $print cells
	void set_effects_trigger(RTLIL::Cell *cell);
#endif
	void update_variable_state(slang::SourceLocation loc, VariableBits lvalue, ir::Value unmasked_rvalue, ir::Value mask, bool blocking);
	void do_simple_assign(slang::SourceLocation loc, VariableBits lvalue, ir::Value rvalue, bool blocking);
	ir::Value substitute_rvalue(VariableBits bits);
	void assign_rvalue(const ast::AssignmentExpression &assign, ir::Value rvalue);
	void assign_rvalue(const ast::AssignmentExpression &assign, ir::Value rvalue, bool blocking);

public:
	struct EscapeFrame {
		// The node that receives the current state when escaping through
		// this construct.
		CFGJoinStaging *target = nullptr;

		// Index of this frame in the escape stack.
		int depth = 0;

		// Non-zero if this is a function
		const ast::SubroutineSymbol *subroutine = nullptr;

		enum EscapeConstructKind {
			Loop, // we escape via this for `break`
			LoopBody, // via this for `continue`
			FunctionBody,
		} kind;
	};

	using EscapeConstructKind = EscapeFrame::EscapeConstructKind;

	const ast::SubroutineSymbol *get_current_subroutine();
	void signal_escape(slang::SourceLocation loc, EscapeConstructKind kind);

private:
	std::vector<EscapeFrame> escape_stack;
	int seen_escapes = std::numeric_limits<int>::max();

public:
	ProceduralState state;

	// Variable bits whose pre-assignment value can actually be observed on a
	// reachable path. Their background placeholder is connected to the static
	// signal, and their comb output is taken from the secondary assignment-only
	// mux network.
	hashlib::pool<VariableBit> old_observable;
	// Background placeholders allocated on demand when path merging or masked
	// assignment needs a value for an unassigned static bit. There is one signal
	// per variable, of which only the bits in `placeholder_bits` are in use.
	hashlib::dict<Variable, ir::Value> placeholders;
	hashlib::pool<VariableBit> placeholder_bits;
	// Condition under which at least one explicit assignment to the bit
	// happened; used as the latch enable.
	hashlib::dict<VariableBit, ir::Net> assign_enables;

	bool may_assigned(const VariableBit &bit) const
	{
		return state.secondary_assignments.contains(bit);
	}

	bool def_assigned(const VariableBit &bit) const
	{
		return state.def_assigned.contains(bit);
	}

	ir::Net placeholder(const VariableBit &bit);
	ir::Net assign_enable(const VariableBit &bit);
	void record_assignment(const VariableBits &lvalue, const ir::Value &mask, ir::Net enabled);
	void record_secondary_assignment(
			const VariableBits &lvalue, const ir::Value &unmasked_rvalue, const ir::Value &mask);
	void materialize_placeholders(const VariableBits &bits);
	void finalize_placeholders();

	friend class EscapeTripwire;
	friend class CFGJoinStaging;
	friend class RegisterEscapeConstructGuard;
};

class EscapeTripwire {
public:
	explicit EscapeTripwire(ProceduralContext &context);
	~EscapeTripwire();

	bool engaged() const { return context.seen_escapes < threshold; }

private:
	ProceduralContext &context;
	int saved_seen_escapes;
	int threshold;
};

inline bool is_net_const(ir::Net net)
{
	return net == Trit::S0 || net == Trit::S1 || net == Trit::Sx;
}

inline bool is_net_def(ir::Net net)
{
	return net == Trit::S0 || net == Trit::S1;
}

// A single bit position in a match pattern: either a concrete net or a wildcard
struct PatternBit
{
	enum Kind { Concrete, Wildcard } kind;
	ir::Net net; // meaningful only when kind == Concrete

	PatternBit() : kind(Wildcard) {}
	PatternBit(ir::Net n) : kind(Concrete), net(n) {}
	static PatternBit wildcard() { return {}; }
	bool is_wildcard() const { return kind == Wildcard; }
	bool is_const() const { return kind == Wildcard || is_net_const(net); }
	bool operator==(const PatternBit &o) const
	{
		if (kind != o.kind)
			return false;
		return kind == Wildcard || net == o.net;
	}
	bool operator!=(const PatternBit &o) const { return !(*this == o); }
};

// A match pattern: sequence of PatternBit, used in case compare expressions and `inside` operators
struct ValuePattern
{
	std::vector<PatternBit> bits;

	ValuePattern() {}
	ValuePattern(ir::Net n) : bits{PatternBit(n)} {}
	ValuePattern(Trit t) : bits{PatternBit(ir::Net(t))} {}

	// All-concrete pattern from an ir::Value (no wildcards)
	ValuePattern(ir::Value v)
	{
		bits.reserve(v.size());
		for (uint64_t i = 0; i < v.size(); i++)
			bits.push_back(PatternBit(v[i]));
	}

	uint64_t size() const { return bits.size(); }
	bool empty() const { return bits.empty(); }

	bool is_fully_concrete() const;
	bool is_fully_def() const;
	bool is_fully_const() const;
	ir::Value to_value() const;
};

// Stages incoming CFG edges; their states are merged when the join is
// destroyed.
class CFGJoinStaging {
public:
	CFGJoinStaging(ProceduralContext &context, CFGPathPredicate::Ptr base_predicate);
	virtual ~CFGJoinStaging();

	void add_inedge(ProceduralState state);
	virtual void add_inedge(ProceduralState state,
			[[maybe_unused]] const std::vector<ValuePattern> &compares,
			[[maybe_unused]] std::optional<ir::Net> select = std::nullopt)
	{
		add_inedge(std::move(state));
	}


	CFGJoinStaging(const CFGJoinStaging &) = delete;
	CFGJoinStaging &operator=(const CFGJoinStaging &) = delete;

protected:
	ProceduralContext &context;
	CFGPathPredicate::Ptr base_predicate;
	std::vector<ProceduralState> inedges;
	bool finalized = false;
	EscapeTripwire escape_tripwire;

	virtual ir::Value mux_chunk(NetlistContext &netlist, const VariableChunk &chunk,
			const std::vector<ir::Value> &values, const std::vector<ir::Net> &path_selects);
	void finalize();
};

// Join for parallel case arms: each inedge optionally supplies a select signal
// for the Pmux; an inedge without a select is the background (default) value.
class ParallelCFGJoinStaging : public CFGJoinStaging {
public:
	using CFGJoinStaging::CFGJoinStaging;
	~ParallelCFGJoinStaging() override;

	using CFGJoinStaging::add_inedge;
	void add_inedge(ProceduralState state, const std::vector<ValuePattern> &compares,
			std::optional<ir::Net> select = std::nullopt) override;

protected:
	ir::Value mux_chunk(NetlistContext &netlist, const VariableChunk &chunk,
			const std::vector<ir::Value> &values,
			const std::vector<ir::Net> &path_selects) override;

private:
	std::vector<std::optional<ir::Net>> inedge_selects;
};

// Join for emitting a two-way Mux from if/else
class MuxCFGJoinStaging : public CFGJoinStaging {
public:
	MuxCFGJoinStaging(ProceduralContext &context, CFGPathPredicate::Ptr base_predicate,
			ir::Net condition);
	~MuxCFGJoinStaging() override;

protected:
	ir::Value mux_chunk(NetlistContext &netlist, const VariableChunk &chunk,
			const std::vector<ir::Value> &values,
			const std::vector<ir::Net> &path_selects) override;

private:
	ir::Net condition;
};

// Join for dense constant-pattern case statements, emits via Bmux
class BmuxCFGJoinStaging : public CFGJoinStaging {
public:
	BmuxCFGJoinStaging(ProceduralContext &context, CFGPathPredicate::Ptr base_predicate,
			ir::Value dispatch);
	~BmuxCFGJoinStaging() override;

	using CFGJoinStaging::add_inedge;
	void add_inedge(ProceduralState state, const std::vector<ValuePattern> &compares,
			std::optional<ir::Net> select = std::nullopt) override;

protected:
	ir::Value mux_chunk(NetlistContext &netlist, const VariableChunk &chunk,
			const std::vector<ir::Value> &values,
			const std::vector<ir::Net> &path_selects) override;

private:
	ir::Value dispatch;
	std::vector<std::vector<ValuePattern>> inedge_compares;
};

using EscapeConstructKind = ProceduralContext::EscapeFrame::EscapeConstructKind;

// guard for registering "escape constructs", i.e. loops and functions
// which are escapable via `break`, `continue` and `return`
class RegisterEscapeConstructGuard {
public:
	RegisterEscapeConstructGuard(ProceduralContext &context,
								 EscapeConstructKind kind,
								 const ast::SubroutineSymbol *subroutine,
								 CFGJoinStaging &target);
	RegisterEscapeConstructGuard(ProceduralContext &context,
								 EscapeConstructKind kind,
								 const ast::Statement *statement,
								 CFGJoinStaging &target);
	~RegisterEscapeConstructGuard();

private:
	ProceduralContext &context;
};

struct BackendGraphBuilderBase {
	virtual ~BackendGraphBuilderBase() = default;

	// Emits a node for SystemVerilog unary operator
	virtual ir::Value Unop(ast::UnaryOperator op, ir::Value a, bool a_signed, uint64_t y_width) = 0;

	// Emits a node for SystemVerilog binary operator
	virtual ir::Value Biop(ast::BinaryOperator op, ir::Value a, ir::Value b,
				   bool a_signed, bool b_signed, uint64_t y_width) = 0;

	// Demux the operand `a`, i.e. return a value of width `a.width() << s.width()`
	// where each `a`-sized slot is either zeroed out when inactive, or fed through
	// the value of `a` when active, and where the operand `s` selects the active slot.
	virtual ir::Value Demux(ir::Value a, ir::Value s) = 0;

	// Bitwise mux between `a` and `b` controlled by `s`. All operands and the return value
	// have the same width.
	virtual ir::Value Bwmux(ir::Value a, ir::Value b, ir::Value s) = 0;

	// Mux with addressing input `s`. Width of `a` must be a multiple of `1 << s.width()`
	// and the return value has width `a.width() / (1 << s.width())`
	virtual ir::Value Bmux(ir::Value a, ir::Value s) = 0;

	// Return value `a` shifted to the right by amount `s`. Shiftx pads the output with X
	// while Shift pads with zeroes.
	virtual ir::Value Shift(ir::Value a, ir::Value s, bool s_signed, uint64_t result_width) = 0;
	virtual ir::Value Shiftx(ir::Value a, ir::Value s, bool s_signed, uint64_t result_width) = 0;

	virtual ir::Value Mux(ir::Value a, ir::Value b, ir::Net s) = 0;

	// Parallel mux. `a` is the default word, `b` contains `s.size()`
	// words, and `s` selects between them. On a multi-hot `s` signal the
	// output is `X`.
	virtual ir::Value Pmux(ir::Value a, ir::Value b, ir::Value s)
	{
		assert(b.size() == a.size() * s.size());
		ir::Value ret = a;
		unsigned width = a.size();
		for (int i = (int)s.size() - 1; i >= 0; i--)
			ret = Mux(ret, b.extract(i * width, width), s[i]);
		return ret;
	}

    // Create a placeholder signal which will be connected to a driver using `connect` later
	virtual ir::Value add_placeholder_signal(uint64_t width, std::string_view name_suggestion=""sv, bool public_name=false) = 0;

    // `target` must be composed solely of signal bits created using add_placeholder_signal
	virtual void connect(ir::Value target, ir::Value source) = 0;

	// Set initialization on the driver of `signal`
	//
	// `signal` is exactly as returned from an earlier call to `add_placeholder_signal`
	virtual void set_initialization(ir::Value signal, TritVector init_value) = 0;

	// clang-format on
	virtual ir::Memory *add_memory(
			std::string_view name, uint64_t width, slang::ConstantRange range) = 0;
	virtual void add_read_port(ir::Memory *memory, ir::Value address, ir::Value data) = 0;
	virtual ir::WritePort *add_write_port(ir::Memory *memory, std::span<ir::WritePort *> preceding,
			bool clocked, bool clock_polarity, ir::Net clk, const ir::Value &enable,
			const ir::Value &address, const ir::Value &data) = 0;

	// Add initialization data on the given memory. The data starts
	// at bit position `base` which does not need be a word boundary
	virtual void add_memory_init(
			ir::Memory *memory, uint64_t bit_offset, bool big_endian, TritVector data) = 0;
	// clang-format off

	// Mark a placeholder signal as a module input port.
	virtual void add_input(std::string_view name, ir::Value signal) { (void)name; (void)signal; }

	// Create a module output port driven by the given signal.
	virtual void add_output(std::string_view name, ir::Value signal) { (void)name; (void)signal; }

	// Instantiate a blackbox cell with named port connections.
	struct PortConnection {
		std::string_view name;
		enum Direction { kInput, kOutput, kInOut } direction;
		ir::Value value;
	};

	struct ParameterValue {
		std::string name;
		TritVector value;

		// Indicates the parameter value is a string; some databases (at
		// least Yosys) use this to set a special flag on the constant
		bool is_string;
	};

	virtual void add_instance(std::string_view cell_type,
	                          std::vector<PortConnection> ports) {
		(void)cell_type; (void)ports;
	}

	virtual void instantiate_blackbox(std::string_view cell_type, std::string_view name,
									  std::span<PortConnection> port_connections,
									  std::span<ParameterValue> param_values) = 0;

	virtual void add_dual_edge_aldff(const std::string &base_name, ir::Net clk,
							 		 ir::Net aload, const ir::Value &d, const ir::Value &q,
							 		 const ir::Value &ad, bool aload_polarity) = 0;
	virtual void add_dff(std::string_view name, const ir::Net clk, const ir::Value &d,
		 		 const ir::Value &q, bool clk_polarity=true) = 0;
	virtual void add_dffe(std::string_view name, const ir::Net clk, const ir::Net en,
		 		  const ir::Value &d, const ir::Value &q, bool clk_polarity=true,
				  bool en_polarity=true) = 0;
	virtual void add_aldff(std::string_view name, const ir::Net clk, const ir::Net aload,
		   		   const ir::Value &d, const ir::Value &q, const ir::Value &ad,
				   bool clk_polarity = true, bool aload_polarity = true) = 0;
	virtual void add_aldffe(std::string_view name, const ir::Net clk, const ir::Net en,
				   const ir::Net aload,
				   const ir::Value &d, const ir::Value &q, const ir::Value &ad,
				   bool clk_polarity = true, bool en_polarity = true, bool aload_polarity = true) = 0;
	virtual void add_dffsre(std::string_view name, const ir::Net clk, const ir::Net en,
				   const ir::Net set, const ir::Net clear, const ir::Value &d, const ir::Value &q,
				   bool clk_polarity = true, bool set_polarity = true, bool clear_polarity = true,
				   bool set_over_clear = true) = 0;
	virtual void add_dlatch(std::string_view name, const ir::Net en, const ir::Value &d,
				   const ir::Value &q, bool en_polarity = true) = 0;
};

struct BackendGraphBuilder;

struct GraphBuilder {
	std::unique_ptr<BackendGraphBuilder> backend;
	~GraphBuilder();

	ir::Value Demux(ir::Value a, ir::Value s);
	ir::Value Bwmux(ir::Value a, ir::Value b, ir::Value s);
	ir::Value Bmux(ir::Value a, ir::Value s);
	ir::Value Shift(ir::Value a, ir::Value s, bool s_signed, uint64_t result_width);
	ir::Value Shiftx(ir::Value a, ir::Value s, bool s_signed, uint64_t result_width);
	ir::Net ReduceBool(ir::Value a);
	ir::Net Le(ir::Value a, ir::Value b, bool is_signed);
	ir::Net Ge(ir::Value a, ir::Value b, bool is_signed);
	ir::Net Lt(ir::Value a, ir::Value b, bool is_signed);
	ir::Net Eq(ir::Value a, ir::Value b);
	ir::Net LogicAnd(ir::Value a, ir::Value b);
	ir::Net LogicOr(ir::Value a, ir::Value b);
	ir::Net LogicNot(ir::Value a);
	// Bitwise operations which fold constants away bit by bit. The bits needing a
	// gate share a single cell, adjacent bits with equal inputs a single bit of it.
	ir::Value And(ir::Value a, ir::Value b);
	ir::Value Or(ir::Value a, ir::Value b);
	ir::Value Mux(ir::Value a, ir::Value b, ir::Net s);
	ir::Value Pmux(ir::Value a, ir::Value b, ir::Value s);
	ir::Value Neg(ir::Value a, bool signed_);
	ir::Value Not(ir::Value a);
	ir::Value Unop(ast::UnaryOperator op, ir::Value a, bool a_signed, uint64_t y_width);
	ir::Value Biop(ast::BinaryOperator op, ir::Value a, ir::Value b,
				 bool a_signed, bool b_signed, uint64_t y_width);
	ir::Value CountOnes(ir::Value sig, uint64_t result_width);
	ir::Value OneHot(ir::Value sig, uint64_t result_width);
	ir::Value OneHot0(ir::Value sig, uint64_t result_width);
	ir::Value Clog2(ir::Value sig, uint64_t result_width);

private:
	ir::Value FoldedBitwise(
			ast::BinaryOperator op, Trit identity, const ir::Value &a, const ir::Value &b);

public:
	void add_input(std::string_view name, ir::Value signal);
	void add_output(std::string_view name, ir::Value signal);
	void add_instance(std::string_view cell_type, std::vector<BackendGraphBuilderBase::PortConnection> ports);
	void add_dual_edge_aldff(const std::string &base_name, ir::Net clk,
							 ir::Net aload, const ir::Value &d, const ir::Value &q,
							 const ir::Value &ad, bool aload_polarity);
	void add_dff(std::string_view name, const ir::Net clk, const ir::Value &d,
				 const ir::Value &q, bool clk_polarity=true);
	void add_dffe(std::string_view name, const ir::Net clk, const ir::Net en,
				 const ir::Value &d, const ir::Value &q, bool clk_polarity=true,
				 bool en_polarity=true);
	void add_aldff(std::string_view name, const ir::Net clk, const ir::Net aload,
				   const ir::Value &d, const ir::Value &q, const ir::Value &ad,
				   bool clk_polarity = true, bool aload_polarity = true);
	void add_aldffe(std::string_view name, const ir::Net clk, const ir::Net en,
				   const ir::Net aload,
				   const ir::Value &d, const ir::Value &q, const ir::Value &ad,
				   bool clk_polarity = true, bool en_polarity = true, bool aload_polarity = true);
	void add_dffsre(std::string_view name, const ir::Net clk, const ir::Net en,
				   const ir::Net set, const ir::Net clear, const ir::Value &d, const ir::Value &q,
				   bool clk_polarity = true, bool set_polarity = true, bool clear_polarity = true,
				   bool set_over_clear = true);
	void add_dlatch(std::string_view name, const ir::Net en, const ir::Value &d,
				   const ir::Value &q, bool en_polarity = true);

    // Create a placeholder signal which will be connected to a driver using `connect` later
	ir::Value add_placeholder_signal(uint64_t width, std::string_view name_suggestion=""sv, bool public_name=false);

    // `target` must be composed solely of signal bits created using add_placeholder_signal
	void connect(ir::Value target, ir::Value source);

	// Set initialization on a signal previously returned from `add_placeholder_signal`;
	// caller is responsible for making sure defined (non-X) initialization is only ever
	// applied to signal bits directly driven by a register
	void set_initialization(ir::Value signal, TritVector init_value);

};

class DiagnosticIssuer {
	using DiagCode = slang::DiagCode;
	using Diagnostic = slang::Diagnostic;
	using Diagnostics = slang::Diagnostics;
	using SourceRange = slang::SourceRange;
	using SourceLocation = slang::SourceLocation;
public:
	Diagnostic& add_diag(DiagCode code, SourceLocation location);
	Diagnostic& add_diag(DiagCode code, SourceRange sourceRange);
	void add_diag(Diagnostic diag);
	void add_diagnostics(const Diagnostics &diags);
	void report_into(slang::DiagnosticEngine &engine);
	std::vector<Diagnostic> issued_diagnostics;
};

#define UDP_HANDL(x) x(error) x(blackboxes)
SLANG_ENUM(UdpHandleMode, UDP_HANDL)
#undef UDP_HANDL

struct SynthesisSettings {
	std::optional<bool> dump_ast;
	std::optional<bool> no_proc;
	std::optional<bool> compat_mode;
	std::optional<bool> keep_hierarchy;
	std::optional<bool> best_effort_hierarchy;
	std::optional<bool> ignore_timing;
	std::optional<bool> ignore_initial;
	std::optional<bool> ignore_assertions;
	std::optional<int> unroll_limit_;
	std::optional<int> call_depth_limit_;
	std::optional<bool> extern_modules;
	std::optional<bool> no_implicit_memories;
	std::optional<bool> empty_blackboxes;
	std::optional<bool> ast_compilation_only;
	std::optional<bool> no_default_translate_off;
	std::optional<bool> allow_dual_edge_ff;
	std::optional<bool> allow_always_comb_latches;
	std::optional<bool> no_synthesis_define;
	std::optional<bool> formal;
	std::optional<UdpHandleMode> udp_handling;
	// pass std::less<> to enable transparent lookup
	std::set<std::string, std::less<>> blackboxed_modules;
	bool disable_instance_caching = false;

	enum HierMode {
		NONE,
		BEST_EFFORT,
		ALL
	};

	HierMode hierarchy_mode()
	{
		if (keep_hierarchy.value_or(false))
			return ALL;
		if (best_effort_hierarchy.value_or(false))
			return BEST_EFFORT;
		return NONE;
	}

	int unroll_limit() {
		return unroll_limit_.value_or(4000);
	}

	int call_depth_limit() {
		return call_depth_limit_.value_or(100);
	}

	void addOptions(slang::CommandLine &cmdLine);
};

struct SynthesisSettings;
struct NetlistContext : GraphBuilder, public DiagnosticIssuer {
	VariableIndex variables;
	SynthesisSettings &settings;
	ast::Compilation &compilation;
	const slang::SourceManager &source_mgr();
	const ast::InstanceSymbol &realm_instance;

	// The instance body to which the netlist under construction corresponds.
	//
	// This instance body will be upstream of all the AST nodes we are processing
	// and it may or may not be the direct containing body.
	const ast::InstanceBodySymbol &realm;

	// The background evaluation context. For procedures we will be constructing
	// other specialized contexts.
	EvalContext eval;

	// Returns an ID string to use in the netlist to represent the given symbol.
	std::string id(const ast::Symbol &sym);
	std::string id(const ast::ValueSymbol &sym);
	std::string unescaped_id(const ast::Symbol &sym);
	std::string hdlname(const ast::Symbol &sym);

	const ir::Value &add_wire(const ast::ValueSymbol &sym);
	const ir::Value &wire(const ast::Symbol &sym);
	ir::Value convert_static(VariableBits bits);

	using DeferredDriverFn = std::function<void(ir::Value)>;
	struct DeferredDriver {
		uint64_t base;
		uint64_t length;
		DeferredDriverFn emit;
	};

	// Function-local static variables (including formal arguments and the
	// implicit return value) get their signal and drivers materialized lazily,
	// only when their signal is actually read. Without a reader the values are
	// only used through procedural state inside inlined function calls.
	bool is_deferred_symbol(const ast::ValueSymbol &sym) const;
	void emit_or_defer_driver(const VariableChunk &chunk, const ast::Symbol *attr_source,
			DeferredDriverFn emit);
	void flush_deferred_drivers(const ast::Symbol *symbol, ir::Value signal);
	hashlib::dict<const ast::Symbol*, std::vector<DeferredDriver>> deferred_drivers;

	hashlib::dict<const ast::Symbol*, ir::Memory *> emitted_mems;

	// Used to implement modports on `realm`, populated in `prepare_interface_ports`
	hashlib::dict<const ast::Scope*, std::string> scopes_remap;

	// Cache per-symbol signal
	hashlib::dict<const ast::Symbol*, ir::Value> wire_cache;

	VariableBitArray<bool> driven_variables{false};

	// Driven by a register, including a latch
	VariableBitArray<bool> register_driven_variables{false};

	// wor/wand support
	hashlib::dict<VariableBit, ir::Value> special_net_drivers;
	std::vector<const ast::NetSymbol *> special_net_symbols;

	// Initial variable state
	VariableBitArray<Trit> initial_state{Trit::Sx};


	// Flag to disable elaboration; we set this when `scopes_remap` is
	// incomplete due to prior errors
	bool disabled = false;

	NetlistContext(std::unique_ptr<BackendGraphBuilder> backend,
		SynthesisSettings &settings,
		ast::Compilation &compilation,
		const ast::InstanceSymbol &instance);

	NetlistContext(NetlistContext &other,
		const ast::InstanceSymbol &instance);

	~NetlistContext();

	NetlistContext(const NetlistContext&) = delete;
	NetlistContext& operator=(const NetlistContext&) = delete;

	hashlib::pool<const ast::Symbol *> detected_memories;
	bool is_inferred_memory(const ast::Symbol &symbol);
	bool is_inferred_memory(const ast::Expression &expr);

	bool is_blackbox(const ast::DefinitionSymbol &sym, slang::Diagnostic *why_blackbox=nullptr);
	bool should_dissolve(const ast::InstanceSymbol &sym, slang::Diagnostic *why_not_dissolved=nullptr);
	std::vector<const ast::InstanceSymbol *> collect_nondissolved_instances();

	// Find the "realm" for the given symbol, i.e. the containing instance body
	// which is not getting dissolved during netlist emission. If we are fully flattening
	// this will be the top module.
	const ast::InstanceBodySymbol *find_symbol_realm(const ast::Symbol &symbol);
	const ast::InstanceBodySymbol &find_common_ancestor(const ast::InstanceBodySymbol &a, const ast::InstanceBodySymbol &b);
	bool check_hier_ref(const ast::ValueSymbol &symbol, slang::SourceRange range, bool silent=false);

	void register_driven(const VariableBits &vbits);
	void register_driven(const ast::Symbol &symbol);
	void add_continuous_driver(VariableBits lhs, ir::Value rhs);

	TritVector convert_svint(const slang::SVInt &svint, slang::SourceLocation loc);
	const std::optional<TritVector> convert_const(const slang::ConstantValue &constval, slang::SourceLocation loc);

	void prepare_interface_ports();
};

// slang_frontend.cc
ir::Net matches_pattern(NetlistContext &builder, const ValuePattern &pattern, ir::Value &value);
ir::Value inside_comparison(EvalContext &eval, ir::Value left, const ast::Expression &expr);
extern std::string hierpath_relative_to(const ast::Scope *relative_to, const ast::Scope *scope);
std::string format_src(const slang::SourceManager *sm, slang::SourceRange source_range);
#ifndef SLANG_NO_YOSYS
SrcHandle make_src(RTLIL::Module *owner, const slang::SourceManager *sm, slang::SourceRange source_range);
SrcHandle make_src(NetlistContext &netlist, slang::SourceRange source_range);
SrcHandle make_src(NetlistContext &netlist, const std::vector<slang::SourceLocation> &locs);
void transfer_attrs(NetlistContext &netlist, const ast::Symbol &from, RTLIL::AttrObject *to);
void transfer_attrs(NetlistContext &netlist, const ast::Statement &from, RTLIL::AttrObject *to);
void transfer_attrs(NetlistContext &netlist, const ast::Expression &from, RTLIL::AttrObject *to);
#endif
void transfer_attrs(NetlistContext &netlist, const ast::Symbol &from, AttributeGuard &guard);
void transfer_attrs(NetlistContext &netlist, const ast::Statement &from, AttributeGuard &guard);
void transfer_attrs(NetlistContext &netlist, const ast::Expression &from, AttributeGuard &guard);
uint64_t bitstream_member_offset(const ast::FieldSymbol &member);
bool is_special_net_type(const ast::NetType &type);
bool is_special_net(const ast::Symbol &symbol);
void finalize_special_nets(NetlistContext &netlist);

// blackboxes.cc
#ifndef SLANG_NO_YOSYS
extern void import_blackboxes_from_rtlil(slang::SourceManager &mgr, ast::Compilation &target, RTLIL::Design *source);
#endif
extern bool is_decl_empty_module(const slang::syntax::SyntaxNode &syntax);
#ifndef SLANG_NO_YOSYS
extern void export_blackbox_to_rtlil(NetlistContext &netlist, const ast::InstanceSymbol &inst, RTLIL::Design *target);
#endif

// abort_helpers.cc/slang_frontend.cc
[[noreturn]] void error_(const char *file, int line, const char *condition);
[[noreturn]] void error_on_node_(const ast::Symbol &obj, const char *file, int line, const char *condition);
[[noreturn]] void error_on_node_(const ast::Expression &obj, const char *file, int line, const char *condition);
[[noreturn]] void error_on_node_(const ast::Statement &obj, const char *file, int line, const char *condition);
[[noreturn]] void error_on_node_(const ast::TimingControl &obj, const char *file, int line, const char *condition);
#define require(obj, property) do { if (!(property)) error_on_node_(obj, __FILE__, __LINE__, #property); } while(0)
#define unimplemented(obj) do { slang_frontend::error_on_node_(obj, __FILE__, __LINE__, NULL); } while (0)
#define ast_invariant(obj, property) require(obj, property)
#define ast_unreachable(obj) unimplemented(obj)
#define assert_invariant(property) do { if (!(property)) error_(__FILE__, __LINE__, #property); } while (0)

[[noreturn]] void wire_missing_(NetlistContext &netlist, const ast::Symbol &symbol, const char *file, int line);
#define wire_missing(netlist, symbol) do { wire_missing_(netlist, symbol, __FILE__, __LINE__); } while (0)

// naming.cc
typedef std::pair<VariableChunk, std::string> NamedChunk;
std::vector<NamedChunk> generate_subfield_names(VariableChunk chunk, const ast::Type *type);

// initialization.cc
void evaluate_decl_initializers(NetlistContext &netlist);
void finalize_variable_initialization(NetlistContext &netlist);

// addressing.cc
class AddressingResolver {
public:
	AddressingResolver(EvalContext &eval, const ast::ElementSelectExpression &sel);
	AddressingResolver(EvalContext &eval, const ast::RangeSelectExpression &sel);

	ir::Value shift_up(ir::Value val, bool oor_undef, uint64_t output_len);
	ir::Value demux(ir::Value val, uint64_t output_len);
	ir::Value mux(ir::Value val, uint64_t output_len);
	ir::Value shift_down(ir::Value val, uint64_t output_len);
	template <typename Bundle> Bundle extract(Bundle val, uint64_t width);

	bool is_static();

	slang::ConstantRange range;
	uint64_t stride = 1;
private:
	void interpret_index(ir::Value signal, int64_t width_down = 1, int64_t width_up = 1);

	ir::Value shift_up_bitwise(ir::Value val, bool oor_undef, uint64_t output_len);
	ir::Value shift_down_bitwise(ir::Value val, uint64_t output_len);
	ir::Value raw_demux(ir::Value val, int64_t from, int64_t to);
	ir::Value raw_mux(ir::Value val, int64_t from, int64_t to, uint64_t stride);
	ir::Value embed(ir::Value val, uint64_t output_len, uint64_t stride, Trit padding);

	// these summed together are the zero-based index of the bottom item
	// of the selection
	ir::Value raw_signal;
	int64_t base_offset;

	const ast::Expression &expr;
	EvalContext &eval;
	NetlistContext &netlist;
};

// procedural.cc
void assign_to_lvalue_with_masking(const ast::AssignmentExpression &assign,
								   ProceduralContext &context, LValue &lvalue,
								   ir::Value rvalue, ir::Value mask, bool blocking);

// lvalue.cc
class LValue {
public:
	~LValue() = default;
	LValue(LValue &&) = default;
	LValue &operator=(LValue &&) = default;

	static std::optional<LValue> analyze(EvalContext &context, const ast::Expression &expr, bool silent=false);

	static LValue variable(Variable variable);
	static LValue concatenation(std::vector<LValue> elements);
	static LValue rangeSelect(LValue inner, AddressingResolver resolver, uint64_t bitsize);
	static LValue memberAccess(LValue inner, uint64_t base_offset, uint64_t bitsize);
	static LValue memoryWrite(Variable variable, ir::Value address, uint64_t bitsize);

	bool is_static();
	bool is_contiguous_slice();

	// Only available if is_static() true
	VariableBits evaluate_vbits();

private:
	struct Concatenation {
		std::vector<LValue> elements;
	};

	struct RangeSelect {
		std::unique_ptr<AddressingResolver> resolver;
		std::unique_ptr<LValue> inner;
	};

	struct MemberAccess {
		uint64_t base_offset;
		std::unique_ptr<LValue> inner;
	};

	struct MemoryWrite {
		Variable target;
		ir::Value address;
	};

	std::variant<Variable, Concatenation, RangeSelect, MemberAccess, MemoryWrite> descriptor;
	uint64_t bitsize;
	bool static_;
	bool contiguous_slice_;

	LValue(decltype(descriptor) descriptor, uint64_t bitsize, bool static_, bool contiguous_slice_)
		: descriptor(std::move(descriptor)), bitsize(bitsize), static_(static_), contiguous_slice_(contiguous_slice_) {}

	friend void assign_to_lvalue_with_masking(const ast::AssignmentExpression &assign,
								   ProceduralContext &context, LValue &lvalue,
								   ir::Value rvalue, ir::Value mask, bool blocking);
};

// sva.cc
void process_sva_property(const ast::ConcurrentAssertionStatement &statement,
						  const ast::StatementBlockSymbol *block,
						  ProceduralContext &procedural, const ast::AssertionExpr &expr);
void process_freestanding_sva_property(NetlistContext &netlist,
									   const ast::ConcurrentAssertionStatement &statement,
						  			   const ast::StatementBlockSymbol *block);

// slang_frontend.cc
struct HierarchyQueue {
	template<class... Args>
	std::pair<NetlistContext&, bool> get_or_emplace(const ast::InstanceBodySymbol *symbol, Args&&... args)
	{
		if (netlists.count(symbol)) {
			return {*netlists.at(symbol), false};
		} else {
			NetlistContext *ref = new NetlistContext(std::forward<Args>(args)...);
			netlists[symbol] = ref;
			queue.push_back(ref);
			return {*ref, true};
		}
	}

	~HierarchyQueue()
	{
		for (auto netlist : queue)
			delete netlist;
	}

	std::map<const ast::InstanceBodySymbol *, NetlistContext *> netlists;
	std::vector<NetlistContext *> queue;
};

const std::string module_type_id(const ast::InstanceBodySymbol &sym);
void catch_forbidden_options(slang::driver::Driver &driver);
void fixup_options(SynthesisSettings &settings, slang::driver::Driver &driver);
const ast::InstanceBodySymbol &get_instance_body(SynthesisSettings &settings, const ast::InstanceSymbol &instance);
void populate_netlist(HierarchyQueue &hqueue, NetlistContext &netlist);
void add_internal_symbols(NetlistContext &netlist, const ast::InstanceBodySymbol &body);

};
