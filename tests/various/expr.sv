// This file tests the mapping of SystemVerilog expressions onto
// the internal Yosys cell library.
//
// Each expression passed in argument to `$t` is evaluated twice:
// The result of slang's constant evaluation is checked to agree
// with the result obtained by evaluating the mapped Yosys cells.
//
// Nets and static variables cannot be used; but functions, automatic
// variables, and localparams can be.

module top;

function [7:0] f1();
	f1 = 8'hab;
endfunction;

initial $t(f1());

// unary
initial begin
	$t(-7);
	$t(-4'hf);
	$t(-4'he);
	$t(!(-4));
	$t(!0);
	$t(|3'd0);
	$t(|3'd1);
	$t(|3'd3);
	$t(&3'd0);
	$t(&3'd6);
	$t(&3'd7);
	$t(~&3'd0);
	$t(~&3'd6);
	$t(~&3'd7);
	$t(~|3'd0);
	$t(~|3'd1);
	$t(~|3'd3);
	$t(~^3'd0);
	$t(~^3'd1);
	$t(~^3'd3);
	$t(^3'd0);
	$t(^3'd1);
	$t(^3'd3);
	$t(^4'b1x0x);
	$t(&4'b1x1x);
	$t(|4'b0x0x);
	$t(~&4'b1x1x);
	$t(~|4'b0x0x);
	$t(~^4'b1x0x);
	$t(^~4'b1x0x);
	$t(!4'b0x);
	$t(!4'b1x);
	$t(!4'bxxxx);
	$t(+(3'd3));
end

// binary
initial begin
	$t(-1 + -1);
	$t(-8'd1 + 1);
	$t(8'shff + $unsigned(1));
	$t((8'd5 - 8'd8) + 16'd1);
	$t(3'd1 * 8'd7);
	$t(8'hAB + 8'hx);
	$t(8'hAB - 8'hx);
	$t(8'hAB * 8'hx);
	$t(13 / 4);
	$t(-13 / 4);
	$t(13 / -4);
	$t(-13 / -4);
	$t(13 % 4);
	$t(-13 % 4);
	$t(13 % -4);
	$t(-13 % -4);
	$t(16'd123 & 16'd71);
	$t(16'd123 | 16'd71);
	$t(16'd123 ^ 16'd71);
	$t(16'd123 ~^ 16'd71);
	$t(1'b1 && 1'b1);
	$t(4'b0x00 && 1'b1);
	$t(4'b0x00 && 1'b0);
	$t(4'b1x00 || 1'b0);
	$t(4'b0x00 || 1'b1);
	$t(4'b0x00 && 4'b1x00);
	$t(4'b0x00 || 4'b1x00);
	$t(4'hf > -11);
	$t(-1 > 7);
	$t(3 > 3);
	$t(4'hf >= -11);
	$t(-1 >= 7);
	$t(3 >= 3);
	$t(4'hf < -11);
	$t(-1 < 7);
	$t(3 < 3);
	$t(4'hf <= -11);
	$t(-1 <= 7);
	$t(3 <= 3);
	$t(2 -> 1);
	$t(0 -> 3);
	$t(-1 -> 0);
	$t(0 -> 0);
	$t(2 <-> 1);
	$t(0 <-> 3);
	$t(-1 <-> 0);
	$t(0 <-> 0);
	$t(2 <-> 1);
	$t(0 <-> 3);
	$t(-1 <-> 0);
	$t(8'd1 << 5);
	$t(-8'h2 << 3);
	$t(8'd1 >> 5);
	$t(-8'd2 >> 3);
	$t(8'd1 <<< 5);
	$t(-8'd2 <<< 3);
	$t(8'd1 >>> 5);
	$t(-8'd2 >>> 3);
	$t(8'hAB << 8'hx);
	$t(8'hAB >> 8'hx);
	$t(-8'sd2 <<< 8'hx);
	$t(-8'sd2 >>> 8'hx);
	$t(-32'sd2 >>> 20);
	$t(32'h1234_5678 << 20);
	$t(2'd1 == 8'd2);
	$t(-2'd1 == 8'hff);
	$t(4'b1x0x === 4'b1x0x);
	$t(4'b1x0x !== 4'b1x00);
	$t(3**2);
	$t(-3**2);
	$t(-3**-2);
	$t(-3**-7);
	$t(-3**0);
	$t(0**7);
end

typedef logic [7:0] byte_t;

initial begin
	$t(byte_t'({<<1{8'hd6}}));
	$t(byte_t'({>>1{8'hd6}}));
	$t(byte_t'({<<2{8'hd6}}));
	$t(byte_t'({>>2{8'hd6}}));
	$t(byte_t'({>>3{8'hd6}}));
	$t(byte_t'({<<3{8'hd6}}));
	$t(byte_t'({>>5{8'hd6}}));
	$t(byte_t'({<<5{8'hd6}}));
end

function [7:0] stream1();
	stream1 = {<<1{8'hd6}};
endfunction
function [7:0] stream2();
	stream2 = {>>1{7'h56}};
endfunction
function [7:0] stream3();
	stream3 = {<<2{8'hd6}};
endfunction
function [7:0] stream4();
	stream4 = {>>2{8'hd6}};
endfunction

initial begin
	$t(stream1());
	$t(stream2());
	$t(stream3());
	$t(stream4());
end

function [7:0] stream5();
	{<<1{stream5}} = 8'hd6;
endfunction
function [7:0] stream6();
	{>>1{stream6}} = 9'h56;
endfunction
function [7:0] stream7();
	{<<2{stream7}} = 8'hd6;
endfunction
function [7:0] stream8();
	{>>2{stream8}} = 8'hd6;
endfunction

initial begin
	$t(stream5());
	$t(stream6());
	$t(stream7());
	$t(stream8());
end

// nested streaming
initial $t(byte_t'({>>3{4'h6, {>>2{4'h7}}}}));

function automatic [7:0] f();
    logic [4:0] data[2] = '{12, 43};
	logic [4:0] a, b;
	'{ a, b } = data;
	return {a, b};
endfunction
initial $t(f());

initial begin
	$t(4'b0110 ==? 4'b0z10);
	$t(4'b0010 ==? 4'b0z10);
	$t(4'b1110 ==? 4'b0z10);
	$t(4'b0101 ==? 4'bzz01);
	$t(4'b1001 ==? 4'bzz01);
	$t(4'b1011 ==? 4'bzz01);
	$t(4'bzzzz ==? 4'b0000);
	$t(4'b0110 ==? 4'b0x10);
	$t(4'b0010 ==? 4'b0x10);
	$t(4'b1110 ==? 4'b0x10);
	$t(4'b0101 ==? 4'bxx01);
	$t(4'b1001 ==? 4'bxx01);
	$t(4'b1011 ==? 4'bxx01);
	$t(4'bxxxx ==? 4'b0000);
end

function automatic [15:0] decrpre(logic [7:0] v);
	logic [7:0] a;
	logic [7:0] b;
	a = v--;
	b = v;
	return {a, b};
endfunction

function automatic [15:0] decrpost(logic [7:0] v);
	logic [7:0] a;
	logic [7:0] b;
	a = --v;
	b = v;
	return {a, b};
endfunction

function automatic [15:0] incrpre(logic [7:0] v);
	logic [7:0] a;
	logic [7:0] b;
	a = v++;
	b = v;
	return {a, b};
endfunction

function automatic [15:0] incrpost(logic [7:0] v);
	logic [7:0] a;
	logic [7:0] b;
	a = ++v;
	b = v;
	return {a, b};
endfunction

initial begin
	$t(decrpre(8'h7));
	$t(decrpost(8'h7));
	$t(incrpre(8'h7));
	$t(incrpost(8'h7));
end

// casting and signedness
parameter type hpdcache_mem_id_t = logic [3:0];
function logic f2();
	automatic hpdcache_mem_id_t icache_miss_id_i;
	icache_miss_id_i = hpdcache_mem_id_t'(1 << 3);
	return (8 == int'(icache_miss_id_i));
endfunction
initial $t(f2());

// unpacked struct member access
typedef struct {
    logic a;
    logic [1:0] b;
    logic c;
    logic d;
} unpacked_t;
function logic [4:0] f3();
	unpacked_t x;
	x = unpacked_t'(5'b1x100);
	return {x.a, x.c, x.d, x.b};
endfunction
initial $t(f3());

// unpacked struct write
function unpacked_t f4();
    unpacked_t x;
    x.a = 1'bx;
    x.b = 2'b01;
    x.c = 1'bx;
    x.d = 1'b0;
    return x;
endfunction
initial $t(f4());

// foreach
function int f5();
	automatic logic [3:0] g[2:0][0:3] = '{
		'{0, 5, 2, 4},
		'{3, 1, 1, 1},
		'{9, 6, 0, 2}
	};
	automatic int acc = 0;
	foreach (g[i, j, k]) begin
		acc = (acc << 1) ^ (acc + g[i][j][k]);
	end
    return acc;
endfunction
initial $t(f5());
// foreach
function int f6();
	automatic logic [3:0] g[1:-1][-3:0] = '{
		'{0, 5, 2, 4},
		'{3, 1, 1, 1},
		'{9, 6, 0, 2}
	};
	automatic int acc = 0;
	foreach (g[i, j, k]) begin
		acc = (acc << 1) ^ (acc + i ^ (j << 1) ^ (k << 2));
	end
    return acc;
endfunction
initial $t(f6());

// order of operations
function automatic int f7();
	f7 = 6;
	f7[f7++] = 1;
endfunction
initial $t(f7());
function automatic int f8();
	automatic int j = 5;
	f8 = 6;
	{f8[j++], f8[j++], f8[j++]} = 3;
endfunction
initial $t(f8());
function automatic int f9();
	automatic int j = 2;
	{j[j++], j[j++], j[j++]} = 3'b111;
	f9 = j;
endfunction
initial $t(f9());
function automatic int f10();
	automatic int a = 1;
	automatic int foo[4][4];
	foo = '{default: 0};
	foo[2][1] = 77;
	foo[a++][a++] = 99;
	f10 = foo[2][1];
endfunction
initial $t(f10());
function automatic [11:0] f11();
    automatic logic [3:0] i = 4'd0;
    f11 = {i++, i++, i++};
endfunction
initial $t(f11());
function automatic [11:0] f12();
    automatic logic [3:0] i = 4'd0;
    f12 = {>>4{i++, i++, i++}};
endfunction
initial $t(f12());
function automatic [11:0] f13();
    automatic logic [3:0] i = 4'd0;
    f13 = {<<4{i++, i++, i++}};
endfunction
initial $t(f13());
function automatic [15:0] f14();
    automatic int j = 0;
    automatic logic [11:0] v = 12'b0;
    {>>4{v[4*(j++) +: 4], v[4*(j++) +: 4], v[4*(j++) +: 4]}} = 12'h123;
    f14 = {v, 4'(j)};
endfunction
initial $t(f14());
function automatic [15:0] f15();
    automatic int j = 0;
    automatic logic [11:0] v = 12'b0;
    {<<4{v[j++ +: 4], v[j++ +: 4], v[j++ +: 4]}} = 12'h123;
    f15 = {v, 4'(j)};
endfunction
initial $t(f15());

function automatic [7:0] f16();
    logic [3:0] a = 4'h1;
    logic [3:0] b = 4'h2;
    logic [3:0] c = 4'h3;
    a += (b += c);
    f16 = {a, b};
endfunction
initial $t(f16());

function automatic [13:0] f17();
    logic [3:0] slots [0:1];
    logic [1:0] i = 2'd0;
    logic [3:0] j = 4'h0;
    slots[0] = 4'h1;
    slots[1] = 4'h2;
    slots[i++] += (j += 4'h3);
    f17 = {i, j, slots[0], slots[1]};
endfunction
initial $t(f17());

typedef struct packed {
    logic [1:0] x;
    logic [1:0] y;
} inner2_t;

typedef struct packed {
    inner2_t inner;
    logic [1:0] z;
} outer6_t;

typedef struct packed {
    logic [7:0] x;
    logic [7:0] y;
} pair8_t;

typedef struct packed {
    logic signed [3:0] s;
    logic [3:0] u;
} mixed4_t;

function automatic [2:0] f18();
    logic a = 1'b1;
    logic b = 1'b0;
    logic c = 1'b0;
    logic [2:0] x = 3'b011;
    '{a, b, c} += x;
    f18 = {a, b, c};
endfunction
initial $t(f18());

function automatic [5:0] f19();
    logic [1:0] a = 2'h1;
    logic [1:0] b = 2'h2;
    logic [1:0] c = 2'h3;
    outer6_t v = outer6_t'(6'h01);
    '{'{a, b}, c} += v;
    f19 = {a, b, c};
endfunction
initial $t(f19());

function automatic [17:0] f20();
    logic [7:0] slots [0:1];
    logic [1:0] i = 2'd0;
    pair8_t v = pair8_t'(8'h03);
    slots[0] = 8'h11;
    slots[1] = 8'h22;
    '{slots[i++], slots[1]} += v;
    f20 = {i, slots[0], slots[1]};
endfunction
initial $t(f20());

function automatic [7:0] f21();
    logic [3:0] a = 4'h5;
    logic [3:0] b = 4'h3;
    mixed4_t v = mixed4_t'(8'h07);
    '{a, b} += v;
    f21 = {a, b};
endfunction
initial $t(f21());

function automatic [7:0] f22();
    mixed4_t v = mixed4_t'(8'h12);
    logic [3:0] x = 4'h3;
    v.s += x;
    v.u ^= x;
    f22 = v;
endfunction
initial $t(f22());

function automatic [10:0] f23();
    logic [7:0] v = 8'h96;
    logic [2:0] i = 3'd2;
    logic [3:0] x = 4'h3;
    v[i +: 4] += x;
    f23 = {i, v};
endfunction
initial $t(f23());

function automatic [10:0] f24();
    logic [7:0] v = 8'h96;
    logic [2:0] i = 3'd2;
    logic x = 1'b1;
    v[i +: 1] ^= x;
    f24 = {i, v};
endfunction
initial $t(f24());

function automatic [11:0] f25();
    logic [3:0] arr [0:1];
    logic [3:0] i = 4'd0;
    arr[0] = 4'h0;
    arr[1] = 4'h0;
    arr[i++][i++ +: 2] += 2'd1;
    f25 = {i, arr[0], arr[1]};
endfunction
initial $t(f25());

function automatic [7:0] f26();
    logic [3:0] arr [0:1][0:1];
    logic [3:0] i = 4'd0;
    arr[0][0] = 4'h1;
    arr[0][1] = 4'h2;
    arr[1][0] = 4'h3;
    arr[1][1] = 4'h4;
    f26 = {arr[i++][i++], i};
endfunction
initial $t(f26());

function automatic [5:0] f27();
    logic [3:0] arr [0:1];
    logic [3:0] i = 4'd0;
    arr[0] = 4'h6;
    arr[1] = 4'h4;
    f27 = {arr[i++][i++ +: 2], i};
endfunction
initial $t(f27());

function automatic [13:0] f28();
    logic [3:0] slots [0:1];
    logic [1:0] i = 2'd0;
    logic [3:0] prev;
    slots[0] = 4'h1;
    slots[1] = 4'h2;
    prev = slots[i++]++;
    f28 = {i, prev, slots[0], slots[1]};
endfunction
initial $t(f28());

function automatic [13:0] f29();
    logic [3:0] slots [0:1];
    logic [1:0] i = 2'd0;
    logic [3:0] next;
    slots[0] = 4'h5;
    slots[1] = 4'h9;
    next = --slots[++i];
    f29 = {i, next, slots[0], slots[1]};
endfunction
initial $t(f29());

function automatic [13:0] f30();
    logic [3:0] slots [0:1];
    logic [1:0] i = 2'd0;
    logic [3:0] prev;
    slots[0] = 4'h5;
    slots[1] = 4'h9;
    prev = slots[i++]--;
    f30 = {i, prev, slots[0], slots[1]};
endfunction
initial $t(f30());

function automatic [13:0] f31();
    logic [3:0] slots [0:1];
    logic [1:0] i = 2'd0;
    logic [3:0] next;
    slots[0] = 4'h5;
    slots[1] = 4'h9;
    next = ++slots[++i];
    f31 = {i, next, slots[0], slots[1]};
endfunction
initial $t(f31());

initial begin
	$t($onehot({1'b1, 64'b0}));
	$t($onehot({1'b1, 63'b0, 1'b1}));
	$t($onehot0({1'b1, 63'b0, 1'b1}));
	$t($onehot0({63'b0, 1'b1, 1'b1}));
	$t($clog2({1'b1, 63'b0, 1'b1}));
end

endmodule
